#version 460 core
// Reverse-Z (1=near, 0=far) front-tangent proxy quad guarantees true ray hit depth <= quad depth!
layout(depth_less) out float gl_FragDepth;

layout(binding = 0) uniform sampler2D u_leaf_albedo;
layout(binding = 1) uniform sampler2D u_leaf_normal;
layout(binding = 2) uniform sampler2D u_bark_albedo;
layout(binding = 3) uniform sampler2D u_mtn_gi;

uniform mat4 u_vp;
uniform vec3 u_sun;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform int u_season;
uniform float u_snowline_m;
uniform int u_veg_quality = 1;
uniform vec3 u_tier_hi;
uniform vec4 u_mtn_bounds = vec4(0.0, 0.0, 1.0, 1.0);
uniform int u_dem_enabled = 0; // 1 only in F3 with a valid DEM texture bound

in vec3 v_ray_dir;
flat in vec3 v_base_cam;
flat in vec4 v_meta;
flat in vec3 v_params; // x=height, y=fade, z=min_hit_world_t
flat in float v_ground_msl;
flat in vec2 v_world_en;
flat in float v_dist;
flat in float v_dem_sun;
flat in vec2 v_sway;

layout(location = 0) out vec4 frag_color;

// Lightweight 3D trigonometric bough-cluster turbulence (2 octaves, pure FMA ALU).
float bough_noise(vec3 p, float seed) {
    vec3 s1 = vec3(seed * 6.283, seed * 11.73, seed * 17.31);
    float a = sin(p.x * 9.5 + s1.x) * cos(p.y * 11.0 + s1.y) * sin(p.z * 9.5 + s1.z);
    float b = sin((p.x + p.z) * 19.0 - s1.z) * cos((p.y - p.x) * 22.0 + s1.x);
    return a * 0.62 + b * 0.38;
}

vec2 hit_envelope(vec3 ro, vec3 rd, vec3 center, vec3 inv_rad) {
    vec3 q = (ro - center) * inv_rad;
    vec3 d = rd * inv_rad;
    float a = dot(d, d);
    float b = dot(q, d);
    float c = dot(q, q) - 1.0;
    float disc = b * b - a * c;
    if (disc < 0.0) return vec2(1e9, -1.0);
    float sq = sqrt(disc);
    float inv_a = 1.0 / max(a, 1e-6);
    float t0 = (-b - sq) * inv_a;
    float t1 = (-b + sq) * inv_a;
    if (t1 <= 0.0) return vec2(1e9, -1.0);
    return vec2(max(t0, 0.0), t1);
}

bool hit_trunk(vec3 ro, vec3 rd, float y_top, float r_base, float r_top,
               out float out_t, out vec3 out_n, out vec2 out_uv) {
    float r_mid = 0.5 * (r_base + r_top);
    float a = dot(rd.xz, rd.xz);
    if (a < 1e-6) return false;
    float b = dot(ro.xz, rd.xz);
    float c = dot(ro.xz, ro.xz) - r_mid * r_mid;
    float disc = b * b - a * c;
    if (disc < 0.0) return false;
    float t = (-b - sqrt(disc)) / a;
    if (t <= 0.0) return false;
    vec3 p = ro + rd * t;
    if (p.y < -0.10 || p.y > y_top) return false;
    float h01 = clamp(p.y / max(y_top, 0.01), 0.0, 1.0);
    float r_y = mix(r_base, r_top, h01) * (1.0 + 0.32 * exp(-h01 * 12.0));
    float c2 = dot(ro.xz, ro.xz) - r_y * r_y;
    float disc2 = b * b - a * c2;
    if (disc2 < 0.0) return false;
    t = (-b - sqrt(disc2)) / a;
    if (t <= 0.0) return false;
    p = ro + rd * t;
    if (p.y < -0.10 || p.y > y_top) return false;
    out_t = t;
    out_n = normalize(vec3(p.x, 0.08 * r_base, p.z));
    out_uv = vec2(atan(p.z, p.x) * 0.31831 + 0.5, p.y * 2.6);
    return true;
}

// Irregular 3D botanical crown density (>0 inside jagged bough clusters, <0 in open sky gaps).
float crown_field(vec3 p, int sp, float seed, float width_scale) {
    vec2 lean = vec2(sin(seed * 23.1), cos(seed * 19.7)) * 0.06 * p.y;
    vec3 q = vec3((p.x - lean.x) / width_scale, p.y, (p.z - lean.y) / width_scale);
    float r_xz = length(q.xz);
    float ang = atan(q.z, q.x);
    float bn = bough_noise(q, seed);

    if (sp == 8) { // Open trunk and umbrella-like spread of a Mediterranean pine.
        if (q.y < 0.41 || q.y > 1.03) return -1.0;
        vec3 cap = (q - vec3(0.0, 0.77, 0.0)) / vec3(0.66, 0.24, 0.62);
        float arms = 0.16 * sin(ang * 5.0 + seed * 12.0) + 0.08 * cos(ang * 7.0 - q.y * 8.0);
        return 1.0 - length(cap) + arms + bn * 0.28;
    } else if (sp == 9) { // Cork oak, with uneven side boughs under a compact crown.
        if (q.y < 0.22 || q.y > 1.02) return -1.0;
        vec3 lobes = (q - vec3(0.075 * sin(seed * 19.0), 0.61, 0.05)) / vec3(0.59, 0.35, 0.51);
        return 1.0 - length(lobes) + 0.20 * sin(ang * 4.0 + q.y * 9.0 + seed * 9.0) + bn * 0.31;
    } else if (sp == 10) { // Willow, with a round riverbank crown and falling edge sprays.
        if (q.y < 0.19 || q.y > 1.02) return -1.0;
        float edge = smoothstep(0.25, 0.59, r_xz) * (0.09 + 0.06 * sin(ang * 6.0 + seed * 9.0));
        vec3 sprays = (q - vec3(0.0, 0.63 - edge, 0.0)) / vec3(0.58, 0.39, 0.57);
        return 1.0 - length(sprays) + 0.12 * sin(ang * 8.0 + q.y * 4.0) + bn * 0.27;
    } else if (sp == 11) { // Fine, narrower coastal scrub at existing delta shrub sites.
        if (q.y < 0.03 || q.y > 0.96) return -1.0;
        vec3 spray = (q - vec3(0.08 * cos(seed * 13.0), 0.47, 0.0)) / vec3(0.51, 0.46, 0.49);
        return 1.0 - length(spray) + 0.16 * sin(ang * 7.0 + seed * 9.0 + 8.0 * q.y) + bn * 0.27;
    } else if (sp == 12) { // Fan of drooping palm fronds above a clear trunk.
        if (q.y < 0.58 || q.y > 1.04) return -1.0;
        float s = clamp(r_xz / 0.55, 0.0, 1.0);
        float fan = 0.5 + 0.5 * cos(ang * 8.0 + seed * 14.0);
        float reach = (0.25 + 0.31 * pow(fan, 1.5) - r_xz) * 4.0;
        float curve = 0.89 - 0.21 * s * s;
        float band = (0.105 - 0.061 * s - abs(q.y - curve)) * 6.0;
        return min(reach, band) + bn * 0.19;
    } else if (sp == 13) { // Open, rounded crown of a pruned street plane.
        if (q.y < 0.34 || q.y > 1.04) return -1.0;
        vec3 canopy = (q - vec3(0.0, 0.70, 0.0)) / vec3(0.57, 0.31, 0.54);
        return 1.0 - length(canopy) + 0.19 * cos(ang * 5.0 + seed * 8.0) + bn * 0.29;
    } else if (sp == 6 || sp == 7) { // Irregular mountain pine and tall, tapered silver fir.
        if (q.y < 0.16 || q.y > 1.02) return -1.0;
        const bool fir = sp == 7;
        float h = clamp((q.y - 0.16) / 0.86, 0.0, 1.0);
        float branch = 0.90 + 0.16 * sin(q.y * 22.0 + ang * 3.0 + seed * 9.0);
        float radius = fir ? mix(0.39, 0.026, pow(h, 0.78))
                           : mix(0.41, 0.074, pow(h, 1.15));
        return (radius * branch - r_xz) * 3.0 + bn * (fir ? 0.22 : 0.39);
    } else if (sp == 4 || sp == 5) { // Broad Atlantic oak and taller oval beech.
        if (q.y < 0.25 || q.y > 1.04) return -1.0;
        vec3 radii = sp == 4 ? vec3(0.58, 0.34, 0.56) : vec3(0.39, 0.38, 0.37);
        vec3 relative = (q - vec3(0.0, sp == 4 ? 0.63 : 0.66, 0.0)) / radii;
        return 1.0 - length(relative) + bn * (sp == 4 ? 0.40 : 0.28);
    } else if (sp == 1) { // Pyrenean Scots Pine: broken radiating conifer whorls
        if (q.y < 0.18 || q.y > 1.02) return -1.0;
        float h01 = clamp((q.y - 0.20) / 0.80, 0.0, 1.0);
        float base_rad = mix(0.48, 0.09, pow(h01, 0.85)) * (1.0 - 0.22 * exp(-h01 * 10.0));
        float whorl = 0.58 + 0.42 * sin(q.y * 19.0 + r_xz * 4.5 + sin(ang * 3.0 + seed * 6.28));
        float arms = 0.80 + 0.26 * sin(ang * 5.0 + floor(q.y * 7.0) * 2.1 + seed * 12.0)
                          + 0.15 * cos(ang * 8.0 - q.y * 11.0);
        float eff_r = base_rad * arms * (0.76 + 0.34 * whorl) + bn * 0.12;
        return (eff_r - r_xz) * 2.8 + bn * 0.34;
    } else if (sp == 0) { // Holm Oak: broad gnarled Mediterranean crown
        if (q.y < 0.20 || q.y > 1.02) return -1.0;
        vec3 c_off = vec3(sin(seed * 13.7) * 0.08, 0.60, cos(seed * 17.3) * 0.08);
        vec3 d = (q - c_off) / vec3(0.58, 0.37, 0.58);
        float bough = 0.24 * sin(ang * 4.0 + q.y * 6.0 + seed * 9.0)
                    + 0.16 * cos(ang * 7.0 - q.y * 9.0 + seed * 5.0);
        float under = smoothstep(0.22, 0.40, q.y + bn * 0.09);
        return (1.0 - length(d) + bough * 0.55 + bn * 0.38) * under - (1.0 - under) * 0.5;
    } else if (sp == 2) { // Valley Poplar: tall feathery spire
        if (q.y < 0.16 || q.y > 1.02) return -1.0;
        float h01 = clamp((q.y - 0.18) / 0.82, 0.0, 1.0);
        float plume_r = 0.32 * sin(pow(h01, 0.72) * 3.14159) + 0.05 * (1.0 - h01);
        float tufts = 0.80 + 0.30 * sin(ang * 5.0 + q.y * 14.0 + seed * 8.0);
        return (plume_r * tufts - r_xz) * 3.4 + bn * 0.38;
    } else { // Maquis Shrub: low irregular Mediterranean bush
        if (q.y < -0.02 || q.y > 0.96) return -1.0;
        vec3 d = (q - vec3(0.0, 0.38, 0.0)) / vec3(0.74, 0.48, 0.72);
        float scrub = 0.26 * sin(ang * 5.0 + seed * 7.0) + 0.18 * cos(q.y * 12.0 + ang * 3.0);
        return (1.0 - length(d)) + scrub * 0.42 + bn * 0.42;
    }
}

// Fast 1-tap cylindrical-projected botanical leaf-cluster UV inside 4x2 (8-species) atlas.
vec2 leaf_atlas_uv(vec3 p, int sp, float seed) {
    int qx = 0, qy = 0;
    if (sp == 1 || sp == 6) { qx = 1; qy = 0; }
    else if (sp == 7) { qx = 2; qy = 0; }
    else if (sp == 8) { qx = 3; qy = 0; }
    else if (sp == 4 || sp == 5 || sp == 13) { qx = 0; qy = 1; }
    else if (sp == 12) { qx = 1; qy = 1; }
    else if (sp == 2 || sp == 10) { qx = 2; qy = 1; }
    else if (sp == 3 || sp == 11) { qx = 3; qy = 1; }
    float freq = (qy == 1 && qx == 3) ? 1.85 : ((qy == 0 && qx >= 1) ? 2.45 : 2.15);
    float u = fract((atan(p.z, p.x) * 0.48 + length(p.xz) * 0.95) * freq + seed * 3.7);
    float v = fract((p.y * 1.35 + (p.x - p.z) * 0.25) * freq + seed * 2.1);
    vec2 q_off = vec2(float(qx) * 0.25, float(qy) * 0.50);
    return q_off + vec2(0.010 + 0.230 * u, 0.014 + 0.472 * v);
}

void main() {
    float H = v_params.x;
    float fade = v_params.y;
    float min_world_t = v_params.z;

    // Screen-space interleaved gradient noise: drives BOTH smooth 5-step volume jitter AND
    // seamless pixel-by-pixel LOD dissolve into the rising terrain canopy (zero hard LOD ring!).
    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    if (fade < 0.99 && ign > fade) discard;

    int sp = int(floor(v_meta.w));
    float seed = fract(v_meta.w);
    float yaw = seed * 6.2831853;
    float cy = cos(yaw), sy = sin(yaw);
    mat2 inv_rot = mat2(cy, sy, -sy, cy);
    mat2 fwd_rot = mat2(cy, -sy, sy, cy);

    float far_w = mix(1.0, (u_veg_quality <= 0) ? 1.52 : 1.46, smoothstep(140.0, max(450.0, u_tier_hi.y * 0.85), v_dist));
    float width_scale = (0.76 + fract(seed * 17.31) * 0.50) * far_w;
    vec3 rd_world = normalize(v_ray_dir);
    vec3 ro_w = -v_base_cam / H;
    vec3 ro = vec3(inv_rot * ro_w.xz, ro_w.y).xzy;
    vec3 rd = vec3(inv_rot * rd_world.xz, rd_world.y).xzy;

    vec2 sway = inv_rot * v_sway;

    bool low_shrub = sp == 3 || sp == 11;
    bool new_broad = (sp >= 8 && sp <= 10) || sp == 13;
    bool conifer = sp == 1 || sp == 6 || sp == 7;
    vec3 env_c = low_shrub ? vec3(0.0, 0.42, 0.0) : vec3(0.0, (sp == 8 || sp == 12) ? 0.72 : 0.56, 0.0);
    vec3 env_r = low_shrub ? vec3(0.84, sp == 11 ? 0.54 : 0.52, 0.84)
               : (new_broad ? vec3(0.78, 0.49, 0.78)
               : ((sp == 0 || sp == 4) ? vec3(0.74, 0.49, 0.74)
               : (conifer ? vec3(0.58, 0.50, 0.58) : (sp == 12 ? vec3(0.60, 0.50, 0.60) : vec3(0.51, 0.50, 0.51)))));
    env_r.xz *= width_scale;
    env_r.xz += abs(sway);
    vec2 env_t = hit_envelope(ro, rd, env_c, 1.0 / env_r);

    float far_cut = ((u_veg_quality <= 0) ? 160.0 : ((u_veg_quality == 1) ? 620.0 : (u_veg_quality == 2 ? 850.0 : 1400.0))) * (0.82 + 0.36 * fract(seed * 13.7));
    float trunk_top = low_shrub ? 0.0 : (sp == 12 ? 0.87 : (sp == 8 ? 0.70 : (conifer ? 0.56 : 0.48)));
    float trunk_rb  = (sp == 0 || sp == 4 || sp == 9) ? 0.044 : ((sp == 1 || sp == 8) ? 0.036 : 0.032);
    float trunk_rt  = (sp == 0 || sp == 4 || sp == 9) ? 0.020 : 0.013;
    float t_tr = 1e9;
    vec3 n_tr = vec3(0.0, 1.0, 0.0);
    vec2 uv_tr = vec2(0.0);
    bool has_trunk = (v_dist < 450.0) && (trunk_top > 0.05) && hit_trunk(ro, rd, trunk_top, trunk_rb, trunk_rt, t_tr, n_tr, uv_tr);

    if (env_t.y < 0.0 && !has_trunk) discard;

    bool hit = false;
    bool hit_is_trunk = false;
    float t_hit = 1e9;
    vec3 leaf_tex = vec3(0.0);
    vec3 n_local = vec3(0.0, 1.0, 0.0);
    float interior_ao = 1.0;

    float impostor_mix = smoothstep(far_cut * 0.90, far_cut * 1.10, v_dist);
    if (v_dist > far_cut * 1.45) {
        // Ultra-fast distant crown splat: zero crown_field() trig calls and zero normal-map taps!
        if (env_t.y <= env_t.x) discard;
        float span = env_t.y - env_t.x;
        float thick = smoothstep(u_veg_quality <= 0 ? 0.06 : 0.10, u_veg_quality <= 0 ? 0.42 : 0.55, span / max(0.30, env_r.x * 1.6));
        if (thick < (u_veg_quality <= 0 ? 0.10 : 0.16)) discard;
        t_hit = mix(env_t.x, env_t.y, 0.25);
        vec3 p_env = ro + rd * t_hit;
        vec2 auv = leaf_atlas_uv(p_env, sp, seed);
        vec4 lsample = textureLod(u_leaf_albedo, auv, 0.8);
        if (lsample.a * thick < (u_veg_quality <= 0 ? 0.16 : 0.24)) discard;
        hit = true;
        leaf_tex = lsample.rgb;
        n_local = normalize(vec3(p_env.x * 0.60, (p_env.y - 0.35) * 0.55 + 0.55, p_env.z * 0.60) + vec3(0.0, 0.001, 0.0));
        interior_ao = mix(0.92, 0.72, smoothstep(0.0, 0.75, span));
    } else if (impostor_mix > ign) {
        if (env_t.y <= env_t.x) discard;
        float t_mid = mix(env_t.x, env_t.y, 0.28);
        vec3 p_env = ro + rd * t_mid;
        float d_far = crown_field(p_env, sp, seed, width_scale);
        if (d_far < -0.14) discard;
        vec2 auv = leaf_atlas_uv(p_env, sp, seed);
        vec4 lsample = texture(u_leaf_albedo, auv);
        if (lsample.a * smoothstep(-0.14, 0.25, d_far) < 0.36) discard;
        hit = true;
        t_hit = mix(env_t.x, t_mid, 0.5);
        leaf_tex = lsample.rgb;
        n_local = normalize(vec3(p_env.x * 0.75, (p_env.y - 0.42) * 0.65 + 0.40, p_env.z * 0.75) + vec3(0.0, 0.001, 0.0));
        interior_ao = mix(0.96, 0.74, smoothstep(0.0, 0.6, env_t.y - env_t.x));
    } else if (env_t.y > env_t.x) {
        float dt_norm = clamp(v_dist / far_cut, 0.0, 1.0);
        int steps = (u_veg_quality >= 3) ? int(round(mix(8.0, 4.0, dt_norm)))
                  : ((u_veg_quality == 2) ? int(round(mix(5.0, 3.0, dt_norm)))
                  : int(round(mix(4.0, 3.0, dt_norm))));
        float t_span = env_t.y - env_t.x;
        float dt = t_span / float(steps);
        float t = env_t.x + dt * (0.12 + 0.76 * ign);

        for (int s = 0; s < steps; ++s) {
            if (has_trunk && t > t_tr) break;
            vec3 p = ro + rd * t;
            p.xz -= sway * (p.y * p.y);
            float d = crown_field(p, sp, seed, width_scale);
            if (d > -0.06) {
                vec2 auv = leaf_atlas_uv(p, sp, seed);
                vec4 lsample = texture(u_leaf_albedo, auv);
                float dens_w = smoothstep(-0.06, 0.34, d);
                if (lsample.a * mix(0.65, 1.32, dens_w) >= 0.46) {
                    hit = true;
                    t_hit = t;
                    leaf_tex = lsample.rgb;
                    // Analytic radial + upward crown macro-normal perturbed by HQ leaf normal map (1 tap!).
                    vec3 radial = normalize(vec3(p.x, (p.y - 0.46) * 0.85 + 0.18, p.z) + vec3(0.0, 0.001, 0.0));
                    vec3 ln = texture(u_leaf_normal, auv).rgb * 2.0 - 1.0;
                    vec3 ref = (abs(radial.y) < 0.95) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
                    vec3 T = normalize(cross(ref, radial));
                    vec3 B = cross(radial, T);
                    n_local = normalize(radial + (T * ln.x + B * ln.y) * 1.05);
                    float depth_in = clamp((t - env_t.x) / max(t_span, 0.1), 0.0, 1.0);
                    interior_ao = mix(1.04, 0.46, smoothstep(0.06, 0.72, depth_in));
                    break;
                }
            }
            t += dt;
        }
    }

    if (!hit && has_trunk) {
        hit = true;
        hit_is_trunk = true;
        t_hit = t_tr;
        n_local = n_tr;
        leaf_tex = texture(u_bark_albedo, uv_tr).rgb * 0.52;
        float h_y = (ro + rd * t_tr).y;
        interior_ao = mix(0.42, 0.86, smoothstep(0.0, 0.14, h_y)) * mix(1.0, 0.34, smoothstep(0.20, trunk_top, h_y));
    }

    if (!hit) discard;

    float t_world = max(t_hit * H, min_world_t);
    vec3 hit_cam = rd_world * t_world;
    vec4 clip = u_vp * vec4(hit_cam, 1.0);
    gl_FragDepth = clamp(clip.z / max(clip.w, 1e-6), 0.0, 1.0);

    vec3 p_local = ro + rd * t_hit;
    vec3 n_world = normalize(vec3(fwd_rot * n_local.xz, n_local.y).xzy);
    vec3 sdir = normalize(u_sun);

    // 1-tap volumetric sun self-shadowing inside the crown.
    float self_sun = 1.0;
    vec3 col = leaf_tex;
    if (!hit_is_trunk) {
        vec3 s_local = vec3(inv_rot * sdir.xz, sdir.y).xzy;
        vec3 p_unbent = p_local;
        p_unbent.xz -= sway * (p_local.y * p_local.y);
        vec3 p_sh = p_unbent + s_local * 0.16;
        self_sun = 1.0 - smoothstep(-0.02, 0.42, crown_field(p_sh, sp, seed, width_scale)) * 0.62;
        if (u_veg_quality >= 3 && v_dist < 420.0) {
            vec3 p_sh2 = p_unbent + s_local * 0.30;
            self_sun *= 1.0 - smoothstep(0.0, 0.48, crown_field(p_sh2, sp, seed, width_scale)) * 0.26;
        }

        // Take primary hue from the orthophoto while keeping rich leaf-cluster grain & subtle foliage chroma.
        const vec3 luma_weights = vec3(0.2126, 0.7152, 0.0722);
        float raw_luma = dot(leaf_tex, luma_weights);
        float leaf_detail = clamp(raw_luma / 0.105, 0.58, 1.38);
        vec3 leaf_chroma = clamp(leaf_tex / max(0.035, raw_luma), vec3(0.65), vec3(1.45));
        vec3 textured_leaf = mix(vec3(leaf_detail), leaf_chroma * leaf_detail, 0.26);
        float ground_luma = max(0.012, dot(v_meta.rgb, luma_weights));
        vec3 ground_color = v_meta.rgb * min(1.0, 0.25 / ground_luma);
        col = ground_color * mix(textured_leaf, vec3(1.0), smoothstep(420.0, 1900.0, v_dist) * 0.58);
        col *= mix(1.0, (u_veg_quality <= 0) ? 0.88 : 0.93, smoothstep(140.0, max(420.0, u_tier_hi.y * 0.72), v_dist));

        // Exact same 4-season response as cdlod_terrain.frag!
        bool deciduous = sp == 2 || sp == 4 || sp == 5 || sp == 10 || sp == 11 || sp == 13;
        if (u_season == 0) {
            col *= deciduous ? vec3(0.82, 0.78, 0.68) : vec3(0.90, 0.94, 0.99);
            float snow_w = smoothstep(u_snowline_m - 170.0, u_snowline_m + 120.0, v_ground_msl) *
                           smoothstep(0.35, 0.82, n_world.y);
            col = mix(col, vec3(0.72, 0.78, 0.84), snow_w * 0.65);
        } else if (u_season == 1) {
            col *= vec3(0.98, 1.035, 0.96);
        } else if (u_season == 2) {
            col *= vec3(1.035, 0.99, 0.88);
        } else {
            col *= deciduous ? vec3(1.18, 0.94, 0.52) : vec3(1.04, 0.93, 0.80);
        }
    }

    // Match cdlod_terrain.frag sun, ambient & atmospheric haze identically!
    float far_sh_soft = smoothstep(260.0, max(700.0, u_tier_hi.y * 0.90), v_dist);
    n_world = normalize(mix(n_world, vec3(0.0, 1.0, 0.0), far_sh_soft * 0.58));
    float day = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float wrap = hit_is_trunk ? 0.10 : 0.25;
    float diff = clamp((dot(n_world, sdir) + wrap) / (1.0 + wrap), 0.0, 1.0);
    float vert_ao = mix(mix(0.46, 1.06, smoothstep(0.14, 0.88, p_local.y)), 0.90, far_sh_soft * 0.65);
    float base_grounding = mix(0.68, 1.0, smoothstep(0.0, 0.24, p_local.y));
    float vol_ao = interior_ao * (hit_is_trunk ? 1.0 : vert_ao) * base_grounding;

    vec3 sun_col = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.96, 0.88), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.30, day)
        : vec3(0.14, 0.20, 0.34) * 0.14;
    vec3 sky_amb = mix(vec3(0.014, 0.020, 0.044), mix(vec3(0.32, 0.37, 0.44), u_haze_cool * 0.80, 0.50), day) * 0.45;
    vec3 gnd_amb = mix(vec3(0.006, 0.007, 0.011), vec3(0.16, 0.14, 0.10), day);
    vec3 ambient = mix(gnd_amb, sky_amb, n_world.y * 0.5 + 0.5);

    vec2 mtn_uv = clamp((v_world_en - u_mtn_bounds.xy) * u_mtn_bounds.zw, vec2(0.002), vec2(0.998));
    vec2 mtn_gi = texture(u_mtn_gi, mtn_uv).rg;
    float mtn_sun = mix(0.14, 1.0, mtn_gi.r) * v_dem_sun;
    float mtn_ao = mix(0.55, 1.0, mtn_gi.g);

    float back = pow(max(0.0, dot(rd_world, sdir)), 3.2) * day * (hit_is_trunk ? 0.0 : 1.0);
    float sss_scale = mix((u_veg_quality <= 0) ? 0.28 : 0.40, 0.12, far_sh_soft);
    vec3 sss = col * vec3(0.35, 0.50, 0.16) * (back * sss_scale * self_sun * vol_ao * mtn_sun);
    vec3 leaf_spec = vec3(0.0);
    if (u_dem_enabled == 1 && u_veg_quality >= 3 && !hit_is_trunk) {
        vec3 H_l = normalize(-rd_world + sdir);
        leaf_spec = sun_col * (pow(max(0.0, dot(n_world, H_l)), 28.0) * 0.14 * self_sun * mtn_sun * vol_ao);
    }
    vec3 lit = col * (ambient * vol_ao * mtn_ao + sun_col * (diff * self_sun * mtn_sun * mix(0.56, 1.04, vol_ao))) + sss + leaf_spec;

    float cos_th = max(0.0, dot(rd_world, sdir));
    vec3 haze_c = mix(u_haze_cool * 0.88, u_haze_warm * 1.15, clamp(pow(cos_th, 4.0) * 0.55 * day, 0.0, 0.72));
    float haze = clamp(1.0 - exp(-t_world * max(u_haze_density, 0.000007) * 1.15), 0.0, 0.88);
    frag_color = vec4(mix(lit, haze_c, haze), 1.0);
}
