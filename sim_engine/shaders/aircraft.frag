#version 460 core
layout(binding = 0) uniform sampler2D u_albedo_tex;
layout(binding = 1) uniform sampler2D u_normal_tex;
layout(binding = 2) uniform sampler2D u_mr_tex;
layout(binding = 3) uniform sampler2D u_refl_env; // Pre-baked 256x128 RGBA16F IBL reflection map + mip roughness chain!
layout(binding = 4) uniform sampler3D u_windscreen_rain_front; // Four physically simulated rain-rate relief layers
layout(binding = 5) uniform sampler3D u_windscreen_rain_side;
layout(binding = 6) uniform sampler2D u_output_lut;
layout(binding = 7) uniform sampler2D u_backdrop_tex; // Resolved linear HDR world+sky for true optical raindrop refraction!
layout(binding = 8) uniform sampler2D u_windshield_sim;      // front fluid PDE (R=h, GB=vel, A=wet)
layout(binding = 9) uniform sampler2D u_windshield_sim_side; // lateral, same resolution as front
layout(binding = 10) uniform sampler2D u_windshield_sim_rear; // rear, half the front resolution
layout(binding = 11) uniform sampler2DArray u_cockpit_detail_arr; // F2/F3 4-layer tactile cockpit PBR detail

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
uniform mat4 u_refl_vp;    // camera-relative world -> clip; projects reflected rays for F3 screen-space reflections
uniform int u_ssr_enabled; // 1 only on F3 Ultra native cockpit with a real HDR backdrop (F1/F2 short-circuit)
uniform int u_ac_ultra = 0;
uniform vec3 u_sun_ac = vec3(0.0, 1.0, 0.0);
uniform int u_ext_ssr_enabled = 0;
uniform int u_cockpit_mat_class = 2;
uniform int u_cockpit_gi_tier = -1;
uniform vec3 u_canopy_center_ac = vec3(0.0, 0.35, -0.55);
uniform vec3 u_canopy_inv_ext_ac = vec3(1.4, 2.0, 0.9);
uniform int u_canopy_continuous = 0;
uniform float u_ckpt_lit = 1.0;

in vec3 v_world_pos;
in vec3 v_nrm;
in vec4 v_col;
in vec2 v_uv;
in vec3 v_obj_pos;
in vec3 v_ac_pos;
in vec4 v_clip_pos;

layout(location = 0) out vec4 frag_color;

#include "aircraft_common.glsl"
#include "aircraft_ssr.glsl"
#include "aircraft_rain.glsl"
#include "aircraft_interior.glsl"

void main() {
    vec4 tex = (u_is_interior > 0.5 && u_aircraft_detail > 0) ? texture(u_albedo_tex, v_uv, -0.35) : texture(u_albedo_tex, v_uv);
    vec3 base = tex.rgb * v_col.rgb * u_base_tint.rgb;
    if (u_livery > 0.5 && u_livery < 1.5) {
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
        frag_color = shade_gauge_glass(base, alpha);
        return;
    }

    if (u_unlit != 0) {
        frag_color = shade_baked_interior(base, alpha, tex);
        return;
    }

    if (u_cabin_glass != 0) {
        frag_color = shade_cabin_glass();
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
        vec3 orm = (u_is_interior > 0.5 && u_aircraft_detail != 0)
            ? texture(u_mr_tex, v_uv, -0.35).rgb
            : texture(u_mr_tex, v_uv).rgb;
        ao = clamp(orm.r, 0.22, 1.0);
        rough = clamp(orm.g * u_pbr_factors.y * 1.15, 0.05, 0.96);
        metal = clamp(orm.b * max(0.65, u_pbr_factors.x * 2.0), 0.0, 1.0);
    }
    if (u_is_interior > 0.5 && u_aircraft_detail != 0) {
        vec3 det_n;
        float det_r, det_ao;
        sample_cockpit_pbr_detail(u_cockpit_detail_arr, v_obj_pos, nrm, u_cockpit_mat_class, det_n, det_r, det_ao);
        nrm = det_n;
        rough = clamp(rough + det_r, 0.05, 0.96);
        ao = clamp(ao * det_ao, 0.20, 1.0);
        // Re-center non-baked PBR cockpit materials under OpenSky AgX LUT: lift crushed charcoal blacks and tone glaring white fiberglass
        if (u_baked_reflection < 0.5) {
            float luma_c = dot(base, vec3(0.3333));
            if (luma_c < 0.12) {
                base = mix(base, base * 1.72 + vec3(0.017, 0.020, 0.025), 0.78);
            } else if (luma_c > 0.55) {
                base *= 0.74;
                rough = max(rough, 0.42);
            }
        }
    }
    // Resolution-independent 4K-equivalent object-space OpenSky aviation PBR livery, panel seams & rivets!
    if (u_livery > 0.5 && (u_is_interior < 0.5 || u_livery > 1.5)) {
        vec3 p = v_ac_pos; // X=right, Y=up, Z=aft
        float ax = abs(p.x);
        float z = p.z;
        float y = p.y;
        bool is_p2002 = (u_livery > 1.5);
        float ao_base = is_p2002 ? 1.0 : clamp(dot(base, vec3(0.3333)), 0.55, 1.0);

        vec3 paint = (is_p2002 ? vec3(0.84, 0.86, 0.88) : vec3(0.92, 0.93, 0.95)) * ao_base;
        float liv_rough = is_p2002 ? 0.22 : 0.17;
        float liv_metal = is_p2002 ? 0.08 : 0.07;

        vec3 navy = (is_p2002 ? vec3(0.020, 0.078, 0.195) : vec3(0.032, 0.078, 0.175)) * ao_base;
        vec3 crimson = vec3(0.56, 0.045, 0.055) * ao_base;
        vec3 gold = (is_p2002 ? vec3(0.54, 0.24, 0.090) : vec3(0.68, 0.50, 0.16)) * ao_base;

        float m_navy = 0.0, m_crim = 0.0, m_gold = 0.0, glare_pad = 0.0;
        float seam = 0.0, riv_z = 0.0;
        float fw_z = max(0.0025, fwidth(z) * 1.15);
        float fw_x = max(0.0025, fwidth(ax) * 1.15);

        if (is_p2002) {
            // Official OpenSky P2002 Sierra livery matching OpenSky-Aircraft/P2002-Sierra (Midnight Blue + Copper Metallic)
            float bx = z + 1.97;
            float bz = y + 1.12;
            float on_body = smoothstep(0.68, 0.52, ax) * smoothstep(0.22, 0.34, bx) * smoothstep(6.60, 6.40, bx);
            float rise = max(1.0 - bx / 1.45, 0.0);
            float line = 1.15 + rise * 0.032 - bx * (0.018 / 6.55);
            float offset = bz - line;
            float fw_o = max(0.0045, fwidth(offset) * 1.25);

            float stripe_blue = smoothstep(0.0 - fw_o, 0.0 + fw_o, offset) * smoothstep(0.082 + fw_o, 0.082 - fw_o, offset) * on_body;
            float nose_edge_x = smoothstep(1.11 + fw_z, 1.11 - fw_z, bx);
            float nose_edge_z = smoothstep(1.330 - fw_o, 1.330 + fw_o, bz);
            float nose_blue = nose_edge_x * nose_edge_z * on_body;
            float band_copper = smoothstep(-0.025 - fw_o, -0.025 + fw_o, offset) * smoothstep(-0.006 + fw_o, -0.006 - fw_o, offset) * on_body
                              * smoothstep(0.28, 0.40, bx);

            // Subtle matching Midnight Blue + Copper wingtip & horizontal stabilator cuffs
            float on_wing = smoothstep(0.50, 0.65, ax) * smoothstep(0.55, 0.38, abs(y)) * smoothstep(1.65, 1.20, z);
            float wt_blue = smoothstep(4.02, 4.06, ax) * on_wing;
            float wt_copp = smoothstep(3.96, 3.98, ax) * smoothstep(4.02, 4.00, ax) * on_wing;
            float on_stab = smoothstep(1.26, 1.32, ax) * smoothstep(3.75, 4.00, z) * smoothstep(0.20, 0.05, abs(y));

            m_navy = clamp(max(max(stripe_blue, nose_blue), max(wt_blue, on_stab)), 0.0, 1.0);
            m_gold = clamp(max(band_copper, wt_copp), 0.0, 1.0) * (1.0 - m_navy);

            // Flush riveted Alclad aluminum sheet-metal seams (bulkheads, wing ribs, cowling split & flap/aileron hinges)
            float pz_grid = abs(fract(bx / 0.56) - 0.5) * 0.56;
            float px_grid = abs(fract(ax / 0.62) - 0.5) * 0.62;
            float seam_z = 1.0 - smoothstep(0.0022, 0.0022 + fw_z, pz_grid);
            float seam_x = (1.0 - smoothstep(0.0022, 0.0022 + fw_x, px_grid)) * on_wing;
            float hinge_z = (1.0 - smoothstep(0.0045, 0.0045 + fw_z, abs(z - 0.52))) * on_wing;
            float stab_hz = (1.0 - smoothstep(0.0040, 0.0040 + fw_z, abs(z - 4.02))) * smoothstep(0.16, 0.04, abs(y)) * step(2.8, z);
            float cowl_z = (1.0 - smoothstep(0.0038, 0.0038 + fw_z, abs(bx - 1.11))) * on_body;
            seam = clamp(max(max(seam_z * 0.34, seam_x * 0.36), max(max(hinge_z * 0.78, stab_hz * 0.70), cowl_z * 0.76)), 0.0, 0.78);
            riv_z = smoothstep(0.016, 0.007, abs(pz_grid - 0.019)) *
                    (1.0 - smoothstep(0.003, 0.006, abs(fract(y * 18.0) - 0.5) / 18.0)) *
                    smoothstep(0.012, 0.004, fw_z);
        } else {
            // Cessna 172S classic high-wing swept cheatline (X=+/-5.5, nose ~ -3.7, tail ~ +3.7)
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

            float on_fin = smoothstep(0.28, 0.14, ax) * smoothstep(1.85, 2.25, z) * smoothstep(0.12, 0.35, y);
            float fin_line = (y - 0.18) - (z - 2.15) * 0.72;
            float fw_f = max(0.006, fwidth(fin_line) * 1.25);
            float fin_navy = smoothstep(-0.42 - fw_f, -0.42 + fw_f, fin_line) * smoothstep(-0.08 + fw_f, -0.08 - fw_f, fin_line) * on_fin;
            float fin_crim = smoothstep(-0.06 - fw_f, -0.06 + fw_f, fin_line) * smoothstep( 0.16 + fw_f,  0.16 - fw_f, fin_line) * on_fin;

            float on_wing = smoothstep(0.75, 0.95, ax) * smoothstep(0.10, 0.40, y) * smoothstep(1.20, 0.80, z);
            float wt_navy = smoothstep(4.78, 4.82, ax) * on_wing;
            float wt_gold = smoothstep(4.68, 4.70, ax) * smoothstep(4.78, 4.76, ax) * on_wing;
            float stab_tip = smoothstep(1.25, 1.32, ax) * smoothstep(2.30, 2.55, z) * smoothstep(0.25, 0.05, abs(y - 0.15));

            float on_pant = smoothstep(-0.72, -0.82, y);
            float pant_navy = smoothstep(-1.02, -1.06, y) * on_pant;
            float pant_gold = smoothstep(-0.98, -1.00, y) * smoothstep(-1.04, -1.02, y) * on_pant;

            glare_pad = smoothstep(-2.05, -2.18, z) * smoothstep(-3.60, -3.42, z)
                      * smoothstep(0.08, 0.16, y) * smoothstep(0.42, 0.34, ax) * smoothstep(0.35, 0.65, nrm.y);

            m_navy = clamp(max(max(band_navy, fin_navy), max(max(wt_navy, stab_tip), pant_navy)), 0.0, 1.0);
            m_crim = clamp(max(band_crim, fin_crim), 0.0, 1.0);
            m_gold = clamp(max(max(band_gold, wt_gold), pant_gold), 0.0, 1.0);

            float pz_grid = abs(fract(z / 0.64) - 0.5) * 0.64;
            float px_grid = abs(fract(ax / 0.58) - 0.5) * 0.58;
            float seam_z = 1.0 - smoothstep(0.0025, 0.0025 + fw_z, pz_grid);
            float seam_x = (1.0 - smoothstep(0.0025, 0.0025 + fw_x, px_grid)) * smoothstep(0.75, 0.95, ax);
            float hinge_z = (1.0 - smoothstep(0.004, 0.004 + fw_z, abs(z - (-0.82)))) * on_wing;
            float cowl_z = (1.0 - smoothstep(0.0035, 0.0035 + fw_z, abs(z - (-2.24)))) * on_body;
            seam = clamp(max(max(seam_z * 0.45, seam_x * 0.45), max(hinge_z * 0.85, cowl_z * 0.75)), 0.0, 0.85);
            riv_z = smoothstep(0.018, 0.008, abs(pz_grid - 0.022)) *
                    (1.0 - smoothstep(0.003, 0.006, abs(fract(y * 16.0) - 0.5) / 16.0)) *
                    smoothstep(0.012, 0.004, fw_z);
        }

        paint = mix(paint, navy, m_navy);
        paint = mix(paint, crimson, m_crim);
        paint = mix(paint, gold, m_gold);
        liv_rough = mix(liv_rough, 0.18, max(m_navy, m_crim));
        liv_metal = mix(liv_metal, 0.66, m_gold);
        liv_rough = mix(liv_rough, 0.24, m_gold);

        paint = mix(paint, vec3(0.045, 0.048, 0.054) * ao_base, glare_pad);
        liv_rough = mix(liv_rough, 0.76, glare_pad);

        paint *= (1.0 - seam * 0.30 - riv_z * 0.12);
        liv_rough = clamp(liv_rough + seam * 0.24, 0.10, 0.94);

        if (u_ac_ultra != 0) {
            vec3 dpdx = dFdx(v_world_pos);
            vec3 dpdy = dFdy(v_world_pos);
            float h_panel = -seam * 0.0019 - riv_z * 0.00085 +
                sin(z * 11.5) * cos(ax * 13.0) * 0.00022 * (1.0 - glare_pad);
            float dhdx = dFdx(h_panel);
            float dhdy = dFdy(h_panel);
            vec3 r1 = cross(dpdy, nrm);
            vec3 r2 = cross(nrm, dpdx);
            float det = dot(dpdx, r1);
            if (abs(det) > 1e-8) {
                vec3 surf_grad = sign(det) * (dhdx * r1 + dhdy * r2);
                nrm = normalize(abs(det) * nrm - surf_grad * 1.20);
            }
        }

        base = paint;
        rough = liv_rough;
        metal = liv_metal;
    }

    // F3 Ultra exterior glazing & chrome prop spinner material refinement on C172_Details_CCBY
    float ext_is_glass = 0.0;
    if (u_ac_ultra != 0 && u_is_interior < 0.5 && u_livery < 0.5) {
        bool in_cabin_win = (v_ac_pos.y > 0.06 && v_ac_pos.z > -2.35 && v_ac_pos.z < 0.95 && abs(v_ac_pos.x) < 0.70);
        bool dark_pane = (tex.r < 0.35 && tex.g < 0.35 && tex.b < 0.42 && v_col.r < 0.45);
        if (in_cabin_win && dark_pane) {
            ext_is_glass = 1.0;
            base = vec3(0.025, 0.038, 0.052);
            rough = 0.045;
            metal = 0.12;
        } else if (v_ac_pos.z < -3.32 && length(v_ac_pos.xy) < 0.28) {
            base = mix(base, vec3(0.86, 0.89, 0.93), 0.78);
            rough = 0.055;
            metal = 0.96;
        }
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
        // Low-strength neutral cockpit fill when day/powered; genuine dark cold-and-dark cabin at night when unpowered.
        amb_c *= mix(0.14, 1.0, max(day_t, u_ckpt_lit * 0.72));
        amb_c += vec3(0.075, 0.082, 0.090) * max(day_t, u_ckpt_lit * 0.55);
        float win_fill = max(0.0, nrm.y * 0.55 + nrm.z * 0.45 + 0.35);
        amb_c += vec3(0.16, 0.18, 0.20) * win_fill * day_t;
        amb_c += vec3(0.30, 0.15, 0.065) * max(0.25, dot(nrm, V)) * night_t * u_ckpt_lit;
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
    vec4 ext_ssr = vec4(0.0);
    if (u_ac_ultra != 0 && u_is_interior < 0.5 && u_ext_ssr_enabled != 0) {
        ext_ssr = ssr_trace_exterior(v_world_pos, nrm, V, rough);
        if (ext_ssr.a > 0.0) {
            ibl_env = mix(ibl_env, ext_ssr.rgb, clamp(ext_ssr.a * 0.48, 0.0, 0.48));
        }
    }
    float ckpt_sun_vis = 1.0;
    if (u_is_interior > 0.5) {
        if (u_cockpit_gi_tier == 2) {
            vec3 pt_diff, pt_spec;
            pathtrace_cockpit_f3(v_world_pos, nrm, V, v_ac_pos, rough, u_sun_ac, sun_c, day_t, pt_diff, pt_spec, ckpt_sun_vis);
            amb_c = mix(amb_c, pt_diff * 0.85 + vec3(0.045, 0.050, 0.058) * max(day_t, u_ckpt_lit), 0.72 * max(day_t, 0.25));
            ibl_env = mix(ibl_env, pt_spec, 0.75);
        } else if (u_cockpit_gi_tier == 1) {
            vec3 ss_diff;
            cockpit_ssgi_f2(v_world_pos, nrm, v_ac_pos, u_sun_ac, sun_c, day_t, ss_diff, ckpt_sun_vis);
            amb_c = mix(amb_c, ss_diff * 0.80 + amb_c * 0.45, 0.58 * max(day_t, 0.25));
            vec4 ssr_in = ssr_trace(v_world_pos, nrm, V, rough);
            if (ssr_in.a > 0.0) ibl_env = mix(ibl_env, ssr_in.rgb, clamp(ssr_in.a * 0.65, 0.0, 0.65));
        } else if (u_cockpit_gi_tier == 0) {
            vec3 ss_f1 = cockpit_ss_ambient_f1(v_world_pos, nrm, v_ac_pos, day_t);
            amb_c += ss_f1 * (0.34 * max(day_t, 0.20));
            vec4 ssr_f1 = ssr_trace_fast(v_world_pos, nrm, V, rough);
            if (ssr_f1.a > 0.0) ibl_env = mix(ibl_env, ssr_f1.rgb, clamp(ssr_f1.a * 0.55, 0.0, 0.55));
        }
    }
    vec3 F_ibl = F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(1.0 - ndv, 4.0);
    float pbr_int_ibl = (u_is_interior > 0.5 && u_baked_reflection < 0.5)
        ? mix(0.62, 0.88, smoothstep(0.10, 0.45, metal))
        : 0.34;
    float ibl_w = mix(0.95, pbr_int_ibl * max(day_t, 0.24 + 0.76 * u_ckpt_lit), u_is_interior);

    // Extra glossy Fresnel reflection + procedural windshield crack on exterior cabin glass (never on interior CockpitPropVeil!)
    float is_glass = (u_is_interior < 0.5 && ((u_base_tint.a < 0.94 && u_base_tint.a > 0.25) || ext_is_glass > 0.5)) ? 1.0 : 0.0;
    float glass_fres = is_glass * (0.14 + 0.72 * pow(1.0 - ndv, 3.5));
    float ext_crack = (is_glass > 0.5 && u_dmg_extra.y > 0.02) ? glass_crack_mask(v_uv, u_dmg_extra.y, true) : 0.0;

    float ext_sh = 1.0;
    float ext_cav = 1.0;
    if (u_ac_ultra != 0 && u_is_interior < 0.5) {
        vec2 sh_cav = ac_self_shadow(v_ac_pos, normalize(u_sun_ac), u_livery > 1.5);
        ext_sh = sh_cav.x;
        ext_cav = sh_cav.y;
    }

    vec3 cc_spec = vec3(0.0);
    vec3 cc_ibl = vec3(0.0);
    if (u_ac_ultra != 0 && u_is_interior < 0.5 && (u_livery > 0.5 || ext_is_glass > 0.5)) {
        float cc_rough = (ext_is_glass > 0.5) ? 0.04 : 0.085;
        float cca = cc_rough * cc_rough;
        float cca2 = cca * cca;
        float ccdn = ndh * ndh * (cca2 - 1.0) + 1.0;
        float ccD = cca2 / (3.14159265 * ccdn * ccdn + 1e-5);
        float cck = (cc_rough + 1.0) * (cc_rough + 1.0) * 0.125;
        float ccG = (ndv / (ndv * (1.0 - cck) + cck)) * (max(0.001, ndl) / (max(0.001, ndl) * (1.0 - cck) + cck));
        float F_cc = 0.045 + 0.955 * pow(1.0 - max(0.0, dot(H, V)), 5.0);
        cc_spec = sun_c * clamp((ccD * ccG * F_cc) / (4.0 * ndv * max(0.001, ndl) + 1e-4), 0.0, 8.0) * ndl * ext_sh * 0.65;
        float F_cc_ibl = 0.04 + 0.96 * pow(1.0 - ndv, 5.0);
        vec3 sharp_env = textureLod(u_refl_env, ruv, cc_rough * 3.0).rgb;
        if (ext_ssr.a > 0.0) {
            sharp_env = mix(sharp_env, ext_ssr.rgb, clamp(ext_ssr.a * 0.42, 0.0, 0.42));
        }
        cc_ibl = sharp_env * F_cc_ibl * mix(0.65, 1.15, ext_is_glass) * ext_cav;
    }

    vec3 lit = kD * base * (amb_c * ao * ext_cav + sun_c * (ndl * ao * ext_sh * ckpt_sun_vis)) +
               sun_c * (spec * ndl * 0.80 * ext_sh * ckpt_sun_vis) + cc_spec + cc_ibl +
               ibl_env * (F_ibl * ibl_w * ext_cav + vec3(glass_fres * 0.95)) +
               base * u_emissive_col;
    lit = mix(lit, vec3(0.85, 0.90, 0.95) * (0.35 + 0.65 * day_t), ext_crack * 0.85);
    frag_color = vec4(native_display_color(lit), clamp(alpha + glass_fres * 0.35 + ext_crack * 0.75, 0.0, 1.0));
}
