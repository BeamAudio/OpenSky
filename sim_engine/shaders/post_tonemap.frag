#version 460 core

in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
layout(location = 1) out vec4 out_history; // Linear HDR RGB + reverse-Z depth in A

layout(binding = 0) uniform sampler2D u_scene_tex;
layout(binding = 1) uniform sampler2D u_cloud_tex;  // Quarter-res temporally reprojected volumetric clouds
layout(binding = 2) uniform sampler2D u_lut_tex;    // 256x4 monotonic 1D RGB Spain filmic curve
layout(binding = 3) uniform sampler2D u_scene_depth;// Reverse-Z scene depth for crepuscular sun-shaft scattering!
layout(binding = 4) uniform sampler2D u_history_tex;
layout(binding = 5) uniform sampler2D u_cloud_depth;

uniform float u_exposure;
uniform vec4 u_sun_uv_vis; // xy = projected sun screen UV, z = front-hemisphere visibility [0..1], w = sun elev vis [0..1]
uniform vec3 u_haze_warm;
uniform mat4 u_inv_vp;
uniform mat4 u_prev_vp;
uniform vec3 u_camera_delta; // Current aircraft origin minus previous origin in ENU render axes
uniform int u_history_valid;
uniform int u_aa_mode; // 0 = spatial FXAA, 1 = balanced TAA, 2 = crisp TAA

// F3 (Ultra) only: project every opaque surface toward the sun into the published
// cloud column slice and recover Beer-Lambert transmittance. Applying this here,
// after opaque geometry and before the cloud composite, keeps terrain/roads/
// buildings/vegetation/aircraft on one authoritative shadow (shader AGENTS.md #2).
layout(binding = 6) uniform sampler2DArray u_atmo_field;
layout(binding = 7) uniform sampler2DArray u_prev_atmo_field;
layout(binding = 8) uniform sampler2DArray u_atmo_local_field;
layout(binding = 9) uniform sampler2DArray u_prev_atmo_local_field;
uniform vec2 u_cam_en;
uniform float u_cam_alt_m;
uniform vec3 u_sun_dir;
uniform vec2 u_cloud_advect;
uniform vec4 u_atmo_domain;
uniform vec4 u_atmo_local_domain;
uniform float u_field_blend;
uniform float u_cloud_cov;
uniform float u_cloud_base_m;
uniform float u_frame_phase;
uniform int u_cloud_shadow_enable;

// Blender / Godot AgX Filmic Tonemapper (clean golden highlight rolloff, zero blown-out neon whites!)
vec3 agx_tonemap(vec3 val) {
    val = max(val, vec3(0.0));
    const mat3 agx_mat = mat3(
        vec3(0.84247906, 0.04232824, 0.04237565),
        vec3(0.07843360, 0.87846864, 0.07843360),
        vec3(0.07922375, 0.07916613, 0.87914297)
    );
    const mat3 agx_mat_inv = mat3(
        vec3( 1.19687900, -0.05289685, -0.05297163),
        vec3(-0.09802088,  1.15190313, -0.09804345),
        vec3(-0.09902975, -0.09896118,  1.15107367)
    );
    vec3 v = agx_mat * val;
    v = clamp((log2(max(v, vec3(1e-6))) - (-12.47393)) / (4.026069 - (-12.47393)), 0.0, 1.0);
    vec3 v2 = v * v;
    vec3 v4 = v2 * v2;
    vec3 c = +15.5 * v4 * v2 - 40.14 * v4 * v + 31.96 * v4 - 6.868 * v2 * v + 0.4298 * v2 + 0.1191 * v - 0.00232;
    return clamp(agx_mat_inv * c, 0.0, 1.0);
}

vec4 reconstruct_cloud(float scene_depth) {
    ivec2 csize = textureSize(u_cloud_tex, 0);
    vec4 cloud = texture(u_cloud_tex, v_uv);
    if (cloud.a < 0.003) return cloud;

    // Edge-preserving 4-diagonal algebraic bilateral filter for smooth, noise-free cloud upscaling.
    float cl = dot(cloud.rgb, vec3(0.299, 0.587, 0.114));
    if (cloud.a > 0.002) {
        vec2 px = 1.25 / vec2(csize);
        vec4 n0 = texture(u_cloud_tex, v_uv + vec2( px.x,  px.y));
        vec4 n1 = texture(u_cloud_tex, v_uv + vec2(-px.x,  px.y));
        vec4 n2 = texture(u_cloud_tex, v_uv + vec2( px.x, -px.y));
        vec4 n3 = texture(u_cloud_tex, v_uv + vec2(-px.x, -px.y));
        float l0 = dot(n0.rgb, vec3(0.299, 0.587, 0.114));
        float l1 = dot(n1.rgb, vec3(0.299, 0.587, 0.114));
        float l2 = dot(n2.rgb, vec3(0.299, 0.587, 0.114));
        float l3 = dot(n3.rgb, vec3(0.299, 0.587, 0.114));
        float da0 = n0.a - cloud.a, rl0 = (l0 - cl) / max(0.35, max(cl, l0));
        float da1 = n1.a - cloud.a, rl1 = (l1 - cl) / max(0.35, max(cl, l1));
        float da2 = n2.a - cloud.a, rl2 = (l2 - cl) / max(0.35, max(cl, l2));
        float da3 = n3.a - cloud.a, rl3 = (l3 - cl) / max(0.35, max(cl, l3));
        float w0 = 1.0 / (1.0 + da0 * da0 * 14.0 + rl0 * rl0 * 3.2);
        float w1 = 1.0 / (1.0 + da1 * da1 * 14.0 + rl1 * rl1 * 3.2);
        float w2 = 1.0 / (1.0 + da2 * da2 * 14.0 + rl2 * rl2 * 3.2);
        float w3 = 1.0 / (1.0 + da3 * da3 * 14.0 + rl3 * rl3 * 3.2);
        vec4 smooth_c = (cloud + n0 * w0 + n1 * w1 + n2 * w2 + n3 * w3) / (1.0 + w0 + w1 + w2 + w3);
        cloud = mix(cloud, smooth_c, 0.75);
    }

    if (scene_depth <= 0.000001) return cloud;

    // Smooth depth-aware cloud-to-terrain crest fusion: preserve foreground occlusion without punching hard borders.
    vec4 depth = textureGather(u_cloud_depth, v_uv);
    float bias = max(0.000004, scene_depth * 0.22);
    vec4 weights = smoothstep(vec4(scene_depth - bias * 3.0), vec4(scene_depth - bias), depth);
    if (min(min(weights.x, weights.y), min(weights.z, weights.w)) >= 0.999) return cloud;

    // Only apply hard silhouette cutout for near/mid terrain (<~5km); distant ridges fuse smoothly with cloud mist.
    float crest_mask = smoothstep(0.00015, 0.00075, scene_depth);
    if (crest_mask <= 0.001) return cloud;
    if (max(max(weights.x, weights.y), max(weights.z, weights.w)) <= 0.001) return cloud * (1.0 - crest_mask);

    ivec2 limit = csize - 1;
    vec2 grid = v_uv * vec2(csize) - 0.5;
    ivec2 p = ivec2(floor(grid));
    vec2 f = fract(grid);
    weights *= vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
    float wsum = dot(weights, vec4(1.0));
    if (wsum <= 0.002) return cloud * (1.0 - crest_mask);
    vec4 filtered = texelFetch(u_cloud_tex, clamp(p + ivec2(0, 1), ivec2(0), limit), 0) * weights.x
                  + texelFetch(u_cloud_tex, clamp(p + ivec2(1, 1), ivec2(0), limit), 0) * weights.y
                  + texelFetch(u_cloud_tex, clamp(p + ivec2(1, 0), ivec2(0), limit), 0) * weights.z
                  + texelFetch(u_cloud_tex, clamp(p, ivec2(0), limit), 0) * weights.w;
    return mix(cloud, filtered / wsum, crest_mask);
}

// --- F3 solver-driven cloud shadows -----------------------------------------
// Mirrors the R0/R1 sampling contract of clouds_qres.frag (same slice, same
// half-texel inset, same field crossfade) without pulling in that whole shader.
const float CLOUD_COLUMN_SLICE = 10.0;

vec2 cs_weather_uv(vec2 p_en, vec2 size) {
    vec2 q = clamp((p_en - u_atmo_domain.xy) * u_atmo_domain.zw, 0.0, 1.0);
    return (q * (size - 1.0) + 0.5) / size;
}

float cs_local_weight(vec2 p_en, vec2 size, out vec2 luv) {
    luv = vec2(0.5);
    if (u_atmo_local_domain.z <= 0.0 || u_atmo_local_domain.w <= 0.0) return 0.0;
    vec2 q = (p_en - u_atmo_local_domain.xy) * u_atmo_local_domain.zw;
    if (any(lessThan(q, vec2(0.0))) || any(greaterThan(q, vec2(1.0)))) return 0.0;
    luv = (q * (size - 1.0) + 0.5) / size;
    vec2 edge_m = min(q, 1.0 - q) / u_atmo_local_domain.zw;
    return smoothstep(600.0, 2200.0, min(edge_m.x, edge_m.y));
}

float cs_field_r(sampler2DArray current, sampler2DArray previous, vec3 uv) {
    float r = textureLod(current, uv, 0.0).r;
    if (u_field_blend >= 1.0) return r;
    return mix(textureLod(previous, uv, 0.0).r, r, u_field_blend);
}

float cs_column(vec2 p_en) {
    if (u_atmo_domain.z <= 0.0 || u_atmo_domain.w <= 0.0) return 0.0;
    vec2 asz = vec2(textureSize(u_atmo_field, 0).xy);
    vec2 lsz = vec2(textureSize(u_atmo_local_field, 0).xy);
    vec2 luv;
    float lw = cs_local_weight(p_en, lsz, luv);
    vec2 ruv = cs_weather_uv(p_en, asz);
    float coarse = cs_field_r(u_atmo_field, u_prev_atmo_field, vec3(ruv, CLOUD_COLUMN_SLICE));
    if (lw >= 0.999)
        return cs_field_r(u_atmo_local_field, u_prev_atmo_local_field, vec3(luv, CLOUD_COLUMN_SLICE));
    if (lw <= 0.0) return coarse;
    return mix(coarse, cs_field_r(u_atmo_local_field, u_prev_atmo_local_field,
                                  vec3(luv, CLOUD_COLUMN_SLICE)), lw);
}

float cs_shadow(vec2 world_en, float world_alt) {
    float sun_up = max(u_sun_dir.y, 0.10);
    // Travel from the shaded surface up to the cloud base along the sun ray.
    float t = clamp((max(u_cloud_base_m, 120.0) - world_alt) / sun_up, 0.0, 14000.0);
    vec2 sun_en = vec2(u_sun_dir.x, -u_sun_dir.z); // render -Z is world North
    vec2 p = world_en + sun_en * t + u_cloud_advect;
    // Penumbra grows with cloud-base distance; four rotating taps approximate
    // the spatial extent of the real volumetric cloud without a second raymarch.
    float pen = clamp(t * 0.010, 40.0, 320.0);
    float a = u_frame_phase * 6.2831853;
    float c = cos(a), s = sin(a);
    float cover = cs_column(p);
    cover = mix(cover, cs_column(p + vec2(c, s) * pen), 0.25);
    cover = mix(cover, cs_column(p + vec2(-s, c) * pen), 0.25);
    cover = mix(cover, cs_column(p + vec2(-c, -s) * pen), 0.25);
    cover = mix(cover, cs_column(p + vec2(s, -c) * pen), 0.25);
    float threshold = mix(0.66, 0.24, clamp(u_cloud_cov, 0.06, 0.96));
    float umbra = smoothstep(threshold - 0.03, threshold + 0.17, cover);
    float sun_vis = clamp((u_sun_dir.y + 0.08) / 0.24, 0.0, 1.0);
    return 1.0 - umbra * mix(0.20, 0.55, clamp(cover, 0.0, 1.0)) * sun_vis;
}

void main() {
    // The resolve runs on the same grid as the scene. Fetch exact neighbours
    // for the anti-aliasing clamp and use interpolation for diagonal FXAA taps.
    ivec2 coord = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(u_scene_tex, 0);
    vec2 pixel = 1.0 / vec2(size);
    vec3 scene = texelFetch(u_scene_tex, coord, 0).rgb;
    vec3 north = texelFetch(u_scene_tex, ivec2(coord.x, min(coord.y + 1, size.y - 1)), 0).rgb;
    vec3 south = texelFetch(u_scene_tex, ivec2(coord.x, max(coord.y - 1, 0)), 0).rgb;
    vec3 east = texelFetch(u_scene_tex, ivec2(min(coord.x + 1, size.x - 1), coord.y), 0).rgb;
    vec3 west = texelFetch(u_scene_tex, ivec2(max(coord.x - 1, 0), coord.y), 0).rgb;
    const vec3 weights = vec3(0.2126, 0.7152, 0.0722);
    float centre_luma = dot(scene, weights);
    vec4 neighbours = vec4(dot(north, weights), dot(south, weights), dot(east, weights), dot(west, weights));
    float edge = max(max(neighbours.x, neighbours.y), max(neighbours.z, neighbours.w)) -
                 min(min(neighbours.x, neighbours.y), min(neighbours.z, neighbours.w));
    float grad_x = neighbours.z - neighbours.w;
    float grad_y = neighbours.x - neighbours.y;
    float strength = smoothstep(0.035, 0.16, edge / max(0.08, centre_luma));
    vec3 nb_lo = min(scene, min(min(north, south), min(east, west)));
    vec3 nb_hi = max(scene, max(max(north, south), max(east, west)));
    float d_here = texelFetch(u_scene_depth, coord, 0).r;
    if ((u_aa_mode == 0 && strength > 0.10) || (d_here > 0.000001 && d_here < 0.00012 && strength > 0.16)) {
        // Filter along high-contrast edges (including distant horizon mountain silhouettes) without adding a pass.
        float axis = max(abs(grad_x), abs(grad_y));
        if (axis > 0.0001) {
            vec2 span = vec2(-grad_y, grad_x) * (pixel * 0.58 / axis);
            vec3 edge_pair = 0.5 * (texture(u_scene_tex, v_uv + span).rgb +
                                    texture(u_scene_tex, v_uv - span).rgb);
            float aa_blend = (u_aa_mode == 0) ? (strength * 0.44) : (strength * 0.36);
            scene = mix(scene, edge_pair, aa_blend);
        }
    }
    if (u_aa_mode != 0) {
        // Bounded reconstruction sharpening on near/mid detail (<15km); fade off at far horizon to avoid ridge aliasing.
        vec3 neighborhood = (north + south + east + west) * 0.25;
        float dist_gate = smoothstep(0.000012, 0.00014, d_here);
        float sharpen_amount = (u_aa_mode == 2 ? 0.48 : 0.26) * dist_gate;
        vec3 sharpened = scene + (scene - neighborhood) * (sharpen_amount * (1.0 - strength));
        scene = clamp(sharpened, nb_lo - vec3(0.012), nb_hi + vec3(0.012));
    }
    // F3: authoritative solver-driven cloud shadow + screen-space contact AO on opaque geometry.
    // Sky pixels (d_here == 0) have no surface and stay unshadowed. This runs
    // before the cloud composite so the volumetric clouds keep their own light.
    if (u_cloud_shadow_enable == 1 && d_here > 0.000001) {
        vec2 ndc = v_uv * 2.0 - 1.0;
        vec4 wp = u_inv_vp * vec4(ndc, d_here, 1.0);
        vec3 rel = wp.xyz / max(1e-6, wp.w);
        float dist_m = length(rel);
        if (dist_m < 1200.0) {
            float ao_occ = 0.0;
            float rad_px = clamp(15.0 / max(1.0, sqrt(dist_m * 0.12)), 3.0, 18.0);
            vec2 texel = 1.0 / max(vec2(1.0), vec2(textureSize(u_scene_depth, 0)));
            float ang0 = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
            for (int k = 0; k < 4; ++k) {
                float a = ang0 + float(k) * 0.78539816;
                vec2 offs = vec2(cos(a), sin(a)) * (rad_px * texel * (0.35 + 0.22 * float(k)));
                float sd_pos = min(textureLod(u_scene_depth, clamp(v_uv + offs, vec2(0.001), vec2(0.999)), 0.0).r, d_here * 1.32);
                float sd_neg = min(textureLod(u_scene_depth, clamp(v_uv - offs, vec2(0.001), vec2(0.999)), 0.0).r, d_here * 1.32);
                float cav = max(0.0, 0.5 * (sd_pos + sd_neg) - d_here) / max(1e-5, d_here);
                ao_occ += smoothstep(0.003, 0.075, cav);
            }
            float ao_f = 1.0 - clamp(ao_occ * 0.135, 0.0, 0.48) * (1.0 - smoothstep(450.0, 1200.0, dist_m));
            // Short screen-space contact shadow march (< 280m) tightening curb/wheel/rock grounding
            if (dist_m < 280.0 && u_sun_dir.y > 0.05) {
                vec2 s_ray = normalize(u_sun_uv_vis.xy - v_uv + vec2(1e-5)) * (u_sun_uv_vis.z >= 0.0 ? 1.0 : -1.0);
                float cs_occ = 0.0;
                for (int s = 1; s <= 4; ++s) {
                    vec2 suv = clamp(v_uv + s_ray * (texel * (2.5 * float(s))), vec2(0.001), vec2(0.999));
                    float d_s = textureLod(u_scene_depth, suv, 0.0).r;
                    float dd = (d_s - d_here) / max(1e-5, d_here);
                    if (dd > 0.002 && dd < 0.045) cs_occ = max(cs_occ, smoothstep(0.002, 0.025, dd));
                }
                ao_f *= 1.0 - cs_occ * 0.18 * (1.0 - smoothstep(140.0, 280.0, dist_m));
            }
            scene *= mix(vec3(ao_f), vec3(0.84, 0.90, 1.0) * ao_f + vec3(0.16, 0.10, 0.0) * ao_f, 0.16);
        }
        vec2 world_en = u_cam_en + vec2(rel.x, -rel.z);
        float csh = cs_shadow(world_en, u_cam_alt_m + rel.y);
        // Sky-tinted cloud umbra keeps sunlit highlights crisp while shadows take cool sky fill
        vec3 umbra_tint = mix(vec3(0.82, 0.89, 1.02) * csh, vec3(csh), 0.45);
        scene *= umbra_tint;
    }
    vec4 cld = reconstruct_cloud(d_here);

    // clouds_qres.frag already stops rays conservatively at static terrain depth;
    // fade the distant cloud/rain veil off close aircraft meshes (<~25m)
    // using live Reverse-Z scene depth while keeping nearby terrain fully occluded in IMC clouds.
    float fg_clear = 1.0 - smoothstep(0.0060, 0.0130, d_here);
    vec3 hdr = scene * (1.0 - cld.a * fg_clear) + cld.rgb * fg_clear;

    // A broad atmospheric glow uses the already sampled cloud and depth data.
    if (u_sun_uv_vis.z > 0.01 && u_sun_uv_vis.w > 0.02) {
        float radius = length(u_sun_uv_vis.xy - v_uv);
        float radial = max(0.0, 1.0 - radius);
        float sky = 1.0 - smoothstep(0.000015, 0.0002, d_here);
        hdr += u_haze_warm * (radial * radial * sky * (1.0 - cld.a * 0.78) *
                              u_sun_uv_vis.z * u_sun_uv_vis.w * 0.08);
        if (u_cloud_shadow_enable == 1 && radius < 0.55) {
            // F3 near-field occlusion-marched screen-space sun shafts (complements 3D volumetric shafts)
            float jitter = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233)) + u_frame_phase * 17.3) * 43758.5453);
            vec2 ray_step = (u_sun_uv_vis.xy - v_uv) * (1.0 / 10.0) * 0.88;
            vec2 ruv = v_uv + ray_step * jitter;
            float shaft = 0.0;
            float decay = 1.0;
            for (int r = 0; r < 10; ++r) {
                ruv += ray_step;
                if (any(lessThan(ruv, vec2(0.002))) || any(greaterThan(ruv, vec2(0.998)))) break;
                float rd = textureLod(u_scene_depth, ruv, 0.0).r;
                float rc = textureLod(u_cloud_tex, ruv, 0.0).a;
                float open_sky = (1.0 - smoothstep(0.00001, 0.00015, rd)) * (1.0 - rc * 0.78);
                shaft += open_sky * decay;
                decay *= 0.86;
            }
            float shaft_mask = smoothstep(0.55, 0.05, radius) * (1.0 - cld.a * 0.65);
            hdr += u_haze_warm * (shaft * 0.022 * shaft_mask * u_sun_uv_vis.z * u_sun_uv_vis.w);
        }
    }

    // Subpixel-jitter temporal AA with depth-tested reprojection. History is
    // neighborhood-clamped to avoid trails on moving aircraft, vehicles, and clouds.
    if (u_aa_mode != 0 && u_history_valid != 0) {
        vec2 ndc = v_uv * 2.0 - 1.0;
        vec4 prev_clip;
        float expected_depth = 0.0;
        if (d_here > 0.000001) {
            vec4 world = u_inv_vp * vec4(ndc, d_here, 1.0);
            world.xyz /= max(1e-6, world.w);
            world.xyz += u_camera_delta;
            prev_clip = u_prev_vp * vec4(world.xyz, 1.0);
            expected_depth = prev_clip.z / max(1e-6, prev_clip.w);
        } else {
            vec4 far_wp = u_inv_vp * vec4(ndc, 0.0001, 1.0);
            vec3 ray = normalize(far_wp.xyz / max(1e-6, far_wp.w));
            prev_clip = u_prev_vp * vec4(ray, 0.0);
        }
        vec2 prev_uv = prev_clip.xy / max(1e-6, prev_clip.w) * 0.5 + 0.5;
        if (prev_clip.w > 0.0 && prev_uv.x > 0.002 && prev_uv.x < 0.998 &&
            prev_uv.y > 0.002 && prev_uv.y < 0.998) {
            vec4 hist = texture(u_history_tex, prev_uv);
            float depth_gate = 1.0;
            if (d_here > 0.000001) {
                float depth_tol = max(0.000002, expected_depth * 0.045);
                depth_gate = 1.0 - smoothstep(depth_tol, depth_tol * 3.0,
                                               abs(hist.a - expected_depth));
            } else {
                depth_gate = 1.0 - smoothstep(0.00001, 0.00008, hist.a);
            }
            vec3 lo = min(hdr, min(scene, nb_lo));
            vec3 hi = max(hdr, max(scene, nb_hi));
            vec3 pad = max(vec3(0.025), abs(hdr) * 0.045);
            vec3 history_color = clamp(hist.rgb, lo - pad, hi + pad);
            float delta_luma = abs(dot(history_color - hdr, vec3(0.2126, 0.7152, 0.0722))) /
                               max(0.10, dot(hdr, vec3(0.2126, 0.7152, 0.0722)));
            float stability = 1.0 - smoothstep(0.20, 0.85, delta_luma) * 0.46;
            // The volume already has motion-compensated history. Limit the
            // geometry history where its reprojection sees through clouds.
            float history_weight = (u_aa_mode == 2 ? 0.34 : 0.48) * (1.0 - cld.a * 0.8);
            hdr = mix(hdr, history_color, history_weight * depth_gate * stability);
        }
    }
    out_history = vec4(hdr, d_here);

    if (u_cloud_shadow_enable == 1) {
        // Subtle linear-HDR optical highlight bloom for F3 sun glints, water, and strobes
        vec2 btexel = 2.6 / max(vec2(1.0), vec2(textureSize(u_scene_tex, 0)));
        vec3 bloom_acc = vec3(0.0);
        const vec2 b_offs[4] = vec2[4](
            vec2( 0.707,  0.707), vec2(-0.707,  0.707), vec2( 0.707, -0.707), vec2(-0.707, -0.707)
        );
        for (int b = 0; b < 4; ++b) {
            vec3 bs = textureLod(u_scene_tex, clamp(v_uv + b_offs[b] * btexel, vec2(0.001), vec2(0.999)), 0.0).rgb;
            float bl = dot(bs, vec3(0.2126, 0.7152, 0.0722));
            bloom_acc += bs * max(0.0, bl - 1.35) / max(0.001, bl);
        }
        hdr += (bloom_acc * 0.25) * 0.09;
    }

    // Troy Sobotka 6th-order AgX polynomial ALREADY outputs display-encoded sRGB!
    vec3 srgb = agx_tonemap(hdr * u_exposure);
    // Gentle tonal curve + natural Mediterranean vibrance that preserves authentic PNOA satellite colors!
    srgb = pow(max(srgb, vec3(0.0)), vec3(1.03));
    srgb = mix(srgb, smoothstep(vec3(0.008), vec3(0.992), srgb), 0.14);
    float luma = dot(srgb, vec3(0.2126, 0.7152, 0.0722));
    float max_c = max(srgb.r, max(srgb.g, srgb.b));
    float min_c = min(srgb.r, min(srgb.g, srgb.b));
    float cur_sat = (max_c - min_c) / max(0.001, max_c);
    float vib_boost = 1.12 + 0.08 * (1.0 - cur_sat);
    srgb = clamp(mix(vec3(luma), srgb, vib_boost), 0.0, 1.0);
    vec3 graded = vec3(
        textureLod(u_lut_tex, vec2(srgb.r, 0.5), 0.0).r,
        textureLod(u_lut_tex, vec2(srgb.g, 0.5), 0.0).g,
        textureLod(u_lut_tex, vec2(srgb.b, 0.5), 0.0).b
    );
    frag_color = vec4(graded, 1.0);
}
