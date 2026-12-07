#version 460 core

layout(binding = 3) uniform sampler2D u_mtn_gi;
layout(binding = 6) uniform sampler2DShadow u_sun_shadow;

uniform vec3 u_sun;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform float u_haze_density;
uniform int u_season = 2;
uniform float u_snowline_m = 2600.0;
uniform vec4 u_mtn_bounds = vec4(0.0, 0.0, 1.0, 1.0);
uniform int u_sun_shadow_enable = 0;
uniform mat4 u_sun_shadow_vp;
uniform vec4 u_sun_shadow_bounds = vec4(0.0, 0.0, 540.0, 0.0);

#include "sun_shadow.glsl"

in vec3 v_world_pos;
in vec3 v_normal;
in vec3 v_ortho_col;
in vec2 v_blade_uv;
flat in float v_fade;
flat in int v_biome;
flat in float v_seed;
flat in float v_ground_msl;
flat in vec2 v_world_en;

layout(location = 0) out vec4 frag_color;

void main() {
    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    if (v_fade < 0.02 || (v_fade < 0.99 && ign > v_fade)) discard;

    // Taper blade silhouette cleanly near side margins at very close distance so triangles look like botanical blades
    float tip_env = 1.0 - smoothstep(0.55, 1.0, v_blade_uv.y) * 0.15;
    if (abs(v_blade_uv.x) > tip_env && v_biome != 1) discard;

    vec3 view_dir = normalize(v_world_pos);
    float dist = length(v_world_pos);
    vec3 sdir = normalize(u_sun);
    vec3 n_world = normalize(v_normal);
    if (!gl_FrontFacing) n_world = mix(n_world, -n_world, 0.25);

    const vec3 luma_w = vec3(0.2126, 0.7152, 0.0722);
    float ol = max(0.02, dot(v_ortho_col, luma_w));
    vec3 ground_hue = v_ortho_col * clamp(0.18 / ol, 0.80, 1.45);

    vec3 base_grass = mix(ground_hue * vec3(0.84, 1.06, 0.76), vec3(0.12, 0.22, 0.06), 0.28);
    if (v_biome == 1) { // Forest fern/bracken
        base_grass = mix(ground_hue * vec3(0.75, 1.05, 0.65), vec3(0.09, 0.19, 0.05), 0.42);
    } else if (v_biome == 2) { // Steppe bunchgrass
        base_grass = mix(ground_hue * vec3(1.12, 0.98, 0.68), vec3(0.26, 0.22, 0.09), 0.36);
    } else if (v_biome == 3) { // Alpine scrub
        base_grass = mix(ground_hue * vec3(0.95, 0.98, 0.80), vec3(0.16, 0.20, 0.10), 0.34);
    }

    // Individual tuft tint variation & vertical tip sunlit gradient
    float hue = fract(v_seed * 13.7) - 0.5;
    base_grass *= vec3(1.0 + hue * 0.16, 1.0 + hue * 0.06, 1.0 - hue * 0.12);
    vec3 col = mix(base_grass * 0.68, base_grass * 1.24, smoothstep(0.0, 0.95, v_blade_uv.y));

    // Full 4-season turf/fern/scrub response synchronized with terrain & trees
    if (u_season == 0) {
        vec3 dry_winter = mix(vec3(0.26, 0.22, 0.15), vec3(0.38, 0.33, 0.24), v_blade_uv.y);
        col = mix(col, dry_winter, v_biome == 1 ? 0.78 : 0.68);
        float frost_w = smoothstep(u_snowline_m - 650.0, u_snowline_m - 120.0, v_ground_msl) *
                        smoothstep(0.35, 0.95, v_blade_uv.y);
        col = mix(col, vec3(0.80, 0.85, 0.92), frost_w * 0.62);
    } else if (u_season == 1) {
        col *= mix(vec3(0.96, 1.08, 0.82), vec3(1.06, 1.15, 0.86), v_blade_uv.y);
    } else if (u_season == 2) {
        col *= vec3(1.04, 0.99, 0.86);
    } else {
        vec3 aut_tawny = (v_biome == 1)
            ? mix(vec3(0.32, 0.15, 0.06), vec3(0.46, 0.24, 0.08), fract(v_seed * 7.3))
            : mix(vec3(0.34, 0.26, 0.11), vec3(0.44, 0.32, 0.12), v_blade_uv.y);
        col = mix(col, aut_tawny, v_biome == 1 ? 0.82 : 0.56);
    }

    vec2 mtn_uv = clamp((v_world_en - u_mtn_bounds.xy) * u_mtn_bounds.zw, vec2(0.002), vec2(0.998));
    vec2 mtn_gi = texture(u_mtn_gi, mtn_uv).rg;
    float rt_sh = sample_rt_sun_shadow_biased(v_world_pos, n_world, sdir, 0.14);
    float sun_vis = mix(0.22, 1.0, mtn_gi.r) * rt_sh;
    float ao = mix(0.44, 1.04, smoothstep(0.0, 0.75, v_blade_uv.y)) * mix(0.65, 1.0, mtn_gi.g);

    float day = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float diff = clamp((dot(n_world, sdir) + 0.42) / 1.42, 0.0, 1.0);
    vec3 sun_col = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.62, 0.30), vec3(1.0, 0.96, 0.88), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.55, 2.34, day)
        : vec3(0.14, 0.20, 0.34) * 0.14;
    vec3 sky_amb = mix(vec3(0.014, 0.020, 0.044), mix(vec3(0.34, 0.40, 0.46), u_haze_cool * 0.82, 0.45), day) * 0.54;
    vec3 gnd_amb = mix(vec3(0.006, 0.007, 0.011), vec3(0.18, 0.16, 0.10), day);
    vec3 ambient = mix(gnd_amb, sky_amb, n_world.y * 0.5 + 0.5);

    float back = pow(max(0.0, dot(view_dir, sdir)), 2.4) * day * smoothstep(0.25, 1.0, v_blade_uv.y);
    vec3 sss = col * vec3(0.48, 0.62, 0.20) * (back * 0.65 * sun_vis * ao);
    vec3 lit = col * (ambient * ao + sun_col * (diff * sun_vis)) + sss;

    float cos_th = max(0.0, dot(view_dir, sdir));
    vec3 haze_c = mix(u_haze_cool * 0.88, u_haze_warm * 1.15, clamp(pow(cos_th, 4.0) * 0.55 * day, 0.0, 0.72));
    float haze = clamp(1.0 - exp(-dist * max(u_haze_density, 0.000007) * 1.15), 0.0, 0.88);
    frag_color = vec4(mix(lit, haze_c, haze), 1.0);
}
