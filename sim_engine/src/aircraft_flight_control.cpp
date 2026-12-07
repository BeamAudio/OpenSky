#include "aircraft_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nsim {

namespace {
double dewpoint_from_temperature_rh(double temp_c, double relative_humidity) {
    constexpr double a = 17.625, b = 243.04;
    const double rh = std::clamp(relative_humidity, 0.01, 1.0);
    const double gamma = std::log(rh) + a * temp_c / (b + temp_c);
    return b * gamma / (a - gamma);
}

} // namespace

FlightAssistOut compute_flight_and_taxi_assist(
    double roll_cmd, double pitch_cmd, double manual_rudder,
    bool manual_rudder_active, double taxi_hold_hdg_deg,
    const nspain::FlightState &fs
) {
    FlightAssistOut out{};
    const auto expo = [](double x, double linear, double dz) {
        const double ax = std::abs(x);
        if (ax <= dz) return 0.0;
        const double u = std::copysign((ax - dz) / (1.0 - dz), x);
        return u * (linear + (1.0 - linear) * u * u);
    };
    const double roll_u = expo(std::clamp(roll_cmd, -1.0, 1.0), 0.45, 0.04);
    const double pitch_u = expo(std::clamp(pitch_cmd, -1.0, 1.0), 0.68, 0.04);

    if (fs.on_ground) {
        const double steer = manual_rudder_active ? std::clamp(manual_rudder, -1.0, 1.0) : roll_u;
        const double spd = std::max(0.0, fs.ground_speed_mps);
        // Speed-sensitive yaw rate: agile tight apron turns at taxi speed, calm authority at takeoff speed.
        const double high_spd = std::clamp((spd - 8.0) / 18.0, 0.0, 1.0);
        const double max_yaw_rps = std::lerp(0.42, 0.11, high_spd);
        if (std::abs(steer) <= 0.05 && !manual_rudder_active && spd > 0.6) {
            // Active heading-hold counters C172S P-factor and crosswind weathervaning automatically.
            const double hdg_err = std::remainder(taxi_hold_hdg_deg - fs.heading_deg, 360.0);
            out.rudder = std::clamp(hdg_err * 0.075 - fs.r_rps * 1.15, -0.85, 0.85);
            out.holding_heading = true;
        } else {
            const double target_r = steer * max_yaw_rps;
            out.rudder = std::clamp((target_r - fs.r_rps) * 2.1 + steer * 0.48, -0.95, 0.95);
            // Gentle differential toe-brake assist only while creeping slowly; higher-speed
            // differential grabs tip light aircraft onto their outside wheel.
            if (spd < 4.0 && std::abs(steer) > 0.45) {
                const double diff_brk = std::clamp((std::abs(steer) - 0.45) / 0.55, 0.0, 1.0) * 0.24;
                if (steer < 0.0) out.brake_left_add = diff_brk;
                else out.brake_right_add = diff_brk;
            }
        }
        // Keep wings level in crosswind on ground; pitch-damped rotation lifts off cleanly at 55 kt without zoom-stalling.
        out.aileron = std::clamp(-fs.roll_deg * 0.05 + roll_u * 0.18, -0.40, 0.40);
        if (pitch_u > 0.0) {
            const double rot_pitch = std::min(11.0, 3.5 + pitch_u * 13.0);
            const double rot_ff = std::clamp((rot_pitch - 3.0) * 0.045, 0.0, 0.36);
            out.elevator = std::clamp(rot_ff + (rot_pitch - fs.pitch_deg) * 0.095 - fs.q_rps * 0.90, -0.15, 0.70);
        } else {
            out.elevator = std::clamp(pitch_u * 0.65, -0.65, 0.0);
        }
        return out;
    }

    out.target_bank_deg = roll_u * 30.0;
    const double turn_pitch_comp = std::min(2.4, std::abs(fs.roll_deg) * 0.065);
    const double vsi_hold_pitch = std::clamp(1.6 + turn_pitch_comp - fs.vsi_mps * 1.45, -6.0, 9.5);
    const double direct_pitch = 1.6 + turn_pitch_comp + pitch_u * (pitch_u >= 0.0 ? 11.8 : 11.5);
    const double blend_t = std::clamp(std::abs(pitch_u) / 0.035, 0.0, 1.0);
    const double smooth_w = blend_t * blend_t * (3.0 - 2.0 * blend_t);
    out.target_pitch_deg = std::lerp(vsi_hold_pitch, direct_pitch, smooth_w);
    const double stall_onset_kt = (fs.cl > 1.25) ? 45.0 : 50.0;
    const double stall_guard = std::max(
        std::clamp((stall_onset_kt - fs.ias_kt) / 10.0, 0.0, 1.0),
        std::clamp((fs.alpha_deg - 13.5) / 3.5, 0.0, 1.0));
    out.target_pitch_deg = std::min(out.target_pitch_deg, 13.5 - stall_guard * 12.0);
    if (fs.ias_kt > 136.0) {
        const double overspd = std::clamp((fs.ias_kt - 136.0) / 18.0, 0.0, 1.0);
        out.target_pitch_deg = std::max(out.target_pitch_deg, overspd * 5.5);
    }

    const double q_scale = std::clamp(92.0 / std::max(46.0, fs.ias_kt), 0.65, 1.45);
    // Static-stability elevator feedforward prevents 3-5 deg nose-down droop right after liftoff or in flare.
    const double pitch_ff = std::clamp((out.target_pitch_deg - 1.5) * 0.022, -0.20, 0.28);
    out.aileron = std::clamp(((out.target_bank_deg - fs.roll_deg) * 0.044 - fs.p_rps * 0.72) * q_scale, -0.85, 0.85);
    out.elevator = std::clamp(pitch_ff + ((out.target_pitch_deg - fs.pitch_deg) * 0.088 - fs.q_rps * 0.92) * q_scale, -0.85, 0.88);
    out.rudder = manual_rudder_active
        ? std::clamp(manual_rudder, -1.0, 1.0)
        : std::clamp(out.aileron * 0.38 - fs.beta_deg * 0.050 - fs.r_rps * 0.36, -0.55, 0.55);
    return out;
}

FlightAssistOut compute_trim_hold_assist(
    double target_bank_deg, double target_pitch_deg,
    double manual_rudder, bool manual_rudder_active,
    const nspain::FlightState &fs
) {
    FlightAssistOut out{};
    out.target_bank_deg = std::clamp(target_bank_deg, -25.0, 25.0);
    out.target_pitch_deg = std::clamp(target_pitch_deg, -6.0, 14.0);
    const double q_scale = std::clamp(92.0 / std::max(50.0, fs.ias_kt), 0.65, 1.45);
    const double pitch_ff = std::clamp((out.target_pitch_deg - 1.5) * 0.022, -0.20, 0.28);
    out.aileron = std::clamp((out.target_bank_deg - fs.roll_deg) * 0.044 * q_scale - fs.p_rps * 0.72, -0.70, 0.70);
    out.elevator = std::clamp(pitch_ff + ((out.target_pitch_deg - fs.pitch_deg) * 0.088 - fs.q_rps * 0.92) * q_scale, -0.70, 0.70);
    out.rudder = manual_rudder_active
        ? std::clamp(manual_rudder, -1.0, 1.0)
        : std::clamp(out.aileron * 0.38 - fs.beta_deg * 0.050 - fs.r_rps * 0.36, -0.55, 0.55);
    return out;
}

void AircraftAndHud::apply_autopilot(
    const nspain::FlightState &fs_cur, double dt, double &eff_roll, double &eff_pitch,
    double &ap_ail_out, double &ap_elv_out, double &ap_rud_out) {
    if (st_.ap_disconnect_warn_s > 0.0f) {
        st_.ap_disconnect_warn_s = std::max(0.0f, st_.ap_disconnect_warn_s - static_cast<float>(dt));
    }
    const bool elec_ok = systems_.is_avionics_bus_powered(1) &&
                         systems_.is_circuit_powered(nspain::CB_TURN_COORD);
    const bool gyro_ok = ai_gyro_spool_ > 0.70f;
    const bool env_ok = !fs_cur.on_ground && !st_.slew_fast &&
                        fs_cur.ias_kt >= 52.0 && fs_cur.ias_kt <= 160.0 &&
                        std::abs(fs_cur.roll_deg) <= 45.0 && std::abs(fs_cur.pitch_deg) <= 26.0;
    const bool manual_override = (std::abs(eff_roll) > 0.35 || std::abs(eff_pitch) > 0.35);

    const auto release_ap_commands = [&]() {
        st_.ap_trim_annunc = 0;
        ap_cmd_bank_deg_ = std::clamp(fs_cur.roll_deg, -22.0, 22.0);
        ap_cmd_ail_ = ap_cmd_elv_ = ap_cmd_rud_ = 0.0;
        ap_cmd_vsi_fpm_ = fs_cur.vsi_mps * 196.85;
        ap_cmd_pitch_deg_ = std::clamp(fs_cur.pitch_deg, -11.0, 12.5);
    };
    if (!st_.ap_master) {
        release_ap_commands();
        return;
    }
    if (!elec_ok || !gyro_ok || !env_ok || manual_override) {
        st_.ap_master = false;
        st_.ap_disconnect_warn_s = 3.5f;
        release_ap_commands();
        return;
    }

    // 1. Lateral axis: NAV (GPS Route or VOR1 OBS/CDI), HDG Bug, or ROL Hold
    double tgt_bank = st_.ap_rol_bank_deg;
    if (st_.ap_nav_hold) {
        if (st_.ap_nav_source == 1 && systems_.get_nav_to_from(1) != 0) {
            const double obs = static_cast<double>(systems_.get_nav_obs_deg(1));
            const double cdi = systems_.get_nav_cdi(1);
            const double intercept = obs + std::clamp(cdi * 38.0, -45.0, 45.0);
            const double err = std::remainder(intercept - fs_cur.heading_deg, 360.0);
            tgt_bank = std::clamp(err * 1.15, -22.0, 22.0);
        } else if (st_.ap_nav_source == 0 && st_.ap_nav_valid) {
            const double err = std::remainder(st_.ap_nav_brg_deg - fs_cur.heading_deg, 360.0);
            tgt_bank = std::clamp(err * 1.15, -22.0, 22.0);
        } else if (st_.ap_hdg_hold) {
            const double err = std::remainder(st_.ap_hdg_deg - fs_cur.heading_deg, 360.0);
            tgt_bank = std::clamp(err * 1.15, -22.0, 22.0);
        }
    } else if (st_.ap_hdg_hold) {
        const double err = std::remainder(st_.ap_hdg_deg - fs_cur.heading_deg, 360.0);
        tgt_bank = std::clamp(err * 1.15, -22.0, 22.0);
    }

    ap_cmd_bank_deg_ += std::clamp(tgt_bank - ap_cmd_bank_deg_, -7.0 * dt, 7.0 * dt);
    const double q_scale = std::clamp(92.0 / std::max(50.0, fs_cur.ias_kt), 0.65, 1.45);
    const double bank_err = ap_cmd_bank_deg_ - fs_cur.roll_deg;
    const double p_cmd = std::clamp(bank_err * 0.045, -0.35, 0.35);
    const double raw_ail = std::clamp(((p_cmd - fs_cur.p_rps) * 0.72 + bank_err * 0.024) * q_scale, -0.60, 0.60);
    const double raw_rud = std::clamp(raw_ail * 0.38 - fs_cur.beta_deg * 0.055 - fs_cur.r_rps * 0.38, -0.55, 0.55);
    // Rate-limit the solved commands: a new heading/altitude bug eases the surfaces in.
    ap_ail_out = approach_bounded(ap_cmd_ail_, raw_ail, 1.0 * dt);
    ap_rud_out = approach_bounded(ap_cmd_rud_, raw_rud, 0.9 * dt);
    ap_cmd_ail_ = ap_ail_out;
    ap_cmd_rud_ = ap_rud_out;

    // 2. Vertical axis: ALT ARM capture, Kollsman Baro ALT hold, VS hold, or PIT hold
    const double alt_true_ft = fs_cur.alt_msl_m * 3.28084;
    const double cur_ind_ft = alt_true_ft + (systems_.get_baro_hpa() - last_air_.qnh_hpa) * 27.3;
    st_.ind_alt_ft = cur_ind_ft;

    const double cur_vsi_fpm = fs_cur.vsi_mps * 196.85;
    const double alt_err_ft = st_.ap_alt_ft - cur_ind_ft;
    if (st_.ap_vs_hold && st_.ap_alt_arm) {
        const double cap_band = std::clamp(std::abs(cur_vsi_fpm) * 0.12, 45.0, 160.0);
        if (std::abs(alt_err_ft) <= cap_band && (alt_err_ft * st_.ap_vs_fpm >= -50.0)) {
            st_.ap_alt_hold = true;
            st_.ap_vs_hold = false;
            st_.ap_alt_arm = false;
        }
    }

    double tgt_vsi_fpm = cur_vsi_fpm;
    if (st_.ap_alt_hold) {
        tgt_vsi_fpm = std::clamp(alt_err_ft * 2.2, -800.0, 720.0);
    } else if (st_.ap_vs_hold) {
        tgt_vsi_fpm = std::clamp(st_.ap_vs_fpm, -1500.0, 1200.0);
    } else {
        tgt_vsi_fpm = std::clamp(cur_vsi_fpm, -900.0, 800.0);
    }

    if (fs_cur.ias_kt < 66.0 && tgt_vsi_fpm > 0.0) {
        const double fade = std::clamp((fs_cur.ias_kt - 56.0) / 10.0, 0.0, 1.0);
        tgt_vsi_fpm = std::lerp(-220.0, tgt_vsi_fpm, fade);
    }
    // Smooth the vertical speed request before it becomes a pitch target.
    tgt_vsi_fpm = approach_bounded(ap_cmd_vsi_fpm_, tgt_vsi_fpm, 180.0 * dt);
    ap_cmd_vsi_fpm_ = tgt_vsi_fpm;

    const double tgt_vsi_mps = tgt_vsi_fpm / 196.85;
    const double vsi_err_mps = tgt_vsi_mps - fs_cur.vsi_mps;
    const double turn_comp = std::min(2.4, std::abs(fs_cur.roll_deg) * 0.065);
    const double raw_pitch = std::clamp(2.2 + turn_comp + tgt_vsi_mps * 1.8 + vsi_err_mps * 1.0, -11.0, 12.5);
    // A second rate limiter on the pitch *target* removes the derivative kick a
    // VS bug step otherwise delivers to the elevator in a single frame.
    ap_cmd_pitch_deg_ = approach_bounded(ap_cmd_pitch_deg_, raw_pitch, 2.5 * dt);
    const double tgt_pitch_deg = ap_cmd_pitch_deg_;
    const double pitch_ff = std::clamp((tgt_pitch_deg - 1.5) * 0.022, -0.20, 0.28);
    const double raw_elv = std::clamp(pitch_ff + ((tgt_pitch_deg - fs_cur.pitch_deg) * 0.088 - fs_cur.q_rps * 0.92) * q_scale, -0.68, 0.68);
    ap_elv_out = approach_bounded(ap_cmd_elv_, raw_elv, 0.9 * dt);
    ap_cmd_elv_ = ap_elv_out;

    // Electric trim servo: hysteresis prevents chatter and a slower rate stops
    // the previously unrate-limited fast path into JSBSim's elevator trim.
    const double trim_threshold = st_.ap_trim_annunc != 0 ? 0.035 : 0.09;
    if (ap_elv_out > trim_threshold) {
        st_.ap_trim_annunc = +1;
        st_.trim = std::clamp(st_.trim + dt * 0.03, -0.55, 0.55);
    } else if (ap_elv_out < -trim_threshold) {
        st_.ap_trim_annunc = -1;
        st_.trim = std::clamp(st_.trim - dt * 0.03, -0.55, 0.55);
    } else {
        st_.ap_trim_annunc = 0;
    }
}

void AircraftAndHud::step_autonomous_assist(double dt, double roll_cmd, double pitch_cmd, double throttle_tgt, double brake_cmd,
                                            const AtmosphereState &atmo, const RegionalAtmosphere &reg_atmo, double sim_time_sec) {
    const nspain::FlightState &fs = fdm_.state();
    if (!taxi_hold_valid_) { taxi_hold_hdg_deg_ = fs.heading_deg; taxi_hold_valid_ = true; }
    double eff_roll = std::clamp(roll_cmd, -1.0, 1.0);
    double eff_pitch = std::clamp(pitch_cmd, -1.0, 1.0);
    double ap_ail = 0.0, ap_elv = 0.0, ap_rud = 0.0;
    apply_autopilot(fs, dt, eff_roll, eff_pitch, ap_ail, ap_elv, ap_rud);
    double ail_tgt = 0.0, elv_tgt = 0.0, rud_tgt = 0.0, brk_l = 0.0, brk_r = 0.0;
    if (st_.ap_master) {
        ail_tgt = ap_ail;
        elv_tgt = ap_elv;
        rud_tgt = ap_rud;
    } else {
        const FlightAssistOut assist = compute_flight_and_taxi_assist(
            eff_roll, eff_pitch, 0.0, false, taxi_hold_hdg_deg_, fs);
        if (fs.on_ground && !assist.holding_heading) taxi_hold_hdg_deg_ = fs.heading_deg;
        ail_tgt = assist.aileron;
        elv_tgt = assist.elevator;
        rud_tgt = assist.rudder;
        const bool no_diff_brk = systems_.is_rotax_912();
        brk_l = no_diff_brk ? 0.0 : assist.brake_left_add;
        brk_r = no_diff_brk ? 0.0 : assist.brake_right_add;
        if (!fs.on_ground && std::abs(pitch_cmd) < 0.14)
            st_.trim = std::clamp(st_.trim + assist.elevator * dt * 0.14, -0.55, 0.55);
    }
    st_.aileron  += (ail_tgt - st_.aileron)  * std::min(1.0, dt * 11.0);
    st_.elevator += (elv_tgt - st_.elevator) * std::min(1.0, dt * 11.0);
    st_.rudder   += (rud_tgt - st_.rudder)   * std::min(1.0, dt * 12.0);
    st_.throttle += (std::clamp(throttle_tgt, 0.0, 1.0) - st_.throttle) * std::min(1.0, dt * 3.5);

    advance_aircraft(dt, atmo, reg_atmo, sim_time_sec, st_.rudder,
                     std::clamp(brake_cmd + brk_l, 0.0, 1.0),
                     std::clamp(brake_cmd + brk_r, 0.0, 1.0));
}

void AircraftAndHud::poll_yoke() {
    nspain::YokeConfig ycfg{};
    ycfg.deadzone = static_cast<double>(graphics_settings_.yoke_deadzone_pct) * 0.01;
    ycfg.curve = static_cast<double>(graphics_settings_.yoke_curve_pct) * 0.01;
    ycfg.invert_roll = graphics_settings_.yoke_invert_roll;
    ycfg.invert_pitch = graphics_settings_.yoke_invert_pitch;
    ycfg.invert_throttle = graphics_settings_.yoke_invert_throttle;
    ycfg.direct_control = graphics_settings_.yoke_direct;
    yoke_.poll(ycfg);
}

void AircraftAndHud::poll_saitek_panels(double sim_time_sec) {
    std::vector<nspain::SaitekEvent> events;
    saitek_panels_.poll(events);
    auto set_light = [&](int idx, bool on) { systems_.set_light_switch(idx, on); };
    // Multi Panel tuning knob follows the currently selected AP mode.
    auto tune_multi = [&](int delta) {
        switch (saitek_multi_mode_) {
            case nspain::MODE_ALT:
                st_.ap_alt_ft = std::clamp(st_.ap_alt_ft + delta * 100.0, 1000.0, 14500.0);
                break;
            case nspain::MODE_VS:
                st_.ap_vs_fpm = std::clamp(st_.ap_vs_fpm + delta * 100.0, -1500.0, 1200.0);
                break;
            case nspain::MODE_HDG:
                st_.ap_hdg_deg = std::fmod(st_.ap_hdg_deg + delta + 360.0, 360.0);
                break;
            case nspain::MODE_CRS:
                systems_.set_nav_obs_deg(1, systems_.get_nav_obs_deg(1) + delta);
                break;
            case nspain::MODE_IAS:
                saitek_target_ias_kt_ = std::clamp(saitek_target_ias_kt_ + delta * 1.0, 50.0, 160.0);
                break;
            default: break;
        }
    };
    auto tune = [&](int mode, int delta, bool fine) {
        const double step = fine ? 0.05 : 1.0;
        switch (mode) {
            // PistonAircraftSystems uses 1-based COM/NAV slots (idx=1 -> first,
            // idx=2 -> second); idx=0 would alias the first slot.
            case nspain::MODE_TOP_COM1: systems_.step_com_standby(1, delta * step); break;
            case nspain::MODE_TOP_COM2: systems_.step_com_standby(2, delta * step); break;
            case nspain::MODE_TOP_NAV1: systems_.step_nav_standby(1, delta * step); break;
            case nspain::MODE_TOP_NAV2: systems_.step_nav_standby(2, delta * step); break;
            case nspain::MODE_BOTTOM_COM1: systems_.step_com_standby(1, delta * step); break;
            case nspain::MODE_BOTTOM_COM2: systems_.step_com_standby(2, delta * step); break;
            case nspain::MODE_BOTTOM_NAV1: systems_.step_nav_standby(1, delta * step); break;
            case nspain::MODE_BOTTOM_NAV2: systems_.step_nav_standby(2, delta * step); break;
            default: break;
        }
    };
    for (const auto &e : events) {
        if (e.kind == nspain::SaitekEventKind::Switch) {
            switch (e.code) {
                case nspain::SW_MASTER_BAT: systems_.set_master_battery(e.press); break;
                case nspain::SW_MASTER_ALT: systems_.set_master_alternator(e.press); break;
                case nspain::SW_AVIONICS: systems_.set_avionics_master(e.press); break;
                case nspain::SW_FUEL_PUMP: systems_.set_fuel_pump_switch(e.press); break;
                case nspain::SW_DE_ICE: systems_.set_carb_heat(e.press ? 1.0 : 0.0); break;
                case nspain::SW_PITOT: systems_.set_pitot_heat_switch(e.press); break;
                case nspain::SW_COWL: break;
                case nspain::SW_PANEL_LIGHT: set_light(4, e.press); break;
                case nspain::SW_BEACON: set_light(0, e.press); break;
                case nspain::SW_NAV_LIGHT: set_light(2, e.press); break;
                case nspain::SW_STROBE: set_light(3, e.press); break;
                case nspain::SW_TAXI_LIGHT: set_light(1, e.press); break;
                case nspain::SW_LANDING_LIGHT: set_light(1, e.press); break;
                case nspain::SW_MAG_OFF: if (e.press) systems_.set_magnetos(0); break;
                case nspain::SW_MAG_RIGHT: if (e.press) systems_.set_magnetos(1); break;
                case nspain::SW_MAG_LEFT: if (e.press) systems_.set_magnetos(2); break;
                case nspain::SW_MAG_BOTH: if (e.press) systems_.set_magnetos(3); break;
                case nspain::SW_STARTER: systems_.set_starter_switch(e.press); break;
                case nspain::SW_AUTOTHROTTLE: saitek_autothrottle_ = e.press; break;
                default: break;
            }
        } else if (e.kind == nspain::SaitekEventKind::Button) {
            switch (e.code) {
                case nspain::BTN_AP:
                    st_.ap_master = !st_.ap_master;
                    st_.ap_disconnect_warn_s = 0.0f;
                    if (st_.ap_master) {
                        st_.ap_rol_bank_deg = std::clamp(st_.roll_deg, -22.0, 22.0);
                        st_.ap_hdg_deg = std::round(st_.heading_deg);
                        if (!st_.ap_vs_hold) st_.ap_alt_ft = std::round(st_.ind_alt_ft / 100.0) * 100.0;
                    }
                    break;
                case nspain::BTN_HDG:
                    st_.ap_hdg_hold = !st_.ap_hdg_hold;
                    if (st_.ap_hdg_hold) st_.ap_nav_hold = false;
                    break;
                case nspain::BTN_NAV:
                    st_.ap_nav_hold = !st_.ap_nav_hold;
                    if (st_.ap_nav_hold) st_.ap_hdg_hold = false;
                    break;
                case nspain::BTN_ALT:
                    st_.ap_alt_hold = !st_.ap_alt_hold;
                    if (st_.ap_alt_hold) st_.ap_vs_hold = st_.ap_alt_arm = false;
                    break;
                case nspain::BTN_VS:
                    st_.ap_vs_hold = !st_.ap_vs_hold;
                    if (st_.ap_vs_hold) st_.ap_alt_hold = false;
                    break;
                case nspain::BTN_IAS: saitek_autothrottle_ = !saitek_autothrottle_; break;
                case nspain::BTN_APR: st_.ap_nav_source = 1; break;
                case nspain::BTN_REV: st_.ap_nav_source = 0; break;
                case nspain::BTN_TOP_ACT_STBY:
                    if (saitek_radio_top_mode_ == nspain::MODE_TOP_COM1 ||
                        saitek_radio_top_mode_ == nspain::MODE_BOTTOM_COM1) systems_.swap_com(1);
                    else if (saitek_radio_top_mode_ == nspain::MODE_TOP_COM2 ||
                             saitek_radio_top_mode_ == nspain::MODE_BOTTOM_COM2) systems_.swap_com(2);
                    else if (saitek_radio_top_mode_ == nspain::MODE_TOP_NAV1 ||
                             saitek_radio_top_mode_ == nspain::MODE_BOTTOM_NAV1) systems_.swap_nav(1);
                    else if (saitek_radio_top_mode_ == nspain::MODE_TOP_NAV2 ||
                             saitek_radio_top_mode_ == nspain::MODE_BOTTOM_NAV2) systems_.swap_nav(2);
                    break;
                case nspain::BTN_BOTTOM_ACT_STBY:
                    if (saitek_radio_bottom_mode_ == nspain::MODE_BOTTOM_COM1) systems_.swap_com(1);
                    else if (saitek_radio_bottom_mode_ == nspain::MODE_BOTTOM_COM2) systems_.swap_com(2);
                    else if (saitek_radio_bottom_mode_ == nspain::MODE_BOTTOM_NAV1) systems_.swap_nav(1);
                    else if (saitek_radio_bottom_mode_ == nspain::MODE_BOTTOM_NAV2) systems_.swap_nav(2);
                    break;
                default: break;
            }
        } else if (e.kind == nspain::SaitekEventKind::Mode) {
            if (e.code >= nspain::MODE_ALT && e.code <= nspain::MODE_CRS)
                saitek_multi_mode_ = e.code;
            else if (e.code >= nspain::MODE_TOP_COM1 && e.code <= nspain::MODE_TOP_XPDR)
                saitek_radio_top_mode_ = e.code;
            else if (e.code >= nspain::MODE_BOTTOM_COM1 && e.code <= nspain::MODE_BOTTOM_XPDR)
                saitek_radio_bottom_mode_ = e.code;
        } else if (e.kind == nspain::SaitekEventKind::Encoder) {
            if (e.code == nspain::ENC_FLAPS)
                systems_.set_flaps_target_deg(systems_.get_flaps_target_deg() + e.delta * 10.0);
            else if (e.code == nspain::ENC_TRIM)
                st_.trim = std::clamp(st_.trim + e.delta * 0.05, -0.55, 0.55);
            else if (e.code == nspain::ENC_TUNE)
                tune_multi(e.delta);
            else if (e.code >= nspain::ENC_TOP_SMALL && e.code <= nspain::ENC_BOTTOM_BIG) {
                const bool top = e.code <= nspain::ENC_TOP_BIG;
                const bool fine = (e.code == nspain::ENC_TOP_SMALL || e.code == nspain::ENC_BOTTOM_SMALL);
                tune(top ? saitek_radio_top_mode_ : saitek_radio_bottom_mode_, e.delta, fine);
            }
        }
    }

    if (sim_time_sec < 0.0 || sim_time_sec - last_saitek_display_s_ >= 0.20 ||
        sim_time_sec < last_saitek_display_s_) {
        last_saitek_display_s_ = sim_time_sec;
        uint8_t annunciators = 0;
        if (st_.ap_master) annunciators |= 0x01;
        if (st_.ap_hdg_hold && !st_.ap_nav_hold) annunciators |= 0x02;
        if (st_.ap_nav_hold) annunciators |= 0x04;
        if (st_.ap_alt_hold) annunciators |= 0x10;
        if (st_.ap_vs_hold) annunciators |= 0x20;
        if (saitek_autothrottle_) annunciators |= 0x08;
        if (st_.ap_nav_source == 1) annunciators |= 0x40;
        // Show the currently tuned autopilot bug, not raw flight data: turning
        // the mode dial then gives immediate feedback on the panel's glass.
        const int alt_bug = static_cast<int>(std::lround(st_.ap_alt_ft));
        const int vs_bug = static_cast<int>(std::lround(st_.ap_vs_fpm));
        const int ias_bug = static_cast<int>(std::lround(saitek_target_ias_kt_));
        const int hdg_bug = static_cast<int>(std::lround(st_.ap_hdg_deg)) % 360;
        const int crs_bug = static_cast<int>(std::lround(systems_.get_nav_obs_deg(1))) % 360;
        saitek_panels_.set_multi_display(saitek_multi_mode_, alt_bug, vs_bug,
                                         ias_bug, hdg_bug, crs_bug, annunciators);
    }
}

void AircraftAndHud::step_inputs_and_physics(const PlatformWindow &win, double dt, const AtmosphereState &atmo, const RegionalAtmosphere &reg_atmo, double sim_time_sec) {
    opentrack_.poll(dt);
    poll_yoke();
    poll_saitek_panels(sim_time_sec);
    const auto &yk = yoke_.state();
    const bool pause = win.key_pressed(KEY_ESC) || win.key_pressed(KEY_SPACE);
    if (!st_.menu_open && pause) {
        st_.menu_open = st_.paused = true;
        return;
    }
    if (st_.menu_open) return;
    const nspain::FlightState &fs_cur = fdm_.state();
    // Releasing the mouse yoke after takeoff must hold the direction the pilot set,
    // not snap back to wings-level. Capture that attitude as the autotrim target.
    const auto engage_autotrim = [&]() {
        st_.autotrim = true;
        st_.autotrim_bank_deg = std::clamp(fs_cur.roll_deg, -25.0, 25.0);
        st_.autotrim_pitch_deg = std::clamp(fs_cur.pitch_deg, -6.0, 14.0);
        kb_bank_cmd_ = kb_pitch_cmd_ = 0.0;
    };

    if (win.key_pressed(KEY_Y)) {
        const bool was_enabled = st_.mouse_yoke_enabled;
        st_.mouse_yoke_enabled = !st_.mouse_yoke_enabled;
        mouse_yoke_roll_ = mouse_yoke_pitch_ = 0.0;
        raw_yoke_x_ = raw_yoke_y_ = 0.0;
        kb_bank_cmd_ = kb_pitch_cmd_ = 0.0;
        anchor_mx_ = static_cast<double>(win.mouse_x());
        anchor_my_ = static_cast<double>(win.mouse_y());
        yoke_anchor_valid_ = true;
        if (!st_.mouse_yoke_enabled && was_enabled && !fs_cur.on_ground && fs_cur.ias_kt > 45.0) engage_autotrim();
        else if (st_.mouse_yoke_enabled) st_.autotrim = false;
    }
    if (win.key_pressed(KEY_Z)) {
        if (st_.autotrim) st_.autotrim = false;
        else if (!fs_cur.on_ground) engage_autotrim();
    }
    const bool yoke_deflected = yk.has_yoke && (std::abs(yk.roll) > 0.02 || std::abs(yk.pitch) > 0.02);
    if (st_.autotrim && (fs_cur.on_ground || fs_cur.ias_kt < 40.0 || yoke_deflected || st_.ap_master)) st_.autotrim = false;
    const bool mouse_yoke = st_.mouse_yoke_enabled && st_.view_mode != 2;
    const bool hovering_ckpt_ctrl = (st_.view_mode == 0 && cockpit_hotspot_hovered_);
    if (win.mouse_right_down() || (win.mouse_left_down() && !mouse_yoke && !hovering_ckpt_ctrl)) {
        st_.look_yaw_deg   = std::clamp(st_.look_yaw_deg   - win.mouse_dx() * 0.22f, -165.0f, 165.0f);
        st_.look_pitch_deg = std::clamp(st_.look_pitch_deg - win.mouse_dy() * 0.18f, -75.0f,  75.0f);
    }
    if (win.key_pressed(KEY_R) || yk.recenter_pressed) {
        st_.cockpit_fov_zoom_deg = -1.0f; // wheel zoom returns to the Settings FOV
        if (st_.autotrim) engage_autotrim(); // re-capture the current direction
        st_.look_yaw_deg = 0.0f;
        st_.look_pitch_deg = 0.0f;
        st_.free_cam_off_m = {0.0f, 3.0f, 12.0f};
        mouse_yoke_roll_ = mouse_yoke_pitch_ = 0.0;
        raw_yoke_x_ = raw_yoke_y_ = 0.0;
        kb_bank_cmd_ = kb_pitch_cmd_ = 0.0;
        anchor_mx_ = static_cast<double>(win.mouse_x());
        anchor_my_ = static_cast<double>(win.mouse_y());
        yoke_anchor_valid_ = true;
        taxi_hold_hdg_deg_ = fdm_.state().heading_deg;
        taxi_hold_valid_ = true;
    }
    // Yoke A1/A2 triggers zoom the cockpit view exactly like mouse-wheel
    // notches, without touching the saved Settings FOV.
    if (st_.view_mode == 0 && (yk.zoom_in_pressed || yk.zoom_out_pressed)) {
        const float base = st_.cockpit_fov_zoom_deg >= 0.0f
            ? st_.cockpit_fov_zoom_deg : static_cast<float>(graphics_settings_.cockpit_fov_deg);
        const int steps = int(yk.zoom_in_pressed) - int(yk.zoom_out_pressed);
        st_.cockpit_fov_zoom_deg = std::clamp(base - static_cast<float>(steps) * 3.0f, 16.0f, 72.0f);
    }
    if (std::abs(yk.hat_x) > 0.2 || std::abs(yk.hat_y) > 0.2) {
        st_.look_yaw_deg = std::clamp(st_.look_yaw_deg - static_cast<float>(yk.hat_x * dt * 110.0), -165.0f, 165.0f);
        st_.look_pitch_deg = std::clamp(st_.look_pitch_deg - static_cast<float>(yk.hat_y * dt * 85.0), -75.0f, 75.0f);
    }
    if (win.key_pressed(KEY_C)) {
        st_.view_mode = (st_.view_mode + 1) % 3;
        st_.cockpit_fov_zoom_deg = -1.0f;
    }
    if (st_.view_mode == 0) {
        st_.seat_height_m = std::clamp(st_.seat_height_m + float(dt) * 0.18f *
            (int(win.key_down(KEY_PAGEUP)) - int(win.key_down(KEY_PAGEDOWN))), -0.22f, 0.22f);
        st_.seat_fore_m = std::clamp(st_.seat_fore_m + float(dt) * 0.18f *
            (int(win.key_down(KEY_HOME)) - int(win.key_down(KEY_END))), -0.25f, 0.25f);
        st_.seat_lat_m = std::clamp(st_.seat_lat_m + float(dt) * 0.18f *
            (int(win.key_down(KEY_RIGHT)) - int(win.key_down(KEY_LEFT))), -0.24f, 0.24f);
        if (win.key_pressed(KEY_BACKSPACE)) st_.seat_height_m = st_.seat_fore_m = st_.seat_lat_m = 0.0f;
    } else if (st_.view_mode == 1) {
        st_.chase_dist_m = std::clamp(st_.chase_dist_m + float(dt) * 9.0f *
            (int(win.key_down(KEY_PAGEDOWN)) - int(win.key_down(KEY_PAGEUP))), 5.5f, 26.0f);
        st_.look_yaw_deg = std::clamp(st_.look_yaw_deg + float(dt) * 75.0f *
            (int(win.key_down(KEY_LEFT)) - int(win.key_down(KEY_RIGHT))), -165.0f, 165.0f);
        if (win.key_pressed(KEY_BACKSPACE)) { st_.chase_dist_m = 10.6f; st_.look_yaw_deg = st_.look_pitch_deg = 0.0f; }
    } else if (st_.view_mode == 2) {
        const float cam_spd = win.key_down(KEY_SHIFT) ? 28.0f : 11.0f;
        const float yaw_r = st_.look_yaw_deg * DEG2RAD_F;
        const float fwd_in = float(int(win.key_down(KEY_HOME)) - int(win.key_down(KEY_END)));
        const float lat_in = float(int(win.key_down(KEY_RIGHT)) - int(win.key_down(KEY_LEFT)));
        const float vrt_in = float(int(win.key_down(KEY_PAGEUP)) - int(win.key_down(KEY_PAGEDOWN)));
        st_.free_cam_off_m.x = std::clamp(st_.free_cam_off_m.x + (-std::sin(yaw_r) * fwd_in + std::cos(yaw_r) * lat_in) * cam_spd * float(dt), -120.0f, 120.0f);
        st_.free_cam_off_m.z = std::clamp(st_.free_cam_off_m.z + (-std::cos(yaw_r) * fwd_in - std::sin(yaw_r) * lat_in) * cam_spd * float(dt), -120.0f, 120.0f);
        st_.free_cam_off_m.y = std::clamp(st_.free_cam_off_m.y + vrt_in * cam_spd * float(dt), -15.0f, 80.0f);
        if (win.key_pressed(KEY_BACKSPACE)) { st_.free_cam_off_m = {0.0f, 3.0f, 12.0f}; st_.look_yaw_deg = st_.look_pitch_deg = 0.0f; }
    }
    if (win.key_pressed(KEY_K)) quick_start_or_shutdown();
    const bool rotax = systems_.is_rotax_912();
    if (owned_mode_) {
        if (win.key_pressed(KEY_1)) {
            const bool next = !systems_.get_master_battery();
            systems_.set_master_battery(next);
            systems_.set_master_alternator(next);
            systems_.set_light_switch(0, next); // Beacon with master
        }
        if (win.key_pressed(KEY_2)) systems_.set_avionics_master(!systems_.get_avionics_master());
        if (!rotax && win.key_pressed(KEY_3)) systems_.set_magnetos((systems_.get_magnetos() + 1) % 4);
        if (win.key_down(KEY_4) || mouse_starter_cranking_) {
            if (!systems_.is_engine_running()) {
                systems_.set_starter_switch(true);
                starter_held_ = true;
            }
        } else if (starter_held_) {
            systems_.set_starter_switch(false);
            starter_held_ = false;
        }
        if (rotax) {
            if (win.key_pressed(KEY_5)) systems_.set_ignition_circuit(true, !systems_.ignition_circuit_on(true));
            if (win.key_pressed(KEY_6)) systems_.set_ignition_circuit(false, !systems_.ignition_circuit_on(false));
        } else {
            if (win.key_down(KEY_5)) { st_.mixture = std::clamp(st_.mixture - dt * 0.55, 0.0, 1.0); mixture_hw_active_ = false; }
            if (win.key_down(KEY_6)) { st_.mixture = std::clamp(st_.mixture + dt * 0.55, 0.0, 1.0); mixture_hw_active_ = false; }
            if (yk.has_mixture) {
                if (mixture_hw_last_ < 0.0) mixture_hw_last_ = yk.mixture;
                else if (std::abs(yk.mixture - mixture_hw_last_) > 0.015) mixture_hw_active_ = true;
                if (mixture_hw_active_) { st_.mixture = yk.mixture; mixture_hw_last_ = yk.mixture; }
            }
        }
        if (win.key_pressed(KEY_7)) systems_.set_carb_heat(systems_.get_carb_heat() > 0.5 ? 0.0 : 1.0);
        if (win.key_pressed(KEY_8)) {
            if (rotax) systems_.set_choke(!systems_.get_choke());
            else if (!systems_.is_engine_running()) systems_.actuate_primer();
            else systems_.set_pitot_heat_switch(!systems_.get_pitot_heat_switch());
        }
    }
    if (win.key_pressed(KEY_F) || yk.flaps_down_pressed) systems_.set_flaps_target_deg(std::min(aircraft_.max_flaps_deg, systems_.get_flaps_target_deg() + 10.0));
    if (win.key_pressed(KEY_V) || yk.flaps_up_pressed) systems_.set_flaps_target_deg(std::max(0.0, systems_.get_flaps_target_deg() - 10.0));
    if (!rotax && win.key_pressed(KEY_J)) st_.wiper_mode = (st_.wiper_mode + 1) % 4;
    if (yk.parking_brake_pressed) set_parking_brake(!st_.parking_brake);
    if (yk.ap_disc_pressed) st_.ap_master = false;
    if (std::abs(yk.trim_rate) > 0.1) st_.trim = std::clamp(st_.trim + yk.trim_rate * dt * 0.28, -0.55, 0.55);
    // Cursor-Anchored Trackpad/Mouse Yoke (zero XWarpPointer -> zero XWayland runaway!):
    // Anchors seamlessly around current cursor with compact trackpad travel, magnetic center detent,
    // sliding boundary clamp, and Left-Click / R instant level+recenter.
    if (!taxi_hold_valid_) {
        taxi_hold_hdg_deg_ = fs_cur.heading_deg;
        taxi_hold_valid_ = true;
    }
    const bool rmb_down = win.mouse_right_down();
    const bool moving_yoke = mouse_yoke && !rmb_down;
    const double cur_mx = static_cast<double>(win.mouse_x());
    const double cur_my = static_cast<double>(win.mouse_y());
    if (moving_yoke) {
        const auto prect = win.presentation_rect(GAME_OUTPUT_W, GAME_OUTPUT_H);
        const double rad = std::clamp(std::min<double>(prect.w, prect.h) * 0.17, 96.0, 155.0);
        if (!yoke_anchor_valid_) {
            anchor_mx_ = cur_mx;
            anchor_my_ = cur_my;
            raw_yoke_x_ = raw_yoke_y_ = 0.0;
            yoke_anchor_valid_ = true;
        } else if (was_rmb_down_) {
            anchor_mx_ = cur_mx - raw_yoke_x_ * rad;
            anchor_my_ = cur_my - raw_yoke_y_ * rad;
        }
        if (win.mouse_left_clicked() && !hovering_ckpt_ctrl) {
            anchor_mx_ = cur_mx;
            anchor_my_ = cur_my;
            raw_yoke_x_ = raw_yoke_y_ = 0.0;
            mouse_yoke_roll_ = mouse_yoke_pitch_ = 0.0;
            kb_bank_cmd_ = kb_pitch_cmd_ = 0.0;
            taxi_hold_hdg_deg_ = fs_cur.heading_deg;
        }
        double dx = cur_mx - anchor_mx_;
        double dy = cur_my - anchor_my_;
        if (std::abs(dx) > rad) {
            dx = std::copysign(rad, dx);
            anchor_mx_ = cur_mx - dx;
        }
        if (std::abs(dy) > rad) {
            dy = std::copysign(rad, dy);
            anchor_my_ = cur_my - dy;
        }
        raw_yoke_x_ = std::clamp(dx / rad, -1.0, 1.0);
        raw_yoke_y_ = std::clamp(dy / rad, -1.0, 1.0);
        auto shape_axis = [](double u) {
            const double a = std::abs(u);
            if (a <= 0.09) return 0.0;
            const double t = (a - 0.09) / 0.91;
            return std::copysign(t * (0.45 + 0.55 * t), u);
        };
        mouse_yoke_roll_ = shape_axis(raw_yoke_x_);
        mouse_yoke_pitch_ = shape_axis(raw_yoke_y_);
    } else if (!mouse_yoke) {
        yoke_anchor_valid_ = false;
        raw_yoke_x_ = raw_yoke_y_ = 0.0;
        mouse_yoke_roll_ = 0.0;
        mouse_yoke_pitch_ = 0.0;
    }
    was_rmb_down_ = rmb_down;

    // Keyboard A/D & Up/Down smoothly drive the SAME attitude/taxi assist so keyboard flying is effortless too!
    const double key_roll_in = (win.key_down(KEY_D) ? 1.0 : 0.0) - (win.key_down(KEY_A) ? 1.0 : 0.0);
    const double key_pitch_in = (win.key_down(KEY_DOWN) ? 1.0 : 0.0) - (win.key_down(KEY_UP) ? 1.0 : 0.0);
    const bool hw_yoke_active = yk.has_yoke && (!mouse_yoke || std::abs(yk.roll) > 0.02 || std::abs(yk.pitch) > 0.02);
    const bool trim_keys = st_.autotrim && !mouse_yoke && !hw_yoke_active && !st_.paused;
    if (trim_keys) {
        // Manual trim: nudge the held attitude instead of flying a temporary stick command.
        st_.autotrim_bank_deg = std::clamp(st_.autotrim_bank_deg + key_roll_in * dt * 6.0, -25.0, 25.0);
        st_.autotrim_pitch_deg = std::clamp(st_.autotrim_pitch_deg - key_pitch_in * dt * 2.8, -6.0, 14.0);
        kb_bank_cmd_ = kb_pitch_cmd_ = 0.0;
    } else {
        if (key_roll_in != 0.0) kb_bank_cmd_ = std::clamp(kb_bank_cmd_ + key_roll_in * dt * 1.35, -1.0, 1.0);
        else kb_bank_cmd_ *= std::exp(-dt * (fs_cur.on_ground ? 4.5 : 2.2));
        if (key_pitch_in != 0.0) kb_pitch_cmd_ = std::clamp(kb_pitch_cmd_ + key_pitch_in * dt * 1.15, -1.0, 1.0);
        else if ((fs_cur.on_ground && fs_cur.ias_kt < 38.0) || std::abs(kb_pitch_cmd_) < 0.09) kb_pitch_cmd_ *= std::exp(-dt * 3.5);
    }

    const bool key_rud = win.key_down(KEY_E) || win.key_down(KEY_Q);
    const double kb_rud = (win.key_down(KEY_E) ? 0.65 : 0.0) - (win.key_down(KEY_Q) ? 0.65 : 0.0);
    const bool manual_rud = key_rud || yk.has_rudder;
    const double man_rud = key_rud ? kb_rud : (yk.has_rudder ? yk.rudder : 0.0);
    const double roll_cmd = std::clamp((hw_yoke_active ? yk.roll : (mouse_yoke ? mouse_yoke_roll_ : 0.0)) + kb_bank_cmd_, -1.0, 1.0);
    const double pitch_cmd = std::clamp((hw_yoke_active ? yk.pitch : (mouse_yoke ? mouse_yoke_pitch_ : 0.0)) + kb_pitch_cmd_, -1.0, 1.0);
    if (fs_cur.on_ground && (std::abs(roll_cmd) > 0.05 || manual_rud)) {
        taxi_hold_hdg_deg_ = fs_cur.heading_deg;
    }

    double ail_tgt = roll_cmd;
    double elv_tgt = pitch_cmd;
    double rud_tgt = man_rud;
    double assist_brk_l = 0.0, assist_brk_r = 0.0;
    // 2-axis study-level cockpit autopilot (operates identically under Direct Yoke or Flight Assist;
    // disconnect occurs on breaker/bus loss, gyro failure, flight envelope exceedances, or stick override >35%).
    if (!st_.slew_fast) {
        double eff_roll = roll_cmd, eff_pitch = pitch_cmd;
        double ap_ail = 0.0, ap_elv = 0.0, ap_rud = 0.0;
        apply_autopilot(fs_cur, dt, eff_roll, eff_pitch, ap_ail, ap_elv, ap_rud);
        if (st_.ap_master) {
            ail_tgt = ap_ail;
            elv_tgt = ap_elv;
            rud_tgt = manual_rud ? man_rud : ap_rud;
        } else if (st_.autotrim && !fs_cur.on_ground && !(hw_yoke_active && graphics_settings_.yoke_direct)) {
            // Hands-off hold of the direction captured when the mouse yoke was released.
            const FlightAssistOut hold = compute_trim_hold_assist(
                st_.autotrim_bank_deg, st_.autotrim_pitch_deg, man_rud, manual_rud, fs_cur);
            ail_tgt = hold.aileron;
            elv_tgt = hold.elevator;
            rud_tgt = hold.rudder;
            taxi_hold_hdg_deg_ = fs_cur.heading_deg;
        } else if (hw_yoke_active && graphics_settings_.yoke_direct) {
            // Direct physical yoke authority: bypasses bank/VSI assist envelope for true manual flight feel.
            ail_tgt = eff_roll;
            elv_tgt = eff_pitch;
            if (manual_rud) {
                rud_tgt = man_rud;
            } else if (fs_cur.on_ground) {
                const double spd = std::max(0.0, fs_cur.ground_speed_mps);
                if (std::abs(eff_roll) <= 0.04 && spd > 0.6) {
                    const double hdg_err = std::remainder(taxi_hold_hdg_deg_ - fs_cur.heading_deg, 360.0);
                    rud_tgt = std::clamp(hdg_err * 0.065 - fs_cur.r_rps * 1.1, -0.75, 0.75);
                } else {
                    rud_tgt = std::clamp(eff_roll * 0.85, -0.95, 0.95);
                }
            } else {
                rud_tgt = std::clamp(ail_tgt * 0.35 - fs_cur.beta_deg * 0.050 - fs_cur.r_rps * 0.35, -0.55, 0.55);
            }
            const bool holding_hdg = (std::abs(eff_roll) <= 0.04 && !manual_rud && fs_cur.on_ground && fs_cur.ground_speed_mps > 0.6);
            if (!fs_cur.on_ground || !holding_hdg) taxi_hold_hdg_deg_ = fs_cur.heading_deg;
            if (fs_cur.on_ground && (std::abs(eff_roll) > 0.10 || manual_rud)) st_.runway_tracking = false;
        } else {
            const FlightAssistOut assist = compute_flight_and_taxi_assist(
                eff_roll, eff_pitch, man_rud, manual_rud, taxi_hold_hdg_deg_, fs_cur);
            ail_tgt = assist.aileron;
            elv_tgt = assist.elevator;
            rud_tgt = assist.rudder;
            assist_brk_l = assist.brake_left_add;
            assist_brk_r = assist.brake_right_add;
            if (fs_cur.on_ground) {
                if (!assist.holding_heading) taxi_hold_hdg_deg_ = fs_cur.heading_deg;
                if (std::abs(roll_cmd) > 0.10 || manual_rud) st_.runway_tracking = false;
            } else {
                taxi_hold_hdg_deg_ = fs_cur.heading_deg;
                if (std::abs(pitch_cmd) < 0.14 && !st_.paused)
                    st_.trim = std::clamp(st_.trim + assist.elevator * dt * 0.14, -0.55, 0.55);
            }
        }
    }
    const double ctrl_rate = (hw_yoke_active && graphics_settings_.yoke_direct) ? 28.0 : 11.0;
    st_.aileron  += (ail_tgt - st_.aileron) * std::min(1.0, dt * ctrl_rate);
    st_.elevator += (elv_tgt - st_.elevator) * std::min(1.0, dt * ctrl_rate);
    st_.rudder   += (rud_tgt - st_.rudder) * std::min(1.0, dt * (yk.has_rudder ? 24.0 : 12.0));
    if (win.key_down(KEY_W)) { st_.throttle = std::clamp(st_.throttle + dt * 0.55, 0.0, 1.0); throttle_hw_active_ = false; }
    if (win.key_down(KEY_S)) { st_.throttle = std::clamp(st_.throttle - dt * 0.55, 0.0, 1.0); throttle_hw_active_ = false; }
    if (yk.has_throttle) {
        if (throttle_hw_last_ < 0.0) throttle_hw_last_ = yk.throttle;
        else if (std::abs(yk.throttle - throttle_hw_last_) > 0.015) throttle_hw_active_ = true;
        if (throttle_hw_active_) { st_.throttle = yk.throttle; throttle_hw_last_ = yk.throttle; }
    }
    if (saitek_autothrottle_ && !throttle_hw_active_ &&
        !win.key_down(KEY_W) && !win.key_down(KEY_S)) {
        const double err_kt = saitek_target_ias_kt_ - fs_cur.ias_kt;
        st_.throttle = std::clamp(st_.throttle + std::clamp(err_kt * 0.0015, -dt * 0.25, dt * 0.25), 0.0, 1.0);
    }
    // Convenience ground brake: holding S at idle smoothly slows the aircraft to a stop!
    const double idle_s_brake = (fs_cur.on_ground && st_.throttle <= 0.02 && win.key_down(KEY_S)) ? 0.65 : 0.0;

    float wx_est = std::clamp((atmo.cloud_cov - 0.16f) / 0.78f, 0.0f, 1.0f);
    if (st_.paused) {
        st_.ground_m = pack_->sample_elevation(st_.lat_deg, st_.lon_deg);
        last_air_ = reg_atmo.sample_at(st_.lat_deg, st_.lon_deg, st_.alt_msl_m, atmo.sun_dir, sim_time_sec, wx_est);
        systems_.update_navigation(st_.lat_deg, st_.lon_deg, st_.alt_msl_m);
        st_.ind_alt_ft = st_.alt_msl_m * 3.28084 + (systems_.get_baro_hpa() - last_air_.qnh_hpa) * 27.3;
        return;
    }

    if (st_.slew_fast) {
        // 350 kt high-speed streaming & CDLOD smoothness stress mode!
        double spd = win.key_down(KEY_SHIFT) ? 260.0 : 180.0; // 350..505 kt!
        st_.heading_deg = std::fmod(st_.heading_deg + (ail_tgt * 55.0) * dt + 360.0, 360.0);
        st_.pitch_deg = std::clamp(st_.pitch_deg + (elv_tgt * 30.0) * dt, -30.0, 30.0);
        st_.roll_deg = ail_tgt * 22.0;
        double hr = st_.heading_deg * DEG2RAD_D;
        double pr = st_.pitch_deg * DEG2RAD_D;
        st_.vel_east_mps = std::sin(hr) * std::cos(pr) * spd;
        st_.vel_north_mps = std::cos(hr) * std::cos(pr) * spd;
        st_.vsi_mps = std::sin(pr) * spd;
        st_.speed_mps = spd;
        st_.lat_deg += st_.vel_north_mps * dt / pack_->anchor_m_lat();
        st_.lon_deg += st_.vel_east_mps * dt / pack_->anchor_m_lon();
        st_.ground_m = pack_->sample_elevation(st_.lat_deg, st_.lon_deg);
        st_.alt_msl_m = std::max(st_.ground_m + 80.0, st_.alt_msl_m + st_.vsi_mps * dt);
        last_air_ = reg_atmo.sample_at(st_.lat_deg, st_.lon_deg, st_.alt_msl_m, atmo.sun_dir, sim_time_sec, wx_est);
        return;
    }

    const auto &fs = fdm_.state();
    double brake_left = 0.0, brake_right = 0.0, rudder = st_.rudder;
    // X releases the parking brake; Shift+X sets it explicitly. Both are idempotent.
    if (win.key_pressed(KEY_X)) {
        if (win.key_down(KEY_SHIFT)) set_parking_brake(true);
        else set_parking_brake(false);
    }
    st_.service_brake = win.key_down(KEY_B) || yk.brake_held;
    const double brake_eff = std::clamp(1.0 - 0.55 * brake_wear_, 0.35, 1.0);
    if (chocks_on_ || tie_downs_on_) {
        brake_left = brake_right = 1.0;
    } else {
        const double brk_btn = st_.service_brake ? brake_eff : 0.0;
        const double brk = st_.parking_brake ? 1.0 : std::max(brk_btn, idle_s_brake * brake_eff);
        brake_left = std::clamp(std::max(brk, yk.brake_left * brake_eff) + (systems_.is_rotax_912() ? 0.0 : assist_brk_l * brake_eff), 0.0, 1.0);
        brake_right = std::clamp(std::max(brk, yk.brake_right * brake_eff) + (systems_.is_rotax_912() ? 0.0 : assist_brk_r * brake_eff), 0.0, 1.0);
    }
    if (fs.on_ground && fs.ground_speed_mps > 2.0 && std::abs(gear_alignment_) > 0.01) {
        rudder = std::clamp(rudder + gear_alignment_ * 0.16, -1.0, 1.0);
    }
    if (st_.runway_tracking) {
        const double heading = departure_heading_ * DEG2RAD_D;
        const double north = (fs.lat_deg - departure_lat_) * pack_->anchor_m_lat();
        const double east = (fs.lon_deg - departure_lon_) * pack_->anchor_m_lon();
        const double cross_track = east * std::cos(heading) - north * std::sin(heading);
        if ((!fs.on_ground && fs.agl_m > 2.0) || std::abs(cross_track) > 15.0 ||
            win.key_down(KEY_Q) || win.key_down(KEY_E) || std::abs(yk.rudder) > 0.12) {
            st_.runway_tracking = false;
        } else if (fs.on_ground && !st_.parking_brake) {
            // Aim ahead on the centreline, damping yaw so the nose wheel does
            // not overcorrect. Pedal input immediately returns full control.
            const double lookahead = 18.0 + fs.ground_speed_mps * 0.85;
            const double target_heading = departure_heading_ - std::atan2(cross_track, lookahead) * RAD2DEG_D;
            const double heading_error = std::remainder(target_heading - fs.heading_deg, 360.0);
            rudder = std::clamp(0.048 * heading_error - 0.20 * fs.r_rps, -0.32, 0.32);
        }
    }
    advance_aircraft(dt, atmo, reg_atmo, sim_time_sec, rudder, brake_left, brake_right);
}

void AircraftAndHud::advance_aircraft(double dt, const AtmosphereState &atmo, const RegionalAtmosphere &reg_atmo,
                                     double sim_time_sec, double rudder, double brake_left, double brake_right) {
    if (dt <= 0) return;
    const float wx_est = std::clamp((atmo.cloud_cov - 0.16f) / 0.78f, 0.0f, 1.0f);
    const nspain::FlightState &fs = fdm_.state();
    last_air_ = reg_atmo.sample_at(fs.lat_deg, fs.lon_deg, fs.alt_msl_m, atmo.sun_dir, sim_time_sec, wx_est,
                                   dt, fs.heading_deg, std::max(14.0, fs.tas_kt * 0.514444));

    nspain::C172EnvStep env_step{};
    env_step.dt = dt;
    env_step.throttle01 = st_.throttle;
    env_step.mixture01 = systems_.mixture_command(st_.mixture);
    env_step.rpm = systems_.is_rotax_912() ? fs.engine_rpm : fs.rpm;
    env_step.ias_kt = fs.ias_kt;
    env_step.fuel_flow_demand_gph = fs.fuel_flow_gph;
    env_step.ambient_temp_c = last_air_.oat_c;
    env_step.precip_mm = last_air_.precipitation_mm_hr;
    env_step.dewpoint_c = dewpoint_from_temperature_rh(last_air_.oat_c, last_air_.relative_humidity);
    env_step.cloud_cover_pct = atmo.cloud_cov * 100.0;
    systems_.update(env_step);
    systems_.update_navigation(fs.lat_deg, fs.lon_deg, fs.alt_msl_m);
    st_.ind_alt_ft = fs.alt_msl_m * 3.28084 + (systems_.get_baro_hpa() - last_air_.qnh_hpa) * 27.3;

    double g_here = pack_->sample_elevation(fs.lat_deg, fs.lon_deg);

    nspain::FlightControls ci{};
    ci.aileron = (broken_wing_l_ && broken_wing_r_) ? 0.0 : (broken_wing_l_ || broken_wing_r_ ? st_.aileron * 0.25 : st_.aileron);
    ci.elevator = broken_tail_ ? 0.0 : st_.elevator;
    ci.rudder = broken_tail_ ? 0.0 : rudder;
    ci.elevator_trim = broken_tail_ ? 0.0 : st_.trim;
    ci.throttle = (broken_prop_ || airframe_destroyed_) ? 0.0 : st_.throttle;
    ci.mixture = systems_.mixture_command(st_.mixture);
    ci.flaps = (broken_wing_l_ || broken_wing_r_) ? 0.0 : systems_.get_flaps01();
    const double belly_drag = (airframe_destroyed_ || broken_gear_n_ || broken_gear_l_ || broken_gear_r_) && fs.on_ground ? 0.92 : 0.0;
    ci.brake_left = std::max(brake_left, belly_drag);
    ci.brake_right = std::max(brake_right, belly_drag);
    if (systems_.is_rotax_912()) ci.brake_left = ci.brake_right = std::max(ci.brake_left, ci.brake_right);
    fdm_.set_controls(ci);

    nspain::FlightEnvironment ei{};
    ei.air_temp_c = last_air_.oat_c;
    ei.relative_humidity = last_air_.relative_humidity;
    ei.qnh_hpa = last_air_.qnh_hpa;
    ei.terrain_elev_m = g_here;
    ei.wind_east_mps = last_air_.wind_east_mps;
    ei.wind_north_mps = last_air_.wind_north_mps;
    ei.wind_down_mps = -last_air_.wind_up_mps; // NED convention: +Down = -Up!
    ei.p_turb_rps = last_air_.p_turb_rps;
    ei.q_turb_rps = last_air_.q_turb_rps;
    ei.r_turb_rps = last_air_.r_turb_rps;
    ei.airframe_ice_factor = std::clamp(static_cast<double>(airframe_ice01_), 0.0, 1.0);
    ei.airframe_ice_kg = std::max(systems_.get_airframe_ice_kg(), static_cast<double>(airframe_ice01_) * 22.0);
    ei.rain_drag_factor = std::clamp(last_air_.precipitation_mm_hr / 40.0 + (broken_wing_l_ || broken_wing_r_ || broken_tail_ ? 0.65 : 0.0), 0.0, 1.0);
    fdm_.set_environment(ei);
    nspain::FlightEngineInputs engine{};
    engine.pressure_compensated_mixture = systems_.is_rotax_912();
    engine.idle_rpm = systems_.is_rotax_912() ? 1400.0 : 600.0;
    engine.left_fuel_gal = systems_.get_left_tank_gal();
    engine.right_fuel_gal = systems_.get_right_tank_gal();
    engine.magnetos = (broken_prop_ || airframe_destroyed_) ? 0 : systems_.get_magnetos();
    engine.power_multiplier = (broken_prop_ || airframe_destroyed_) ? 0.0
                              : (systems_.get_engine_power_mult() * (1.0 - damage_ * 0.55) * (1.0 - prop_nicks_ * 0.12));
    engine.starter = !broken_prop_ && !airframe_destroyed_ && systems_.is_starter_cranking();
    engine.fuel_starved = systems_.is_fuel_starved();
    engine.running = !broken_prop_ && !airframe_destroyed_ && systems_.is_engine_running();
    fdm_.set_engine(engine);

    if (!fdm_.advance(dt)) {
        std::fprintf(stderr, "[JSBSIM] Flight executive stopped; pausing flight\n");
        st_.paused = st_.menu_open = true;
        return;
    }
    const nspain::FlightState &ns = fdm_.state();
    // Missing wing / missing tail aerodynamic collapse: impossible to fly straight with a sheared wing or tail!
    if (!ns.on_ground && (broken_wing_l_ || broken_wing_r_ || broken_tail_)) {
        const double asym_roll = (broken_wing_l_ ? -3.4 : 0.0) + (broken_wing_r_ ? +3.4 : 0.0);
        const double tail_pitch = broken_tail_ ? -1.4 : 0.0;
        const double sink_add = (broken_wing_l_ || broken_wing_r_) ? -6.5 : -2.5;
        fdm_.apply_impact_impulse(
            0.0, 0.0, 0.0,
            ns.vel_east_mps, ns.vsi_mps + sink_add * dt, ns.vel_north_mps,
            std::clamp(ns.p_rps + asym_roll * dt, -4.5, 4.5),
            std::clamp(ns.q_rps + tail_pitch * dt, -3.5, 3.5),
            std::clamp(ns.r_rps - asym_roll * 0.45 * dt, -3.5, 3.5)
        );
    }
    // Integrate ballistic tumbling detached debris parts
    const float fdt_d = static_cast<float>(std::min(dt, 0.05));
    for (auto &bp : broken_parts_) {
        if (!bp.detached) continue;
        bp.vel.y -= 9.81f * fdt_d;
        bp.pos_off = bp.pos_off + bp.vel * fdt_d;
        bp.rot = bp.rot + bp.ang_vel * fdt_d;
        const float min_y = static_cast<float>(st_.ground_m - ns.alt_msl_m) + 0.15f;
        if (bp.pos_off.y < min_y) {
            bp.pos_off.y = min_y;
            bp.vel.y = std::abs(bp.vel.y) * 0.25f;
            bp.vel.x *= 0.72f;
            bp.vel.z *= 0.72f;
            bp.ang_vel = bp.ang_vel * 0.65f;
        }
    }
    st_.lat_deg = ns.lat_deg;
    st_.lon_deg = ns.lon_deg;
    st_.alt_msl_m = ns.alt_msl_m;
    st_.ground_m = pack_->sample_elevation(ns.lat_deg, ns.lon_deg);

    // Accumulate real rain-soaked ground wetness (wets runways/terrain quickly in rain, dries slowly in sun).
    if (last_air_.precipitation_mm_hr > 0.15) {
        const double wet_rate = std::clamp(last_air_.precipitation_mm_hr / 10.0, 0.15, 2.0) * 0.065;
        ground_wetness_ = std::min(1.0, ground_wetness_ + wet_rate * dt);
    } else {
        const double dry_rate = 0.012 + std::max(0.0, static_cast<double>(atmo.sun_dir.y)) * 0.018;
        ground_wetness_ = std::max(0.0, ground_wetness_ - dry_rate * dt);
    }

    // Dynamic windscreen frost/rime, cabin misting, and physically-coupled cockpit turbulence/buffet!
    const float ice_rate = last_air_.icing_intensity;
    if (ice_rate > 0.02f) {
        windscreen_frost_ = std::min(1.0f, windscreen_frost_ + ice_rate * static_cast<float>(dt) * 0.085f);
        airframe_ice01_ = std::min(1.0f, std::max(airframe_ice01_ + ice_rate * static_cast<float>(dt) * 0.065f,
                                                  static_cast<float>(systems_.get_airframe_ice_kg() / 22.0)));
    } else if (last_air_.oat_c > 1.5) {
        const float melt = static_cast<float>(std::clamp((last_air_.oat_c - 1.5) * 0.015, 0.01, 0.14) * dt);
        windscreen_frost_ = std::max(0.0f, windscreen_frost_ - melt);
        airframe_ice01_ = std::max(0.0f, airframe_ice01_ - melt * 0.85f);
    }
    const float warm_cabin = std::clamp(static_cast<float>((systems_.get_oil_temp_f() - 105.0) / 55.0), 0.0f, 1.0f);
    const float mist_target = (last_air_.oat_c < 9.5 && last_air_.relative_humidity > 0.74)
        ? std::clamp(static_cast<float>((9.5 - last_air_.oat_c) / 10.0 * (last_air_.relative_humidity - 0.70) * 3.0) * (1.0f - warm_cabin * 0.92f), 0.0f, 0.85f)
        : 0.0f;
    cabin_mist_ += (mist_target - cabin_mist_) * static_cast<float>(std::min(1.0, dt * 0.35));

    const float head_scale = (graphics_settings_.head_motion_mode == 0) ? 0.0f
                           : ((graphics_settings_.head_motion_mode == 1) ? 0.50f : 1.0f);
    const float g_delta = static_cast<float>(std::clamp(ns.g_load - 1.0, -1.8, 2.5));
    const float g_jerk = static_cast<float>(std::clamp((ns.g_load - prev_g_load_) / std::max(0.008, dt), -8.0, 8.0));
    prev_g_load_ = ns.g_load;
    // Crisp touchdown seat jolt when main gear makes runway contact.
    if (!prev_on_ground_pov_ && ns.on_ground && head_scale > 0.01f) {
        const float impact = std::clamp(static_cast<float>(-prev_vsi_pov_) * 0.16f, 0.06f, 0.65f);
        cockpit_head_vel_.y -= impact * head_scale;
    }
    prev_on_ground_pov_ = ns.on_ground;
    prev_vsi_pov_ = ns.vsi_mps;

    const float lat_lean = static_cast<float>(std::clamp(-ns.beta_deg * 0.0018 - ns.p_rps * 0.012, -0.024, 0.024)) * head_scale;
    const float target_y = std::clamp(-g_delta * 0.020f - g_jerk * 0.0018f, -0.042f, 0.042f) * head_scale;
    const float target_z = std::clamp(static_cast<float>((ns.tas_kt - 95.0) * 0.00022), -0.012f, 0.012f) * head_scale;
    // Natural frequency ~11 rad/s, critical damping ratio ~0.92 -> solid human head inertia, no bounce/jello
    const float fdt = static_cast<float>(std::min(dt, 0.04));
    const float k_spring = 115.0f, c_damp = 19.5f;
    cockpit_head_vel_.x += ((lat_lean - cockpit_shake_pos_.x) * k_spring - cockpit_head_vel_.x * c_damp) * fdt;
    cockpit_head_vel_.y += ((target_y - cockpit_shake_pos_.y) * k_spring - cockpit_head_vel_.y * c_damp) * fdt;
    cockpit_head_vel_.z += ((target_z - cockpit_shake_pos_.z) * k_spring - cockpit_head_vel_.z * c_damp) * fdt;
    cockpit_shake_pos_.x += cockpit_head_vel_.x * fdt;
    cockpit_shake_pos_.y += cockpit_head_vel_.y * fdt;
    cockpit_shake_pos_.z += cockpit_head_vel_.z * fdt;

    // Tactile mechanical vibration: stall buffet, runway/grass rollout, starter crank & subtle idle engine thrum.
    const float stall_buffet = (!ns.on_ground && ns.ias_kt > 20.0)
        ? std::clamp(static_cast<float>((ns.alpha_deg - 11.8) / 4.5), 0.0f, 1.0f) * 0.0055f : 0.0f;
    const float ground_rumble = (ns.on_ground && ns.ground_speed_mps > 2.0)
        ? std::clamp(static_cast<float>(ns.ground_speed_mps / 26.0), 0.0f, 1.0f) * 0.0040f : 0.0f;
    const float eng_shudder = (systems_.is_starter_cranking() || systems_.is_sputtering()) ? 0.0042f : 0.0f;
    const float idle_thrum = (systems_.is_engine_running() && ns.rpm > 450.0 && ns.rpm < 1250.0)
        ? (0.0007f * std::sin(static_cast<float>(sim_time_sec) * 48.0f) * head_scale) : 0.0f;
    const float mech_amp = (stall_buffet + ground_rumble + eng_shudder) * head_scale;
    if (mech_amp > 1e-5f) {
        static thread_local std::mt19937 vib_rng{std::random_device{}()};
        std::uniform_real_distribution<float> u11(-1.0f, 1.0f);
        cockpit_shake_pos_.x += u11(vib_rng) * mech_amp * 0.65f;
        cockpit_shake_pos_.y += u11(vib_rng) * mech_amp;
    }
    cockpit_shake_pos_.y += idle_thrum;

    // Dynamic pilot gaze anticipation: smoothly look slightly into coordinated turns + gentle horizon hold!
    const float look_blend = std::min(1.0f, fdt * 4.2f);
    const float want_yaw   = (!ns.on_ground) ? std::clamp(static_cast<float>(-ns.roll_deg * 0.16), -6.5f, 6.5f) * head_scale : 0.0f;
    const float want_pitch = (!ns.on_ground) ? std::clamp(static_cast<float>(ns.pitch_deg * 0.10), -2.2f, 2.2f) * head_scale : 0.0f;
    const float want_roll  = (!ns.on_ground) ? std::clamp(static_cast<float>(ns.roll_deg * 0.075), -2.6f, 2.6f) * head_scale : 0.0f;
    cockpit_look_feel_.x += (want_yaw   - cockpit_look_feel_.x) * look_blend;
    cockpit_look_feel_.y += (want_pitch - cockpit_look_feel_.y) * look_blend;
    cockpit_look_feel_.z += (want_roll  - cockpit_look_feel_.z) * look_blend;
    cockpit_shake_rot_ = {0.0f, 0.0f};
    st_.heading_deg = ns.heading_deg;
    st_.pitch_deg = ns.pitch_deg;
    st_.roll_deg = ns.roll_deg;
    st_.speed_mps = ns.ground_speed_mps;
    st_.vsi_mps = ns.vsi_mps;
    st_.vel_east_mps = ns.vel_east_mps;
    st_.vel_north_mps = ns.vel_north_mps;
    resolve_world_collisions(dt);
}

void AircraftAndHud::detach_structural_part(const char *node_name, Vec3 local_vel, Vec3 ang_vel) {
    for (const auto &bp : broken_parts_) {
        if (bp.node == node_name && bp.detached) return;
    }
    BrokenPart bp{};
    bp.node = node_name;
    bp.vel = local_vel;
    bp.ang_vel = ang_vel;
    bp.detached = true;
    broken_parts_.push_back(std::move(bp));
}

void AircraftAndHud::trigger_catastrophic_breakup(const char *reason, double impact_spd) {
    const float s = static_cast<float>(std::clamp(impact_spd / 22.0, 0.5, 2.5));
    airframe_destroyed_ = true;
    damage_ = 1.0;
    dmg_nose_ = 1.0;
    prop_nicks_ = 1.0;
    windshield_crack_ = 1.0;
    st_.ap_master = false;
    if (!broken_prop_) {
        broken_prop_ = true;
        detach_structural_part("PropBlades", {2.5f * s, 4.2f * s, -3.5f * s}, {9.0f, 14.0f, 11.0f});
    }
    if (!broken_gear_n_) {
        broken_gear_n_ = true;
        detach_structural_part("NoseGear", {-1.8f * s, 2.2f * s, 3.8f * s}, {6.0f, 3.0f, 8.0f});
    }
    if (!broken_gear_l_) broken_gear_l_ = true;
    if (!broken_gear_r_) broken_gear_r_ = true;
    if (!broken_wing_l_) {
        broken_wing_l_ = true;
        dmg_wing_l_ = 1.0;
        detach_structural_part("Wing_L", {-6.5f * s, 4.8f * s, 5.2f * s}, {3.2f, 2.4f, 4.8f});
    }
    if (impact_spd > 28.0 && !broken_tail_) {
        broken_tail_ = true;
        dmg_tail_ = 1.0;
        detach_structural_part("Tail", {2.0f * s, 5.5f * s, 7.5f * s}, {-4.2f, 3.5f, 2.6f});
    }
    systems_.set_magnetos(0);
    systems_.set_avionics_master(false);
    systems_.set_engine_running_state(false, last_air_.oat_c);
    impact_fx_s_ = 3.5f;
    collision_msg_ = reason;
    collision_msg_s_ = 12.0;
}

void AircraftAndHud::resolve_world_collisions(double dt) {
    if (impact_fx_s_ > 0.0f) impact_fx_s_ = std::max(0.0f, impact_fx_s_ - static_cast<float>(dt));
    if (impact_cooldown_s_ > 0.0) impact_cooldown_s_ = std::max(0.0, impact_cooldown_s_ - dt);
    if (collision_msg_s_ > 0.0) collision_msg_s_ = std::max(0.0, collision_msg_s_ - dt);
    if (st_.slew_fast) return;

    const nspain::FlightState &fs = fdm_.state();
    const double spd_total = std::hypot(std::hypot(fs.vel_east_mps, fs.vel_north_mps), fs.vsi_mps);

    // 0. Airborne structural overload (VNE overspeed > 178 kt or > +5.4G / < -2.8G snaps wing clean off!)
    if (!fs.on_ground) {
        if ((fs.ias_kt > 178.0 || fs.g_load > 5.4 || fs.g_load < -2.8) && (!broken_wing_l_ || !broken_wing_r_)) {
            const bool snap_left = !broken_wing_l_ && (fs.roll_deg >= 0.0 || broken_wing_r_);
            if (snap_left) {
                broken_wing_l_ = true;
                dmg_wing_l_ = 1.0;
                detach_structural_part("Wing_L", {-7.5f, 5.5f, 9.0f}, {3.5f, 2.2f, 6.0f});
                fdm_.apply_impact_impulse(0, 0, 0, fs.vel_east_mps, fs.vsi_mps - 2.0, fs.vel_north_mps, fs.p_rps - 2.6, fs.q_rps, fs.r_rps + 1.2);
            } else {
                broken_wing_r_ = true;
                dmg_wing_r_ = 1.0;
                detach_structural_part("Wing_R", {+7.5f, 5.5f, 9.0f}, {3.5f, -2.2f, -6.0f});
                fdm_.apply_impact_impulse(0, 0, 0, fs.vel_east_mps, fs.vsi_mps - 2.0, fs.vel_north_mps, fs.p_rps + 2.6, fs.q_rps, fs.r_rps - 1.2);
            }
            damage_ = std::min(1.0, damage_ + 0.65);
            st_.ap_master = false;
            impact_fx_s_ = 2.0f;
            collision_msg_ = (fs.ias_kt > 178.0) ? "OVERSPEED BREAKUP: WING SHEARED OFF!" : "OVER-G STRUCTURAL FAILURE: WING SHEARED OFF!";
            collision_msg_s_ = 8.0;
        }
        if (aircraft_.uses_rotax_912() && systems_.get_flaps_actual_deg() > 0.5 &&
            fs.ias_kt > aircraft_.max_flap_speed_kt && impact_cooldown_s_ <= 0.0) {
            char message[72];
            std::snprintf(message, sizeof(message), "FLAPS EXTENDED ABOVE %.0f KIAS", aircraft_.max_flap_speed_kt);
            collision_msg_ = message;
            collision_msg_s_ = 2.0;
            impact_cooldown_s_ = 2.0;
        } else if (!aircraft_.uses_rotax_912() && systems_.get_flaps_actual_deg() > 15.0 &&
                   fs.ias_kt > aircraft_.max_flap_speed_kt && impact_cooldown_s_ <= 0.0) {
            systems_.set_flaps_target_deg(0.0);
            dmg_wing_l_ = std::min(1.0, dmg_wing_l_ + 0.35);
            dmg_wing_r_ = std::min(1.0, dmg_wing_r_ + 0.35);
            damage_ = std::min(1.0, damage_ + 0.25);
            impact_cooldown_s_ = 1.0;
            char message[72];
            std::snprintf(message, sizeof(message), "FLAP OVERSPEED (>%.0f KT): FLAP ACTUATOR DAMAGED!",
                          aircraft_.max_flap_speed_kt);
            collision_msg_ = message;
            collision_msg_s_ = 5.5;
        }
    }

    // 1. Ground impact, gear collapse, prop strike, wingtip/tail strike & catastrophic crash breakup
    if (!prev_ground_coll_ && fs.on_ground) {
        const bool bad_attitude = (std::abs(fs.roll_deg) > 58.0 || std::abs(fs.pitch_deg) > 36.0);
        if (prev_vsi_coll_ < -8.0 || (bad_attitude && spd_total > 12.0)) {
            trigger_catastrophic_breakup("CRASH IMPACT: AIRFRAME DESTROYED! (Esc -> Park/Reset)", spd_total);
            // Kill rubber-ball rebound: slide/crumple onto ground
            fdm_.apply_impact_impulse(0, 0, 0, fs.vel_east_mps * 0.25, 0.0, fs.vel_north_mps * 0.25,
                                      fs.p_rps * 0.2, fs.q_rps * 0.2, fs.r_rps * 0.4);
        } else if (prev_vsi_coll_ < -4.2) {
            // Severe hard landing: collapses nose or main gear + prop strike kills engine!
            const double sev = std::clamp((-prev_vsi_coll_ - 4.0) / 5.0, 0.25, 1.0);
            damage_ = std::min(1.0, damage_ + sev * 0.65);
            gear_alignment_ = std::clamp(gear_alignment_ + (fs.roll_deg >= 0.0 ? 1.0 : -1.0) * sev * 0.85, -1.0, 1.0);
            tire_wear_ = 1.0;
            if (fs.pitch_deg < -0.5) {
                broken_gear_n_ = true;
                broken_prop_ = true;
                dmg_nose_ = std::min(1.0, dmg_nose_ + 0.85);
                prop_nicks_ = 1.0;
                systems_.set_magnetos(0);
                systems_.set_engine_running_state(false, last_air_.oat_c);
                collision_msg_ = "HARD NOSE IMPACT: NOSE GEAR COLLAPSED & PROP STRIKE!";
            } else if (fs.roll_deg < -6.0) {
                broken_gear_l_ = true;
                dmg_wing_l_ = std::min(1.0, dmg_wing_l_ + 0.65);
                collision_msg_ = "HARD LANDING: LEFT MAIN GEAR COLLAPSED!";
            } else if (fs.roll_deg > 6.0) {
                broken_gear_r_ = true;
                dmg_wing_r_ = std::min(1.0, dmg_wing_r_ + 0.65);
                collision_msg_ = "HARD LANDING: RIGHT MAIN GEAR COLLAPSED!";
            } else {
                broken_gear_l_ = broken_gear_r_ = true;
                collision_msg_ = "HARD LANDING: MAIN LANDING GEAR COLLAPSED!";
            }
            if (sev > 0.45) windshield_crack_ = std::min(1.0, windshield_crack_ + sev * 0.85);
            impact_fx_s_ = std::max(impact_fx_s_, 1.8f);
            cockpit_head_vel_.y -= static_cast<float>(sev * 1.8);
            collision_msg_s_ = 7.5;
        } else if (prev_vsi_coll_ < -3.0) {
            const double sev = std::clamp((-prev_vsi_coll_ - 3.0) / 4.0, 0.08, 0.40);
            damage_ = std::min(1.0, damage_ + sev * 0.35);
            tire_wear_ = std::min(1.0, tire_wear_ + sev * 0.40);
            cockpit_head_vel_.y -= static_cast<float>(sev * 1.1);
            collision_msg_ = "HARD LANDING: CHECK LANDING GEAR";
            collision_msg_s_ = 4.5;
        }
    }
    // Continuous ground-roll wingtip / nose-prop / tail strikes
    if (fs.on_ground && spd_total > 12.0 && impact_cooldown_s_ <= 0.0) {
        if (fs.roll_deg < -18.0 && !broken_wing_l_) {
            dmg_wing_l_ = std::min(1.0, dmg_wing_l_ + 0.55);
            damage_ = std::min(1.0, damage_ + 0.45);
            if (spd_total > 24.0 || fs.roll_deg < -32.0) {
                broken_wing_l_ = true;
                detach_structural_part("Wing_L", {-4.5f, 3.0f, 4.5f}, {2.5f, 3.0f, 4.0f});
                collision_msg_ = "WINGTIP GROUND STRIKE: LEFT WING BROKEN OFF!";
            } else {
                collision_msg_ = "LEFT WINGTIP GROUND STRIKE!";
            }
            collision_msg_s_ = 6.0;
            impact_fx_s_ = 1.5f;
            impact_cooldown_s_ = 0.5;
        } else if (fs.roll_deg > 18.0 && !broken_wing_r_) {
            dmg_wing_r_ = std::min(1.0, dmg_wing_r_ + 0.55);
            damage_ = std::min(1.0, damage_ + 0.45);
            if (spd_total > 24.0 || fs.roll_deg > 32.0) {
                broken_wing_r_ = true;
                detach_structural_part("Wing_R", {+4.5f, 3.0f, 4.5f}, {2.5f, -3.0f, -4.0f});
                collision_msg_ = "WINGTIP GROUND STRIKE: RIGHT WING BROKEN OFF!";
            } else {
                collision_msg_ = "RIGHT WINGTIP GROUND STRIKE!";
            }
            collision_msg_s_ = 6.0;
            impact_fx_s_ = 1.5f;
            impact_cooldown_s_ = 0.5;
        } else if (fs.pitch_deg < -10.0 && !broken_prop_) {
            broken_prop_ = true;
            broken_gear_n_ = true;
            prop_nicks_ = 1.0;
            dmg_nose_ = 1.0;
            systems_.set_magnetos(0);
            systems_.set_engine_running_state(false, last_air_.oat_c);
            detach_structural_part("PropBlades", {2.2f, 3.0f, -2.5f}, {10.0f, 12.0f, 8.0f});
            collision_msg_ = "PROP STRIKE ON GROUND: ENGINE SEIZED!";
            collision_msg_s_ = 7.0;
            impact_fx_s_ = 1.8f;
            impact_cooldown_s_ = 0.5;
        } else if (fs.pitch_deg > 17.0 && !broken_tail_) {
            dmg_tail_ = std::min(1.0, dmg_tail_ + 0.70);
            if (spd_total > 26.0) {
                broken_tail_ = true;
                detach_structural_part("Tail", {1.0f, 2.5f, 5.5f}, {-3.5f, 2.0f, 2.0f});
                collision_msg_ = "TAILSTRIKE: EMPENNAGE BROKEN OFF!";
            } else {
                collision_msg_ = "TAILSTRIKE: TAIL STRUCTURE DAMAGED!";
            }
            collision_msg_s_ = 6.0;
            impact_cooldown_s_ = 0.5;
        }
    }
    prev_ground_coll_ = fs.on_ground;
    prev_vsi_coll_ = fs.vsi_mps;

    if (!pack_ || impact_cooldown_s_ > 0.0 || fs.agl_m > 125.0) return;

    double mlat = 111132.0, mlon = 82600.0;
    nspain::meters_per_degree(fs.lat_deg, mlat, mlon);
    const Mat4 ac_rot = Mat4::rotate_yxz(
        static_cast<float>(-fs.heading_deg * DEG2RAD_D),
        static_cast<float>(fs.pitch_deg * DEG2RAD_D),
        static_cast<float>(-fs.roll_deg * DEG2RAD_D)
    );
    struct Probe { Vec3 local; double radius; int zone; }; // zone: 0=nose,1=wingL,2=wingR,3=tail,4=cabin/gear
    static const Probe kProbes[5] = {
        {{ 0.00f, -0.05f, -2.05f}, 0.55, 0},
        {{-5.35f,  0.42f, -0.15f}, 0.50, 1},
        {{ 5.35f,  0.42f, -0.15f}, 0.50, 2},
        {{ 0.00f,  0.35f,  4.35f}, 0.50, 3},
        {{ 0.00f, -0.45f,  0.15f}, 0.70, 4},
    };

    PackReader::ObjectCollisionHit best{};
    int best_zone = -1;
    for (const Probe &p : kProbes) {
        const Vec4 w = ac_rot.mul({p.local.x, p.local.y, p.local.z, 0.0f});
        const double plat = fs.lat_deg + (-w.z) / mlat;
        const double plon = fs.lon_deg + w.x / mlon;
        const double palt = fs.alt_msl_m + w.y;
        const PackReader::ObjectCollisionHit hit = pack_->query_object_collision(plat, plon, palt, p.radius);
        if (hit.hit && (!best.hit || hit.kind < best.kind || (hit.kind == best.kind && hit.penetration_m > best.penetration_m))) {
            best = hit;
            best_zone = p.zone;
        }
    }
    if (!best.hit) return;

    const double ve = fs.vel_east_mps, vu = fs.vsi_mps, vn = fs.vel_north_mps;
    const double spd = std::hypot(std::hypot(ve, vn), vu);
    if (best.kind == 3) {
        // Tree crown canopy foliage snag: slow aircraft, chip prop/leading edge, push gently clear
        const double sev = std::clamp(spd / 62.0, 0.05, 0.30);
        damage_ = std::min(1.0, damage_ + sev * 0.45);
        if (best_zone == 0 || best_zone == 4) {
            prop_nicks_ = std::min(1.0, prop_nicks_ + sev * 0.75);
            dmg_nose_ = std::min(1.0, dmg_nose_ + sev * 0.55);
            windshield_crack_ = std::min(1.0, windshield_crack_ + sev * 0.35);
        } else if (best_zone == 1) {
            dmg_wing_l_ = std::min(1.0, dmg_wing_l_ + sev * 0.85);
        } else if (best_zone == 2) {
            dmg_wing_r_ = std::min(1.0, dmg_wing_r_ + sev * 0.85);
        } else {
            dmg_tail_ = std::min(1.0, dmg_tail_ + sev * 0.75);
        }
        const double roll_kick = (best_zone == 1) ? 0.55 : ((best_zone == 2) ? -0.55 : 0.0);
        const double yaw_kick  = (best_zone == 1) ? -0.45 : ((best_zone == 2) ? 0.45 : 0.0);
        fdm_.apply_impact_impulse(
            0.0, best.penetration_m + 0.35, 0.0,
            ve * 0.86, std::max(vu * 0.75 + 1.2, 0.8), vn * 0.86,
            fs.p_rps + roll_kick, fs.q_rps + 0.22, fs.r_rps + yaw_kick
        );
        impact_fx_s_ = std::max(impact_fx_s_, 0.9f);
        impact_cooldown_s_ = 0.25;
        cockpit_head_vel_.y -= 0.45f;
        collision_msg_ = "TREE CANOPY STRIKE! PROP & WING SCRAPED";
        collision_msg_s_ = 4.5;
    } else {
        // Solid impact (building, bridge/wall/landmark, or tree trunk)
        const double v_into = -(ve * best.normal_e + vu * best.normal_up + vn * best.normal_n);
        if (v_into < -1.0 && best.penetration_m < 0.25) return;
        const double imp = std::max(std::max(v_into, spd * 0.45), 1.8);
        const double sev = std::clamp(imp / 24.0, 0.12, 0.96);

        damage_ = std::min(1.0, damage_ + sev * 0.85);
        if (best_zone == 0) {
            dmg_nose_ = std::min(1.0, dmg_nose_ + sev * 1.15);
            prop_nicks_ = 1.0;
            windshield_crack_ = std::min(1.0, windshield_crack_ + sev * 0.95);
            if (imp > 20.0) {
                trigger_catastrophic_breakup("HEAD-ON COLLISION: AIRFRAME DESTROYED!", imp);
            } else {
                broken_prop_ = true;
                broken_gear_n_ = true;
                detach_structural_part("PropBlades", {2.0f, 3.5f, -2.5f}, {9.0f, 11.0f, 8.0f});
                systems_.set_magnetos(0);
                systems_.set_engine_running_state(false, last_air_.oat_c);
            }
        } else if (best_zone == 1) {
            dmg_wing_l_ = std::min(1.0, dmg_wing_l_ + sev * 1.25);
            if (imp > 16.0 && !broken_wing_l_) {
                broken_wing_l_ = true;
                detach_structural_part("Wing_L", {-6.0f, 4.5f, 6.0f}, {3.5f, 2.5f, 5.0f});
            }
        } else if (best_zone == 2) {
            dmg_wing_r_ = std::min(1.0, dmg_wing_r_ + sev * 1.25);
            if (imp > 16.0 && !broken_wing_r_) {
                broken_wing_r_ = true;
                detach_structural_part("Wing_R", {+6.0f, 4.5f, 6.0f}, {3.5f, -2.5f, -5.0f});
            }
        } else if (best_zone == 3) {
            dmg_tail_ = std::min(1.0, dmg_tail_ + sev * 1.25);
            if (imp > 18.0 && !broken_tail_) {
                broken_tail_ = true;
                detach_structural_part("Tail", {1.5f, 4.2f, 6.5f}, {-4.0f, 2.5f, 2.2f});
            }
        } else {
            if (imp > 22.0) trigger_catastrophic_breakup("STRUCTURAL COLLISION: AIRFRAME DESTROYED!", imp);
            dmg_nose_ = std::min(1.0, dmg_nose_ + sev * 0.55);
            gear_alignment_ = std::clamp(gear_alignment_ + (fs.roll_deg >= 0.0 ? 1.0 : -1.0) * sev * 0.85, -1.0, 1.0);
            tire_wear_ = std::min(1.0, tire_wear_ + sev * 0.75);
            windshield_crack_ = std::min(1.0, windshield_crack_ + sev * 0.90);
        }

        const double bounce = airframe_destroyed_ ? 0.4 : ((1.0 + 0.18) * std::max(0.0, v_into) + 1.2);
        const double keep_v = airframe_destroyed_ ? 0.18 : 0.40;
        const double nve = std::clamp(ve * keep_v + best.normal_e * bounce, -45.0, 45.0);
        const double nvu = std::clamp(vu * keep_v + best.normal_up * bounce, -25.0, 14.0);
        const double nvn = std::clamp(vn * keep_v + best.normal_n * bounce, -45.0, 45.0);
        const double roll_kick = (best_zone == 1) ? (1.8 * sev) : ((best_zone == 2) ? (-1.8 * sev) : 0.0);
        const double yaw_kick  = (best_zone == 1) ? (-1.9 * sev) : ((best_zone == 2) ? (1.9 * sev) : 0.0);
        const double push = std::clamp(static_cast<double>(best.penetration_m) + 0.32, 0.25, 16.0);
        fdm_.apply_impact_impulse(
            best.normal_e * push, best.normal_up * push + 0.12, best.normal_n * push,
            nve, nvu, nvn,
            std::clamp(fs.p_rps + roll_kick, -3.5, 3.5),
            std::clamp(fs.q_rps + (best_zone == 0 ? 0.6 : -0.4) * sev, -2.5, 2.5),
            std::clamp(fs.r_rps + yaw_kick, -3.0, 3.0)
        );
        impact_fx_s_ = 1.6f;
        impact_cooldown_s_ = 0.22;
        cockpit_head_vel_.y -= static_cast<float>(0.65 + sev * 1.1);
        cockpit_head_vel_.z -= static_cast<float>(0.85 * sev);
        collision_msg_ = (best.kind == 0) ? "COLLISION: BUILDING IMPACT!"
            : ((best.kind == 1) ? "COLLISION: STRUCTURE / WALL IMPACT!" : "COLLISION: TREE TRUNK STRIKE!");
        collision_msg_s_ = 5.5;
    }

    const nspain::FlightState &post = fdm_.state();
    st_.lat_deg = post.lat_deg;
    st_.lon_deg = post.lon_deg;
    st_.alt_msl_m = post.alt_msl_m;
    st_.ground_m = pack_->sample_elevation(post.lat_deg, post.lon_deg);
    st_.heading_deg = post.heading_deg;
    st_.pitch_deg = post.pitch_deg;
    st_.roll_deg = post.roll_deg;
    st_.speed_mps = post.ground_speed_mps;
    st_.vsi_mps = post.vsi_mps;
    st_.vel_east_mps = post.vel_east_mps;
    st_.vel_north_mps = post.vel_north_mps;
}


} // namespace nsim
