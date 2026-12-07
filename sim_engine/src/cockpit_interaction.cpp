#include "aircraft_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nsim {

void AircraftAndHud::render_cockpit_interaction(
    int win_w, int win_h, const PlatformWindow &win,
    float sim_time_sec, bool allow_pointer, bool ui_blocks_pointer) {
    if (st_.view_mode != 0 || !last_ckpt_valid_ || last_ckpt_world_m_.empty()) {
        mouse_starter_cranking_ = false;
        cockpit_hotspot_hovered_ = false;
        return;
    }
    const bool rotax = systems_.is_rotax_912();
    const auto pi = ckpt_mesh_.node_index.find(visual_node_name(ckpt_mesh_, "PanelGroup"));
    const bool panel_available = pi != ckpt_mesh_.node_index.end() &&
        static_cast<size_t>(pi->second) < last_ckpt_world_m_.size();
    if (!rotax && !panel_available) {
        mouse_starter_cranking_ = false;
        cockpit_hotspot_hovered_ = false;
        return;
    }

    const float wf = static_cast<float>(win_w);
    const float hf = static_cast<float>(win_h);
    const float ui = std::clamp(std::min(wf, hf) / 1080.0f, 0.75f, 1.4f);
    const Mat4 panel_mvp = panel_available
        ? last_ckpt_vp_ * last_ckpt_root_ * last_ckpt_world_m_[static_cast<size_t>(pi->second)]
        : Mat4::identity();

    auto project_mvp = [&](const Mat4 &mvp, const Vec3 &p, float &sx, float &sy) -> bool {
        const float cx = mvp.m[0] * p.x + mvp.m[4] * p.y + mvp.m[8] * p.z + mvp.m[12];
        const float cy = mvp.m[1] * p.x + mvp.m[5] * p.y + mvp.m[9] * p.z + mvp.m[13];
        const float cw = mvp.m[3] * p.x + mvp.m[7] * p.y + mvp.m[11] * p.z + mvp.m[15];
        if (cw <= 0.05f) return false;
        const float nx = cx / cw, ny = cy / cw;
        if (nx < -1.05f || nx > 1.05f || ny < -1.05f || ny > 1.05f) return false;
        sx = (nx * 0.5f + 0.5f) * wf;
        sy = (0.5f - ny * 0.5f) * hf;
        return true;
    };
    auto project_node = [&](const char *node_name, const Vec3 &off, float &sx, float &sy) -> bool {
        auto it = ckpt_mesh_.node_index.find(visual_node_name(ckpt_mesh_, node_name));
        if (it == ckpt_mesh_.node_index.end() || static_cast<size_t>(it->second) >= last_ckpt_world_m_.size()) {
            // Older standalone Sierra packages predate the separate starter
            // and switch meshes. Keep their cockpit controls usable at the
            // matching panel coordinates while the pack's GLB is rebuilt.
            double x = 0.0, y = 0.0, z = 0.0;
            bool found = true;
            if (std::strcmp(node_name, "MasterStartSwitch") == 0 || std::strcmp(node_name, "BatteryMaster") == 0) {
                x = 1.641; y = -0.359; z = 1.148;
            } else if (std::strcmp(node_name, "IgnitionLeft") == 0) {
                x = 1.645; y = -0.126; z = 1.145;
            } else if (std::strcmp(node_name, "IgnitionRight") == 0) {
                x = 1.645; y = -0.101; z = 1.145;
            } else if (std::strcmp(node_name, "StarterButton") == 0) {
                x = 1.641; y = -0.074; z = 1.148;
            } else if (std::strcmp(node_name, "FuelPumpSwitch") == 0) {
                x = 1.645; y = -0.270; z = 1.145;
            } else if (std::strcmp(node_name, "FlapLever") == 0) {
                x = 1.645; y = -0.309; z = 1.145;
            } else {
                found = false;
            }
            if (!found) return false;
            // build_cockpit.py exports aircraft coordinates around PILOT_EYE
            // and converts them to the simulator's X-right/Y-up/Z-aft frame.
            const Vec3 local{static_cast<float>(y + 0.245), static_cast<float>(z - 1.65),
                             static_cast<float>(x - 2.30)};
            return project_mvp(last_ckpt_vp_ * last_ckpt_root_, local, sx, sy);
        }
        const Mat4 mvp = last_ckpt_vp_ * last_ckpt_root_ * last_ckpt_world_m_[static_cast<size_t>(it->second)];
        return project_mvp(mvp, off, sx, sy);
    };
    auto avn_pt = [](float u, float v) -> Vec3 {
        // Matches export_glb_models.py av_rect = (0.214, 0.482, -0.102, 0.140), v=0 top -> 0.140
        return {0.214f + u * (0.482f - 0.214f), 0.140f - v * (0.140f - (-0.102f)), 0.014f};
    };

    enum class SpotKind { Panel, Node };
    struct Hotspot {
        const char *id;
        SpotKind kind;
        const char *node;
        Vec3 p;
        float r_px;
        std::string tip;
        bool hold_action = false;
    };

    const bool running = systems_.is_engine_running();
    const bool shift = win.key_down(KEY_SHIFT);
    const auto &fs = fdm_.state();
    (void)sim_time_sec;
    static constexpr const char *kMagStr[5] = {"OFF", "R", "L", "BOTH", "START"};
    static constexpr const char *kFuelStr[4] = {"OFF", "LEFT", "BOTH", "RIGHT"};
    static constexpr const char *kXpdrStr[4] = {"OFF", "STBY", "ON", "ALT"};

    char buf[128];
    std::vector<Hotspot> spots;
    spots.reserve(48);
    auto add_p = [&](const char *id, Vec3 p, float r, const char *tip, bool hold = false) {
        spots.push_back({id, SpotKind::Panel, nullptr, p, r * ui, tip, hold});
    };
    auto add_n = [&](const char *id, const char *node, float r, const char *tip, Vec3 off = {0.0f, 0.0f, 0.0f}) {
        spots.push_back({id, SpotKind::Node, node, off, r * ui, tip, false});
    };

    static constexpr int kPanelCbs[10] = {
        nspain::CB_ALT_FIELD, nspain::CB_AVIONICS_BUS_1, nspain::CB_AVIONICS_BUS_2, nspain::CB_FUEL_PUMP, nspain::CB_FLAPS,
        nspain::CB_INST_LIGHTS, nspain::CB_BCN_LIGHT, nspain::CB_LAND_LIGHT, nspain::CB_NAV_LIGHT, nspain::CB_TURN_COORD
    };

    const bool has_avionics_node = ckpt_mesh_.node_index.count("AvionicsStack") > 0;
    auto add_avn = [&](const char *id, float u, float v, float r, const char *tip) {
        if (!rotax) {
            add_p(id, avn_pt(u, v), r, tip);
        } else if (has_avionics_node) {
            add_n(id, "AvionicsStack", r, tip, {0.025f + u * 0.136f, 1.483f - v * 0.210f, 0.0125f});
        }
    };

    if (rotax) {
        add_n("master_start", "MasterStartSwitch", 22.0f, systems_.get_master_battery()
              ? "MASTER ON (Shift click off)" : "MASTER OFF (Click on)");
        if (has_avionics_node && avionics_tex_ != 0) {
            add_avn("avn", 0.50f, 0.042f, 20.0f, systems_.get_avionics_master() ? "AVIONICS MASTER: ON" : "AVIONICS MASTER: OFF");
        }
        add_n("ign_l", "IgnitionLeft", 18.0f, systems_.ignition_circuit_on(true) ? "IGNITION A: ON" : "IGNITION A: OFF");
        add_n("ign_r", "IgnitionRight", 18.0f, systems_.ignition_circuit_on(false) ? "IGNITION B: ON" : "IGNITION B: OFF");
        add_n("starter", "StarterButton", 20.0f, "STARTER (Hold to crank)");
        add_n("pump", "FuelPumpSwitch", 18.0f, systems_.get_fuel_pump_switch() ? "ELECTRIC FUEL PUMP: ON" : "ELECTRIC FUEL PUMP: OFF");
        add_n("fuel_l", "FuelValveLeft", 22.0f, systems_.fuel_valve_open(true) ? "LEFT FUEL VALVE: OPEN" : "LEFT FUEL VALVE: CLOSED");
        add_n("fuel_r", "FuelValveRight", 22.0f, systems_.fuel_valve_open(false) ? "RIGHT FUEL VALVE: OPEN" : "RIGHT FUEL VALVE: CLOSED");
        add_n("choke", "ChokeKnob", 20.0f, systems_.get_choke() ? "CHOKE: ON" : "CHOKE: OFF");
        add_n("throttle", "ThrottleKnob", 24.0f, "THROTTLE (Click increase / Shift decrease)");
        add_n("throttle", "ThrottleKnobLeft", 24.0f, "THROTTLE (Click increase / Shift decrease)");
        add_n("carb_heat", "CarbHeatKnob", 20.0f, systems_.get_carb_heat() > 0.5 ? "CARB HEAT: ON" : "CARB HEAT: OFF");
        add_n("flaps", "FlapLever", 20.0f, "ELECTRIC FLAPS (Click extend / Shift retract)");
        add_n("trim", "TrimWheel", 20.0f, "STABILATOR TRIM (Click up / Shift down)");
        add_n("park_brk", "ParkingBrake", 22.0f, st_.parking_brake ? "PARKING BRAKE: SET" : "PARKING BRAKE: OFF");
    } else {
        // 1. Lower Switch Bar: MAGS, ALT, BAT + 8 Toggles (AVN, PUMP, BCN, LDG, TAXI/INST, NAV, STRB, PITOT/PRIME)
        std::snprintf(buf, sizeof(buf), "IGNITION MAGS: %s  (Click cycle / Hold crank)", kMagStr[std::clamp(systems_.get_magnetos(), 0, 4)]);
        add_p("mags", {-0.422f, -0.136f, 0.018f}, 24.0f, buf, true);
        add_p("alt",  {-0.370f, -0.136f, 0.018f}, 18.0f, systems_.get_master_alternator() ? "ALT MASTER: ON" : "ALT MASTER: OFF");
        add_p("bat",  {-0.354f, -0.136f, 0.018f}, 18.0f, systems_.get_master_battery() ? "BAT MASTER: ON" : "BAT MASTER: OFF");
        add_p("avn",  {-0.312f, -0.136f, 0.018f}, 18.0f, systems_.get_avionics_master() ? "AVIONICS MASTER: ON" : "AVIONICS MASTER: OFF");
        add_p("pump", {-0.280f, -0.136f, 0.018f}, 18.0f, systems_.get_fuel_pump_switch() ? "AUX FUEL PUMP: ON" : "AUX FUEL PUMP: OFF");
        add_p("bcn",  {-0.248f, -0.136f, 0.018f}, 18.0f, systems_.get_light_switch(0) ? "BEACON LIGHT: ON" : "BEACON LIGHT: OFF");
        add_p("ldg",  {-0.216f, -0.136f, 0.018f}, 18.0f, systems_.get_light_switch(1) ? "LANDING LIGHT: ON" : "LANDING LIGHT: OFF");
        add_p("inst", {-0.184f, -0.136f, 0.018f}, 18.0f, systems_.get_light_switch(4) ? "PANEL / TAXI LIGHT: ON" : "PANEL / TAXI LIGHT: OFF");
        add_p("nav",  {-0.152f, -0.136f, 0.018f}, 18.0f, systems_.get_light_switch(2) ? "NAV LIGHTS: ON" : "NAV LIGHTS: OFF");
        add_p("strb", {-0.120f, -0.136f, 0.018f}, 18.0f, systems_.get_light_switch(3) ? "STROBE LIGHTS: ON" : "STROBE LIGHTS: OFF");
        if (!running) {
            std::snprintf(buf, sizeof(buf), "ENGINE PRIMER (%d strokes)  (Click to prime)", systems_.get_primer_strokes());
            add_p("pitot_prime", {-0.088f, -0.136f, 0.018f}, 18.0f, buf);
        } else {
            add_p("pitot_prime", {-0.088f, -0.136f, 0.018f}, 18.0f, systems_.get_pitot_heat_switch() ? "PITOT HEAT: ON" : "PITOT HEAT: OFF");
        }
        if (!rotax) {
            static constexpr const char *kWiperStr[4] = {"OFF (PARKED)", "AUTO (RAIN-SENSING)", "LOW", "HIGH"};
            std::snprintf(buf, sizeof(buf), "WINDSHIELD WIPERS: %s  (Key J)", kWiperStr[std::clamp(st_.wiper_mode, 0, 3)]);
            add_p("wipers", {-0.056f, -0.136f, 0.018f}, 18.0f, buf);
        }

        // 2. 10 Physical 28V Circuit Breakers on Panel (click pulls/resets real CB!)
        static constexpr const char *kCbIds[10] = {"cb0","cb1","cb2","cb3","cb4","cb5","cb6","cb7","cb8","cb9"};
        for (int i = 0; i < 10; ++i) {
            const float bx = 0.236f + (i % 5) * 0.028f;
            const float by = -0.138f - (i / 5) * 0.024f;
            const int cb = kPanelCbs[i];
            std::snprintf(buf, sizeof(buf), "CB %s: %s (Click pull/reset)",
                          nspain::PistonAircraftSystems::get_breaker_name(cb),
                          systems_.is_breaker_pulled(cb) ? "PULLED OUT" : "IN");
            add_p(kCbIds[i], {bx, by, 0.016f}, 14.0f, buf);
        }

        // 3. Movable 3D Engine & Flight Controls (node-tracked at each physical handle/knob!)
        add_n("carb_heat", "CarbHeatKnob", 24.0f, systems_.get_carb_heat() > 0.5 ? "CARB HEAT / ALT AIR: ON" : "CARB HEAT / ALT AIR: OFF", {0.0f, 0.0f, 0.022f});
        std::snprintf(buf, sizeof(buf), "THROTTLE %.0f%% (Click +10%% / Shift -10%%)", st_.throttle * 100.0);
        add_n("throttle", "ThrottleKnob", 28.0f, buf, {0.0f, 0.0f, 0.022f});
        std::snprintf(buf, sizeof(buf), "MIXTURE %.0f%% (Click Rich / Shift Lean)", st_.mixture * 100.0);
        add_n("mixture", "MixtureKnob", 28.0f, buf, {0.0f, 0.0f, 0.022f});
        std::snprintf(buf, sizeof(buf), "FLAPS %.0f deg (Click +10 / Shift -10)", systems_.get_flaps_target_deg());
        add_n("flaps", "FlapLever", 26.0f, buf, {0.0f, 0.0f, 0.052f});
        std::snprintf(buf, sizeof(buf), "ELEVATOR TRIM %+.2f (Click UP / Shift DN)", st_.trim);
        add_n("trim", "TrimWheel", 26.0f, buf, {0.0f, 0.0f, 0.020f});
        add_n("park_brk", "ParkingBrake", 24.0f, st_.parking_brake ? "PARKING BRAKE: SET (Click / X to release)" : "PARKING BRAKE: OFF (Click / Shift+X to set)", {0.0f, 0.0f, 0.008f});
        std::snprintf(buf, sizeof(buf), "FUEL SELECTOR: %s (Click cycle)", kFuelStr[std::clamp(systems_.get_fuel_selector(), 0, 3)]);
        add_n("fuel_sel", "FuelSelector", 28.0f, buf, {0.0f, 0.012f, -0.012f});
        add_n("fuel_shutoff", "FuelShutoff", 24.0f, systems_.get_fuel_shutoff_pulled() ? "FUEL SHUTOFF: PULLED (Click open)" : "FUEL SHUTOFF: OPEN", {0.0f, 0.0f, 0.010f});

        // 4. 3D Gauge Corner Knobs & Davtron M803 QNH sync
        std::snprintf(buf, sizeof(buf), "KOLLSMAN BARO %.0f hPa (Click +1 / Shift -1)", systems_.get_baro_hpa());
        add_p("baro_knob", {-0.043f, 0.025f, 0.022f}, 20.0f, buf);
        std::snprintf(buf, sizeof(buf), "VOR1 OBS %03d deg (Click +10 / Shift -10)", systems_.get_nav_obs_deg(1));
        add_p("obs_knob", {0.071f, 0.025f, 0.022f}, 20.0f, buf);
        std::snprintf(buf, sizeof(buf), "HDG BUG %03d deg (Click +10 / Shift -10)", ((int(std::round(st_.ap_hdg_deg)) % 360) + 360) % 360);
        add_p("hdg_knob", {-0.157f, -0.085f, 0.022f}, 20.0f, buf);
        std::snprintf(buf, sizeof(buf), "DAVTRON M803 (Click match QNH %.0f / Shift STD 1013)", last_air_.qnh_hpa);
        add_p("davtron_qnh", {0.652f, 0.082f, 0.012f}, 24.0f, buf);

        // 5. Center AvionicsStack Live Interactive Displays & Buttons (zero fake buttons!)
    }
    if (!rotax || (has_avionics_node && avionics_tex_ != 0)) {
        static constexpr const char *kAudIds[6] = {"aud0","aud1","aud2","aud3","aud4","aud5"};
        static constexpr const char *kAudNames[6] = {"COM1","COM2","NAV1","MKR","SPKR","ICS"};
        for (int i = 0; i < 6; ++i) {
            const float u = (314.0f + i * 120.0f) / 1024.0f;
            std::snprintf(buf, sizeof(buf), "AUDIO %s: %s (Click toggle)", kAudNames[i],
                          (st_.audio_sel_mask & (1u << i)) ? "ON" : "OFF");
            add_avn(kAudIds[i], u, 195.0f / 1536.0f, 15.0f, buf);
        }
        std::snprintf(buf, sizeof(buf), "COM 1 %.2f/%.2f (Click swap / Shift +25k)", systems_.get_com_active(1), systems_.get_com_standby(1));
        add_avn("com1", 0.18f, 0.29f, 26.0f, buf);
        std::snprintf(buf, sizeof(buf), "NAV 1 %.2f [%s] (Click swap / Shift next VOR)", systems_.get_nav_active(1), systems_.get_nav_ident(1).c_str());
        add_avn("nav1", 0.18f, 0.42f, 26.0f, buf);
        static constexpr const char *kGpsPages[4] = {"MAP", "TAWS TERR", "NRST", "NAV HSI"};
        std::snprintf(buf, sizeof(buf), st_.gps_page == 2 ? "GNS430 RNG: NEXT NRST ROW" : "GNS430 RNG: %d NM (Click out / Shift in)",
                      int(kGpsRangesNm[std::clamp(st_.gps_range_idx, 0, 3)]));
        add_avn("gps_rng",  916.0f / 1024.0f, 378.0f / 1536.0f, 16.0f, buf);
        add_avn("gps_dto",  916.0f / 1024.0f, 446.0f / 1536.0f, 16.0f,
              st_.gps_direct_active ? "GNS430 D-> DIRECT-TO (Click next / CLR cancel)" : "GNS430 D-> DIRECT-TO NEAREST AIRFIELD");
        std::snprintf(buf, sizeof(buf), "GNS430 MENU: %s (Click next page)", kGpsPages[std::clamp(st_.gps_page, 0, 3)]);
        add_avn("gps_menu", 916.0f / 1024.0f, 514.0f / 1536.0f, 16.0f, buf);
        add_avn("gps_clr",  916.0f / 1024.0f, 582.0f / 1536.0f, 16.0f,
              "GNS430 CLR (Click clear D-> / Shift North-Up/Track-Up)");
        add_avn("gps_ent",  916.0f / 1024.0f, 650.0f / 1536.0f, 16.0f,
              st_.ap_nav_source ? "GNS430 ENT / CDI: VLOC (Click -> GPS)" : "GNS430 ENT / CDI: GPS (Click -> VLOC)");
        std::snprintf(buf, sizeof(buf), "COM 2 %.2f/%.2f (Click swap / Shift +50k)", systems_.get_com_active(2), systems_.get_com_standby(2));
        add_avn("com2", 0.32f, 0.61f, 24.0f, buf);
        std::snprintf(buf, sizeof(buf), "NAV 2 %.2f/%.2f (Click swap / Shift +50k)", systems_.get_nav_active(2), systems_.get_nav_standby(2));
        add_avn("nav2", 0.69f, 0.61f, 24.0f, buf);

        // 2-Axis Autopilot Softkeys & Knobs directly on the 3D radio stack!
        add_avn("ap_btn",  0.196f, 0.824f, 16.0f, st_.ap_master ? "AUTOPILOT: ENGAGED (Click disconnect)" : "AUTOPILOT: STANDBY (Click engage)");
        add_avn("ap_hdg",  0.296f, 0.824f, 16.0f, "AP HDG MODE (Click engage HDG)");
        add_avn("ap_nav",  0.395f, 0.824f, 16.0f, st_.ap_nav_source ? "AP NAV MODE: VOR1" : "AP NAV MODE: GPS");
        add_avn("ap_vs",   0.495f, 0.824f, 16.0f, "AP VS MODE (Click hold Vertical Speed)");
        add_avn("ap_arm",  0.595f, 0.824f, 16.0f, st_.ap_alt_arm ? "AP ALT ARM: ARMED" : "AP ALT ARM: OFF (Click arm capture)");
        add_avn("ap_dn",   0.694f, 0.824f, 16.0f, st_.ap_vs_hold ? "AP VS -50 fpm (Shift -100)" : "AP ALT -100 ft");
        add_avn("ap_up",   0.794f, 0.824f, 16.0f, st_.ap_vs_hold ? "AP VS +50 fpm (Shift +100)" : "AP ALT +100 ft");
        add_avn("ap_hdgk", 0.082f, 0.744f, 18.0f, "AP HDG KNOB (Click +10 / Shift -10)");
        add_avn("ap_altk", 0.918f, 0.744f, 18.0f, "AP ALT KNOB (Click +250 / Shift -250)");

        std::snprintf(buf, sizeof(buf), "XPDR MODE: %s (Click cycle)", kXpdrStr[std::clamp(systems_.get_xpdr_mode(), 0, 3)]);
        add_avn("xpdr_m", 0.24f, 0.895f, 20.0f, buf);
        std::snprintf(buf, sizeof(buf), "XPDR %04d (Click 7000 VFR)", systems_.get_xpdr_squawk());
        add_avn("xpdr_c", 0.49f, 0.895f, 22.0f, buf);
        add_avn("xpdr_i", 0.918f, 0.942f, 18.0f, "XPDR IDENT KNOB (Click transmit IDENT)");
        static constexpr const char *kXpIds[8] = {"xp0","xp1","xp2","xp3","xp4","xp5","xp6","xp7"};
        for (int d = 0; d < 8; ++d) {
            std::snprintf(buf, sizeof(buf), "XPDR DIGIT %d (Enter squawk)", d);
            add_avn(kXpIds[d], (98.0f + d * 100.0f) / 1024.0f, 1469.0f / 1536.0f, 13.0f, buf);
        }

    }

    const PixelRect pr = win.presentation_rect(win_w, win_h);
    const float mx = (static_cast<float>(win.mouse_x() - pr.x)) * (wf / std::max(1.0f, static_cast<float>(pr.w)));
    const float my = (static_cast<float>(win.mouse_y() - pr.y)) * (hf / std::max(1.0f, static_cast<float>(pr.h)));
    const bool pointer_active = allow_pointer && !ui_blocks_pointer && !st_.menu_open && !win.mouse_right_down();

    int hover_idx = -1;
    float hover_d2 = 1e9f;
    float hover_sx = 0.0f, hover_sy = 0.0f;

    if (pointer_active) {
        for (size_t i = 0; i < spots.size(); ++i) {
            float sx = 0.0f, sy = 0.0f;
            const bool ok = (spots[i].kind == SpotKind::Panel)
                ? project_mvp(panel_mvp, spots[i].p, sx, sy)
                : project_node(spots[i].node, spots[i].p, sx, sy);
            if (!ok) continue;
            const float dx = mx - sx, dy = my - sy;
            const float d2 = dx * dx + dy * dy;
            if (d2 <= spots[i].r_px * spots[i].r_px && d2 < hover_d2) {
                hover_d2 = d2;
                hover_idx = static_cast<int>(i);
                hover_sx = sx;
                hover_sy = sy;
            }
        }
    }

    cockpit_hotspot_hovered_ = (pointer_active && hover_idx >= 0);

    // Handle continuous starter crank while holding LMB on 3D MAGS key
    const bool starter_hit = hover_idx >= 0 &&
        (rotax ? std::strcmp(spots[hover_idx].id, "starter") == 0
               : std::strcmp(spots[hover_idx].id, "mags") == 0 && systems_.get_magnetos() >= 3);
    if (pointer_active && starter_hit && win.mouse_left_down() && !running) {
        mouse_starter_cranking_ = true;
    } else if (!win.mouse_left_down()) {
        mouse_starter_cranking_ = false;
    }

    // Dispatch real system action on Left Click!
    if (pointer_active && hover_idx >= 0 && win.mouse_left_clicked()) {
        const std::string id = spots[hover_idx].id;
        const bool ap_control = id.rfind("ap_", 0) == 0 || id == "hdg_knob";
        const bool ap_key_ok = !ap_control || sim_time_sec < 0.0 || ap_key_last_s_ < 0.0 ||
                               (sim_time_sec - ap_key_last_s_) >= 0.20;
        if (ap_control && ap_key_ok) ap_key_last_s_ = sim_time_sec;
        static constexpr double kVorFreqs[10] = {113.00, 114.50, 112.30, 115.80, 113.60, 115.90, 112.50, 116.40, 117.20, 112.70};
        if (id == "mags") {
            if (!running && systems_.get_magnetos() == 3) { systems_.set_magnetos(4); mouse_starter_cranking_ = true; }
            else systems_.set_magnetos((systems_.get_magnetos() + 1) % 4);
        } else if (id == "master_start") {
            if (shift) systems_.set_master_battery(false);
            else systems_.set_master_battery(true);
        } else if (id == "ign_l") systems_.set_ignition_circuit(true, !systems_.ignition_circuit_on(true));
        else if (id == "ign_r") systems_.set_ignition_circuit(false, !systems_.ignition_circuit_on(false));
        else if (id == "fuel_l") systems_.set_fuel_valve(true, !systems_.fuel_valve_open(true));
        else if (id == "fuel_r") systems_.set_fuel_valve(false, !systems_.fuel_valve_open(false));
        else if (id == "choke") systems_.set_choke(!systems_.get_choke());
        else if (id == "alt") systems_.set_master_alternator(!systems_.get_master_alternator());
        else if (id == "bat") systems_.set_master_battery(!systems_.get_master_battery());
        else if (id == "avn") systems_.set_avionics_master(!systems_.get_avionics_master());
        else if (id == "pump") systems_.set_fuel_pump_switch(!systems_.get_fuel_pump_switch());
        else if (id == "bcn") systems_.set_light_switch(0, !systems_.get_light_switch(0));
        else if (id == "ldg") systems_.set_light_switch(1, !systems_.get_light_switch(1));
        else if (id == "inst") systems_.set_light_switch(4, !systems_.get_light_switch(4));
        else if (id == "nav") systems_.set_light_switch(2, !systems_.get_light_switch(2));
        else if (id == "strb") systems_.set_light_switch(3, !systems_.get_light_switch(3));
        else if (id == "pitot_prime") {
            if (!running) systems_.actuate_primer();
            else systems_.set_pitot_heat_switch(!systems_.get_pitot_heat_switch());
        } else if (id == "wipers" && !rotax) {
            st_.wiper_mode = (st_.wiper_mode + 1) % 4;
        } else if (id.size() == 3 && id[0] == 'c' && id[1] == 'b') {
            systems_.toggle_breaker(kPanelCbs[id[2] - '0']);
        } else if (id == "carb_heat") systems_.set_carb_heat(systems_.get_carb_heat() > 0.5 ? 0.0 : 1.0);
        else if (id == "throttle") {
            if (!running && !shift && st_.throttle < 0.08) st_.throttle = 0.12;
            else st_.throttle = std::clamp(st_.throttle + (shift ? -0.10 : 0.10), 0.0, 1.0);
            throttle_hw_active_ = false;
        } else if (id == "mixture") {
            if (!running && !shift) st_.mixture = 1.0;
            else st_.mixture = std::clamp(st_.mixture + (shift ? -0.15 : 0.15), 0.0, 1.0);
            mixture_hw_active_ = false;
        } else if (id == "flaps") {
            const double f = systems_.get_flaps_target_deg();
            if (rotax) {
                systems_.set_flaps_target_deg(f + (shift ? -5.0 : 5.0));
            } else {
                systems_.set_flaps_target_deg(shift ? std::max(0.0, f - 10.0) : ((f >= 29.0) ? 0.0 : f + 10.0));
            }
        } else if (id == "trim") st_.trim = std::clamp(st_.trim + (shift ? -0.06 : 0.06), -0.55, 0.55);
        else if (id == "park_brk") set_parking_brake(!st_.parking_brake);
        else if (id == "fuel_sel") systems_.cycle_fuel_selector();
        else if (id == "fuel_shutoff") systems_.set_fuel_shutoff_pulled(!systems_.get_fuel_shutoff_pulled());
        else if (id == "baro_knob") systems_.set_baro_hpa(systems_.get_baro_hpa() + (shift ? -1.0 : 1.0));
        else if (id == "davtron_qnh") systems_.set_baro_hpa(shift ? 1013.25 : last_air_.qnh_hpa);
        else if (id == "obs_knob") systems_.set_nav_obs_deg(1, systems_.get_nav_obs_deg(1) + (shift ? -10 : 10));
        else if ((id == "hdg_knob" || id == "ap_hdgk") && ap_key_ok)
            st_.ap_hdg_deg = std::fmod(st_.ap_hdg_deg + (shift ? 355.0 : 5.0), 360.0);
        else if (id.size() == 4 && id.compare(0, 3, "aud") == 0) {
            const int bit = id[3] - '0';
            if (bit >= 0 && bit < 6) st_.audio_sel_mask ^= static_cast<uint8_t>(1u << bit);
        } else if (id == "com1") { if (shift) systems_.step_com_standby(1, 0.025); else systems_.swap_com(1); }
        else if (id == "nav1") {
            if (shift) { vor_cycle_idx_ = (vor_cycle_idx_ + 1) % 10; systems_.tune_nav_standby(1, kVorFreqs[vor_cycle_idx_]); }
            else systems_.swap_nav(1);
        } else if (id == "gps_rng") {
            if (st_.gps_page == 2) st_.gps_nrst_cursor = (st_.gps_nrst_cursor + (shift ? 4 : 1)) % 5;
            else st_.gps_range_idx = (st_.gps_range_idx + (shift ? 3 : 1)) % 4;
        } else if (id == "gps_dto") {
            if (pack_ && !pack_->airports().empty()) {
                std::vector<std::pair<double, const AirportInfo *>> aps;
                aps.reserve(pack_->airports().size());
                for (const auto &ap : pack_->airports()) {
                    aps.push_back({nspain::haversine_m(st_.lat_deg, st_.lon_deg, ap.lat, ap.lon), &ap});
                }
                std::sort(aps.begin(), aps.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
                const int n_cand = std::min<int>(5, static_cast<int>(aps.size()));
                const int idx = (st_.gps_page == 2)
                    ? ((st_.gps_nrst_cursor % n_cand + n_cand) % n_cand)
                    : (st_.gps_direct_active ? ((st_.gps_nrst_cursor + 1) % n_cand) : 0);
                st_.gps_nrst_cursor = idx;
                const AirportInfo *ap = aps[static_cast<size_t>(idx)].second;
                st_.gps_direct_active = true;
                st_.gps_direct_lat = ap->lat;
                st_.gps_direct_lon = ap->lon;
                st_.gps_direct_label = ap->id;
                st_.ap_nav_source = 0;
                st_.ap_nav_valid = true;
                if (st_.gps_page == 2) st_.gps_page = 0;
            }
        } else if (id == "gps_menu") {
            st_.gps_page = (st_.gps_page + 1) % 4;
        } else if (id == "gps_clr") {
            if (shift) st_.gps_north_up = !st_.gps_north_up;
            else if (st_.gps_direct_active) { st_.gps_direct_active = false; st_.gps_direct_label.clear(); }
            else st_.gps_page = 0;
        } else if (id == "gps_ent") {
            if (st_.gps_page == 2 && pack_ && !pack_->airports().empty()) {
                std::vector<std::pair<double, const AirportInfo *>> aps;
                aps.reserve(pack_->airports().size());
                for (const auto &ap : pack_->airports()) {
                    aps.push_back({nspain::haversine_m(st_.lat_deg, st_.lon_deg, ap.lat, ap.lon), &ap});
                }
                std::sort(aps.begin(), aps.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
                const int n_cand = std::min<int>(5, static_cast<int>(aps.size()));
                const int idx = (st_.gps_nrst_cursor % n_cand + n_cand) % n_cand;
                systems_.tune_com_standby(1, aps[static_cast<size_t>(idx)].second->freq_mhz);
                systems_.swap_com(1);
            } else {
                st_.ap_nav_source = (st_.ap_nav_source + 1) % 2;
            }
        } else if (id == "com2") { if (shift) systems_.step_com_standby(2, 0.05); else systems_.swap_com(2); }
        else if (id == "nav2") { if (shift) systems_.step_nav_standby(2, 0.05); else systems_.swap_nav(2); }
        else if (id == "ap_btn" && !fs.on_ground && ap_key_ok) {
            st_.ap_master = !st_.ap_master;
            st_.ap_disconnect_warn_s = 0.0f;
            if (st_.ap_master) {
                st_.ap_rol_bank_deg = std::clamp(st_.roll_deg, -22.0, 22.0);
                st_.ap_hdg_deg = std::round(st_.heading_deg);
                if (!st_.ap_vs_hold) st_.ap_alt_ft = std::round(st_.ind_alt_ft / 100.0) * 100.0;
            }
        } else if (id == "ap_hdg" && ap_key_ok) { st_.ap_hdg_hold = true; st_.ap_nav_hold = false; if (!fs.on_ground) st_.ap_master = true; }
        else if (id == "ap_nav" && ap_key_ok) { st_.ap_nav_hold = true; st_.ap_hdg_hold = false; if (!fs.on_ground) st_.ap_master = true; }
        else if (id == "ap_vs" && ap_key_ok) {
            st_.ap_vs_hold = true; st_.ap_alt_hold = false;
            st_.ap_vs_fpm = std::clamp(std::round((st_.vsi_mps * 196.85) / 100.0) * 100.0, -1500.0, 1200.0);
            if (!fs.on_ground) st_.ap_master = true;
        } else if (id == "ap_arm" && ap_key_ok) st_.ap_alt_arm = !st_.ap_alt_arm;
        else if (id == "ap_dn" && ap_key_ok) {
            const double step = shift ? 100.0 : 50.0;
            if (st_.ap_vs_hold) st_.ap_vs_fpm = std::max(-1500.0, st_.ap_vs_fpm - step);
            else st_.ap_alt_ft = std::max(1000.0, st_.ap_alt_ft - step);
        } else if (id == "ap_up" && ap_key_ok) {
            const double step = shift ? 100.0 : 50.0;
            if (st_.ap_vs_hold) st_.ap_vs_fpm = std::min(1200.0, st_.ap_vs_fpm + step);
            else st_.ap_alt_ft = std::min(14500.0, st_.ap_alt_ft + step);
        } else if (id == "ap_altk" && ap_key_ok)
            st_.ap_alt_ft = std::clamp(st_.ap_alt_ft + (shift ? -250.0 : 250.0), 1000.0, 14500.0);
        else if (id == "xpdr_m") systems_.cycle_xpdr_mode();
        else if (id == "xpdr_c") { systems_.set_xpdr_vfr_7000(); xpdr_edit_pos_ = 0; }
        else if (id == "xpdr_i") systems_.trigger_xpdr_ident();
        else if (id.size() == 3 && id[0] == 'x' && id[1] == 'p' && id[2] >= '0' && id[2] <= '7') {
            if (systems_.is_avionics_bus_powered(1)) {
                static constexpr int kMul[4] = {1000, 100, 10, 1};
                const int d = id[2] - '0';
                const int sq = systems_.get_xpdr_squawk();
                const int m = kMul[xpdr_edit_pos_ & 3];
                const int cur_d = (sq / m) % 10;
                systems_.set_xpdr_squawk(sq + (d - cur_d) * m);
                xpdr_edit_pos_ = (xpdr_edit_pos_ + 1) & 3;
            }
        }
    }

    // Draw clean 3D-tracked hover highlight & tooltip only when pointing at a 3D cockpit control.
    if (hover_idx < 0) return;
    hud_verts_.clear();

    const float r = spots[hover_idx].r_px;
    hud_rect(hover_sx - r, hover_sy - r, 2.0f * r, 2.0f * r, 0.30f, 0.88f, 0.96f, 0.18f);
    hud_border(hover_sx - r, hover_sy - r, 2.0f * r, 2.0f * r, 2.0f * ui, 0.42f, 0.94f, 1.0f, 0.95f);
    const std::string &tip = spots[hover_idx].tip;
    const float tw = std::max(180.0f * ui, static_cast<float>(tip.size()) * 9.2f * ui + 22.0f * ui);
    const float th = 30.0f * ui;
    const float tx = std::clamp(hover_sx - tw * 0.5f, 14.0f * ui, wf - tw - 14.0f * ui);
    const float ty = std::clamp(hover_sy - r - th - 8.0f * ui, 14.0f * ui, hf - th - 14.0f * ui);
    hud_rect(tx, ty, tw, th, 0.04f, 0.07f, 0.10f, 0.90f);
    hud_border(tx, ty, tw, th, 1.5f * ui, 0.35f, 0.88f, 0.95f, 0.92f);
    hud_text(tx + 10.0f * ui, ty + 6.0f * ui, 15.0f * ui, tip.c_str(), 0.90f, 0.97f, 1.0f, 1.0f);

    glViewport(0, 0, win_w, win_h);
    flush_hud(wf, hf);
}


} // namespace nsim
