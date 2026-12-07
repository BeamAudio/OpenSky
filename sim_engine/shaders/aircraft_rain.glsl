// Cabin glass water beads, rivulets, wiper sweep, frost/mist/grime/cracks, and optical refraction.

float rain_hash11(float p) {
    p = fract(p * 0.1031);
    p *= p + 33.33;
    p *= p + p;
    return fract(p);
}
vec3 rain_hash32(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yxz + 33.33);
    return fract((p3.xxy + p3.yzz) * p3.zyx);
}

// Clinging micro impact droplets with organic size variance and zero cell-border clipping.
// Returns xy = dome normal in uv space (+u right/aft, +v down), z = drop mask, w = dome relief.
vec4 rain_static_beads(vec2 uv, float scale, float t, float dens, vec2 dir, float stretch, float seed) {
    vec2 st = uv * scale;
    float px_cell = max(length(vec2(dFdx(st.x), dFdy(st.x))), length(vec2(dFdx(st.y), dFdy(st.y))));
    float aa = clamp(px_cell * 1.15, 0.010, 0.055);
    vec2 id = floor(st);
    vec2 gv = fract(st) - 0.5;
    vec2 perp = vec2(-dir.y, dir.x);

    vec3 h = rain_hash32(id + vec2(scale * 7.31 + seed, 1.93));
    if (h.x > dens) return vec4(0.0);

    // Independent asynchronous spawn timing and drop radius per bead so they pop naturally.
    float phase = t * mix(0.45, 1.65, h.z) + h.y * 47.3 + seed * 3.1;
    float epoch = floor(phase);
    float c = fract(phase);
    vec3 rnd = rain_hash32(id + vec2(epoch * 13.7 + seed, epoch * 29.1));
    if (rnd.x > dens) return vec4(0.0);

    float fade = smoothstep(0.0, 0.05, c) * smoothstep(1.0, 0.48, c);
    if (fade < 0.01) return vec4(0.0);

    vec2 p0 = (rnd.yz - 0.5) * 0.50;
    float r = mix(0.038, 0.112, h.z * h.z) * (0.68 + 0.32 * smoothstep(0.0, 0.14, c));

    vec2 d = gv - p0;
    vec2 d_loc = vec2(dot(d, perp), dot(d, dir) / stretch);
    float dist = length(d_loc);
    float m = smoothstep(r + aa, r - aa, dist) * fade;
    vec2 n_loc = clamp(d_loc / max(r, 1e-4), vec2(-1.0), vec2(1.0));
    vec2 n_uv = (perp * n_loc.x + dir * n_loc.y) * m;
    return vec4(n_uv, m, sqrt(max(0.0, 1.0 - dot(n_loc, n_loc))) * m);
}

// Individual stochastic raindrops with unique stick-stop-surge bursts, directional scatter, and
// piecewise random-walk tracks (zero parallel comb lanes, zero shared path, zero block scrolling).
// Returns xyz = (n_u, n_v, drop_mask), w = crooked wake wipe mask.
vec4 rain_rivulet_streams(vec2 uv, vec2 dir, float scale, float dens, float t, float flow_mag, float seed, out float out_relief) {
    vec2 perp = vec2(-dir.y, dir.x);
    float across = dot(uv, perp) * scale;
    float along  = dot(uv, dir) * (scale * 0.55);

    float px_w = max(length(vec2(dFdx(across), dFdy(across))), length(vec2(dFdx(along), dFdy(along))));
    float aa = clamp(px_w * 1.15, 0.012, 0.060);

    vec2 base_id = vec2(floor(across), floor(along));
    vec2 base_gv = vec2(fract(across), fract(along));

    vec2 best_n = vec2(0.0);
    float best_m = 0.0;
    float best_h = 0.0;
    float wake_wipe = 0.0;
    float aspect_v = 1.0 / 0.55; // convert row units into isotropic across units

    for (int dc = -1; dc <= 1; ++dc) {
        for (int dr = -1; dr <= 0; ++dr) {
            vec2 cid = base_id + vec2(float(dc), float(dr));
            vec3 hc = rain_hash32(cid * vec2(1.73, 2.31) + vec2(seed * 5.1, seed * 3.7));
            if (hc.x > dens) continue;

            // Independent droplet cycle frequency and start offset so every drop has a fresh generation.
            float rate = mix(0.24, 0.64, hc.y) * (0.45 + 0.75 * clamp(flow_mag, 0.0, 1.3));
            float cyc = t * rate + hc.z * 23.17;
            float epoch = floor(cyc);
            float life = fract(cyc);

            vec3 hr = rain_hash32(cid * vec2(3.11, 5.79) + vec2(epoch * 7.13 + seed, epoch * 11.41));
            vec3 hs = rain_hash32(cid * vec2(7.43, 1.97) + vec2(epoch * 13.37, seed * 9.73));
            if (hr.x > dens) continue;

            // Smooth landing & end-of-run fade-out (never pops cleanly at cell boundary).
            float fade = smoothstep(0.0, 0.08, life) * smoothstep(1.0, 0.76, life);
            if (fade < 0.01) continue;

            // Per-drop irregular start position inside its home cell.
            vec2 origin = vec2(0.22 + 0.56 * hr.y, 0.16 + 0.42 * hr.z);

            // Stick-stop-surge physics: settle briefly -> jerk free -> mid-slide pause -> rapid surge.
            float u = clamp((life - (0.10 + 0.14 * hs.x)) / 0.86, 0.0, 1.0);
            float burst1 = smoothstep(0.0, 0.34 + 0.12 * hs.y, u);
            float burst2 = smoothstep(0.46 + 0.14 * hs.z, 0.96, u);
            float progress = mix(0.38, 0.62, hr.y) * burst1 + mix(0.62, 0.38, hr.y) * burst2;
            float max_travel = mix(0.28, 1.25, clamp(flow_mag * 0.72 + hs.x * 0.42, 0.0, 1.0));
            float slide = max_travel * progress;

            // Individual drop lateral deflection + piecewise 1D random walk along its unique path.
            float speed01 = clamp(flow_mag, 0.0, 1.0);
            float dir_skew = (hs.y - 0.5) * mix(0.58, 0.24, speed01);
            float wk_s = slide * 3.1 + hr.z * 19.3;
            float wi = floor(wk_s);
            float wf = smoothstep(0.0, 1.0, fract(wk_s));
            float w0 = rain_hash11(wi * 7.13 + hs.z * 31.7 + epoch * 3.1) - 0.5;
            float w1 = rain_hash11((wi + 1.0) * 7.13 + hs.z * 31.7 + epoch * 3.1) - 0.5;
            float head_x = origin.x + (dir_skew * slide + mix(w0, w1, wf) * mix(0.42, 0.24, speed01)) * smoothstep(0.0, 0.12, slide);
            float head_y = origin.y + slide;

            // Pixel relative position in neighbor cell coords (dx in across, dy_iso in isotropic along).
            vec2 px_cell = base_gv - vec2(float(dc), float(dr));
            float dy_head_iso = (px_cell.y - head_y) * aspect_v;
            float dx_head = px_cell.x - head_x;

            // Fine natural 2-5mm scale droplet with smooth rounded gravity-flattened front lobe.
            float r = mix(0.044, 0.095, hs.x * hr.z) * (0.76 + 0.28 * burst1);
            float stretch = mix(1.08, 1.56, speed01 * smoothstep(0.02, 0.22, slide));
            float y_squash = dy_head_iso / ((dy_head_iso > 0.0) ? (stretch * 0.86) : (stretch * 1.28));
            float dist_head = length(vec2(dx_head, y_squash));
            float m_head = smoothstep(r + aa * 1.1, max(0.0, r - aa * 1.1), dist_head) * fade;

            // Subtle faint translucent damp wake behind moving drop (no opaque polka-dot ropes!).
            float m_tail = 0.0;
            float m_wipe = 0.0;
            float dx_trail = dx_head;
            float u_tail = 1.0;
            if (slide > 0.05 && px_cell.y >= origin.y && px_cell.y <= head_y) {
                float s_px = px_cell.y - origin.y;
                float wk_px = s_px * 3.1 + hr.z * 19.3;
                float pi = floor(wk_px);
                float pf = smoothstep(0.0, 1.0, fract(wk_px));
                float pw0 = rain_hash11(pi * 7.13 + hs.z * 31.7 + epoch * 3.1) - 0.5;
                float pw1 = rain_hash11((pi + 1.0) * 7.13 + hs.z * 31.7 + epoch * 3.1) - 0.5;
                float trail_x = origin.x + (dir_skew * s_px + mix(pw0, pw1, pf) * mix(0.42, 0.24, speed01)) * smoothstep(0.0, 0.12, s_px);
                dx_trail = px_cell.x - trail_x;
                u_tail = clamp((head_y - px_cell.y) / max(0.05, slide), 0.0, 1.0);
                float r_tail = r * mix(0.28, 0.07, u_tail);
                m_tail = smoothstep(r_tail + aa * 0.85, max(0.0, r_tail - aa * 0.85), abs(dx_trail))
                       * (1.0 - u_tail) * (1.0 - u_tail) * 0.42 * fade;
                float wipe_r = r * 1.45;
                m_wipe = smoothstep(wipe_r + aa, wipe_r * 0.45, abs(dx_trail)) * (1.0 - u_tail * 0.55) * fade;
            }
            wake_wipe = max(wake_wipe, max(m_head, m_wipe));

            float m = max(m_head, m_tail);
            if (m > best_m) {
                best_m = m;
                bool is_head = (m_head >= m_tail);
                float dx_u = is_head ? dx_head : dx_trail;
                float dy_u = is_head ? y_squash : (-0.18 * (1.0 - u_tail));
                float r_eff = is_head ? r : max(0.015, r * mix(0.28, 0.07, u_tail));
                vec2 n_loc = clamp(vec2(dx_u / max(r_eff, 1e-4), dy_u / (is_head ? max(r, 1e-4) : 1.0)), vec2(-1.0), vec2(1.0));
                best_n = (perp * n_loc.x + dir * n_loc.y) * m;
                best_h = sqrt(max(0.0, 1.0 - dot(n_loc, n_loc) * 0.72)) * m;
            }
        }
    }
    out_relief = best_h;
    return vec4(best_n, best_m, wake_wipe);
}

// Continuous analytic dual-arm bottom-pivoted windshield wiper sweep & pushed water ridge in Windshield UV space.
float eval_single_wiper_arc(vec2 uv, vec2 piv, float wiper_pos, float mod_phase, float total_rad,
                            float park_age_s, float rain_mm, out float out_ridge) {
    out_ridge = 0.0;
    const float kAx = 2.25;
    vec2 d = vec2((uv.x - piv.x) * kAx, piv.y - uv.y);
    float r = length(d);
    if (r < 0.12 || r > 0.65 || d.x < -0.02 || d.y < -0.02) return 0.0;
    float r_fade = smoothstep(0.12, 0.16, r) * (1.0 - smoothstep(0.59, 0.65, r));

    float ang = atan(max(0.0, d.y), max(0.0, d.x));
    const float ang0 = -0.02, ang1 = 1.38;
    float phi = (ang - ang0) / (ang1 - ang0);
    if (phi < -0.03 || phi > 1.03) return 0.0;
    float phi_c = clamp(phi, 0.0, 1.0);
    float edge_fade = smoothstep(-0.02, 0.03, phi) * (1.0 - smoothstep(0.97, 1.03, phi));

    // Distance in arc-angle from current blade + pushed liquid meniscus bow wave ahead/trailing the blade edge.
    float blade_dist = abs(phi - wiper_pos);
    float active_sweep = smoothstep(0.015, 0.06, total_rad) * (1.0 - smoothstep(0.0, 0.35, park_age_s));
    out_ridge = exp(-blade_dist * blade_dist / 0.00042) * r_fade * active_sweep;
    if (total_rad <= 0.01 && park_age_s > 3.5) return 0.0;

    // Exact analytic time elapsed since wiper blade crossed phi on either up-stroke or down-stroke.
    float th_up = acos(clamp(1.0 - 2.0 * phi_c, -1.0, 1.0));
    float th_dn = 6.2831853 - th_up;
    float dt_up = (total_rad >= th_up) ? mod(mod_phase - th_up, 6.2831853) : 99.0;
    float dt_dn = (total_rad >= th_dn) ? mod(mod_phase - th_dn, 6.2831853) : 99.0;
    float min_dt = min(dt_up, dt_dn);
    if (min_dt > 50.0) return 0.0;

    float age_cyc = min_dt / 6.2831853;
    float refill_rate = mix(0.28, 0.85, clamp(rain_mm / 16.0, 0.0, 1.0));
    float regrow = clamp(age_cyc * (0.45 + refill_rate * 0.75) + park_age_s * (0.28 + refill_rate * 0.52), 0.0, 1.0);
    return (1.0 - smoothstep(0.06, 0.92, regrow)) * r_fade * edge_fade;
}

float wiper_wipe_state(vec2 uv, float rain_mm, out float out_ridge) {
    float r_l = 0.0, r_r = 0.0;
    float w_l = eval_single_wiper_arc(uv, vec2(0.18, 1.02), u_glass_wiper.x, u_glass_wiper.y,
                                      u_glass_wiper.w, u_glass_wiper.z, rain_mm, r_l);
    float w_r = eval_single_wiper_arc(uv, vec2(0.54, 1.02), u_glass_wiper.x, u_glass_wiper.y,
                                      u_glass_wiper.w, u_glass_wiper.z, rain_mm, r_r);
    out_ridge = clamp(max(r_l, r_r), 0.0, 1.0);
    return clamp(max(w_l, w_r), 0.0, 1.0);
}

vec4 sample_glass_water(sampler2D film, vec2 uv, float base_width, bool wrap_x, out vec2 gradient) {
    vec2 resolution = vec2(textureSize(film, 0));
    vec2 px = 1.0 / resolution;
    vec2 uvL = vec2(wrap_x ? fract(uv.x - px.x) : max(0.002, uv.x - px.x), uv.y);
    vec2 uvR = vec2(wrap_x ? fract(uv.x + px.x) : min(0.998, uv.x + px.x), uv.y);
    float left  = texture(film, uvL).r;
    float right = texture(film, uvR).r;
    float down  = texture(film, clamp(uv - vec2(0.0, px.y), vec2(0.002), vec2(0.998))).r;
    float up    = texture(film, clamp(uv + vec2(0.0, px.y), vec2(0.002), vec2(0.998))).r;
    gradient = vec2(right - left, down - up) * (resolution.x / base_width);
    return texture(film, uv);
}

void canopy_dome_coords(vec3 ac_pos, out vec2 dome_uv, out vec2 base_uv, out float theta) {
    vec3 rel = (ac_pos - u_canopy_center_ac) * u_canopy_inv_ext_ac;
    theta = atan(rel.x, -rel.z); // 0 at nose center, +/-PI aft
    float u_cont = fract(theta * (0.5 / 3.14159265) + 0.5);
    float v_cont = clamp(0.5 - rel.y * 0.52, 0.03, 0.97);
    dome_uv = vec2(u_cont, v_cont);
    base_uv = vec2(u_cont * 3.0, v_cont * 1.15);
}

// Rear-window fluid wave normals.
vec2 rear_glass_film_normals(vec2 base_uv, vec2 flow_dir, vec2 flow_off, float sim_time, float speed01) {
    vec2 perp = vec2(-flow_dir.y, flow_dir.x);
    vec2 p = base_uv - flow_off * 0.35;
    float u_a = dot(p, perp);
    float u_f = dot(p, flow_dir);
    vec3 q = vec3(u_a * 11.0, u_f * 6.5 - sim_time * (0.6 + 0.8 * speed01), sim_time * 0.25);
    float h0 = cabin_grain(q);
    float ha = cabin_grain(q + vec3(0.08, 0.0, 0.0)) - h0;
    float hf = cabin_grain(q + vec3(0.0, 0.08, 0.0)) - h0;
    return clamp((perp * ha + flow_dir * hf) * 14.0, vec2(-1.2), vec2(1.2));
}

vec4 shade_cabin_glass() {
    vec3 N = normalize(v_nrm);
    vec3 V = normalize(-v_world_pos);
    if (dot(N, V) < 0.0) N = -N;
    float rain_mm = max(0.0, u_glass_weather.x);
    float wet = smoothstep(0.45, 2.8, rain_mm);
    float heavy_rain = smoothstep(3.5, 22.0, rain_mm);
    float frost_raw = clamp(u_glass_fx.x, 0.0, 1.0);
    float mist_raw  = clamp(u_glass_fx.y, 0.0, 1.0);
    float grime_raw = clamp(u_glass_fx.z, 0.0, 1.0);
    float snow_fac  = clamp(u_glass_fx.w, 0.0, 1.0);
    float crack_raw = clamp(u_dmg_extra.y, 0.0, 1.0);
    float flash = clamp(u_plane_wx.y, 0.0, 1.0);

    // Dry, clean, ice-free, uncracked optical acrylic glass fast path (zero texture fetches / zero AgX-LUT
    // across 1080p windshield pixels, keeping >=60 FPS on Renoir while rendering Fresnel sky + sun + dash bounce).
    if (wet < 0.005 && frost_raw < 0.005 && mist_raw < 0.005 && grime_raw < 0.025 && crack_raw < 0.02) {
        float ndv = max(0.0, dot(N, V));
        float omv = 1.0 - ndv;
        float omv2 = omv * omv;
        float fresnel = 0.028 + 0.34 * (omv2 * omv2);
        vec3 L = normalize(u_sun_dir);
        float daylight = smoothstep(-0.10, 0.16, L.y);
        vec3 R = reflect(-V, N);
        float sky_t = clamp(R.y * 0.5 + 0.5, 0.0, 1.0);
        vec3 sky_col = mix(u_haze_warm * 0.50, u_haze_cool * 1.25, smoothstep(0.28, 0.86, sky_t));
        if (u_ssr_enabled != 0) {
            vec4 ssr = ssr_trace(v_world_pos, N, V, 0.08);
            if (ssr.a > 0.0) {
                float w = clamp(ssr.a * (0.28 + 0.72 * (fresnel / 0.37)) * (0.35 + 0.65 * daylight), 0.0, 0.62);
                sky_col = mix(sky_col, ssr.rgb, w);
            }
        }
        float sun_fwd = pow(max(0.0, dot(-V, L)), 18.0) * daylight;
        float dash_bounce = (u_cabin_glass == 2) ? ((1.0 - smoothstep(0.04, 0.48, v_uv.y)) * 0.028 * daylight) : 0.0;
        vec3 glass_c = sky_col * (fresnel * (0.48 + 0.65 * daylight))
                     + vec3(1.12, 0.96, 0.78) * (sun_fwd * 0.11)
                     + vec3(0.18, 0.20, 0.24) * (dash_bounce * 7.5);
        float glass_alpha = clamp(fresnel * (0.14 + 0.16 * daylight) + sun_fwd * 0.04 + dash_bounce, 0.0, 0.22);
        return vec4(u_native_output != 0 ? sqrt(max(glass_c, vec3(0.0))) : glass_c, glass_alpha);
    }

    float sim_time = u_glass_weather.y;
    bool front_glass = (u_cabin_glass == 2);

    // 1. Live asynchronous gravity + slipstream droplets, rivulets & continuous superficial water film.
    vec2 drop_nrm = vec2(0.0);
    vec2 sheet_nrm = vec2(0.0);
    float drop_mask = 0.0;
    float drop_relief = 0.0;
    float film_sheet = 0.0;
    float bow_ridge = 0.0;
    bool use_windshield_rain = front_glass;
    mat2 rain_to_screen = mat2(1.0);
    if (wet > 0.005) {
        vec4 flow_in = front_glass ? u_glass_flow_front : u_glass_flow_side;
        float airspeed_mps = max(0.0, u_glass_weather.z);
        vec2 rain_uv = v_uv;
        vec2 base_uv = vec2(v_uv.x * 1.45, v_uv.y);
        vec2 gradient;
        vec4 water;
        if (front_glass && u_canopy_continuous == 0) {
            water = sample_glass_water(u_windshield_sim, rain_uv, 256.0, false, gradient);
        } else {
            float theta;
            canopy_dome_coords(v_ac_pos, rain_uv, base_uv, theta);
            use_windshield_rain = true;
            // Seam-free analytic tangent projection (no dFdx(atan) wrap spikes at +/-PI!)
            vec3 t_az_ac = normalize(vec3(cos(theta), 0.0, sin(theta)));
            vec3 t_mer_ac = normalize(cross(N, t_az_ac));
            if (t_mer_ac.y > 0.0) t_mer_ac = -t_mer_ac;
            if (u_native_output != 0) {
                vec4 c0 = u_refl_vp * vec4(v_world_pos, 1.0);
                vec4 cu = u_refl_vp * vec4(v_world_pos + t_az_ac * 0.08, 1.0);
                vec4 cv = u_refl_vp * vec4(v_world_pos + t_mer_ac * 0.08, 1.0);
                if (c0.w > 1e-4 && cu.w > 1e-4 && cv.w > 1e-4) {
                    vec2 su = ((cu.xy / cu.w) - (c0.xy / c0.w)) * 0.5;
                    vec2 sv = ((cv.xy / cv.w) - (c0.xy / c0.w)) * 0.5;
                    rain_to_screen = mat2(su / max(0.015, length(su)), sv / max(0.015, length(sv)));
                }
            }
            water = sample_glass_water(u_windshield_sim_side, rain_uv, 256.0, true, gradient);
        }

        float sim_h = water.r;
        float sim_wet = water.a;
        float sim_fill = 0.0;
        vec2 flow_vel = flow_in.zw;
        if (use_windshield_rain) {
            // Both the windshield and side panes shade the simulated water film and rivulets the same way.
            flow_vel = mix(flow_vel, water.gb * 1.25, clamp(max(sim_h * 4.0, sim_wet), 0.0, 0.85));
            vec2 grad_sim = gradient * (front_glass ? 19.5 : 22.0);
            sheet_nrm = clamp(grad_sim, vec2(-1.4), vec2(1.4));
            film_sheet = clamp(smoothstep(0.02, 0.30, sim_h) * 0.92 + smoothstep(0.05, 0.45, sim_wet) * 0.24, 0.0, 1.0);
            sim_fill = clamp(smoothstep(0.015, 0.22, max(sim_h, sim_wet * 0.65)), 0.0, 1.0);
            bow_ridge = clamp(length(grad_sim) * smoothstep(0.18, 0.55, sim_h) * 0.38, 0.0, 1.0);
        }
        float vel_mag = length(flow_vel);
        float speed01 = smoothstep(0.05, 1.05, max(vel_mag, airspeed_mps / 44.0));
        vec2 raw_dir = (vel_mag > 1e-4) ? (flow_vel / vel_mag) : vec2(0.0, 1.0);
        vec2 flow_dir = normalize(mix(vec2(0.0, 1.0), raw_dir, smoothstep(0.02, 0.14, vel_mag)));
        if (front_glass) {
            // Curved windshield airflow pushes drops outward as they climb the pane.
            float up_flow = clamp(-flow_vel.y, 0.0, 1.5);
            flow_dir = normalize(flow_dir + vec2((v_uv.x - 0.5) * 0.42 * up_flow, 0.0));
        } else if (!use_windshield_rain) {
            flow_dir = normalize(vec2(v_ac_pos.x * 0.25 * speed01, 1.0));
            vec2 ripples = rear_glass_film_normals(base_uv, flow_dir, flow_in.xy, sim_time, speed01);
            float sheet_base = wet * mix(0.32, 0.86, smoothstep(0.6, 8.0, rain_mm));
            film_sheet = clamp(max(sheet_base, smoothstep(0.02, 0.26, max(sim_h, sim_wet * 0.6)) * 0.92), 0.0, 1.0);
            sheet_nrm = clamp(mix(vec2(ripples.x, -ripples.y), gradient * 14.5, 0.82) * film_sheet, vec2(-1.35), vec2(1.35));
            sim_fill = clamp(smoothstep(0.012, 0.16, max(sim_h, sim_wet * 0.65)), 0.0, 1.0);
            if (length(water.gb) > 0.05) flow_dir = normalize(mix(flow_dir, normalize(water.gb), 0.55));
        }
        float flow_drive = mix(0.14, 2.35, clamp(max(vel_mag, airspeed_mps / 42.0), 0.0, 1.35)) * (0.72 + 0.48 * wet);
        float stretch = mix(1.02, 2.35, speed01);

        float rain_dens = clamp((0.30 + 0.52 * wet + 0.28 * heavy_rain) * mix(0.06, 1.0, sim_fill), 0.0, 0.98);

        float rel0 = 0.0, rel1 = 0.0;
        vec4 rv0 = rain_rivulet_streams(base_uv, flow_dir, 22.0,
                                        rain_dens * mix(0.46, 0.78, speed01), sim_time, flow_drive, 1.7, rel0);
        vec4 rv1 = rain_rivulet_streams(base_uv + vec2(0.31, 0.47), flow_dir, 36.0,
                                        rain_dens * mix(0.34, 0.66, speed01), sim_time * 1.09 + 4.3, flow_drive * 0.82, 5.9, rel1);
        float wake = clamp(max(rv0.w, rv1.w), 0.0, 1.0);

        float imp_dens = rain_dens * mix(0.76, 0.48, speed01);
        vec4 st0 = rain_static_beads(base_uv, 34.0, sim_time, imp_dens, flow_dir, stretch, 2.3);
        vec4 st1 = (u_aircraft_detail != 0)
            ? rain_static_beads(base_uv + vec2(0.37, 0.61), 54.0, sim_time * 1.19 + 3.1, imp_dens * 0.82, flow_dir, stretch, 8.1)
            : vec4(0.0);

        float sweep = 1.0 - wake * 0.85;
        float m_st = max(st0.z, st1.z * 0.85) * sweep;
        vec2 n_st = mix(st1.xy * 0.84, st0.xy, st0.z) * sweep;
        float m_rv = max(rv0.z, rv1.z * 0.86);
        vec2 n_rv = mix(rv1.xy * 0.85, rv0.xy, rv0.z);

        drop_mask = clamp((max(m_st, m_rv) * sim_fill + bow_ridge * 0.35) * wet, 0.0, 1.0);
        vec2 n_uv = mix(n_st, n_rv, clamp(m_rv * 1.25, 0.0, 1.0)) * sim_fill;
        drop_nrm = vec2(n_uv.x, -n_uv.y);
        drop_relief = clamp((max(max(st0.w, st1.w * 0.75) * sweep, max(rel0, rel1 * 0.82)) * sim_fill) + bow_ridge * 0.30, 0.0, 1.0) * wet;
    }

    // 2. Crystalline Frost / Rime Ice creeping inward from A-pillars & top frame, cleared by lower-center defroster!
    vec2 edge_d = abs(v_uv - vec2(0.5));
    float frame_edge = smoothstep(0.12, 0.49, max(edge_d.x * 1.04, edge_d.y * 1.04));
    // Pilot-side warm air defroster plume clears the lower-center horizon sightline (v_uv.y ~ 0.62)
    float defrost_zone = 1.0 - smoothstep(0.18, 0.42, length((v_uv - vec2(0.46, 0.62)) * vec2(1.25, 1.55)));
    float defrost_melt = clamp(u_plane_wx.z, 0.0, 1.0) * defrost_zone * (front_glass ? 0.96 : 0.25);
    float frost_mask = 0.0;
    float crystal_sparkle = 0.0;
    if (frost_raw > 0.005) {
        float c1 = cabin_grain(vec3(v_uv * 16.0, 1.3));
        float c2 = cabin_grain(vec3(v_uv * 54.0, 4.7));
        float c3 = cabin_grain(vec3(v_uv * 160.0, 9.1));
        float dendrite = 1.0 - abs(c2 * 2.0 - 1.0);
        float crystal = c1 * 0.40 + dendrite * 0.40 + c3 * 0.20;
        float reach = mix(0.26, 1.28, sqrt(frost_raw)) * (0.28 + 1.08 * frame_edge) - defrost_melt * 0.92;
        frost_mask = smoothstep(0.38, 0.78, reach + (crystal - 0.48) * 0.62) * smoothstep(0.02, 0.45, frost_raw);
        crystal_sparkle = smoothstep(0.70, 0.94, c3 * 0.6 + dendrite * 0.4) * frost_mask;
    }

    // 3. Cold-morning cabin condensation mist + persistent bug/rain grime
    float mist_mask = mist_raw * (0.35 + 0.65 * frame_edge) * (1.0 - defrost_melt * 0.85) * 0.30;
    float grime_mask = 0.0;
    if (grime_raw > 0.025) {
        float g_speck = cabin_grain(vec3(v_uv * 72.0, 11.4)) * cabin_grain(vec3(v_uv * 22.0, 2.8));
        grime_mask = (smoothstep(0.48, 0.84, g_speck) * 0.20 + 0.03 * frame_edge) * grime_raw;
    }
    float crack_mask = glass_crack_mask(v_uv, crack_raw, front_glass);

    float fresnel = pow(1.0 - max(0.0, dot(N, V)), 4.5);
    float drop_alpha = smoothstep(0.02, 0.30, drop_mask);
    // Active optical superficial water layer across all rain intensities (cleared cleanly by wipers!)
    float film_alpha = film_sheet > 0.01 ?
        clamp(film_sheet * (use_windshield_rain ? 0.14 : 0.09) + bow_ridge * 0.14, 0.0, 0.28) : 0.0;
    float non_drop_alpha = fresnel * 0.055 + frost_mask * 0.80 + mist_mask + grime_mask + crack_mask * 0.72;
    float glass_alpha = clamp(max(max(drop_alpha * 0.45, film_alpha), non_drop_alpha), 0.0, 0.96);
    if (glass_alpha < 0.012) return vec4(0.0);

    float daylight = smoothstep(-0.10, 0.16, u_sun_dir.y);
    vec3 glass_color;
    if (u_native_output != 0 && (drop_alpha > 0.02 || film_alpha > 0.015)) {
        vec2 comb_nrm = clamp(drop_nrm + sheet_nrm * mix(0.65, 0.28, drop_alpha), vec2(-1.4), vec2(1.4));
        float slope_mag = clamp(length(comb_nrm), 0.0, 1.15);
        float sheet_slope = clamp(length(sheet_nrm), 0.0, 1.15);
        float dome_z = sqrt(max(0.08, 1.0 - min(1.0, slope_mag * slope_mag * 0.82)));
        vec3 bead_n = normalize(vec3(comb_nrm * 0.92, dome_z));
        float film_vis = clamp(max(drop_alpha, film_sheet * 0.72), 0.0, 1.0);
        float water_fresnel = (0.02 + 0.88 * pow(1.0 - dome_z, 4.2)) * film_vis;
        float spec = (pow(max(0.0, dot(bead_n, normalize(vec3(0.24, 0.62, 0.75)))), 72.0) * drop_alpha)
                   + (pow(max(0.0, dot(bead_n, normalize(vec3(0.18, 0.58, 0.79)))), 36.0) * film_sheet * 0.34);
        float sky_arc = pow(max(0.0, dot(bead_n, normalize(vec3(-0.15, 0.85, 0.50)))), 6.0) * smoothstep(0.28, 0.92, slope_mag) * film_vis;
        float meniscus_rim = smoothstep(0.56, 0.95, clamp(length(drop_nrm), 0.0, 1.0)) * drop_alpha;
        vec3 sky_refl = mix(vec3(0.22, 0.28, 0.36), mix(u_haze_cool, vec3(0.95, 0.98, 1.0), 0.40), daylight);
        vec3 spec_col = mix(vec3(0.65, 0.75, 0.88), vec3(1.55, 1.58, 1.62), daylight);
        vec3 water_hdr;
        float out_drop_a;
        {
            // Continuous superficial water-layer refraction + discrete droplet lenses over live HDR backdrop!
            vec2 screen_uv = clamp((v_clip_pos.xy / max(1e-5, v_clip_pos.w)) * 0.5 + 0.5, vec2(0.002), vec2(0.998));
            float edge_guard = smoothstep(0.0, 0.035, min(min(screen_uv.x, 1.0 - screen_uv.x), min(screen_uv.y, 1.0 - screen_uv.y)));
            vec2 sheet_scale = use_windshield_rain ? vec2(0.014, 0.020) : vec2(0.011, 0.016);
            vec2 drop_scale  = use_windshield_rain ? vec2(0.030, 0.046) : vec2(0.025, 0.038);
            vec2 pane_refr = sheet_nrm * sheet_scale + drop_nrm * drop_scale * (0.55 + 0.65 * drop_relief);
            vec2 total_refr = (rain_to_screen * pane_refr) * edge_guard;
            vec2 refr_uv = clamp(screen_uv - total_refr, vec2(0.002), vec2(0.998));
            vec3 refr_hdr = textureLod(u_backdrop_tex, refr_uv, 0.0).rgb;
            if (u_ac_ultra != 0 && drop_alpha > 0.08) {
                vec2 disp = total_refr * 0.06;
                refr_hdr.r = textureLod(u_backdrop_tex, clamp(refr_uv + disp, vec2(0.002), vec2(0.998)), 0.0).r;
                refr_hdr.b = textureLod(u_backdrop_tex, clamp(refr_uv - disp, vec2(0.002), vec2(0.998)), 0.0).b;
            }
            if (film_sheet > 0.25 && drop_alpha < 0.75) {
                // Subtle flow-aligned directional light dispersion only in thickest unwiped sheet pockets
                vec2 blur_r = abs(rain_to_screen * (abs(sheet_nrm) * 0.0014 + vec2(0.0008, 0.0012))) * (film_sheet * edge_guard);
                vec3 film_hdr = 0.5 * (
                    textureLod(u_backdrop_tex, clamp(refr_uv + blur_r, vec2(0.002), vec2(0.998)), 0.0).rgb +
                    textureLod(u_backdrop_tex, clamp(refr_uv - blur_r, vec2(0.002), vec2(0.998)), 0.0).rgb);
                refr_hdr = mix(refr_hdr, film_hdr, clamp((film_sheet - 0.25) * 0.65 * (1.0 - drop_alpha), 0.0, 0.55));
            }
            if (u_ssr_enabled != 0) {
                vec4 ssr = ssr_trace(v_world_pos, N, V, 0.24);
                if (ssr.a > 0.0) {
                    // Fresnel-weighted screen-space reflection blended into the live refraction.
                    float w = clamp(ssr.a * (0.20 + 0.80 * max(water_fresnel, fresnel * 0.5)), 0.0, 0.55) * film_vis;
                    refr_hdr = mix(refr_hdr, ssr.rgb * (0.85 + 0.15 * daylight), w);
                }
            }
            // Dark total-internal-reflection drop rim + crystal-clear wavy water lens + liquid specular glint (ZERO milky veil!)
            float rim_tint = smoothstep(0.65, 0.96, clamp(length(drop_nrm), 0.0, 1.0)) * 0.50 * drop_alpha;
            float sheet_edge_hl = smoothstep(0.38, 0.96, sheet_slope) * film_sheet * (1.0 - drop_alpha);
            float glints = spec * 1.30 + sheet_edge_hl * 0.08 * daylight;
            water_hdr = mix(refr_hdr * mix(1.0, 0.96, film_sheet * 0.4 + drop_alpha * 0.6), vec3(0.06, 0.08, 0.11), rim_tint)
                      + sky_refl * (water_fresnel * 0.34 + sky_arc * 0.26)
                      + spec_col * glints
                      + vec3(0.68, 0.84, 1.20) * (flash * (0.07 * film_vis + spec * 0.90));
            float sheet_out_a = smoothstep(0.03, 0.20, film_sheet) * 0.94 + bow_ridge * 0.16;
            out_drop_a = clamp(max(sheet_out_a, drop_alpha * (0.14 + 0.46 * meniscus_rim + 0.55 * water_fresnel)) + spec * 0.85, 0.0, 0.96);
        }
        water_hdr = mix(water_hdr, vec3(0.84, 0.90, 0.97) * (0.30 + 0.72 * daylight), snow_fac * 0.28 * drop_alpha);

        vec3 frost_col = mix(vec3(0.80, 0.89, 0.98), vec3(1.12, 1.16, 1.20), crystal_sparkle) * (0.25 + 0.88 * daylight)
                       + vec3(0.55, 0.70, 0.95) * (flash * 0.30);
        vec3 mist_col  = mix(vec3(0.64, 0.72, 0.80), u_haze_cool * 0.95, 0.45) * (0.20 + 0.78 * daylight);
        vec3 grime_col = vec3(0.32, 0.30, 0.24) * (0.20 + 0.75 * daylight);
        glass_color = mix(water_hdr, frost_col, frost_mask * 0.85);
        glass_color = mix(glass_color, mist_col, mist_mask);
        glass_color = mix(glass_color, grime_col, grime_mask);
        vec3 crack_col = mix(vec3(0.68, 0.76, 0.84), vec3(1.18, 1.22, 1.26), fresnel) * (0.28 + 0.82 * daylight);
        glass_color = mix(glass_color, crack_col, crack_mask * 0.88);
        return vec4(native_display_color(glass_color), clamp(max(out_drop_a, non_drop_alpha), 0.0, 0.96));
    }

    // Frost / mist / grime / cracks non-native fallback
    vec3 base_glass = mix(vec3(0.45, 0.56, 0.68), u_haze_cool, 0.65);
    vec3 frost_col = mix(vec3(0.80, 0.89, 0.98), vec3(1.12, 1.16, 1.20), crystal_sparkle) * (0.25 + 0.88 * daylight)
                   + vec3(0.55, 0.70, 0.95) * (flash * 0.30);
    vec3 mist_col  = mix(vec3(0.64, 0.72, 0.80), u_haze_cool * 0.95, 0.45) * (0.20 + 0.78 * daylight);
    vec3 grime_col = vec3(0.32, 0.30, 0.24) * (0.20 + 0.75 * daylight);
    vec3 crack_col = mix(vec3(0.68, 0.76, 0.84), vec3(1.15, 1.20, 1.25), fresnel) * (0.28 + 0.82 * daylight);
    float w_sum = max(0.001, fresnel * 0.055 + frost_mask * 0.80 + mist_mask + grime_mask + crack_mask * 0.72);
    glass_color = (base_glass * (fresnel * 0.055) + frost_col * (frost_mask * 0.80) +
                   mist_col * mist_mask + grime_col * grime_mask + crack_col * (crack_mask * 0.72)) / w_sum;
    if (drop_alpha > 0.02) {
        float rim = clamp(length(drop_nrm) * 1.8, 0.0, 1.0);
        glass_color = mix(glass_color, mix(vec3(0.12), u_haze_cool, rim), drop_alpha * 0.55);
        non_drop_alpha = max(non_drop_alpha, drop_alpha * (0.04 + rim * 0.20));
    }
    return vec4(native_display_color(glass_color), clamp(non_drop_alpha, 0.0, 0.90));
}
