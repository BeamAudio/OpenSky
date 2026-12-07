#version 460 core

layout(binding = 0) uniform sampler2D u_leaf_albedo;
layout(binding = 1) uniform sampler2D u_leaf_normal;
layout(binding = 2) uniform sampler2D u_bark_albedo;
layout(binding = 3) uniform sampler2D u_mtn_gi;

uniform vec3 u_sun;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform int u_season;
uniform float u_snowline_m;
uniform vec4 u_mtn_bounds = vec4(0.0, 0.0, 1.0, 1.0);
uniform int u_f3_traced_light = 0; // 1 only for F3 near-field 3D trees
uniform int u_dem_enabled = 0; // 1 only in F3 with a valid DEM texture bound

in vec3 v_world_pos;
in vec3 v_nrm;
in vec2 v_uv;
in float v_local_y;
in float v_rad_ao;
in float v_fade;
in float v_dist;
flat in vec4 v_meta;
flat in float v_ground_msl;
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
    if (is_bark) {
        col = texture(u_bark_albedo, vec2(v_uv.x, v_uv.y - 2.0)).rgb * 0.26;
        vol_ao = mix(0.42, 0.86, smoothstep(0.0, 0.25, v_local_y));
    } else {
        vec4 lsample = texture(u_leaf_albedo, v_uv);
        if (lsample.a < 0.42) discard;
        int sp = int(floor(v_meta.w));
        bool deciduous = sp == 2 || sp == 4 || sp == 5 || sp == 10 || sp == 11 || sp == 13;

        vec3 ln = texture(u_leaf_normal, v_uv).rgb * 2.0 - 1.0;
        vec3 ref = (abs(n_world.y) < 0.95) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        vec3 T = normalize(cross(ref, n_world));
        vec3 B = cross(n_world, T);
        n_world = normalize(n_world + (T * ln.x + B * ln.y) * 0.90);

        const vec3 luma_weights = vec3(0.2126, 0.7152, 0.0722);
        float raw_luma = dot(lsample.rgb, luma_weights);
        float leaf_detail = clamp(raw_luma / 0.105, 0.58, 1.38);
        vec3 leaf_chroma = clamp(lsample.rgb / max(0.035, raw_luma), vec3(0.65), vec3(1.45));
        vec3 textured_leaf = mix(vec3(leaf_detail), leaf_chroma * leaf_detail, 0.26);
        float ground_luma = max(0.012, dot(v_meta.rgb, luma_weights));
        col = v_meta.rgb * min(1.0, 0.25 / ground_luma) * mix(textured_leaf, vec3(1.0), smoothstep(320.0, 1200.0, v_dist) * 0.45);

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
        vol_ao = mix(0.42, 1.02, smoothstep(0.15, 0.88, v_local_y)) * mix(0.62, 1.04, v_rad_ao);
    }

    vec2 mtn_uv = clamp((v_world_en - u_mtn_bounds.xy) * u_mtn_bounds.zw, vec2(0.002), vec2(0.998));
    vec2 mtn_gi = texture(u_mtn_gi, mtn_uv).rg;
    float mtn_sun = mix(0.14, 1.0, mtn_gi.r) * v_dem_sun;
    float mtn_ao = mix(0.55, 1.0, mtn_gi.g);

    float day = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float wrap = is_bark ? 0.10 : 0.28;
    float diff = clamp((dot(n_world, sdir) + wrap) / (1.0 + wrap), 0.0, 1.0);
    vec3 sun_col = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.96, 0.88), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.30, day)
        : vec3(0.14, 0.20, 0.34) * 0.14;
    vec3 sky_amb = mix(vec3(0.014, 0.020, 0.044), mix(vec3(0.32, 0.37, 0.44), u_haze_cool * 0.80, 0.50), day) * 0.45;
    vec3 gnd_amb = mix(vec3(0.006, 0.007, 0.011), vec3(0.16, 0.14, 0.10), day);
    vec3 ambient = mix(gnd_amb, sky_amb, n_world.y * 0.5 + 0.5);

    float back = pow(max(0.0, dot(view_dir, sdir)), 3.2) * day * (is_bark ? 0.0 : 1.0);
    vec3 sss = col * vec3(0.35, 0.50, 0.16) * (back * 0.42 * vol_ao * mtn_sun);
    vec3 leaf_spec = vec3(0.0);
    if (u_dem_enabled == 1 && u_f3_traced_light == 1 && !is_bark) {
        vec3 H_l = normalize(-view_dir + sdir);
        leaf_spec = sun_col * (pow(max(0.0, dot(n_world, H_l)), 28.0) * 0.14 * mtn_sun * vol_ao);
    }
    vec3 lit = col * (ambient * vol_ao * mtn_ao + sun_col * (diff * mtn_sun * mix(0.60, 1.04, vol_ao))) + sss + leaf_spec;

    float cos_th = max(0.0, dot(view_dir, sdir));
    vec3 haze_c = mix(u_haze_cool * 0.88, u_haze_warm * 1.15, clamp(pow(cos_th, 4.0) * 0.55 * day, 0.0, 0.72));
    float haze = clamp(1.0 - exp(-v_dist * max(u_haze_density, 0.000007) * 1.15), 0.0, 0.88);
    frag_color = vec4(mix(lit, haze_c, haze), 1.0);
}
