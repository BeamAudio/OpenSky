// Instrument cover glass and Cycles-baked cockpit interior shading for aircraft.frag.

vec4 shade_gauge_glass(vec3 base, float alpha) {
    if (u_base_tint.a < 0.25) {
        // Physically simulated dielectric instrument glass (zero texture fetch fast path for Renoir 60 FPS):
        // Fresnel sky-horizon reflection, anti-reflective MgF2 sheen, and directional sun specular catchlight.
        vec3 N = normalize(v_nrm);
        vec3 V = normalize(-v_world_pos);
        if (dot(N, V) < 0.0) N = -N;
        vec3 L = normalize(u_sun_dir);
        float ndv = max(0.0, dot(N, V));
        float omv = 1.0 - ndv;
        float omv2 = omv * omv;
        float daylight = smoothstep(-0.10, 0.16, L.y);
        vec3 R = reflect(-V, N);
        float sky_t = clamp(R.y * 0.5 + 0.5, 0.0, 1.0);
        vec3 env_refl = mix(u_haze_warm * 0.52, u_haze_cool * 1.25, smoothstep(0.30, 0.85, sky_t));
        float fresnel = 0.032 + 0.32 * (omv2 * omv2);
        if (u_ssr_enabled != 0) {
            vec4 ssr = ssr_trace(v_world_pos, N, V, 0.20);
            if (ssr.a > 0.0) {
                // Fresnel-weighted real-world reflection for cover glass (hangar, terrain, sky).
                float w = clamp(ssr.a * (0.30 + 0.70 * (fresnel / 0.36)) * (0.35 + 0.65 * daylight), 0.0, 0.72);
                env_refl = mix(env_refl, ssr.rgb, w);
            }
        } else if (u_cockpit_gi_tier == 0) {
            vec4 ssr_f1 = ssr_trace_fast(v_world_pos, N, V, 0.20);
            if (ssr_f1.a > 0.0) {
                float w = clamp(ssr_f1.a * (0.25 + 0.65 * (fresnel / 0.36)) * (0.35 + 0.65 * daylight), 0.0, 0.58);
                env_refl = mix(env_refl, ssr_f1.rgb, w);
            }
        }
        vec3 H = normalize(V + L);
        float sun_glint = pow(max(0.0, dot(N, H)), 128.0) * daylight * smoothstep(0.0, 0.25, dot(N, L));
        vec3 ar_tint = vec3(0.46, 0.62, 0.78) * (0.04 + 0.06 * daylight);
        vec3 glass_c = env_refl * (0.34 + 0.56 * daylight) + ar_tint + vec3(1.15, 1.12, 1.05) * (sun_glint * 0.90);
        float out_a = clamp(fresnel * (0.28 + 0.44 * daylight) + sun_glint * 0.28, 0.016, 0.30);
        return vec4(u_native_output != 0 ? sqrt(max(glass_c, vec3(0.0))) : glass_c, out_a);
    }
    float daylight = smoothstep(-0.10, 0.14, u_sun_dir.y);
    vec3 prop_c = base * mix(vec3(0.12, 0.14, 0.18), vec3(0.90, 0.92, 0.95), daylight);
    return vec4(native_display_color(prop_c), alpha);
}

vec4 shade_baked_interior(vec3 base, float alpha, vec4 tex) {
    // Cycles baked diffuse and occlusion enhanced with crisp object-space micro-grain
    // (leather/anodized panel finish) + live sun-angle response as the aircraft banks & turns!
    vec3 sdir = normalize(u_sun_dir);
    float daylight = smoothstep(-0.14, 0.10, sdir.y);
    vec3 N = normalize(v_nrm);
    vec3 V = normalize(-v_world_pos);
    if (dot(N, V) < 0.0) N = -N;
    vec3 cabin_scale = mix(vec3(0.12, 0.13, 0.16), vec3(1.0), daylight);
    vec3 baked_color = base * mix(vec3(1.0), cabin_scale, u_is_interior);
    if (u_is_interior > 0.5) {
        // Subtle high-frequency vinyl/leather micro-pebble grain (zero coarse 5mm blotches on close trim).
        float det_rough = 0.0;
        float det_ao = 1.0;
        if (u_aircraft_detail != 0) {
            vec3 det_n;
            sample_cockpit_pbr_detail(u_cockpit_detail_arr, v_obj_pos, N, u_cockpit_mat_class, det_n, det_rough, det_ao);
            N = det_n;
        }
        float g_micro = (u_aircraft_detail != 0)
            ? (cabin_grain(v_obj_pos * 1350.0) * 0.65 + cabin_grain(v_obj_pos * 480.0) * 0.35)
            : cabin_grain(v_obj_pos * 880.0);
        float micro = (0.985 + 0.032 * g_micro) * det_ao;
        float sun_resp = mix(1.0, 0.86 + 0.28 * max(0.0, dot(N, sdir)), daylight);
        vec3 sun_tint = mix(vec3(1.0), mix(vec3(1.07, 0.93, 0.80), vec3(1.0, 0.99, 0.97), clamp(sdir.y / 0.35, 0.0, 1.0)), daylight * 0.50);

        if (u_cockpit_gi_tier == 2) {
            vec3 pt_diff, pt_spec;
            float sun_vis = 1.0;
            float r_pt = clamp(0.48 + det_rough, 0.14, 0.92);
            pathtrace_cockpit_f3(v_world_pos, N, V, v_ac_pos, r_pt, u_sun_ac, sun_tint * 1.15, daylight, pt_diff, pt_spec, sun_vis);
            baked_color *= micro * mix(0.76, 1.08, sun_vis) * sun_tint;
            baked_color += base * pt_diff * 0.52;
            float omv = 1.0 - max(0.0, dot(N, V));
            float fres = 0.025 + 0.18 * pow(omv, 4.0);
            baked_color += pt_spec * fres * clamp(tex.a + 0.18, 0.10, 0.65) * 0.32;
        } else if (u_cockpit_gi_tier == 1) {
            vec3 ss_diff;
            float sun_vis = 1.0;
            cockpit_ssgi_f2(v_world_pos, N, v_ac_pos, u_sun_ac, sun_tint, daylight, ss_diff, sun_vis);
            baked_color *= micro * mix(0.80, 1.05, sun_vis) * sun_tint;
            baked_color += base * ss_diff * 0.42;
        } else {
            if (u_cockpit_gi_tier == 0) {
                vec3 ss_f1 = cockpit_ss_ambient_f1(v_world_pos, N, v_ac_pos, daylight);
                baked_color += base * ss_f1 * 0.24;
            }
            baked_color *= micro * sun_resp * sun_tint;
        }
        // Subtle crisp specular highlight on glareshield & anodized bezels
        vec3 H = normalize(V + sdir);
        float ndh = max(0.0, dot(N, H));
        float s2 = ndh * ndh; float s4 = s2 * s2; float s8 = s4 * s4; float s16 = s8 * s8;
        float rim_spec = (s16 * s16) * daylight * clamp(tex.a, 0.08, 0.65);
        baked_color += vec3(0.95, 0.93, 0.88) * rim_spec * 0.18;
        // Gentle warm panel floodlight at dusk/night (when panel lights powered) + storm lightning cabin bounce
        float night_t = clamp((0.08 - sdir.y) / 0.14, 0.0, 1.0);
        baked_color += base * vec3(0.45, 0.22, 0.08) * (night_t * 0.65 * u_ckpt_lit);
        baked_color += base * vec3(0.55, 0.68, 0.96) * (u_plane_wx.y * 0.48);
    }
    if (u_baked_reflection > 0.5 && (u_is_interior < 0.5 || u_aircraft_detail != 0)) {
        float ndv = max(0.0, dot(N, V));
        float reflect_mask = clamp(tex.a, 0.025, 0.88);
        if (reflect_mask > (u_aircraft_detail != 0 ? 0.20 : 0.32)) {
            vec3 R = reflect(-V, N);
            float roughness = mix(mix(0.88, 0.96, u_is_interior), mix(0.26, 0.68, u_is_interior), reflect_mask);
            vec3 environment;
            if (u_is_interior > 0.5) {
                float sky_t = clamp(R.y * 0.5 + 0.5, 0.0, 1.0);
                vec3 sky_env = mix(u_haze_warm * 0.45, u_haze_cool * 1.15, smoothstep(0.30, 0.85, sky_t));
                environment = mix(vec3(0.08, 0.09, 0.11), sky_env, daylight) * (0.35 + 0.55 * (1.0 - roughness));
                if (u_ssr_enabled != 0) {
                    vec4 ssr = ssr_trace(v_world_pos, N, V, roughness);
                    if (ssr.a > 0.0) {
                        environment = mix(environment, ssr.rgb * (0.90 + 0.10 * daylight),
                                          clamp(ssr.a * (0.35 + 0.45 * reflect_mask) * daylight, 0.0, 0.70));
                    }
                }
            } else {
                vec2 ruv = vec2(atan(R.z, R.x) * (0.5 / 3.14159265) + 0.5,
                                asin(clamp(R.y, -1.0, 1.0)) * (1.0 / 3.14159265) + 0.5);
                environment = min(textureLod(u_refl_env, ruv, roughness * 5.2).rgb, vec3(4.0));
            }
            float omv = 1.0 - ndv;
            float omv2 = omv * omv;
            float fresnel = 0.04 + mix(0.50, 0.22, u_is_interior) * (omv2 * omv2 * omv);
            float reflection_gain = mix(0.20 + fresnel * 1.2, 0.035 + fresnel * 0.30, u_is_interior);
            baked_color += environment * reflect_mask * reflection_gain;
        }
    }
    return vec4(native_display_color(baked_color), alpha);
}
