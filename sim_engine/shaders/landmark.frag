#version 460 core
layout(binding = 0) uniform sampler2D u_atlas_albedo;
layout(binding = 1) uniform sampler2D u_atlas_normal;
layout(binding = 4) uniform sampler2D u_mtn_gi;
layout(binding = 5) uniform sampler2D u_refl_env;
layout(binding = 6) uniform sampler2DShadow u_sun_shadow;

uniform vec3 u_sun_dir;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform float u_cam_alt_m;
uniform vec4 u_mtn_bounds;
uniform int u_sun_shadow_enable = 0;
uniform mat4 u_sun_shadow_vp;
uniform vec4 u_sun_shadow_bounds = vec4(0.0, 0.0, 540.0, 0.0);

float sample_rt_sun_shadow(vec3 rel_pos, vec3 N, vec3 L) {
    if (u_sun_shadow_enable == 0) return 1.0;
    float d = length(rel_pos.xz - u_sun_shadow_bounds.xy);
    float fade = 1.0 - smoothstep(u_sun_shadow_bounds.z * 0.78, u_sun_shadow_bounds.z * 0.96, d);
    if (fade <= 0.01) return 1.0;
    vec3 pb = rel_pos + N * (0.28 + 0.55 * (1.0 - max(0.0, dot(N, L)))) + L * 0.18;
    vec4 sc = u_sun_shadow_vp * vec4(pb, 1.0);
    vec3 suv = sc.xyz / max(1e-5, sc.w);
    suv.xy = suv.xy * 0.5 + 0.5;
    if (any(lessThan(suv.xy, vec2(0.002))) || any(greaterThan(suv.xy, vec2(0.998))) || suv.z <= 0.0 || suv.z >= 1.0) return 1.0;
    const float t = 1.15 / 2048.0;
    float pcf = 0.25 * (
        texture(u_sun_shadow, vec3(suv.xy + vec2(-0.7, -0.4) * t, suv.z)) +
        texture(u_sun_shadow, vec3(suv.xy + vec2( 0.7,  0.4) * t, suv.z)) +
        texture(u_sun_shadow, vec3(suv.xy + vec2(-0.4,  0.7) * t, suv.z)) +
        texture(u_sun_shadow, vec3(suv.xy + vec2( 0.4, -0.7) * t, suv.z))
    );
    return mix(1.0, mix(0.18, 1.0, pcf), fade);
}

in vec3 v_world_pos;
in vec3 v_nrm;
in vec4 v_col;
in vec2 v_meta;
in vec2 v_world_en;
in float v_elev_m;
in float v_dist;

layout(location = 0) out vec4 frag_color;

vec3 sample_lm_tile(int col, int row, vec2 cont_uv, out vec3 map_n) {
    vec2 f = clamp(fract(cont_uv), vec2(0.01), vec2(0.99));
    vec2 tuv = (vec2(float(col), float(row)) + f) * 0.25;
    vec2 gx = dFdx(cont_uv) * 0.25;
    vec2 gy = dFdy(cont_uv) * 0.25;
    map_n = textureGrad(u_atlas_normal, tuv, gx, gy).rgb * 2.0 - 1.0;
    return textureGrad(u_atlas_albedo, tuv, gx, gy).rgb;
}

void main() {
    vec3 nrm = normalize(v_nrm);
    vec3 sdir = normalize(u_sun_dir);
    vec3 view_dir = normalize(v_world_pos);
    float day_t = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float night_t = clamp((0.08 - sdir.y) / 0.14, 0.0, 1.0);

    vec3 wabs = v_world_pos;
    float is_wall = 1.0 - smoothstep(0.45, 0.75, abs(nrm.y));
    float horz = (abs(nrm.x) > abs(nrm.z)) ? (wabs.z + v_elev_m * 0.01) : (wabs.x + v_elev_m * 0.01);
    float is_masonry = step(v_meta.x, 0.25) * is_wall;
    float is_roof = step(v_meta.x, 0.25) * smoothstep(0.35, 0.75, nrm.y);

    vec3 map_n = vec3(0.0, 0.0, 1.0);
    vec3 base = v_col.rgb;
    if (is_masonry > 0.5) {
        bool white_plaster = min(v_col.r, min(v_col.g, v_col.b)) > 0.45;
        vec2 sc = vec2(horz * 0.45, v_elev_m * 0.72);
        float row_id = floor(sc.y);
        vec2 bf = fract(vec2(sc.x + mod(row_id, 2.0) * 0.5, sc.y));
        float mortar = smoothstep(0.0, 0.07, bf.y) * smoothstep(0.0, 0.05, bf.x) * (1.0 - smoothstep(0.95, 1.0, bf.x));
        float block_var = fract(sin(dot(vec2(floor(sc.x + mod(row_id, 2.0) * 0.5), row_id), vec2(127.1, 311.7))) * 43758.5453);
        float grain = fract(sin(dot(floor(vec2(horz, v_elev_m) * 4.5), vec2(269.5, 183.3))) * 43758.5453);
        float stone_mod = white_plaster
            ? (0.94 + 0.08 * grain)
            : ((0.84 + 0.24 * block_var) * mix(0.76, 1.0, mortar) * (0.93 + 0.14 * grain));
        base *= stone_mod;
    } else if (is_roof > 0.5) {
        bool cool_slate = (v_col.b >= v_col.r * 0.95 && v_col.r < 0.20);
        vec2 ruv = v_world_en * 0.20;
        vec3 r_alb = sample_lm_tile(cool_slate ? 3 : 0, 0, ruv, map_n);
        float r_luma = clamp(dot(r_alb, vec3(0.299, 0.587, 0.114)) / 0.22, 0.55, 1.45);
        base = mix(base * r_luma, r_alb, 0.45);
        if (v_dist < 2200.0 && (map_n.x != 0.0 || map_n.y != 0.0)) {
            vec3 dp1 = dFdx(v_world_pos);
            vec3 dp2 = dFdy(v_world_pos);
            vec2 duv1 = dFdx(ruv);
            vec2 duv2 = dFdy(ruv);
            vec3 dp2p = cross(dp2, nrm);
            vec3 dp1p = cross(nrm, dp1);
            vec3 T = dp2p * duv1.x + dp1p * duv2.x;
            vec3 B = dp2p * duv1.y + dp1p * duv2.y;
            float invm = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-8);
            mat3 TBN = mat3(T * invm, B * invm, nrm);
            vec3 mn = normalize(vec3(map_n.xy * 0.92, max(0.25, map_n.z)));
            nrm = normalize(TBN * mn);
        }
    }

    float win_x = abs(fract(horz * 0.145) - 0.5);
    float win_y = fract(v_elev_m * 0.165);
    float arch_win = is_masonry * step(v_meta.y, 0.78) * (1.0 - smoothstep(0.11, 0.16, win_x)) * smoothstep(0.22, 0.30, win_y) * (1.0 - smoothstep(0.70, 0.80, win_y));
    base = mix(base, base * 0.42 + vec3(0.02, 0.024, 0.03), arch_win * 0.72);
    float rough = mix(clamp(v_col.a, 0.06, 0.96), 0.14, arch_win);
    float metal = clamp(v_meta.x, 0.0, 1.0);

    vec2 mtn_uv = clamp((v_world_en - u_mtn_bounds.xy) * u_mtn_bounds.zw, vec2(0.002), vec2(0.998));
    vec2 mtn_gi = texture(u_mtn_gi, mtn_uv).rg;
    float mtn_sun = mix(0.14, 1.0, mtn_gi.r);
    mtn_sun = min(mtn_sun, sample_rt_sun_shadow(v_world_pos, nrm, sdir));
    float mtn_ao = mix(0.55, 1.0, mtn_gi.g);

    // Full Cook-Torrance GGX PBR + Sky/Ground Hemisphere IBL
    vec3 ldir = (sdir.y >= -0.025) ? sdir : normalize(vec3(-sdir.x, 0.55, -sdir.z));
    vec3 sun_c = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.95, 0.86), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.44, day_t)
        : vec3(0.14, 0.20, 0.34) * 0.14;
    vec3 sky_amb = mix(vec3(0.012, 0.018, 0.042), u_haze_cool * 0.92, day_t);
    vec3 gnd_amb = mix(vec3(0.005, 0.006, 0.010), vec3(0.24, 0.21, 0.17), day_t);
    vec3 amb_c = mix(gnd_amb, sky_amb, nrm.y * 0.5 + 0.5) * 0.52 * mtn_ao;

    vec3 V = -view_dir;
    vec3 H = normalize(V + ldir);
    float ndl = max(0.0, dot(nrm, ldir));
    float ndv = max(0.001, dot(nrm, V));
    float ndh = max(0.0, dot(nrm, H));
    float a = max(0.04, rough * rough);
    float a2 = a * a;
    float dn = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * dn * dn + 1e-5);
    float k = (rough + 1.0) * (rough + 1.0) * 0.125;
    float G = (ndv / (ndv * (1.0 - k) + k)) * (ndl / (ndl * (1.0 - k) + k));
    vec3 F0 = mix(vec3(0.04), base, metal);
    vec3 F = F0 + (1.0 - F0) * pow(1.0 - max(0.0, dot(H, V)), 5.0);
    vec3 spec = (D * G * F) / (4.0 * ndv * ndl + 1e-4);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metal);

    vec3 refl = reflect(view_dir, nrm);
    vec2 ruv = vec2(atan(refl.z, refl.x) * (0.5 / 3.14159265) + 0.5, asin(clamp(refl.y, -1.0, 1.0)) * (1.0 / 3.14159265) + 0.5);
    vec3 ibl_env = textureLod(u_refl_env, ruv, rough * 5.2).rgb;
    vec3 F_ibl = F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(1.0 - ndv, 4.0);
    vec3 lit = kD * base * (amb_c + sun_c * (ndl * mtn_sun)) + sun_c * (spec * ndl * mtn_sun) + ibl_env * F_ibl * (0.65 * day_t * mtn_ao);

    // Textured architectural monument floodlighting at dusk & night (preserves stone courses, brick & blue/gold domes!)
    float flood_dir = (0.28 + 0.72 * (1.0 - smoothstep(0.55, 0.95, nrm.y))) * (0.65 + 0.35 * abs(nrm.x + nrm.z * 0.7));
    vec3 emiss = (base * vec3(1.45, 0.96, 0.48) * flood_dir + vec3(1.15, 0.76, 0.32) * (arch_win * 0.65)) * (v_meta.y * night_t);

    // EXACT Terrain-Matched 2-Layer Analytic Height Fog + Rayleigh/Mie Scattering
    float cos_th = max(0.0, dot(view_dir, sdir));
    float sun_vis = clamp((sdir.y + 0.08) / 0.24, 0.0, 1.0);
    float dy = v_elev_m - u_cam_alt_m;
    float H_v = 290.0;
    float h_cam_v = max(0.0, u_cam_alt_m - 320.0);
    float d_ov_hv = dy / H_v;
    float int_v = exp(-h_cam_v / H_v) * ((abs(d_ov_hv) < 0.02) ? (1.0 - 0.5 * d_ov_hv) : ((1.0 - exp(-d_ov_hv)) / d_ov_hv));
    float H_a = 2800.0;
    float h_cam_a = max(0.0, u_cam_alt_m);
    float d_ov_ha = dy / H_a;
    float int_a = exp(-h_cam_a / H_a) * ((abs(d_ov_ha) < 0.02) ? (1.0 - 0.5 * d_ov_ha) : ((1.0 - exp(-d_ov_ha)) / d_ov_ha));
    float rho = max(u_haze_density, 0.000007);
    float tau_v = v_dist * (rho * 1.45) * clamp(int_v, 0.0, 1.85);
    float tau_a = v_dist * (rho * 0.92) * clamp(int_a, 0.0, 1.50);
    float mist = clamp(1.0 - exp(-(tau_v + tau_a)), 0.0, 0.88);
    float valley_frac = clamp(tau_v / max(0.0001, tau_v + tau_a), 0.0, 1.0);
    float rayleigh = 0.75 * (1.0 + cos_th * cos_th);
    float hg_w = (1.0 - 0.3844) / (4.0 * 3.14159 * pow(max(0.04, 1.3844 - 1.24 * cos_th), 1.5));
    float mie = clamp(hg_w * 0.52 * sun_vis + pow(1.0 - clamp(abs(view_dir.y) * 2.4, 0.0, 1.0), 2.2) * 0.32 * sun_vis, 0.0, 1.35);
    vec3 ray_col = mix(u_haze_cool * (0.62 + 0.22 * rayleigh), mix(u_haze_cool, vec3(0.76, 0.84, 0.92), 0.38), valley_frac * 0.65);
    vec3 insc = mix(ray_col, u_haze_warm * 1.32, clamp(mie * 0.80, 0.0, 0.92));

    frag_color = vec4(mix(lit, insc, mist * 0.90) + emiss * (1.0 - mist * 0.6), 1.0);
}
