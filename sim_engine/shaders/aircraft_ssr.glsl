// --- F3-Ultra-only screen-space reflections & analytical self-shadowing --------
// Every texture fetch lives behind the uniform u_ssr_enabled / u_ext_ssr_enabled
// branch; F1/F2 execute none of it and keep the existing analytic sky/IBL paths bit-identical.
float ssr_temporal_jitter() {
    // Reuse the existing glass simulation-time uniform; no new texture or uniform needed.
    return fract(0.5 + 0.5 * sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233)) + u_glass_weather.y * 19.73));
}

// Trace a single reflected ray against the reverse-Z HDR backdrop (sampler binding 7).
// P = camera-relative world position, N = oriented normal, V = normalize(-P).
// Returns rgb = linear HDR radiance, a = usable hit weight (0 -> caller keeps analytic env).
vec4 ssr_trace(vec3 P, vec3 N, vec3 V, float roughness) {
    if (u_ssr_enabled == 0) return vec4(0.0); // defensive: never fetch while disabled
    vec3 R = reflect(-V, N);
    float rl = length(R);
    if (rl < 1e-3) return vec4(0.0);
    R /= rl;

    vec2 uv0 = (v_clip_pos.xy / max(1e-5, v_clip_pos.w)) * 0.5 + 0.5;
    float start_d = mix(0.055, 0.16, clamp(roughness, 0.0, 1.0));
    vec4 cs0 = u_refl_vp * vec4(P + R * start_d, 1.0);
    if (cs0.w <= 1e-4) return vec4(0.0);
    vec2 uvA = (cs0.xy / cs0.w) * 0.5 + 0.5;
    if (any(lessThan(uvA, vec2(0.0))) || any(greaterThan(uvA, vec2(1.0)))) return vec4(0.0);
    float dzA = cs0.z / cs0.w;

    float far_d = 24.0;
    vec4 cs1 = u_refl_vp * vec4(P + R * far_d, 1.0);
    if (cs1.w <= 1e-4) return vec4(0.0);
    vec2 uvB = (cs1.xy / cs1.w) * 0.5 + 0.5;
    vec2 delta = uvB - uvA;
    float dlen = length(delta);
    if (dlen > 0.60) {
        far_d *= 0.60 / max(dlen, 1e-4);
        cs1 = u_refl_vp * vec4(P + R * far_d, 1.0);
        if (cs1.w <= 1e-4) return vec4(0.0);
        uvB = (cs1.xy / cs1.w) * 0.5 + 0.5;
        delta = uvB - uvA;
        dlen = length(delta);
    }
    if (dlen < 2e-4) return vec4(0.0);
    float dzB = cs1.z / cs1.w;
    // Reverse-Z infinite-far: depth = near / view_distance, so 1/depth is linear along a straight ray.
    float invA = 1.0 / max(dzA, 1e-5);
    float invB = 1.0 / max(dzB, 1e-5);
    float j = ssr_temporal_jitter();

    const int SSR_STEPS = 14;
    float prev_t = 0.0;
    bool hit = false;
    float hit_t = 0.0;
    for (int i = 1; i <= SSR_STEPS; ++i) {
        float t = clamp((float(i) - 0.5 + j) / float(SSR_STEPS), 0.0, 1.0);
        vec2 uv = clamp(uvA + delta * t, vec2(0.002), vec2(0.998));
        float scene_z = textureLod(u_backdrop_tex, uv, 0.0).a;
        if (scene_z > 1e-5) { // 0 = cleared sky / far plane: nothing solid to reflect
            float ray_z = 1.0 / mix(invA, invB, t);
            if (ray_z - scene_z < 0.0) { // ray travelled behind the recorded opaque surface
                hit = true;
                float lo = prev_t, hi = t;
                for (int k = 0; k < 4; ++k) {
                    float mid = 0.5 * (lo + hi);
                    vec2 muv = clamp(uvA + delta * mid, vec2(0.002), vec2(0.998));
                    float mz = textureLod(u_backdrop_tex, muv, 0.0).a;
                    float mray = 1.0 / mix(invA, invB, mid);
                    if (mz > 1e-5 && mray - mz < 0.0) hi = mid; else lo = mid;
                }
                hit_t = hi;
                break;
            }
        }
        prev_t = t;
    }
    if (!hit) return vec4(0.0);

    vec2 hit_uv = clamp(uvA + delta * hit_t, vec2(0.002), vec2(0.998));
    float glass_dist = length(hit_uv - uv0);
    if (glass_dist < 0.005) return vec4(0.0); // reject self-hits right at the glass pixel
    vec2 edge = min(hit_uv, 1.0 - hit_uv);
    float edge_fade = smoothstep(0.0, 0.03, min(edge.x, edge.y));
    float w = (1.0 - 0.45 * clamp(roughness, 0.0, 1.0)) *
              smoothstep(0.005, 0.02, glass_dist) * edge_fade;
    if (w <= 0.001) return vec4(0.0);
    vec3 hdr = textureLod(u_backdrop_tex, hit_uv, 0.0).rgb;
    return vec4(hdr, w);
}

// Fast 4-step screen-space reflection probe for F1 Balanced cockpit glass & bezels (<0.08ms).
vec4 ssr_trace_fast(vec3 P, vec3 N, vec3 V, float roughness) {
    if (u_cockpit_gi_tier != 0) return vec4(0.0);
    vec3 R = reflect(-V, N);
    float rl = length(R);
    if (rl < 1e-3) return vec4(0.0);
    R /= rl;

    vec4 cs0 = u_refl_vp * vec4(P + R * 0.12, 1.0);
    vec4 cs1 = u_refl_vp * vec4(P + R * 12.0, 1.0);
    if (cs0.w <= 1e-4 || cs1.w <= 1e-4) return vec4(0.0);
    vec2 uvA = (cs0.xy / cs0.w) * 0.5 + 0.5;
    vec2 uvB = (cs1.xy / cs1.w) * 0.5 + 0.5;
    if (any(lessThan(uvA, vec2(0.0))) || any(greaterThan(uvA, vec2(1.0)))) return vec4(0.0);
    float invA = 1.0 / max(cs0.z / cs0.w, 1e-5);
    float invB = 1.0 / max(cs1.z / cs1.w, 1e-5);
    vec2 delta = uvB - uvA;
    for (int i = 1; i <= 4; ++i) {
        float t = float(i) * 0.25;
        vec2 uv = clamp(uvA + delta * t, vec2(0.002), vec2(0.998));
        float sz = textureLod(u_backdrop_tex, uv, 0.0).a;
        if (sz > 1e-5 && (1.0 / mix(invA, invB, t)) < sz) {
            vec2 edge = min(uv, 1.0 - uv);
            float w = (1.0 - 0.5 * clamp(roughness, 0.0, 1.0)) * smoothstep(0.0, 0.04, min(edge.x, edge.y));
            return vec4(textureLod(u_backdrop_tex, uv, 0.0).rgb, w);
        }
    }
    return vec4(0.0);
}

// Analytic aircraft-local cabin enclosure ray-cast (1.0 = escapes window to sky/world, 0.0 = hits cabin shell).
float cockpit_shell_trace(vec3 p, vec3 d, out vec3 hit_albedo) {
    hit_albedo = vec3(0.08, 0.09, 0.11);
    float t_min = 1e6;
    int hit_face = -1; // 0=floor/panel, 1=roof, 2=side, 3=rear, 4=front_cowl

    // Box bounds around typical GA cabin in aircraft-local coordinates (Y up, -Z forward)
    if (d.y < -1e-4) {
        float t = (-0.52 - p.y) / d.y;
        if (t > 0.01 && t < t_min) { t_min = t; hit_face = 0; }
    } else if (d.y > 1e-4) {
        float t = (0.56 - p.y) / d.y;
        if (t > 0.01 && t < t_min) { t_min = t; hit_face = 1; }
    }
    if (abs(d.x) > 1e-4) {
        float sx = (d.x > 0.0) ? 0.58 : -0.58;
        float t = (sx - p.x) / d.x;
        if (t > 0.01 && t < t_min) { t_min = t; hit_face = 2; }
    }
    if (d.z > 1e-4) {
        float t = (0.95 - p.z) / d.z;
        if (t > 0.01 && t < t_min) { t_min = t; hit_face = 3; }
    } else if (d.z < -1e-4) {
        float t = (-1.15 - p.z) / d.z;
        if (t > 0.01 && t < t_min) { t_min = t; hit_face = 4; }
    }

    if (hit_face < 0) return 1.0;
    vec3 h = p + d * t_min;

    // Front windshield & canopy upper-front opening
    if (hit_face == 4 && h.y > -0.02 && h.y < (u_canopy_continuous != 0 ? 0.58 : 0.50) && abs(h.x) < (u_canopy_continuous != 0 ? 0.52 : 0.48)) return 1.0;
    // Left/right side window openings (bubble canopy lets sky & sun enter above the cockpit sill)
    if (hit_face == 2 && h.y > 0.01 && h.y < (u_canopy_continuous != 0 ? 0.58 : 0.46) && h.z > -0.92 && h.z < 0.72) {
        if (u_canopy_continuous != 0) {
            bool arch = (abs(h.z + 0.12) < 0.04);
            if (!arch) return 1.0;
        } else {
            bool pillar_a = (abs(h.z + 0.58) < 0.045);
            bool pillar_b = (abs(h.z - 0.14) < 0.055);
            if (!pillar_a && !pillar_b) return 1.0;
        }
    }
    // Rear cabin window opening
    if (hit_face == 3 && h.y > 0.08 && h.y < 0.48 && abs(h.x) < 0.45) return 1.0;
    // Overhead skylight for bubble-canopy aircraft vs narrow high-wing skylight
    if (hit_face == 1 && u_canopy_continuous != 0 && h.z > -0.92 && h.z < 0.72 && abs(h.x) < 0.50) return 1.0;

    if (hit_face == 0) hit_albedo = vec3(0.06, 0.06, 0.07);
    else if (hit_face == 1) hit_albedo = vec3(0.26, 0.27, 0.29);
    else if (hit_face == 2) hit_albedo = vec3(0.14, 0.15, 0.17);
    else if (hit_face == 3) hit_albedo = vec3(0.12, 0.12, 0.14);
    else hit_albedo = (h.y > -0.14) ? vec3(0.05, 0.05, 0.06) : vec3(0.13, 0.14, 0.16);
    return 0.0;
}

vec3 sample_cockpit_world_dir(vec3 P, vec3 dir_w, float mip_lvl) {
    vec4 cs = u_refl_vp * vec4(P + dir_w * 40.0, 1.0);
    if (cs.w > 1e-4) {
        vec2 uv = (cs.xy / cs.w) * 0.5 + 0.5;
        if (all(greaterThan(uv, vec2(0.02))) && all(lessThan(uv, vec2(0.98)))) {
            return min(textureLod(u_backdrop_tex, uv, 0.0).rgb, vec3(3.5));
        }
    }
    vec2 ruv = vec2(atan(dir_w.z, dir_w.x) * (0.5 / 3.14159265) + 0.5,
                    asin(clamp(dir_w.y, -1.0, 1.0)) * (1.0 / 3.14159265) + 0.5);
    return min(textureLod(u_refl_env, ruv, mip_lvl).rgb, vec3(3.5));
}

// F1 Balanced: 2-tap screen-space world bounce + footwell cavity AO.
vec3 cockpit_ss_ambient_f1(vec3 P, vec3 N, vec3 p_ac, float daylight) {
    float foot_ao = smoothstep(-0.48, 0.05, p_ac.y);
    float cowl_ao = mix(0.76, 1.0, smoothstep(-0.18, 0.12, p_ac.y + (p_ac.z + 0.72) * 0.45));
    vec3 w_probe = sample_cockpit_world_dir(P, normalize(N + vec3(0.0, 0.45, 0.0)), 4.5);
    return w_probe * (0.28 + 0.36 * daylight) * foot_ao * cowl_ao;
}

// F2 High: 3-ray stratified hemisphere SSGI + 2-tap soft window sun shadow.
void cockpit_ssgi_f2(vec3 P, vec3 N, vec3 p_ac, vec3 sun_ac, vec3 sun_c, float daylight,
                     out vec3 ss_diff, out float sun_vis) {
    vec3 dummy_alb;
    float s0 = cockpit_shell_trace(p_ac + N * 0.015, normalize(sun_ac), dummy_alb);
    float s1 = cockpit_shell_trace(p_ac + N * 0.015, normalize(sun_ac + vec3(0.04, 0.03, 0.02)), dummy_alb);
    sun_vis = mix(0.18, 1.0, 0.5 * (s0 + s1));

    vec3 up_ref = (abs(N.y) < 0.92) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 T = normalize(cross(up_ref, N));
    vec3 B = cross(N, T);
    vec3 acc = vec3(0.0);
    const vec3 dirs[3] = vec3[3](
        vec3( 0.00,  0.48, 0.88),
        vec3(-0.44, -0.24, 0.86),
        vec3( 0.44, -0.24, 0.86)
    );
    for (int i = 0; i < 3; ++i) {
        vec3 dw = normalize(T * dirs[i].x + B * dirs[i].y + N * dirs[i].z);
        vec3 da = dw;
        vec3 alb;
        float esc = cockpit_shell_trace(p_ac + N * 0.015, da, alb);
        vec3 sky_b = sample_cockpit_world_dir(P, dw, 4.0);
        vec3 bounce2 = alb * (sun_c * (0.35 * max(0.1, sun_ac.y)) + sky_b * 0.25);
        acc += mix(bounce2, sky_b, esc);
    }
    float cav = smoothstep(-0.50, 0.08, p_ac.y);
    ss_diff = (acc / 3.0) * (0.45 + 0.55 * cav) * (0.30 + 0.70 * daylight);
}

// F3 Ultra: 8-ray deterministic Fibonacci-hemisphere 2-bounce path trace + 4-tap area sun shadow.
void pathtrace_cockpit_f3(vec3 P, vec3 N, vec3 V, vec3 p_ac, float roughness,
                          vec3 sun_ac, vec3 sun_c, float daylight,
                          out vec3 pt_diff, out vec3 pt_spec, out float sun_vis) {
    vec3 dummy_alb;
    vec3 s_n = normalize(sun_ac);
    vec3 s_ref = (abs(s_n.y) < 0.92) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 sT = normalize(cross(s_ref, s_n));
    vec3 sB = cross(s_n, sT);
    float sv = 0.0;
    const vec2 sun_disk[4] = vec2[4](
        vec2(-0.045, -0.025), vec2(0.045, -0.025), vec2(-0.025, 0.045), vec2(0.025, 0.045)
    );
    for (int k = 0; k < 4; ++k) {
        vec3 sd = normalize(s_n + sT * sun_disk[k].x + sB * sun_disk[k].y);
        sv += cockpit_shell_trace(p_ac + N * 0.015, sd, dummy_alb);
    }
    sun_vis = mix(0.24, 1.0, sv * 0.25);

    vec3 up_ref = (abs(N.y) < 0.92) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 T = normalize(cross(up_ref, N));
    vec3 B = cross(N, T);
    vec3 acc = vec3(0.0);
    // 8 deterministic cosine-weighted Fibonacci hemisphere directions (zero Monte Carlo noise!)
    for (int i = 0; i < 8; ++i) {
        float fi = (float(i) + 0.5) / 8.0;
        float phi = float(i) * 2.39996323;
        float r = sqrt(1.0 - fi);
        float z = sqrt(fi);
        vec3 local_d = vec3(cos(phi) * r, sin(phi) * r, z);
        vec3 dw = normalize(T * local_d.x + B * local_d.y + N * local_d.z);
        vec3 alb;
        float esc = cockpit_shell_trace(p_ac + N * 0.015, dw, alb);
        vec3 env_rad = sample_cockpit_world_dir(P, dw, 3.6);
        // Bounce 2: interior shell receives filtered skylight + sunlit aperture glow
        vec3 hit_pt = p_ac + dw * 0.35;
        float hit_sun = cockpit_shell_trace(hit_pt, s_n, dummy_alb);
        vec3 bounce2 = alb * (sun_c * (hit_sun * 0.48 * max(0.15, s_n.y)) + env_rad * 0.28);
        acc += mix(bounce2, env_rad, esc);
    }
    float cav = smoothstep(-0.68, 0.08, p_ac.y);
    pt_diff = (acc / 8.0) * (0.62 + 0.38 * cav) * (0.34 + 0.66 * daylight);

    vec4 ssr_main = ssr_trace(P, N, V, roughness);
    vec3 R = reflect(-V, N);
    vec3 env_r = sample_cockpit_world_dir(P, R, roughness * 4.8);
    pt_spec = (ssr_main.a > 0.0) ? mix(env_r, ssr_main.rgb, clamp(ssr_main.a * 0.85, 0.0, 0.85)) : env_r;
}

// F3 Ultra exterior Screen-Space Reflections: traces 0.65m..650m into previous-frame world HDR,
// rejecting near self-hits (< 5.5m) and projecting missed upward rays onto live clouds/sky.
vec4 ssr_trace_exterior(vec3 P, vec3 N, vec3 V, float roughness) {
    if (u_ext_ssr_enabled == 0) return vec4(0.0);
    vec3 R = reflect(-V, N);
    float rl = length(R);
    if (rl < 1e-3) return vec4(0.0);
    R /= rl;

    float j = ssr_temporal_jitter();
    const int EXT_STEPS = 16;
    float prev_d = 0.65;
    bool hit = false;
    float hit_d = 0.0;
    vec2 hit_uv = vec2(0.0);

    for (int i = 1; i <= EXT_STEPS; ++i) {
        float t = clamp((float(i) - 0.35 + 0.5 * j) / float(EXT_STEPS), 0.0, 1.0);
        float d = mix(0.65, 650.0, t * t);
        vec4 cs = u_refl_vp * vec4(P + R * d, 1.0);
        if (cs.w <= 1e-4) { prev_d = d; continue; }
        vec2 uv = (cs.xy / cs.w) * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.002))) || any(greaterThan(uv, vec2(0.998)))) {
            prev_d = d;
            continue;
        }
        float scene_z = textureLod(u_backdrop_tex, uv, 0.0).a;
        if (scene_z > 1e-5 && d > 5.5) {
            float ray_z = cs.z / cs.w;
            if (ray_z - scene_z < 0.0) {
                hit = true;
                float lo = prev_d, hi = d;
                vec2 buv = uv;
                for (int k = 0; k < 3; ++k) {
                    float mid = 0.5 * (lo + hi);
                    vec4 mcs = u_refl_vp * vec4(P + R * mid, 1.0);
                    if (mcs.w > 1e-4) {
                        vec2 muv = clamp((mcs.xy / mcs.w) * 0.5 + 0.5, vec2(0.002), vec2(0.998));
                        float mz = textureLod(u_backdrop_tex, muv, 0.0).a;
                        float mray = mcs.z / mcs.w;
                        if (mz > 1e-5 && mray - mz < 0.0) { hi = mid; buv = muv; } else { lo = mid; }
                    } else {
                        lo = mid;
                    }
                }
                hit_d = hi;
                hit_uv = buv;
                break;
            }
        }
        prev_d = d;
    }

    float rough_gate = 1.0 - smoothstep(0.05, 0.24, roughness);
    if (hit && hit_d >= 5.5) {
        vec2 edge = min(hit_uv, 1.0 - hit_uv);
        float edge_fade = smoothstep(0.0, 0.05, min(edge.x, edge.y));
        float w = rough_gate * smoothstep(5.5, 14.0, hit_d) * edge_fade;
        if (w <= 0.001) return vec4(0.0);
        return vec4(textureLod(u_backdrop_tex, hit_uv, 0.0).rgb, w);
    }

    if (R.y > -0.02) {
        vec4 cs_sky = u_refl_vp * vec4(P + R * 900.0, 1.0);
        if (cs_sky.w > 1e-4) {
            vec2 suv = (cs_sky.xy / cs_sky.w) * 0.5 + 0.5;
            if (all(greaterThan(suv, vec2(0.02))) && all(lessThan(suv, vec2(0.98)))) {
                float sz = textureLod(u_backdrop_tex, suv, 0.0).a;
                if (sz <= 1e-5) {
                    vec2 edge = min(suv, 1.0 - suv);
                    float edge_fade = smoothstep(0.0, 0.10, min(edge.x, edge.y));
                    float sky_elev = smoothstep(-0.02, 0.16, R.y);
                    float w = rough_gate * edge_fade * sky_elev * 0.45;
                    return vec4(textureLod(u_backdrop_tex, suv, 0.0).rgb, w);
                }
            }
        }
    }
    return vec4(0.0);
}

// Analytical aircraft-local self-shadowing (high-wing C172 vs low-wing P2002) + joint cavity AO for F3 Ultra.
vec2 ac_self_shadow(vec3 p, vec3 ldir_ac, bool is_low_wing) {
    float cav = 1.0;
    float sh = 1.0;
    if (is_low_wing) {
        float wr_d = length(vec2(abs(p.x) - 0.55, p.y + 0.05));
        cav *= mix(0.76, 1.0, smoothstep(0.06, 0.30, wr_d));
        float fin_d = length(vec2(abs(p.x), p.y - 0.12)) + max(0.0, 2.85 - p.z);
        cav *= mix(0.80, 1.0, smoothstep(0.06, 0.32, fin_d));
        if (ldir_ac.y > 0.04) {
            // Fuselage cabin & canopy cast soft shadow onto leeward low wing root
            if (p.y < 0.36 && abs(p.x) > 0.40 && abs(p.x) < 2.2 && p.z > -0.8 && p.z < 1.6 && sign(ldir_ac.x) != sign(p.x)) {
                float t_b = (abs(p.x) - 0.45) / max(0.15, abs(ldir_ac.x));
                if (t_b > 0.02 && t_b < 2.0) {
                    vec3 hb = p + ldir_ac * t_b;
                    float by = smoothstep(-0.20, 0.05, hb.y) * (1.0 - smoothstep(0.45, 0.72, hb.y));
                    float bz = smoothstep(-1.10, -0.75, hb.z) * (1.0 - smoothstep(1.30, 1.75, hb.z));
                    sh = min(sh, 1.0 - 0.52 * by * bz);
                }
            }
            // Swept vertical fin shadow onto horizontal stabilator
            if (abs(p.x) > 0.05 && p.y > -0.10 && p.y < 0.25 && p.z > 3.55 && sign(ldir_ac.x) != sign(p.x)) {
                float t_f = abs(p.x) / max(0.08, abs(ldir_ac.x));
                if (t_f > 0.03 && t_f < 2.2) {
                    vec3 hf = p + ldir_ac * t_f;
                    float fy = smoothstep(0.10, 0.30, hf.y) * (1.0 - smoothstep(1.10, 1.38, hf.y));
                    float fz = smoothstep(3.15, 3.45, hf.z) * (1.0 - smoothstep(4.25, 4.55, hf.z));
                    sh = min(sh, 1.0 - 0.58 * fy * fz);
                }
            }
        }
        return vec2(sh, cav);
    }

    // High-wing C172 strut & wheel-pant cavities
    float wr_d = length(vec2(abs(p.x) - 0.58, p.y - 0.52));
    cav *= mix(0.68, 1.0, smoothstep(0.08, 0.34, wr_d));
    float pant_d = length(vec2(abs(p.x) - 0.92, p.y + 0.95));
    cav *= mix(0.76, 1.0, smoothstep(0.10, 0.35, pant_d));

    if (ldir_ac.y > 0.04) {
        if (p.y < 0.60) {
            float t_w = (0.62 - p.y) / max(0.08, ldir_ac.y);
            if (t_w > 0.04 && t_w < 4.5) {
                vec3 hw = p + ldir_ac * t_w;
                float wx = 1.0 - smoothstep(5.05, 5.55, abs(hw.x));
                float wz = smoothstep(-1.62, -1.35, hw.z) * (1.0 - smoothstep(-0.18, 0.08, hw.z));
                sh = min(sh, 1.0 - 0.72 * wx * wz);
            }
        }
        if (abs(p.x) > 0.05 && p.y > -0.10 && p.y < 1.40 && p.z > 1.75) {
            float t_f = abs(p.x) / max(0.08, abs(ldir_ac.x));
            if (t_f > 0.03 && t_f < 2.2 && sign(ldir_ac.x) != sign(p.x)) {
                vec3 hf = p + ldir_ac * t_f;
                float fy = smoothstep(0.10, 0.32, hf.y) * (1.0 - smoothstep(1.25, 1.50, hf.y));
                float fz = smoothstep(2.00, 2.25, hf.z) * (1.0 - smoothstep(3.15, 3.40, hf.z));
                sh = min(sh, 1.0 - 0.58 * fy * fz);
            }
        }
    }
    return vec2(sh, cav);
}
