#version 460 core

layout(binding = 0) uniform sampler2D u_building_albedo;

uniform vec3 u_sun_dir;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform float u_cam_alt_m;
uniform float u_lod_in_start;
uniform float u_lod_in_end;
uniform float u_far_start;
uniform float u_far_end;
uniform float u_material_end;

in vec3 v_world_pos;
in vec3 v_world_n;
in vec4 v_roof_ao;
in float v_is_roof;
in float v_elev_m;
in float v_dist;
flat in int v_archetype;
flat in float v_finish;
flat in ivec2 v_material_tile;
in vec2 v_material_uv;

layout(location = 0) out vec4 frag_color;

void main() {
    vec2 material_dx = dFdx(v_material_uv) * 0.25;
    vec2 material_dy = dFdy(v_material_uv) * 0.25;
    // Seamless dither cross-fade in from LOD0 (b_rad*0.80..b_rad) & smooth fade out into horizon haze (17..22km)!
    float fin  = smoothstep(u_lod_in_start, u_lod_in_end, v_dist);
    float fout = 1.0 - smoothstep(u_far_start, u_far_end, v_dist);
    float vis = fin * fout;
    if (vis < 0.02) discard;
    if (vis < 0.98) {
        float dither = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        if (vis < dither) discard;
    }

    vec3 nrm = normalize(v_world_n);
    vec3 sdir = normalize(u_sun_dir);
    vec3 view_dir = normalize(v_world_pos);
    float day_t = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float night_t = clamp((0.06 - sdir.y) / 0.12, 0.0, 1.0);

    // Keep the aerial roof color and use the pack's building type for the
    // dominant wall material at a distance.
    vec3 roof_lin = pow(max(v_roof_ao.rgb, vec3(0.05)), vec3(2.2));
    vec3 wall = vec3(0.41, 0.35, 0.29);
    if (v_archetype == 0 || v_archetype == 3) {
        wall = mix(vec3(0.29, 0.28, 0.26), vec3(0.54, 0.48, 0.38), v_finish);
    } else if (v_archetype == 1) {
        wall = mix(vec3(0.59, 0.54, 0.46), vec3(0.42, 0.27, 0.18), v_finish);
    } else if (v_archetype == 2) {
        wall = (v_finish < 0.28) ? vec3(0.58, 0.54, 0.45) :
               (v_finish < 0.54) ? vec3(0.44, 0.32, 0.23) :
               (v_finish < 0.76) ? vec3(0.35, 0.23, 0.19) : vec3(0.43, 0.43, 0.41);
    } else if (v_archetype == 4) {
        wall = mix(vec3(0.31, 0.35, 0.37), vec3(0.57, 0.56, 0.53), v_finish);
    }
    vec3 wall_lin = mix(wall, roof_lin, 0.18);
    vec3 col = mix(wall_lin, roof_lin, v_is_roof);
    if (v_dist < u_material_end) {
        vec2 uv = (vec2(v_material_tile) + clamp(fract(v_material_uv), 0.008, 0.992)) * 0.25;
        vec3 atlas = textureGrad(u_building_albedo, uv, material_dx, material_dy).rgb;
        float material_weight = 1.0 - smoothstep(u_material_end * 0.63, u_material_end, v_dist);
        // Keep the aerial roof color and preserve individual brick, masonry
        // and window bays where they still cover pixels in the flight view.
        float luma = dot(atlas, vec3(0.299, 0.587, 0.114));
        vec3 roof_material = roof_lin * clamp(0.68 + luma, 0.72, 1.24);
        col = mix(col, mix(atlas, roof_material, v_is_roof), material_weight * 0.90);
    }

    vec3 ldir = (sdir.y >= -0.025) ? sdir : normalize(vec3(-sdir.x, 0.55, -sdir.z));
    vec3 sun_c = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.95, 0.86), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 1.38, day_t)
        : vec3(0.32, 0.45, 0.72) * 0.36;
    vec3 sky_amb = mix(vec3(0.07, 0.11, 0.20), mix(vec3(0.34, 0.39, 0.45), u_haze_cool * 0.82, 0.52), day_t);
    vec3 gnd_amb = mix(vec3(0.04, 0.04, 0.05), vec3(0.28, 0.24, 0.19), day_t);
    vec3 amb_c = mix(gnd_amb, sky_amb, nrm.y * 0.5 + 0.5) * 0.52;
    float ao = mix(0.62, 1.0, v_roof_ao.a);
    float ndl = max(0.0, dot(nrm, ldir));
    vec3 lit = col * (amb_c * ao + sun_c * (ndl * mix(0.72, 1.0, ao)));

    // Warm distant Spanish city glow at twilight & Short Night!
    vec3 emiss = vec3(1.25, 0.78, 0.36) * ((1.0 - v_is_roof) * night_t * 0.55);

    // EXACT Terrain-Matched 2-Layer Analytic Height Fog (H_v=290m + H_a=2800m)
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
