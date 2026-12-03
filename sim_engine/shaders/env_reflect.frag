#version 460 core
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

uniform vec3 u_sun_dir;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform vec3 u_cloud_lit;
uniform vec3 u_cloud_shadow;
uniform float u_cloud_cov;
uniform float u_precip;
uniform vec3 u_ground_albedo = vec3(0.18, 0.16, 0.12);
uniform float u_water_frac = 0.0;
uniform float u_cam_agl = 150.0;

float hash21(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash21(i), hash21(i + vec2(1.0, 0.0)), u.x),
        mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x),
        u.y
    );
}

// Pre-Baked Equirectangular IBL Reflection Map (256x128 RGBA16F + hardware mipmap roughness chain!)
// Refreshed at <=0.5 Hz when sun, cloud color/coverage, precipitation, or haze changes.
void main() {
    float phi = (v_uv.x - 0.5) * 6.28318530;
    float theta = (v_uv.y - 0.5) * 3.14159265;
    float ct = cos(theta);
    vec3 dir = normalize(vec3(ct * cos(phi), sin(theta), ct * sin(phi)));
    vec3 sdir = normalize(u_sun_dir);

    float day_t = clamp((sdir.y + 0.06) / 0.22, 0.0, 1.0);
    float night_t = clamp((0.06 - sdir.y) / 0.14, 0.0, 1.0);
    float cos_th = max(0.0, dot(dir, sdir));
    float y_pos = max(0.0, dir.y);

    // 1. Upper Hemisphere: Rayleigh Zenith + Golden Horizon + Mie Sun Corona + 3-Octave Cloud Band Reflection!
    vec3 zenith = mix(vec3(0.015, 0.032, 0.075), mix(vec3(0.055, 0.19, 0.60), vec3(0.09, 0.27, 0.72), clamp(sdir.y * 1.8, 0.0, 1.0)), day_t);
    vec3 horiz  = mix(vec3(0.03, 0.05, 0.10), mix(u_haze_cool * 1.15, u_haze_warm * 1.24, pow(cos_th, 2.0) * 0.72), day_t);
    vec3 sky = mix(horiz, zenith, pow(y_pos, 0.56));
    float rain_dim = smoothstep(0.06, 0.85, u_precip);
    sky = mix(sky, sky * vec3(0.69, 0.76, 0.84), rain_dim * 0.52);

    // Solar Mie corona + crisp specular sun disc (drives natural sun glints on water, windows & aircraft!)
    float mie_halo = pow(cos_th, 8.0) * 0.65 + pow(cos_th, 96.0) * 2.5 + smoothstep(0.9982, 0.9997, cos_th) * 11.5;
    sky += u_haze_warm * (mie_halo * day_t * (1.0 - rain_dim * 0.72));

    // 3-octave reflected cumulus cloud band overhead (keeps aircraft glass, clearcoat & water alive with sky clouds!)
    if (dir.y > 0.025 && u_cloud_cov > 0.06) {
        vec2 cuv = dir.xz / max(0.12, dir.y) * 0.42;
        float n = vnoise(cuv * 2.2) * 0.54 + vnoise(cuv * 5.4 + vec2(3.1, 1.7)) * 0.30 + vnoise(cuv * 11.2 + vec2(7.3, 2.9)) * 0.16;
        float cm = smoothstep(0.66 - u_cloud_cov * 0.44, 0.86 - u_cloud_cov * 0.38, n) * smoothstep(0.025, 0.18, dir.y);
        float rim = smoothstep(0.45, 0.85, n) * pow(cos_th, 2.0);
        vec3 ccol = mix(u_cloud_shadow, u_cloud_lit * 1.28, clamp(0.35 + 0.65 * pow(cos_th, 2.0) + rim * 0.25, 0.0, 1.15));
        ccol = mix(ccol, ccol * vec3(0.78, 0.84, 0.91), rain_dim * 0.44);
        sky = mix(sky, ccol, cm * 0.78);
    }

    // 2. AGL-Aware Horizon Dip + Pyrenean Silhouette Band + Live Terrain/Water Ground Bounce!
    float dip = -clamp(sqrt(2.0 * max(0.0, u_cam_agl) / 6378137.0) * 0.85, 0.0, 0.08);
    float dir_y_dip = dir.y - dip;
    float ridge_h = 0.022 + 0.042 * vnoise(vec2(phi * 2.8, 1.3)) * smoothstep(-0.3, 0.4, -dir.z);
    vec3 mtn_col = mix(u_haze_cool * 0.38, mix(vec3(0.10, 0.12, 0.14), u_haze_cool * 0.68, 0.62), day_t);
    vec3 land_bounce = mix(vec3(0.015, 0.018, 0.024), clamp(u_ground_albedo * 1.15, vec3(0.06), vec3(0.42)), day_t);
    vec3 water_refl_col = mix(vec3(0.025, 0.10, 0.13) * max(0.18, day_t), horiz * 0.65, 0.42 + 0.30 * pow(max(0.0, 1.0 - abs(dir.y)), 3.0));
    float w_glint = pow(max(0.0, dot(normalize(vec3(dir.x, -dir.y, dir.z)), sdir)), 42.0) * day_t * (1.0 - rain_dim * 0.7);
    water_refl_col += u_haze_warm * (w_glint * 0.85);
    vec3 gnd_col = mix(land_bounce, water_refl_col, clamp(u_water_frac, 0.0, 1.0));
    // Warm subtle Spanish town glow on night horizon
    vec3 night_glow = vec3(0.14, 0.08, 0.035) * (night_t * exp(-abs(dir_y_dip) * 14.0));

    float below_ridge = 1.0 - smoothstep(ridge_h - 0.015, ridge_h + 0.02, dir_y_dip);
    float below_gnd = 1.0 - smoothstep(-0.14, 0.01, dir_y_dip);
    vec3 col = mix(sky, mtn_col, below_ridge * 0.82);
    col = mix(col, gnd_col, below_gnd) + night_glow;
    frag_color = vec4(max(col, vec3(0.0)), 1.0);
}
