#version 460 core

layout(binding = 0) uniform sampler2D u_leaf_albedo;
layout(binding = 1) uniform sampler2D u_leaf_normal;
layout(binding = 2) uniform sampler2D u_bark_albedo;
layout(binding = 3) uniform sampler2D u_mtn_gi;
layout(binding = 4) uniform sampler2D u_bark_normal;
layout(binding = 6) uniform sampler2DShadow u_sun_shadow;

uniform vec3 u_sun;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform int u_season;
uniform float u_snowline_m;
uniform vec4 u_mtn_bounds = vec4(0.0, 0.0, 1.0, 1.0);
uniform int u_f3_traced_light = 0; // 1 only for F3 near-field 3D trees
uniform int u_dem_enabled = 0; // 1 only in F3 with a valid DEM texture bound
uniform int u_bark_nrm_enabled = 0;
uniform int u_sun_shadow_enable = 0;
uniform mat4 u_sun_shadow_vp;
uniform vec4 u_sun_shadow_bounds = vec4(0.0, 0.0, 540.0, 0.0);

#include "sun_shadow.glsl"

in vec3 v_world_pos;
in vec3 v_nrm;
in vec2 v_uv;
in vec4 v_col;
in float v_local_y;
in float v_fade;
in float v_dist;
flat in vec4 v_meta;
flat in float v_ground_msl;
flat in float v_height;
flat in vec2 v_world_en;
flat in float v_dem_sun;

layout(location = 0) out vec4 frag_color;

void main() {
    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    if (v_fade < 0.02 || (v_fade < 0.99 && ign > v_fade)) discard;

    bool is_bark = (v_uv.y >= 1.5);
    vec3 sdir = normalize(u_sun);
    vec3 view_dir = normalize(v_world_pos);
    vec3 n_world = normalize(v_nrm);
    if (!gl_FrontFacing) n_world = -n_world;

    vec3 col;
    float vol_ao = 1.0;
    float sun_exp = 0.65;
    if (is_bark) {
        vec2 buv = vec2(v_uv.x, v_uv.y - 2.0);
        col = texture(u_bark_albedo, buv).rgb * 0.36;
        if (u_bark_nrm_enabled == 1 && v_dist < 160.0) {
            vec3 bn = texture(u_bark_normal, buv).rgb * 2.0 - 1.0;
            vec3 ref = (abs(n_world.y) < 0.95) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
            vec3 T = normalize(cross(ref, n_world));
            vec3 B = cross(n_world, T);
            float bfade = 1.0 - smoothstep(45.0, 160.0, v_dist);
            n_world = normalize(n_world + (T * bn.x + B * bn.y) * (0.78 * bfade));
        }
        float moss = (1.0 - smoothstep(0.02, 0.16, v_local_y)) * (u_season == 0 ? 0.16 : 0.38);
        col = mix(col, col * vec3(0.68, 0.96, 0.48), moss);
        if (u_season == 0) {
            float bsnow = smoothstep(u_snowline_m - 380.0, u_snowline_m + 80.0, v_ground_msl + v_local_y * v_height) *
                          smoothstep(0.42, 0.85, n_world.y);
            col = mix(col, vec3(0.78, 0.84, 0.90), bsnow * 0.72);
        }
        vol_ao = mix(0.38, 0.88, clamp(v_col.r, 0.25, 1.0)) * mix(0.62, 1.0, smoothstep(0.0, 0.22, v_local_y));
        sun_exp = 0.25;
    } else {
        int sp = int(floor(v_meta.w));
        float seed = fract(v_meta.w);
        bool holm_evergreen = (sp == 0 && fract(seed * 7.31) >= 0.62);
        bool deciduous = (!holm_evergreen && (sp == 0 || sp == 2 || sp == 4 || sp == 5 || sp == 10 || sp == 11 || sp == 13));

        vec4 lsample = texture(u_leaf_albedo, v_uv);
        // Gentle edge feather only on outermost 12% of quadrant margin so cards stay lush & gap-free
        vec2 quv = vec2(fract(v_uv.x * 4.0), fract(v_uv.y * 2.0)) - 0.5;
        float box_r = max(abs(quv.x), abs(quv.y)) * 2.0;
        float edge_feather = 1.0 - smoothstep(0.84, 0.99, box_r);
        float winter_shed = 1.0;
        if (u_season == 0 && deciduous) {
            // Shed ~82% of leaf clusters on deciduous branches in winter, keeping bare dark skeletal twigs
            float cluster_id = fract(sin(dot(floor(v_uv * vec2(26.0, 14.0)), vec2(12.9898, 78.233)) + seed * 37.0) * 43758.5453);
            winter_shed = (cluster_id < 0.82) ? 0.0 : 0.92;
        }
        if (lsample.a * mix(edge_feather, 1.0, smoothstep(120.0, 280.0, v_dist) * 0.7) * winter_shed < 0.41) discard;

        vec3 ln = texture(u_leaf_normal, v_uv).rgb * 2.0 - 1.0;
        vec3 ref = (abs(n_world.y) < 0.95) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        vec3 T = normalize(cross(ref, n_world));
        vec3 B = cross(n_world, T);
        n_world = normalize(n_world + (T * ln.x + B * ln.y) * 0.95);

        const vec3 luma_weights = vec3(0.2126, 0.7152, 0.0722);
        float raw_luma = dot(lsample.rgb, luma_weights);
        float leaf_detail = clamp(raw_luma / 0.115, 0.56, 1.42);
        vec3 leaf_chroma = clamp(lsample.rgb / max(0.035, raw_luma), vec3(0.65), vec3(1.42));
        vec3 textured_leaf = mix(vec3(leaf_detail), leaf_chroma * leaf_detail, 0.18);
        float ground_luma = max(0.012, dot(v_meta.rgb, luma_weights));
        vec3 ground_col = v_meta.rgb * clamp(0.16 / ground_luma, 0.88, 1.18);
        col = ground_col * mix(textured_leaf, vec3(1.0), smoothstep(220.0, 720.0, v_dist) * 0.30);

        float bough_v = clamp(v_col.b, 0.0, 1.0);
        col *= mix(vec3(0.94, 0.99, 1.03), vec3(1.06, 1.02, 0.91), bough_v);
        float tree_hue = fract(seed * 13.73) - 0.5;
        col *= vec3(1.0 + tree_hue * 0.09, 1.0 + tree_hue * 0.03, 1.0 - tree_hue * 0.08);

        float clump_noise = fract(sin(dot(floor(v_uv * vec2(12.0, 6.0)), vec2(12.9898, 78.233)) + seed * 19.0) * 43758.5453);
        float patch_snow = smoothstep(0.32, 0.90, leaf_detail * 0.70 + clump_noise * 0.45);
        float snow_w = smoothstep(u_snowline_m - 360.0, u_snowline_m + 90.0, v_ground_msl + v_local_y * v_height) *
                       smoothstep(0.28, 0.82, n_world.y) * patch_snow;
        if (u_season == 0) {
            if (deciduous) {
                float cl = dot(col, luma_weights);
                vec3 dry_bark = mix(vec3(0.08, 0.06, 0.045), vec3(0.14, 0.10, 0.072), bough_v) * clamp(leaf_detail * 1.08, 0.65, 1.32);
                col = mix(vec3(cl) * vec3(0.48, 0.40, 0.32), dry_bark, 0.80);
                snow_w *= mix(0.18, 0.52, smoothstep(0.45, 0.88, v_local_y));
            } else {
                col *= vec3(0.84, 0.90, 0.96);
            }
            float rime = smoothstep(u_snowline_m - 760.0, u_snowline_m - 260.0, v_ground_msl) * smoothstep(0.36, 0.82, n_world.y) * patch_snow * 0.16;
            col = mix(col, vec3(0.80, 0.86, 0.92), clamp(max(snow_w * 0.72, rime), 0.0, 0.76));
        } else if (u_season == 1) {
            if (deciduous) {
                float bloom = step(0.84, fract(seed * 17.1)) * smoothstep(0.58, 0.92, leaf_detail);
                col *= mix(vec3(0.95, 1.12, 0.74), vec3(1.24, 1.16, 1.02), bloom * 0.46);
            } else {
                float new_tip = smoothstep(0.58, 0.92, leaf_detail) * smoothstep(0.42, 0.92, v_local_y);
                col *= mix(vec3(0.96, 1.05, 0.92), vec3(1.10, 1.22, 0.80), new_tip * 0.55);
            }
            col = mix(col, vec3(0.80, 0.86, 0.92), snow_w * 0.42);
        } else if (u_season == 2) {
            col *= vec3(1.03, 0.995, 0.88);
        } else {
            if (deciduous) {
                float cl = max(0.05, dot(col, luma_weights));
                float ah = fract(seed * 11.17 + bough_v * 0.28);
                vec3 pal = mix(mix(vec3(1.18, 0.94, 0.20), vec3(1.16, 0.52, 0.13), clamp(ah * 2.0, 0.0, 1.0)),
                               vec3(0.88, 0.26, 0.14), clamp((ah - 0.5) * 2.0, 0.0, 1.0));
                col = mix(col, pal * (cl * 1.45), 0.88);
            } else {
                col *= vec3(0.95, 0.94, 0.86);
            }
            col = mix(col, vec3(0.80, 0.86, 0.92), smoothstep(u_snowline_m + 60.0, u_snowline_m + 380.0, v_ground_msl) * snow_w * 0.44);
        }
        float baked_ao = clamp(v_col.r, 0.25, 1.08);
        vol_ao = baked_ao * mix(0.66, 1.08, smoothstep(0.08, 0.92, v_local_y));
        sun_exp = clamp(v_col.g, 0.15, 1.0);
        col *= mix(0.84, 1.12, clamp(v_local_y, 0.0, 1.0));
    }

    vec2 mtn_uv = clamp((v_world_en - u_mtn_bounds.xy) * u_mtn_bounds.zw, vec2(0.002), vec2(0.998));
    vec2 mtn_gi = texture(u_mtn_gi, mtn_uv).rg;
    float raw_rt_sh = sample_rt_sun_shadow_biased(v_world_pos, n_world, sdir, is_bark ? 0.12 : (0.44 + 0.045 * v_height));
    float rt_sh = is_bark ? raw_rt_sh : mix(0.46, 1.0, raw_rt_sh);
    float mtn_sun = mix(0.18, 1.0, mtn_gi.r) * v_dem_sun * rt_sh;
    float mtn_ao = mix(0.60, 1.0, mtn_gi.g);

    float day = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float wrap = is_bark ? 0.12 : 0.44;
    float diff = clamp((dot(n_world, sdir) + wrap) / (1.0 + wrap), 0.0, 1.0);
    vec3 sun_col = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.96, 0.88), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.34, day)
        : vec3(0.14, 0.20, 0.34) * 0.14;
    vec3 sky_amb = mix(vec3(0.014, 0.020, 0.044), mix(vec3(0.36, 0.42, 0.48), u_haze_cool * 0.85, 0.45), day) * 0.56;
    vec3 gnd_amb = mix(vec3(0.006, 0.007, 0.011), vec3(0.18, 0.17, 0.11), day);
    vec3 ambient = mix(gnd_amb, sky_amb, n_world.y * 0.5 + 0.5);

    float back = (0.22 + 0.78 * pow(max(0.0, dot(view_dir, sdir)), 2.5)) * day * (is_bark ? 0.0 : 1.0);
    vec3 sss = col * vec3(0.42, 0.56, 0.18) * (back * (0.34 + 0.30 * sun_exp) * vol_ao * mtn_sun);
    vec3 leaf_spec = vec3(0.0);
    if (!is_bark) {
        vec3 H_l = normalize(-view_dir + sdir);
        float spec_gain = (u_f3_traced_light == 1) ? 0.16 : 0.09;
        leaf_spec = sun_col * (pow(max(0.0, dot(n_world, H_l)), 26.0) * spec_gain * mtn_sun * vol_ao * sun_exp);
    }
    vec3 lit = col * (ambient * vol_ao * mtn_ao + sun_col * (diff * mtn_sun * mix(0.52, 1.08, vol_ao))) + sss + leaf_spec;

    float cos_th = max(0.0, dot(view_dir, sdir));
    vec3 haze_c = mix(u_haze_cool * 0.88, u_haze_warm * 1.15, clamp(pow(cos_th, 4.0) * 0.55 * day, 0.0, 0.72));
    float haze = clamp(1.0 - exp(-v_dist * max(u_haze_density, 0.000007) * 1.15), 0.0, 0.88);
    frag_color = vec4(mix(lit, haze_c, haze), 1.0);
}
