#version 460 core
layout(binding = 0) uniform sampler2D u_albedo_tex;
layout(binding = 1) uniform sampler2D u_normal_tex;
layout(binding = 2) uniform sampler2D u_mr_tex;
layout(binding = 3) uniform sampler2D u_refl_env; // Pre-baked 256x128 RGBA16F IBL reflection map + mip roughness chain!
layout(binding = 4) uniform sampler3D u_windscreen_rain_front; // Four physically simulated rain-rate relief layers
layout(binding = 5) uniform sampler3D u_windscreen_rain_side;
layout(binding = 6) uniform sampler2D u_output_lut;
layout(binding = 7) uniform sampler2D u_backdrop_tex; // Resolved linear HDR world+sky for true optical raindrop refraction!
layout(binding = 8) uniform sampler2D u_windshield_sim;     // front 256x160 fluid PDE (R=h, GB=vel, A=wet)
layout(binding = 9) uniform sampler2D u_windshield_sim_side; // lateral 128x80, same model
layout(binding = 10) uniform sampler2D u_windshield_sim_rear; // rear 128x80, same model

uniform vec3 u_sun_dir;
uniform vec3 u_haze_cool;
uniform vec3 u_haze_warm;
uniform vec4 u_base_tint;
uniform vec4 u_pbr_factors; // x=metallic, y=roughness, z=has_nrm, w=has_mr
uniform vec3 u_emissive_col;
uniform float u_is_interior;
uniform float u_alpha_mul;
uniform float u_livery;
uniform int u_unlit;
uniform int u_cabin_glass;
uniform float u_baked_reflection;
uniform vec3 u_glass_weather; // x=local rain mm/h, y=simulation seconds, z=aircraft speed m/s
uniform vec4 u_glass_flow_front; // xy=integrated uv offset, zw=flow velocity vector
uniform vec4 u_glass_flow_side;  // xy=integrated uv offset, zw=flow velocity vector
uniform vec4 u_glass_fx;      // x=frost_ice01, y=cabin_mist01, z=grime01, w=snow_factor01
uniform vec4 u_plane_wx;      // x=airframe_ice01, y=lightning_flash01, z=defrost_clear01, w=wet_sheen01
uniform vec4 u_glass_wiper;   // x=wiper_pos [0..1], y=mod_phase [0..2PI), z=park_age_s, w=capped_total_rad
uniform vec4 u_dmg_zones;     // x=nose, y=wing_l, z=wing_r, w=tail
uniform vec4 u_dmg_extra;     // x=airframe, y=windshield_crack, z=scorch, w=is_interior
uniform int u_native_output;
uniform int u_aircraft_detail;
uniform int u_rain_luts;
uniform float u_output_exposure;

in vec3 v_world_pos;
in vec3 v_nrm;
in vec4 v_col;
in vec2 v_uv;
in vec3 v_obj_pos;
in vec3 v_ac_pos;
in vec4 v_clip_pos;

layout(location = 0) out vec4 frag_color;

vec3 agx_tonemap(vec3 val) {
    val = max(val, vec3(0.0));
    const mat3 agx_mat = mat3(
        vec3(0.84247906, 0.04232824, 0.04237565),
        vec3(0.07843360, 0.87846864, 0.07843360),
        vec3(0.07922375, 0.07916613, 0.87914297)
    );
    const mat3 agx_mat_inv = mat3(
        vec3( 1.19687900, -0.05289685, -0.05297185),
        vec3(-0.09802088,  1.15190313, -0.09804345),
        vec3(-0.09902975, -0.09896118,  1.15107367)
    );
    vec3 v = agx_mat * val;
    v = clamp((log2(max(v, vec3(1e-6))) - (-12.47393)) / (4.026069 - (-12.47393)), 0.0, 1.0);
    vec3 v2 = v * v;
    vec3 v4 = v2 * v2;
    vec3 c = +15.5 * v4 * v2 - 40.14 * v4 * v + 31.96 * v4 - 6.868 * v2 * v + 0.4298 * v2 + 0.1191 * v - 0.00232;
    return clamp(agx_mat_inv * c, 0.0, 1.0);
}

vec3 native_display_color(vec3 linear_color) {
    if (u_native_output == 0) return linear_color;
    vec3 srgb = agx_tonemap(linear_color * u_output_exposure);
    srgb = max(srgb, vec3(0.0));
    srgb = srgb * (0.97 + 0.03 * srgb);
    srgb = mix(srgb, smoothstep(vec3(0.008), vec3(0.992), srgb), 0.14);
    float luma = dot(srgb, vec3(0.2126, 0.7152, 0.0722));
    float max_c = max(srgb.r, max(srgb.g, srgb.b));
    float min_c = min(srgb.r, min(srgb.g, srgb.b));
    float cur_sat = (max_c - min_c) / max(0.001, max_c);
    float vib_boost = 1.12 + 0.08 * (1.0 - cur_sat);
    srgb = clamp(mix(vec3(luma), srgb, vib_boost), 0.0, 1.0);
    return vec3(
        textureLod(u_output_lut, vec2(srgb.r, 0.5), 0.0).r,
        textureLod(u_output_lut, vec2(srgb.g, 0.5), 0.0).g,
        textureLod(u_output_lut, vec2(srgb.b, 0.5), 0.0).b
    );
}

vec3 perturb_normal(vec3 N, vec3 pos, vec2 uv, vec3 map_n, float strength) {
    vec3 dp1 = dFdx(pos);
    vec3 dp2 = dFdy(pos);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = inversesqrt(max(dot(T, T), dot(B, B)) + 1e-8);
    mat3 TBN = mat3(T * invmax, B * invmax, N);
    vec3 tn = normalize(vec3(map_n.xy * strength, max(0.15, map_n.z)));
    return normalize(TBN * tn);
}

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

// Forward declaration for non-periodic fluid ripples on side glazing.
float cabin_grain(vec3 p);

// Side-window organic domain-warped fluid wave normals (zero periodic sine bars).
vec2 side_glass_film_normals(vec2 base_uv, vec2 flow_dir, vec2 flow_off, float sim_time, float speed01) {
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

// Fast zero-trig tactile micro-grain for vinyl/leather & bead-blasted aluminum panel finish (~4 ALU ops!)
float cabin_hash3(vec3 p) {
    vec3 q = fract(p * vec3(0.1031, 0.1030, 0.0973));
    q += dot(q, q.yxz + 33.33);
    return fract((q.x + q.y) * q.z);
}
float cabin_grain(vec3 p) {
    vec3 i = floor(p);
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float n0 = mix(cabin_hash3(i), cabin_hash3(i + vec3(1.0, 0.0, 0.0)), f.x);
    float n1 = mix(cabin_hash3(i + vec3(0.0, 1.0, 0.0)), cabin_hash3(i + vec3(1.0, 1.0, 0.0)), f.x);
    return mix(n0, n1, f.y);
}

// Procedural glass spiderweb shatter + crazing field anchored at impact focal point.
float glass_crack_mask(vec2 uv, float crack, bool front_glass) {
    if (crack < 0.02) return 0.0;
    vec2 orig = front_glass ? vec2(0.42, 0.44) : vec2(0.48, 0.46);
    vec2 d = (uv - orig) * (front_glass ? vec2(1.15, 1.35) : vec2(1.0, 1.25));
    float rad = length(d);
    float reach = mix(0.08, 0.85, sqrt(crack));
    if (rad > reach) return 0.0;
    float env = 1.0 - smoothstep(reach * 0.45, reach, rad);
    float ang = atan(d.y, d.x);
    float n1 = cabin_grain(vec3(d * 19.0, 3.1));
    float n2 = cabin_grain(vec3(d * 48.0, 8.7));
    float rays = abs(fract((ang / 6.2831853) * 13.0 + (n1 - 0.5) * 0.48 + rad * 1.4) - 0.5) * 2.0;
    float ray_line = 1.0 - smoothstep(0.0, mix(0.045, 0.12, crack) / max(0.08, rad * 3.2), rays);
    float ring_pos = rad * (14.0 + crack * 8.0) + (n2 - 0.5) * 1.35;
    float rings = abs(fract(ring_pos) - 0.5) * 2.0;
    float ring_line = (1.0 - smoothstep(0.0, 0.085, rings)) * smoothstep(0.04, 0.14, rad);
    float core = (1.0 - smoothstep(0.02, 0.095, rad)) * smoothstep(0.20, 0.90, crack);
    return clamp(max(max(ray_line, ring_line * 0.85), core) * env, 0.0, 1.0);
}

void main() {
    vec4 tex = (u_is_interior > 0.5 && u_aircraft_detail > 0) ? texture(u_albedo_tex, v_uv, -0.25) : texture(u_albedo_tex, v_uv);
    vec3 base = tex.rgb * v_col.rgb * u_base_tint.rgb;
    if (u_livery > 0.5) {
        float side = smoothstep(0.16, 0.27, abs(v_obj_pos.x)) * (1.0 - smoothstep(0.48, 0.58, abs(v_obj_pos.x))) *
                     smoothstep(0.58, 0.82, abs(normalize(v_nrm).x));
        float fuselage = smoothstep(-3.35, -3.00, v_obj_pos.z) * (1.0 - smoothstep(2.80, 3.20, v_obj_pos.z));
        float blue_band = smoothstep(-0.44, -0.34, v_obj_pos.y) * (1.0 - smoothstep(-0.13, -0.03, v_obj_pos.y));
        float red_pin = smoothstep(-0.50, -0.47, v_obj_pos.y) * (1.0 - smoothstep(-0.43, -0.40, v_obj_pos.y));
        float paint = side * fuselage;
        base = mix(base, vec3(0.018, 0.075, 0.17), paint * blue_band * 0.98);
        base = mix(base, vec3(0.82, 0.12, 0.045), paint * red_pin * 0.95);
    }
    float alpha = (u_baked_reflection > 0.5 ? 1.0 : tex.a) * v_col.a * u_base_tint.a * u_alpha_mul;
    // Avoid discard so Hardware Early-Z stays active on opaque cockpit/fuselage passes;
    // all translucent submeshes render in Pass 1 with GL_BLEND + glDepthMask(GL_FALSE).
    if (alpha < 0.015) { frag_color = vec4(0.0); return; }

    // Optical instrument cover glass (GaugeGlass: alpha ~0.09) vs cockpit propeller blur veil (alpha ~0.88).
    if (u_is_interior > 0.5 && u_cabin_glass == 0 && u_unlit == 0 && u_base_tint.a < 0.94) {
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
            vec3 H = normalize(V + L);
            float sun_glint = pow(max(0.0, dot(N, H)), 128.0) * daylight * smoothstep(0.0, 0.25, dot(N, L));
            vec3 ar_tint = vec3(0.46, 0.62, 0.78) * (0.04 + 0.06 * daylight);
            vec3 glass_c = env_refl * (0.34 + 0.56 * daylight) + ar_tint + vec3(1.15, 1.12, 1.05) * (sun_glint * 0.90);
            float out_a = clamp(fresnel * (0.28 + 0.44 * daylight) + sun_glint * 0.28, 0.016, 0.30);
            frag_color = vec4(u_native_output != 0 ? sqrt(max(glass_c, vec3(0.0))) : glass_c, out_a);
            return;
        }
        float daylight = smoothstep(-0.10, 0.14, u_sun_dir.y);
        vec3 prop_c = base * mix(vec3(0.12, 0.14, 0.18), vec3(0.90, 0.92, 0.95), daylight);
        frag_color = vec4(native_display_color(prop_c), alpha);
        return;
    }

    if (u_unlit != 0) {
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
            float g_micro = (u_aircraft_detail != 0)
                ? (cabin_grain(v_obj_pos * 1350.0) * 0.65 + cabin_grain(v_obj_pos * 480.0) * 0.35)
                : cabin_grain(v_obj_pos * 880.0);
            float micro = 0.985 + 0.032 * g_micro;
            float sun_resp = mix(1.0, 0.86 + 0.28 * max(0.0, dot(N, sdir)), daylight);
            vec3 sun_tint = mix(vec3(1.0), mix(vec3(1.07, 0.93, 0.80), vec3(1.0, 0.99, 0.97), clamp(sdir.y / 0.35, 0.0, 1.0)), daylight * 0.50);
            baked_color *= micro * sun_resp * sun_tint;
            // Subtle crisp specular highlight on glareshield & anodized bezels
            vec3 H = normalize(V + sdir);
            float ndh = max(0.0, dot(N, H));
            float s2 = ndh * ndh; float s4 = s2 * s2; float s8 = s4 * s4; float s16 = s8 * s8;
            float rim_spec = (s16 * s16) * daylight * clamp(tex.a, 0.08, 0.65);
            baked_color += vec3(0.95, 0.93, 0.88) * rim_spec * 0.18;
            // Gentle warm panel floodlight at dusk/night + storm lightning cabin bounce
            float night_t = clamp((0.08 - sdir.y) / 0.14, 0.0, 1.0);
            baked_color += base * vec3(0.45, 0.22, 0.08) * (night_t * 0.65);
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
        frag_color = vec4(native_display_color(baked_color), alpha);
        return;
    }
    if (u_cabin_glass != 0) {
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
        float flash     = clamp(u_plane_wx.y, 0.0, 1.0);
        float crack_raw = clamp(u_dmg_extra.y, 0.0, 1.0);

        // Dry, clean, ice-free, uncracked optical acrylic glass fast path (zero texture fetches / zero AgX-LUT
        // across 1080p windshield pixels, keeping >=60 FPS on Renoir while rendering Fresnel sky + sun + dash bounce).
        if (wet < 0.005 && frost_raw < 0.005 && mist_raw < 0.005 && grime_raw < 0.025 && crack_raw < 0.02) {
            float ndv = max(0.0, dot(N, V));
            float omv = 1.0 - ndv;
            float omv2 = omv * omv;
            float fresnel = 0.032 + 0.30 * (omv2 * omv2);
            vec3 L = normalize(u_sun_dir);
            float daylight = smoothstep(-0.12, 0.16, L.y);
            vec3 R = reflect(-V, N);
            float sky_t = clamp(R.y * 0.5 + 0.5, 0.0, 1.0);
            vec3 sky_env = mix(u_haze_warm * 0.45, u_haze_cool * 1.15, smoothstep(0.35, 0.85, sky_t));
            float sun_fwd = pow(max(0.0, dot(-V, L)), 12.0) * daylight;
            float dash_bounce = (u_cabin_glass == 2) ? ((1.0 - smoothstep(0.04, 0.48, v_uv.y)) * 0.028 * daylight) : 0.0;
            vec3 dry_col = sky_env * (0.28 + 0.72 * daylight)
                         + vec3(1.05, 0.96, 0.84) * (sun_fwd * 0.26)
                         + vec3(0.18, 0.20, 0.24) * (dash_bounce * 7.5);
            float glass_alpha = clamp(fresnel * (0.14 + 0.16 * daylight) + sun_fwd * 0.04 + dash_bounce, 0.0, 0.22);
            if (glass_alpha < 0.012) { frag_color = vec4(0.0); return; }
            frag_color = vec4(u_native_output != 0 ? sqrt(max(dry_col, vec3(0.0))) : dry_col, glass_alpha);
            return;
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
        if (wet > 0.005) {
            float wipe_clear = 0.0;
            float sim_fill = 1.0;
            vec4 flow_in = front_glass ? u_glass_flow_front : u_glass_flow_side;
            float airspeed_mps = max(0.0, u_glass_weather.z);
            vec2 flow_vel = flow_in.zw;
            if (front_glass) {
                // Sample true 256x160 GPU Shallow-Water Fluid & Wiper Simulation (R=height, GB=vel, A=wet trail)
                const vec2 sim_px = vec2(1.0 / 256.0, 1.0 / 160.0);
                vec4 sc  = texture(u_windshield_sim, v_uv);
                float hL = texture(u_windshield_sim, v_uv - vec2(sim_px.x, 0.0)).r;
                float hR = texture(u_windshield_sim, v_uv + vec2(sim_px.x, 0.0)).r;
                float hD = texture(u_windshield_sim, v_uv - vec2(0.0, sim_px.y)).r;
                float hU = texture(u_windshield_sim, v_uv + vec2(0.0, sim_px.y)).r;
                float sim_h = sc.r;
                float sim_wet = sc.a;
                // Couple local fluid simulation velocity (crosswind, prop swirl, gravity & wiper) directly into bead streaks!
                flow_vel = mix(flow_vel, sc.gb * 1.25, clamp(max(sim_h * 4.0, sim_wet), 0.0, 0.85));
                // Surface gradient bends light smoothly along real pooled channels, rivulets, and bow-waves!
                vec2 grad_sim = vec2(hR - hL, hD - hU) * 16.5;
                sheet_nrm = clamp(grad_sim, vec2(-1.4), vec2(1.4));
                film_sheet = clamp(smoothstep(0.02, 0.30, sim_h) * 0.92 + smoothstep(0.05, 0.45, sim_wet) * 0.24, 0.0, 1.0);
                // Live bead density & rivulets fill wiped areas strictly from dynamic fluid sim accumulation!
                sim_fill = clamp(smoothstep(0.015, 0.22, max(sim_h, sim_wet * 0.65)), 0.0, 1.0);
                wipe_clear = 1.0 - sim_fill;
                // Bow-wave highlight from steep pushed wavefront on simulated water height
                bow_ridge = clamp(length(grad_sim) * smoothstep(0.18, 0.55, sim_h) * 0.38, 0.0, 1.0);
            }
            float vel_mag = length(flow_vel);
            float speed01 = smoothstep(0.05, 1.05, max(vel_mag, airspeed_mps / 44.0));
            vec2 raw_dir = (vel_mag > 1e-4) ? (flow_vel / vel_mag) : vec2(0.0, 1.0);
            vec2 flow_dir = normalize(mix(vec2(0.0, 1.0), raw_dir, smoothstep(0.02, 0.14, vel_mag)));
            if (front_glass) {
                // Aerodynamic outward radial push around curved windshield sides when airflow lifts drops.
                float up_flow = clamp(-flow_vel.y, 0.0, 1.5);
                flow_dir = normalize(flow_dir + vec2((v_uv.x - 0.5) * 0.42 * up_flow, 0.0));
            }
            float flow_drive = mix(0.14, 2.35, clamp(max(vel_mag, airspeed_mps / 42.0), 0.0, 1.35)) * (0.72 + 0.48 * wet);
            float stretch = mix(1.02, 2.35, speed01);

            // Use physical meter-scale object-space glass coordinates on lateral & rear windows so droplets and
            // rivulets match the front windshield's exact millimeter scale (never stretched by atlas UVs!).
            vec2 base_uv;
            if (front_glass) {
                base_uv = vec2(v_uv.x * 1.45, v_uv.y);
            } else {
                vec3 fn_obj = abs(normalize(cross(dFdx(v_obj_pos), dFdy(v_obj_pos)) + vec3(1e-6, 0.0, 0.0)));
                bool is_side = (fn_obj.x >= fn_obj.z);
                // Side glass: horizontal = aft (+Z), vertical = down (-Y); Rear glass: horizontal = X, vertical = down (-Y).
                vec2 pane_m = is_side ? vec2(v_obj_pos.z * 0.95, -v_obj_pos.y * 1.05)
                                      : vec2(v_obj_pos.x * 1.05, -v_obj_pos.y * 1.05);
                base_uv = pane_m * vec2(1.35, 1.0);
                // On lateral glass, slipstream drives water streaks aft (+X in pane_m) and gravity pulls downward (+Y).
                if (is_side) {
                    vec2 side_air = vec2(mix(0.25, 1.45, speed01), mix(0.95, 0.35, speed01));
                    flow_dir = normalize(side_air);
                } else {
                    flow_dir = normalize(vec2((v_obj_pos.x) * 0.25 * speed01, 1.0));
                }
                // Each lateral/rear pane has its own 128x80 fluid PDE using the same
                // model as the windshield, with crosswind/gravity flow and no wiper holes.
                const vec2 sim_px = vec2(1.0 / 128.0, 1.0 / 80.0);
                vec2 s_raw = is_side ? vec2(-pane_m.y * 0.72, pane_m.x * 0.65) : (pane_m * vec2(0.85, 0.85));
                vec2 s_uv = clamp(s_raw / vec2(1.6, 1.4) + 0.5, vec2(0.04), vec2(0.96));
                vec4 sc;
                float hL, hR, hD, hU;
                if (is_side) {
                    sc  = texture(u_windshield_sim_side, s_uv);
                    hL = texture(u_windshield_sim_side, s_uv - vec2(sim_px.x, 0.0)).r;
                    hR = texture(u_windshield_sim_side, s_uv + vec2(sim_px.x, 0.0)).r;
                    hD = texture(u_windshield_sim_side, s_uv - vec2(0.0, sim_px.y)).r;
                    hU = texture(u_windshield_sim_side, s_uv + vec2(0.0, sim_px.y)).r;
                } else {
                    sc  = texture(u_windshield_sim_rear, s_uv);
                    hL = texture(u_windshield_sim_rear, s_uv - vec2(sim_px.x, 0.0)).r;
                    hR = texture(u_windshield_sim_rear, s_uv + vec2(sim_px.x, 0.0)).r;
                    hD = texture(u_windshield_sim_rear, s_uv - vec2(0.0, sim_px.y)).r;
                    hU = texture(u_windshield_sim_rear, s_uv + vec2(0.0, sim_px.y)).r;
                }
                vec2 grad_sim = vec2(hR - hL, hD - hU) * 14.5;
                vec2 s_uv_n = side_glass_film_normals(base_uv, flow_dir, flow_in.xy, sim_time, speed01);
                float sheet_base = wet * mix(0.32, 0.86, smoothstep(0.6, 8.0, rain_mm));
                film_sheet = clamp(max(sheet_base, smoothstep(0.02, 0.26, max(sc.r, sc.a * 0.6)) * 0.92), 0.0, 1.0);
                sheet_nrm = clamp(mix(vec2(s_uv_n.x, -s_uv_n.y), grad_sim, 0.82) * film_sheet, vec2(-1.35), vec2(1.35));
                // Gate procedural beads/rivulets with the live fluid sheet, as on the windshield.
                sim_fill = clamp(smoothstep(0.012, 0.16, max(sc.r, sc.a * 0.65)), 0.0, 1.0);
                if (length(sc.gb) > 0.05) flow_dir = normalize(mix(flow_dir, normalize(sc.gb), 0.55));
            }

            float rain_dens = clamp((0.24 + 0.46 * wet + 0.26 * heavy_rain) * mix(0.04, 1.0, sim_fill), 0.0, 0.94);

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
            clamp(film_sheet * (front_glass ? 0.14 : 0.09) + bow_ridge * 0.14, 0.0, 0.28) : 0.0;
        float non_drop_alpha = fresnel * 0.055 + frost_mask * 0.80 + mist_mask + grime_mask + crack_mask * 0.72;
        float glass_alpha = clamp(max(max(drop_alpha * 0.45, film_alpha), non_drop_alpha), 0.0, 0.96);
        if (glass_alpha < 0.012) { frag_color = vec4(0.0); return; }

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
                vec2 sheet_scale = front_glass ? vec2(0.011, 0.016) : vec2(0.010, 0.015);
                vec2 drop_scale  = front_glass ? vec2(0.025, 0.039) : vec2(0.023, 0.036);
                vec2 total_refr  = (sheet_nrm * sheet_scale + drop_nrm * drop_scale * (0.55 + 0.65 * drop_relief)) * edge_guard;
                vec2 refr_uv = clamp(screen_uv - total_refr, vec2(0.002), vec2(0.998));
                vec3 refr_hdr = textureLod(u_backdrop_tex, refr_uv, 0.0).rgb;
                if (film_sheet > 0.25 && drop_alpha < 0.75) {
                    // Subtle flow-aligned directional light dispersion only in thickest unwiped sheet pockets
                    vec2 blur_r = (abs(sheet_nrm) * 0.0014 + vec2(0.0008, 0.0012)) * (film_sheet * edge_guard);
                    vec3 film_hdr = 0.5 * (
                        textureLod(u_backdrop_tex, clamp(refr_uv + blur_r, vec2(0.002), vec2(0.998)), 0.0).rgb +
                        textureLod(u_backdrop_tex, clamp(refr_uv - blur_r, vec2(0.002), vec2(0.998)), 0.0).rgb);
                    refr_hdr = mix(refr_hdr, film_hdr, clamp((film_sheet - 0.25) * 0.65 * (1.0 - drop_alpha), 0.0, 0.55));
                }
                // Dark total-internal-reflection drop rim + crystal-clear wavy water lens + liquid specular glint (ZERO milky veil!)
                float rim_tint = smoothstep(0.65, 0.96, clamp(length(drop_nrm), 0.0, 1.0)) * 0.42 * drop_alpha;
                float sheet_edge_hl = smoothstep(0.38, 0.96, sheet_slope) * film_sheet * (1.0 - drop_alpha);
                float glints = spec * 1.15 + sheet_edge_hl * 0.08 * daylight;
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
            frag_color = vec4(native_display_color(glass_color), clamp(max(out_drop_a, non_drop_alpha), 0.0, 0.96));
            return;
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
        frag_color = vec4(native_display_color(glass_color), clamp(non_drop_alpha, 0.0, 0.90));
        return;
    }

    vec3 nrm = normalize(v_nrm);
    if (!gl_FrontFacing) nrm = -nrm;
    if (u_aircraft_detail != 0 && u_pbr_factors.z > 0.5) {
        vec3 mn = texture(u_normal_tex, v_uv).rgb * 2.0 - 1.0;
        nrm = perturb_normal(nrm, v_world_pos, v_uv, mn, mix(0.78, 0.90, u_is_interior));
    }

    float ao = 1.0;
    float rough = clamp(u_pbr_factors.y, 0.05, 0.96);
    float metal = clamp(u_pbr_factors.x, 0.0, 1.0);
    if (u_pbr_factors.w > 0.5) {
        vec3 orm = texture(u_mr_tex, v_uv).rgb;
        ao = clamp(orm.r, 0.22, 1.0);
        rough = clamp(orm.g * u_pbr_factors.y * 1.15, 0.05, 0.96);
        metal = clamp(orm.b * max(0.65, u_pbr_factors.x * 2.0), 0.0, 1.0);
    }
    // Resolution-independent 4K-equivalent object-space OpenSky aviation PBR livery, panel seams & rivets!
    if (u_livery > 0.5 && u_is_interior < 0.5) {
        vec3 p = v_ac_pos; // X=right, Y=up, Z=aft (nose ~ -3.7, tail ~ +3.7, wings +/-5.5)
        float ax = abs(p.x);
        float z = p.z;
        float y = p.y;
        float ao_base = clamp(dot(base, vec3(0.3333)), 0.55, 1.0);

        // Crisp Matterhorn Pearl White clearcoat base
        vec3 paint = vec3(0.92, 0.93, 0.95) * ao_base;
        float liv_rough = 0.17;
        float liv_metal = 0.07;

        vec3 navy = vec3(0.032, 0.078, 0.175) * ao_base;
        vec3 crimson = vec3(0.56, 0.045, 0.055) * ao_base;
        vec3 gold = vec3(0.68, 0.50, 0.16) * ao_base;

        // 1. Fuselage & Vertical Tail swept cheatline (Midnight Navy + Crimson Accent + Metallic Champagne Gold)
        float on_body = smoothstep(1.02, 0.76, ax) * smoothstep(-3.60, -3.25, z) * smoothstep(3.75, 3.35, z);
        float curve_y = -0.30 + 0.07 * sin(clamp((z + 2.8) * 0.65, 0.0, 3.6))
                      + smoothstep(1.35, 3.25, z) * 0.62;
        float dy = y - curve_y;
        float fw_y = max(0.005, fwidth(dy) * 1.25);

        float band_navy = smoothstep(-0.22 - fw_y, -0.22 + fw_y, dy) * smoothstep(0.02 + fw_y, 0.02 - fw_y, dy) * on_body
                        * smoothstep(-3.42, -3.34, z);
        float band_crim = smoothstep(0.035 - fw_y, 0.035 + fw_y, dy) * smoothstep(0.115 + fw_y, 0.115 - fw_y, dy) * on_body
                        * smoothstep(-3.16, -3.08, z);
        float band_gold = smoothstep(0.014 - fw_y, 0.014 + fw_y, dy) * smoothstep(0.034 + fw_y, 0.034 - fw_y, dy) * on_body
                        * smoothstep(-3.36, -3.28, z);

        // Tail fin sweeping crimson/navy flash
        float on_fin = smoothstep(0.28, 0.14, ax) * smoothstep(1.85, 2.25, z) * smoothstep(0.12, 0.35, y);
        float fin_line = (y - 0.18) - (z - 2.15) * 0.72;
        float fw_f = max(0.006, fwidth(fin_line) * 1.25);
        float fin_navy = smoothstep(-0.42 - fw_f, -0.42 + fw_f, fin_line) * smoothstep(-0.08 + fw_f, -0.08 - fw_f, fin_line) * on_fin;
        float fin_crim = smoothstep(-0.06 - fw_f, -0.06 + fw_f, fin_line) * smoothstep( 0.16 + fw_f,  0.16 - fw_f, fin_line) * on_fin;

        // Wingtip & Horizontal Stabilizer Navy + Gold aerodynamic tip bands
        float on_wing = smoothstep(0.75, 0.95, ax) * smoothstep(0.10, 0.40, y) * smoothstep(1.20, 0.80, z);
        float wt_navy = smoothstep(4.78, 4.82, ax) * on_wing;
        float wt_gold = smoothstep(4.68, 4.70, ax) * smoothstep(4.78, 4.76, ax) * on_wing;
        float stab_tip = smoothstep(1.25, 1.32, ax) * smoothstep(2.30, 2.55, z) * smoothstep(0.25, 0.05, abs(y - 0.15));

        // Wheel-pant sleek lower navy fairing stripe
        float on_pant = smoothstep(-0.72, -0.82, y);
        float pant_navy = smoothstep(-1.02, -1.06, y) * on_pant;
        float pant_gold = smoothstep(-0.98, -1.00, y) * smoothstep(-1.04, -1.02, y) * on_pant;

        // Matte anti-glare charcoal top cowling in front of windshield
        float glare_pad = smoothstep(-2.05, -2.18, z) * smoothstep(-3.60, -3.42, z)
                        * smoothstep(0.08, 0.16, y) * smoothstep(0.42, 0.34, ax) * smoothstep(0.35, 0.65, nrm.y);

        float m_navy = clamp(max(max(band_navy, fin_navy), max(max(wt_navy, stab_tip), pant_navy)), 0.0, 1.0);
        float m_crim = clamp(max(band_crim, fin_crim), 0.0, 1.0);
        float m_gold = clamp(max(max(band_gold, wt_gold), pant_gold), 0.0, 1.0);

        paint = mix(paint, navy, m_navy);
        paint = mix(paint, crimson, m_crim);
        paint = mix(paint, gold, m_gold);
        liv_rough = mix(liv_rough, 0.15, max(m_navy, m_crim));
        liv_metal = mix(liv_metal, 0.72, m_gold);
        liv_rough = mix(liv_rough, 0.22, m_gold);

        paint = mix(paint, vec3(0.045, 0.048, 0.054) * ao_base, glare_pad);
        liv_rough = mix(liv_rough, 0.78, glare_pad);

        // Crisp anti-aliased riveted aluminum sheet-metal panel seams (zero pixelation at walkaround distance!)
        float pz_grid = abs(fract(z / 0.64) - 0.5) * 0.64;
        float px_grid = abs(fract(ax / 0.58) - 0.5) * 0.58;
        float fw_z = max(0.0025, fwidth(z) * 1.15);
        float fw_x = max(0.0025, fwidth(ax) * 1.15);
        float seam_z = 1.0 - smoothstep(0.0025, 0.0025 + fw_z, pz_grid);
        float seam_x = (1.0 - smoothstep(0.0025, 0.0025 + fw_x, px_grid)) * smoothstep(0.75, 0.95, ax);
        float hinge_z = (1.0 - smoothstep(0.004, 0.004 + fw_z, abs(z - (-0.82)))) * on_wing;
        float cowl_z = (1.0 - smoothstep(0.0035, 0.0035 + fw_z, abs(z - (-2.24)))) * on_body;
        float seam = clamp(max(max(seam_z * 0.45, seam_x * 0.45), max(hinge_z * 0.85, cowl_z * 0.75)), 0.0, 0.85);
        // Subtle rivet dimples running alongside panel seams
        float riv_z = smoothstep(0.018, 0.008, abs(pz_grid - 0.022)) *
                      (1.0 - smoothstep(0.003, 0.006, abs(fract(y * 16.0) - 0.5) / 16.0)) *
                      smoothstep(0.012, 0.004, fw_z);
        paint *= (1.0 - seam * 0.34 - riv_z * 0.14);
        liv_rough = clamp(liv_rough + seam * 0.25, 0.08, 0.94);

        base = paint;
        rough = liv_rough;
        metal = liv_metal;
    }

    // Exterior / visible high-wing & cowling rime ice + wet rain sheen!
    float exposed_part = (u_is_interior < 0.5 || abs(v_obj_pos.x) > 0.65 || v_obj_pos.z < -0.95) ? 1.0 : 0.0;
    if (exposed_part > 0.5) {
        if (u_plane_wx.w > 0.02) {
            rough = mix(rough, max(0.08, rough * 0.42), u_plane_wx.w * 0.72);
        }
        if (u_plane_wx.x > 0.01) {
            // Heading-independent rime accretion on upper surfaces, nose cowling & forward wing leading edges
            float fwd_edge = smoothstep(0.45, -1.85, v_obj_pos.z);
            float leading = clamp(max(0.0, nrm.y) * 0.60 + fwd_edge * 0.55, 0.0, 1.0);
            float rime_n = cabin_grain(v_obj_pos * 18.0) * 0.6 + cabin_grain(v_obj_pos * 54.0) * 0.4;
            float rime = smoothstep(0.16, 0.78, u_plane_wx.x * (0.55 + 0.95 * leading) + (rime_n - 0.5) * 0.32) * smoothstep(0.02, 0.55, u_plane_wx.x);
            base = mix(base, vec3(0.88, 0.93, 0.98), rime * 0.88);
            rough = mix(rough, 0.82, rime * 0.88);
            metal *= (1.0 - rime * 0.88);
        }
        // Procedural exterior structural scratches, torn paint to bare aluminum, and engine scorch/oil soot
        float z_nose = smoothstep(-1.45, -3.45, v_ac_pos.z) * u_dmg_zones.x;
        float z_wl   = smoothstep(-0.70, -4.20, v_ac_pos.x) * u_dmg_zones.y;
        float z_wr   = smoothstep( 0.70,  4.20, v_ac_pos.x) * u_dmg_zones.z;
        float z_tail = smoothstep( 1.75,  3.75, v_ac_pos.z) * u_dmg_zones.w;
        float z_bel  = smoothstep(-0.20, -0.95, v_ac_pos.y) * u_dmg_extra.x * 0.65;
        float zone_d = clamp(z_nose + z_wl + z_wr + z_tail + z_bel, 0.0, 1.0);
        if (zone_d > 0.02) {
            float streak = cabin_grain(vec3(v_ac_pos.xy * 18.0, v_ac_pos.z * 2.2)) * 0.65 +
                           cabin_grain(vec3(v_ac_pos.xy * 44.0, v_ac_pos.z * 5.0)) * 0.35;
            float gouge = smoothstep(0.50 - zone_d * 0.38, 0.72 - zone_d * 0.25, streak);
            float primer_rim = smoothstep(0.42 - zone_d * 0.38, 0.52 - zone_d * 0.34, streak) * (1.0 - gouge);
            vec3 bare_alu = vec3(0.54, 0.56, 0.60) * (0.85 + 0.30 * streak);
            base = mix(base, vec3(0.11, 0.13, 0.10), primer_rim * zone_d * 0.90);
            base = mix(base, bare_alu, gouge * zone_d);
            metal = mix(metal, 0.90, gouge * zone_d);
            rough = mix(rough, 0.28, gouge * zone_d);
        }
        float scorch_amt = clamp(u_dmg_extra.z, 0.0, 1.0);
        if (scorch_amt > 0.02) {
            float cowl_aft = smoothstep(-3.6, -2.2, v_ac_pos.z) * (1.0 - smoothstep(-0.6, 1.6, v_ac_pos.z));
            float exhaust = smoothstep(0.45, -0.55, v_ac_pos.y) * (1.0 - smoothstep(0.35, 0.90, abs(v_ac_pos.x)));
            float soot_n = cabin_grain(vec3(v_ac_pos.xy * 12.0, v_ac_pos.z * 1.5));
            float soot = clamp(cowl_aft * exhaust * scorch_amt * (0.55 + 0.75 * soot_n), 0.0, 0.95);
            base = mix(base, vec3(0.028, 0.024, 0.022), soot);
            rough = mix(rough, 0.94, soot);
            metal *= (1.0 - soot);
        }
    }

    vec3 sdir = normalize(u_sun_dir);
    vec3 V = normalize(-v_world_pos);
    float day_t = clamp((sdir.y + 0.035) / 0.14, 0.0, 1.0);
    float night_t = clamp((0.08 - sdir.y) / 0.14, 0.0, 1.0);
    vec3 ldir = (sdir.y >= -0.025) ? sdir : normalize(vec3(-sdir.x, 0.55, -sdir.z));

    float sun_scale = mix(2.40, 1.25, u_is_interior);
    vec3 sun_c = (sdir.y >= -0.025)
        ? mix(vec3(1.0, 0.65, 0.34), vec3(1.0, 0.96, 0.90), clamp(sdir.y / 0.45, 0.0, 1.0)) * mix(0.45, sun_scale, day_t)
        : vec3(0.30, 0.44, 0.72) * 0.34;
    vec3 sky_amb = mix(vec3(0.08, 0.12, 0.22), mix(vec3(0.42, 0.50, 0.62), u_haze_cool * 0.95, 0.55), day_t);
    vec3 gnd_amb = mix(vec3(0.03, 0.03, 0.04), vec3(0.24, 0.21, 0.17), day_t);
    // Directional cabin skylight + subtle twilight amber panel floodlight so leather & bezels stay sculpted
    vec3 amb_c = mix(gnd_amb, sky_amb, nrm.y * 0.5 + 0.5) * mix(0.48, 1.00, u_is_interior);
    if (u_is_interior > 0.5) {
        // Low-strength neutral cockpit fill keeps the molded cabin, seat fabric, and
        // lower panel readable without flattening the gauge shadows.
        amb_c += vec3(0.075, 0.082, 0.090);
        float win_fill = max(0.0, nrm.y * 0.55 + nrm.z * 0.45 + 0.35);
        amb_c += vec3(0.16, 0.18, 0.20) * win_fill * day_t;
        amb_c += vec3(0.30, 0.15, 0.065) * max(0.25, dot(nrm, V)) * night_t;
        amb_c += vec3(0.55, 0.70, 1.00) * (u_plane_wx.y * 0.65);
    } else if (u_plane_wx.y > 0.01) {
        amb_c += vec3(0.50, 0.66, 0.95) * (u_plane_wx.y * 0.55);
    }

    // Cook-Torrance GGX PBR + Glossy Aviation Clearcoat & Canopy Sky Reflection!
    vec3 H = normalize(V + ldir);
    float ndl = max(0.0, dot(nrm, ldir));
    float ndv = max(0.001, dot(nrm, V));
    float ndh = max(0.0, dot(nrm, H));
    float a = max(0.04, rough * rough);
    float a2 = a * a;
    float dn = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * dn * dn + 1e-5);
    float k = (rough + 1.0) * (rough + 1.0) * 0.125;
    float G = (ndv / (ndv * (1.0 - k) + k)) * (max(0.001, ndl) / (max(0.001, ndl) * (1.0 - k) + k));
    vec3 F0 = mix(vec3(0.04), base, metal);
    vec3 F = F0 + (1.0 - F0) * pow(1.0 - max(0.0, dot(H, V)), 5.0);
    vec3 spec = clamp((D * G * F) / (4.0 * ndv * max(0.001, ndl) + 1e-4), vec3(0.0), vec3(6.0));
    vec3 kD = (vec3(1.0) - F) * (1.0 - metal);

    vec3 refl = reflect(-V, nrm);
    vec2 ruv = vec2(atan(refl.z, refl.x) * (0.5 / 3.14159265) + 0.5, asin(clamp(refl.y, -1.0, 1.0)) * (1.0 / 3.14159265) + 0.5);
    vec3 ibl_env = textureLod(u_refl_env, ruv, rough * 5.6).rgb;
    vec3 F_ibl = F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(1.0 - ndv, 4.0);
    float ibl_w = mix(0.95, 0.34, u_is_interior);

    // Extra glossy Fresnel reflection + procedural windshield crack on exterior cabin glass (never on interior CockpitPropVeil!)
    float is_glass = (u_is_interior < 0.5 && u_base_tint.a < 0.94 && u_base_tint.a > 0.25) ? 1.0 : 0.0;
    float glass_fres = is_glass * (0.14 + 0.72 * pow(1.0 - ndv, 3.5));
    float ext_crack = (is_glass > 0.5 && u_dmg_extra.y > 0.02) ? glass_crack_mask(v_uv, u_dmg_extra.y, true) : 0.0;

    vec3 lit = kD * base * (amb_c * ao + sun_c * (ndl * ao)) +
               sun_c * (spec * ndl * 0.80) +
               ibl_env * (F_ibl * ibl_w + vec3(glass_fres * 0.95)) +
               base * u_emissive_col;
    lit = mix(lit, vec3(0.85, 0.90, 0.95) * (0.35 + 0.65 * day_t), ext_crack * 0.85);
    frag_color = vec4(native_display_color(lit), clamp(alpha + glass_fres * 0.35 + ext_crack * 0.75, 0.0, 1.0));
}
