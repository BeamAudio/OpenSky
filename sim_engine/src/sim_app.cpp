#include "sim_app.hpp"

#include "app_paths.hpp"
#include "fleet_profile.hpp"
#include "regional_scenery.hpp"
#include "runtime_checks.hpp"
#include "simulation_clock.hpp"
#include "simulation_date_time.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace nsim {

namespace {
bool bbox_contains_region(const PackReader::LoadedRegion &r, double lat, double lon) {
    return lat >= r.hdr.lat_min && lat <= r.hdr.lat_max &&
           lon >= r.hdr.lon_min && lon <= r.hdr.lon_max;
}
} // namespace

void SimApp::show_loading(const char *title, const char *stage, float progress01) {
if (!cfg_.interactive_run) return;
frontend_.draw_loading_screen(ac_hud_, win_.width(), win_.height(), title, stage, progress01);
win_.swap_buffers();
win_.poll_events();
}

void SimApp::cancel_async_crossing() {
if (async_cross_.active) {
    if (async_cross_.cpu_future.valid()) async_cross_.cpu_future.wait();
    async_cross_.cpu_future = {};
    async_cross_.prepared = {};
    async_cross_.active = false;
    async_cross_.stage2_streaming = false;
}
objects_.cancel_road_stream();
objects_.cancel_staged_reanchor_upload();
streamer_.cancel_async_transition();
}

bool SimApp::transition_world(double lat, double lon, const char *loading_title,
                              bool preserve_weather) {
cancel_async_crossing();
if (loading_title) show_loading(loading_title, "Preparing world coordinates...", 0.20f);
const auto next_frame = pack_.prepare_world_frame(lat, lon, !cfg_.promo_only);
if (next_frame) {
    reg_atmo_.finish_pending_initialization();
    objects_.cancel_road_stream();
    pack_.commit_world_frame(next_frame);
    vegetation_.invalidate();
    ground_veg_.invalidate();
    if (loading_title) show_loading(loading_title, "Streaming coarse terrain & IGN PNOA...", 0.50f);
    streamer_.invalidate_all_and_prewarm(sky_clouds_.atmo().sun_dir, lat, lon);
    if (loading_title) show_loading(loading_title, "Loading local buildings, roads & traffic...", 0.78f);
    objects_.on_reanchor();
    living_traffic_.on_reanchor();
    sky_clouds_.reset_temporal_history();
}
reg_atmo_.sync_region(lat, lon);
reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, !cfg_.interactive_run && !preserve_weather, wx_advance_);
return next_frame != nullptr;
}

bool SimApp::step_flight_world_transition(double lat, double lon, double vel_e, double vel_n) {
if (async_cross_.active && async_cross_.stage2_streaming) {
    objects_.pump_staged_reanchor_upload();
    if (!reg_atmo_.poll_pending_initialization()) return false;
    const double elapsed = PlatformWindow::now_sec() - async_cross_.start_wall_t;
    if (!streamer_.is_async_transition_ready(elapsed) || !objects_.staged_reanchor_upload_ready()) return false;
    if (async_cross_.prepared.frame) {
        objects_.cancel_road_stream();
        pack_.commit_world_frame(async_cross_.prepared.frame);
        streamer_.commit_async_transition();
        vegetation_.invalidate();
        ground_veg_.invalidate();
        objects_.commit_staged_reanchor_upload();
        living_traffic_.on_reanchor();
        sky_clouds_.reset_temporal_history();
        reg_atmo_.sync_region(lat, lon);
        reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, false, wx_advance_);
    } else {
        streamer_.cancel_async_transition();
    }
    async_cross_.prepared = {};
    async_cross_.stage2_streaming = false;
    async_cross_.active = false;
    return true;
}
if (async_cross_.active && !async_cross_.stage2_streaming) {
    if (async_cross_.cpu_future.valid() &&
        async_cross_.cpu_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        async_cross_.prepared = async_cross_.cpu_future.get();
        async_cross_.cpu_future = {};
        if (async_cross_.prepared.frame) {
            objects_.begin_staged_reanchor_upload(std::move(async_cross_.prepared.world_objs));
            async_cross_.stage2_streaming = true;
            streamer_.begin_async_transition(async_cross_.prepared.frame, sky_clouds_.atmo().sun_dir,
                                            lat, lon, vel_e, vel_n);
        } else {
            async_cross_.active = false;
        }
    }
    return false;
}
const double anchor_drift_m = nspain::haversine_m(lat, lon, pack_.anchor_lat(), pack_.anchor_lon());
const auto *flight_region = pack_.find_region_at(lat, lon);
const auto *anchor_region = pack_.find_region_at(pack_.anchor_lat(), pack_.anchor_lon());
const bool out_of_anchor_box = anchor_region && !bbox_contains_region(*anchor_region, lat, lon);
const bool region_crossed = flight_region && flight_region != anchor_region && out_of_anchor_box;
// Recenter before the aircraft approaches the edge of the 164 km
// terrain square and loses the distant scenery in its forward view.
const bool recenter = anchor_drift_m > 40000.0;
if (recenter || region_crossed) {
    async_cross_.active = true;
    async_cross_.stage2_streaming = false;
    async_cross_.start_wall_t = PlatformWindow::now_sec();
    async_cross_.cpu_future = std::async(std::launch::async, [this, lat, lon, recenter]() {
        AsyncPrepareResult res;
        res.frame = pack_.prepare_world_frame(lat, lon, !recenter);
        if (res.frame) res.world_objs = objects_.prepare_reanchor_cpu(*res.frame);
        return res;
    });
}
return false;
}

void SimApp::set_vsync(bool enabled) {
if (enabled == requested_vsync_) return;
requested_vsync_ = enabled;
active_vsync_ = win_.set_vsync(enabled) && enabled;
}

void SimApp::pace_present(int limit) {
if (limit <= 0 || (active_vsync_ && limit >= win_.refresh_hz() - 1.5)) {
    paced_fps_ = 0.0;
    return;
}
const double period = 1.0 / limit;
double now = PlatformWindow::now_sec();
if (paced_fps_ != limit || present_deadline_ < now - period * 0.5) present_deadline_ = now;
paced_fps_ = limit;
if (present_deadline_ > now) {
    glFlush();
    PlatformWindow::sleep_sec(present_deadline_ - now);
    now = PlatformWindow::now_sec();
}
present_deadline_ = std::max(present_deadline_ + period, now + period * 0.45);
}

float SimApp::regime_fog_mult() const {
const int clarity = ac_hud_.graphics_settings().atmosphere_clarity;
const float clarity_mult = (clarity == 0) ? 0.85f : (clarity == 1 ? 1.15f : 1.55f);
switch (reg_atmo_.regime()) {
    case WindRegime::CIERZO_NW:        return 0.72f * clarity_mult;
    case WindRegime::PYRENEAN_THERMAL: return 1.00f * clarity_mult;
    case WindRegime::FOEHN_SUR:        return 1.35f * clarity_mult;
    case WindRegime::KATABATIC_DAWN:   return 1.85f * clarity_mult;
    case WindRegime::CONVECTIVE_STORM: return 1.55f * clarity_mult;
    case WindRegime::WINTER_ICING:     return 1.70f * clarity_mult;
    default:                           break;
}
return clarity_mult;
}

void SimApp::step_flight(double dt) {
const double start = profiler_.cpu_start();
ac_hud_.step_inputs_and_physics(win_, dt, sky_clouds_.atmo(), reg_atmo_, sim_time_);
profiler_.cpu_end(FlightProfiler::InputPhysics, start);
}

void SimApp::update_environment(bool step_weather) {
const double weather_start = profiler_.cpu_start();
const bool walking = frontend_.walking();
const auto &walker = frontend_.walker();
const auto &aircraft = ac_hud_.state();
const double lat = walking ? walker.lat : aircraft.lat_deg;
const double lon = walking ? walker.lon : aircraft.lon_deg;
const double cam_ground = walking ? walker.alt - 1.68 : aircraft.ground_m;
const auto date_time = simulation_date_time(sim_time_, cfg_.season_override);
const auto sun = simulation_sun(date_time, lat, lon, tod_slot_);
if (step_weather) {
    if ((frame_idx_ % 180) == 0) reg_atmo_.sync_region(lat, lon);
    if (!walking) reg_atmo_.update_refinement_center(aircraft.lat_deg, aircraft.lon_deg);
    reg_atmo_.update_field(sun.direction, sim_time_, false, wx_advance_);
}
const WeatherSnapshot *bakedw = reg_atmo_.has_weather() ? &reg_atmo_.weather() : nullptr;
Vec2 steer_wind_en{0.0f, 0.0f};
bool have_steer_wind = false;
if (reg_atmo_.has_model()) {
    const double ref_e = (lon - pack_.anchor_lon()) * pack_.anchor_m_lon();
    const double ref_n = (lat - pack_.anchor_lat()) * pack_.anchor_m_lat();
    const auto l1 = reg_atmo_.debug_sample(ref_e, ref_n, 1);
    const auto l2 = reg_atmo_.debug_sample(ref_e, ref_n, 2);
    if (l1.valid && l2.valid) {
        steer_wind_en = {
            0.56f * l1.wind_enu_mps.x + 0.44f * l2.wind_enu_mps.x,
            0.56f * l1.wind_enu_mps.y + 0.44f * l2.wind_enu_mps.y
        };
        have_steer_wind = true;
    }
}
const double env_agl = std::max(0.0, (walking ? walker.alt : aircraft.alt_msl_m) - cam_ground);
const Vec3 env_gnd_alb = pack_.sample_imagery_rgb(lat, lon);
const float env_water = pack_.sample_surface(lat, lon).z;
const auto walk_air = (walking && reg_atmo_.has_model())
    ? reg_atmo_.sample_published_at(lat, lon, walker.alt) : std::nullopt;
sky_clouds_.update_solar_and_weather(cam_ground, tod_slot_, sim_time_, date_time, sun,
                                    regime_fog_mult(), wx_advance_, bakedw,
                                    have_steer_wind ? &steer_wind_en : nullptr,
                                    walk_air ? &*walk_air : &ac_hud_.last_air(), reg_atmo_.model_source(),
                                    env_gnd_alb, env_water, static_cast<float>(env_agl), promo_max_advect_dt_);
streamer_.set_sun_direction(sky_clouds_.atmo().sun_dir);
if (dot(sky_clouds_.atmo().sun_dir, last_stream_sun_) < 0.996f) {
    last_stream_sun_ = sky_clouds_.atmo().sun_dir;
    streamer_.invalidate_shadows();
}
profiler_.cpu_end(FlightProfiler::Weather, weather_start);
}

void SimApp::render_one_frame(bool draw_hud, int max_new_tree_cells, const std::string &save_png, float fov_deg, bool replay_hud, bool weather_model_overlay) {
frame_idx_++;
profiler_.start_frame(frame_idx_, quality_);
double prepare_start = profiler_.cpu_start();
const FlightSimState &st = ac_hud_.state();
const GraphicsSettings &render_settings = ac_hud_.graphics_settings();
const bool adaptive = quality_ == 0 && (render_settings.fps_limit == 60 || (cfg_.quick_profile && !cfg_.fixed_profile)) &&
                      (cfg_.interactive_run || cfg_.promo_clip == "engine_load_balancing" || (cfg_.quick_profile && !cfg_.fixed_profile));
const double pkg_temp_c = adaptive ? FlightProfiler::sample_package_temp_c() : -1.0;
const int eff_pixel_pct = frame_budget_.start(adaptive, scenic_preparing_ ? 45 : render_settings.pixel_percent,
                                             PlatformWindow::now_sec(), frame_idx_,
                                             last_cpu_work_ms_, last_queued_jobs_, pkg_temp_c);
const FlightBudgetDecision &budget_dec = frame_budget_.decision();
const bool worker_limit = budget_dec.limit_terrain_workers;
if (terrain_workers_limited_ != worker_limit) {
    terrain_workers_limited_ = worker_limit;
    streamer_.limit_workers(terrain_workers_limited_);
}
const bool walking = frontend_.walking() && !route_play_.active;
const auto &walker = frontend_.walker();
const double lat = walking ? walker.lat : st.lat_deg;
const double lon = walking ? walker.lon : st.lon_deg;
const double cam_e = (lon - pack_.anchor_lon()) * pack_.anchor_m_lon();
const double cam_n = (lat - pack_.anchor_lat()) * pack_.anchor_m_lat();
const double cam_alt = walking ? walker.alt : st.alt_msl_m;
const double cam_ground = walking ? walker.alt - 1.68 : st.ground_m;
const double cam_agl = std::max(0.0, cam_alt - cam_ground);
if (!cfg_.promo_only) {
    pack_.set_online_camera(lat, lon);
    // Rank PNOA downloads by the nearer of the aircraft and a point ~25 s ahead (capped 4 km)
    // so imagery is fetched in front of the nose, not behind the tail.
    const double vel_e = walking ? 0.0 : st.vel_east_mps;
    const double vel_n = walking ? 0.0 : st.vel_north_mps;
    const double v_len = std::hypot(vel_e, vel_n);
    if (v_len > 8.0) {
        const double ahead_m = std::min(4000.0, v_len * 25.0);
        const double ahead_lat = lat + (vel_n / v_len) * ahead_m / pack_.anchor_m_lat();
        const double ahead_lon = lon + (vel_e / v_len) * ahead_m / pack_.anchor_m_lon();
        pack_.set_online_lookahead(ahead_lat, ahead_lon, true);
    } else {
        pack_.set_online_lookahead(lat, lon, false);
    }
}

sky_clouds_.resize_if_needed(output_w_, output_h_, quality_,
                            eff_pixel_pct, render_settings.aa_mode,
                            render_settings.weather_detail, render_settings.cloud_res_percent);
if (render_settings.anisotropy != active_aniso_) {
    active_aniso_ = render_settings.anisotropy;
    streamer_.set_anisotropy(active_aniso_);
    terrain_.set_anisotropy(active_aniso_);
    objects_.set_anisotropy(active_aniso_);
}
profiler_.cpu_end(FlightProfiler::Prepare, prepare_start);
const LocalAirSample &air_now = ac_hud_.last_air();
const Vec2 local_wind_en{static_cast<float>(air_now.wind_east_mps), static_cast<float>(air_now.wind_north_mps)};
const auto surface_air = quality_ == 2 ? reg_atmo_.sample_published_at(lat, lon, cam_ground + 10.0) : std::nullopt;
const auto &scenery_air = surface_air ? *surface_air : air_now;
const Vec2 scenery_wind_target{static_cast<float>(scenery_air.wind_east_mps), static_cast<float>(scenery_air.wind_north_mps)};
const float scenery_rain_target = static_cast<float>(scenery_air.precipitation_mm_hr) * (1.0f - scenery_air.snow_factor);
const double wind_dt = sim_time_ - last_scenery_wind_time_;
if (last_scenery_wind_time_ < 0.0 || wind_dt < 0.0) {
    scenery_wind_en_ = scenery_wind_target;
    scenery_rain_mm_hr_ = scenery_rain_target;
} else {
    const float blend = static_cast<float>(-std::expm1(-wind_dt / 1.2));
    scenery_wind_en_ = scenery_wind_en_ + (scenery_wind_target - scenery_wind_en_) * blend;
    scenery_rain_mm_hr_ = std::lerp(scenery_rain_mm_hr_, scenery_rain_target, blend);
}
last_scenery_wind_time_ = sim_time_;
streamer_.begin_frame(frame_idx_, cfg_.promo_only);
streamer_.refine_online_pages(PlatformWindow::now_sec());
// Frame-time-budgeted upload cap; drains decoded PBO staging quickly on camera cuts within ms budget.
const int res_n = streamer_.resident_pages();
const int steady_up = (res_n < 192) ? 6 : 3;
const int max_up = streamer_.has_async_transition() ? 4 :
                   (adaptive ? (res_n < 48 ? 4 : budget_dec.max_uploads) : steady_up);
const double up_budget_ms = adaptive ? (streamer_.has_async_transition() ? 1.25 : budget_dec.upload_budget_ms) :
                            (quality_ == 0 ? 0.55 :
                            (streamer_.has_async_transition() ? 1.45 : (quality_ == 1 ? 0.90 : 1.50)));
profiler_.begin(FlightProfiler::Upload);
streamer_.pump_gpu_uploads(static_cast<float>(sim_time_), max_up, up_budget_ms);
profiler_.end(FlightProfiler::Upload);
prepare_start = profiler_.cpu_start();

// Camera basis: Heading 0 = North (-Z), Heading 90 = East (+X)
Mat4 ac_rot = Mat4::rotate_yxz(
    static_cast<float>(-st.heading_deg * DEG2RAD_D),
    static_cast<float>(st.pitch_deg * DEG2RAD_D),
    static_cast<float>(-st.roll_deg * DEG2RAD_D)
);
const Vec2 shake_rot = (!walking && st.view_mode == 0 && !st.paused) ? ac_hud_.cockpit_shake_rot() : Vec2{0.0f, 0.0f};
const Vec3 look_feel = (!walking && st.view_mode == 0 && !st.paused && render_settings.head_motion_mode > 0)
    ? ac_hud_.cockpit_look_feel() : Vec3{0.0f, 0.0f, 0.0f};
Mat4 look_rot = Mat4::rotate_yxz(
    (st.look_yaw_deg + look_feel.x) * DEG2RAD_F,
    (st.look_pitch_deg + shake_rot.x + look_feel.y) * DEG2RAD_F,
    (shake_rot.y + look_feel.z) * DEG2RAD_F
);
Mat4 cam_rot = ac_rot * look_rot;
Vec3 cam_off{0.0f, 0.0f, 0.0f};
if (walking) {
    cam_rot = Mat4::rotate_yxz(float(-walker.heading * DEG2RAD_D), float(walker.pitch * DEG2RAD_D), 0);
    fov_deg = cfg_.portrait_promo ? 58.0f : 46.0f; // Natural human-eye perspective
} else if (st.view_mode == 0) {
    if (std::abs(fov_deg - 50.0f) < 0.05f) {
        const float spd_breath = (!st.paused && render_settings.head_motion_mode > 0)
            ? static_cast<float>(std::clamp((st.speed_mps - 25.0) / 45.0, 0.0, 1.0)) * 1.4f
            : 0.0f;
        // Mouse wheel can zoom the cockpit view without touching the saved Settings FOV.
        const float base_fov = st.cockpit_fov_zoom_deg >= 0.0f
            ? st.cockpit_fov_zoom_deg : static_cast<float>(render_settings.cockpit_fov_deg);
        fov_deg = std::clamp(base_fov + spd_breath, 16.0f, 74.0f);
    }
    const Vec3 shk = st.paused ? Vec3{0.0f, 0.0f, 0.0f} : ac_hud_.cockpit_shake_pos();
    Vec4 co = ac_rot.mul({st.seat_lat_m + shk.x, COCKPIT_EYE_HEIGHT_M + st.seat_height_m + shk.y, -st.seat_fore_m + shk.z, 0.0f});
    cam_off = {co.x, co.y, co.z};
} else if (st.view_mode == 1) {
    Vec4 co = cam_rot.mul({0.0f, 1.65f, st.chase_dist_m, 0.0f});
    cam_off = {co.x, co.y, co.z};
} else if (st.view_mode == 2 && cfg_.topdown_dir.empty()) {
    Vec4 co = ac_rot.mul({st.free_cam_off_m.x, st.free_cam_off_m.y, st.free_cam_off_m.z, 0.0f});
    cam_off = {co.x, co.y, co.z};
}
Mat4 cam_world = Mat4::translate(cam_off) * cam_rot;
Mat4 view = cam_world.inverse();
const float aspect = static_cast<float>(output_w_) / output_h_;
Mat4 proj = Mat4::perspective_reverse_z(fov_deg * DEG2RAD_F, aspect, walking ? 0.075f : (st.view_mode == 1 ? 0.25f : 0.12f));
const Mat4 native_cockpit_vp = proj * view;
// Cover the internal scene pixel footprint over eight frames for TAA modes.
if (render_settings.aa_mode > 0 && sky_clouds_.scene_w() > 0 && sky_clouds_.scene_h() > 0) {
    auto halton = [](uint64_t n, uint32_t base) {
        float f = 1.0f, value = 0.0f;
        while (n > 0) {
            f /= static_cast<float>(base);
            value += f * static_cast<float>(n % base);
            n /= base;
        }
        return value;
    };
    uint64_t sample = ((frame_idx_ - 1) % 8) + 1;
    float jx = (halton(sample, 2) - 0.5f) * 2.0f / static_cast<float>(sky_clouds_.scene_w());
    float jy = (halton(sample, 3) - 0.5f) * 2.0f / static_cast<float>(sky_clouds_.scene_h());
    proj.m[8] -= jx;
    proj.m[9] -= jy;
}
Mat4 vp = proj * view;
Mat4 inv_vp = vp.inverse();
Frustum frustum = Frustum::from_vp_reverse_z(vp);

profiler_.cpu_end(FlightProfiler::Prepare, prepare_start);

const int q_to_detail = (quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3);
const int q_to_world  = (quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 4);
const int eff_terrain_q = render_settings.terrain_detail == 0
    ? q_to_detail : std::clamp(render_settings.terrain_detail - 1, 0, 3);
const int eff_veg_q = render_settings.vegetation_detail == 0
    ? q_to_detail : std::clamp(render_settings.vegetation_detail - 1, 0, 3);

// Real-time directional sun shadow map on High (F2, 2048) and Ultra (F3, 4096) before opaque scene pass
if (!cfg_.cockpit_qa && quality_ >= 1) {
    const Vec4 cf_sh = cam_rot.mul({0.0f, 0.0f, -1.0f, 0.0f});
    objects_.render_sun_shadow_map(
        cam_e, cam_n, cam_alt, {cf_sh.x, cf_sh.y, cf_sh.z}, sky_clouds_.atmo(), quality_,
        [&](GLuint prog, GLint u_model, GLint u_use_model) {
            if (walking) {
                const auto &p = frontend_.parking_spot();
                const Vec3 off{float((p.lon - lon) * pack_.anchor_m_lon()), float(p.alt - cam_alt),
                               float((lat - p.lat) * pack_.anchor_m_lat())};
                ac_hud_.render_aircraft_shadow(prog, u_model, u_use_model, off, float(p.heading), 0.0f, 0.0f);
            } else if (!cfg_.weather_model_video && !weather_overhead_capture_) {
                ac_hud_.render_aircraft_shadow(prog, u_model, u_use_model, cam_off,
                                              static_cast<float>(st.heading_deg),
                                              static_cast<float>(st.pitch_deg),
                                              static_cast<float>(st.roll_deg));
            }
            if (eff_veg_q >= 2 && cfg_.topdown_dir.empty()) {
                const Vec4 sun_b = objects_.sun_shadow_bounds();
                const double sway_t = promo_sway_time_ >= 0.0 ? promo_sway_time_ : sim_time_;
                vegetation_.draw_shadow_casters(
                    objects_.sun_shadow_vp(),
                    Vec3{static_cast<float>(cam_e), static_cast<float>(cam_alt), static_cast<float>(cam_n)},
                    Vec3{sun_b.x, 0.0f, sun_b.y}, sun_b.z,
                    static_cast<float>(cam_agl),
                    static_cast<float>(std::fmod(sway_t * 1.1, 2.0 * PI_D)),
                    scenery_wind_en_, eff_veg_q, reg_atmo_.weather().season
                );
            }
        }
    );
}

// Initialize reverse-Z depth before submitting opaque geometry.
const double t_p0 = PlatformWindow::now_sec();
sky_clouds_.begin_scene_pass();
const double t_p1 = PlatformWindow::now_sec();

// 2. Smooth Continuous CDLOD Quadtree Terrain + 16-Pattern Array + Cliffs + IBL Reflections + Peak Fog + RT Night!
profiler_.begin(FlightProfiler::Terrain);
TerrainGrassZone grass_zone{};
double nearest_runway_m = 1200.0;
auto consider_grass_runway = [&](const AirportRunway &rw) {
    const double ax = (rw.lon_a - pack_.anchor_lon()) * pack_.anchor_m_lon();
    const double an = (rw.lat_a - pack_.anchor_lat()) * pack_.anchor_m_lat();
    const double bx = (rw.lon_b - pack_.anchor_lon()) * pack_.anchor_m_lon();
    const double bn = (rw.lat_b - pack_.anchor_lat()) * pack_.anchor_m_lat();
    const double de = bx - ax, dn = bn - an;
    const double len = std::hypot(de, dn);
    if (len < 100.0) return;
    const double axis_e = de / len, axis_n = dn / len;
    const double t = std::clamp(((cam_e - ax) * axis_e + (cam_n - an) * axis_n) / len, 0.0, 1.0);
    const double dist = std::hypot(cam_e - (ax + de * t), cam_n - (an + dn * t));
    if (dist >= nearest_runway_m) return;
    nearest_runway_m = dist;
    grass_zone.center_en = {static_cast<float>((ax + bx) * 0.5), static_cast<float>((an + bn) * 0.5)};
    grass_zone.axis_en = {static_cast<float>(axis_e), static_cast<float>(axis_n)};
    grass_zone.half_length_m = static_cast<float>(len * 0.5 + 70.0);
    grass_zone.runway_half_width_m = static_cast<float>(rw.width_m * 0.5);
    grass_zone.outer_half_width_m = static_cast<float>(std::max(45.0, rw.width_m * 0.5 + 78.0));
    std::string surface = rw.surface;
    for (char &ch : surface) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    grass_zone.grass_runway = surface.find("grass") != std::string::npos || surface.find("turf") != std::string::npos;
};
for (const AirportInfo &airport : pack_.airports()) {
    if (airport.runways.empty()) {
        consider_grass_runway({airport.rwy_lat_a, airport.rwy_lon_a, airport.rwy_elev_a,
                               airport.rwy_lat_b, airport.rwy_lon_b, airport.rwy_elev_b,
                               airport.rwy_width_m, airport.surface});
    } else {
        for (const AirportRunway &rw : airport.runways) consider_grass_runway(rw);
    }
}
if (nearest_runway_m >= 1200.0) grass_zone = {};
const Vec4 terrain_wx_env{
    ac_hud_.ground_wetness(),
    ac_hud_.last_air().snow_factor,
    ac_hud_.last_air().lightning_flash,
    std::max(reg_atmo_.weather().storm_int, sky_clouds_.atmo().precip)
};
const int base_world_q = render_settings.world_detail == 0 ? q_to_world :
     (render_settings.world_detail == 4 ? 4 : render_settings.world_detail - 1);
const int eff_world_q = budget_dec.reduce_distant_detail ? 0 : base_world_q;
const double hdg_rad = st.heading_deg * DEG2RAD_D;
const Vec4 cam_fwd_v = cam_rot.mul({0.0f, 0.0f, -1.0f, 0.0f});
terrain_.update_and_render(
    streamer_, vp, frustum,
    cam_e, cam_n, cam_alt, cam_agl,
    walking ? 0 : st.vel_east_mps, walking ? 0 : st.vel_north_mps,
    sky_clouds_.atmo().sun_dir,
    sky_clouds_.atmo().haze_cool, sky_clouds_.atmo().haze_warm,
    sky_clouds_.atmo().haze_density, sky_clouds_.atmo().cloud_cov,
    static_cast<float>(sim_time_), scenery_wind_en_, sky_clouds_.refl_env_tex(), quality_,
    reg_atmo_.weather().season, reg_atmo_.weather().snowline_m,
    render_settings.terrain_lod_percent, grass_zone, terrain_wx_env,
    eff_terrain_q, eff_veg_q, budget_dec.terrain_lod_scale, promo_cdlod_debug_alpha_,
    objects_.sun_shadow_tex(), &objects_.sun_shadow_vp(), objects_.sun_shadow_bounds(), scenery_rain_mm_hr_,
    walking ? static_cast<double>(cam_fwd_v.x) : std::sin(hdg_rad),
    walking ? static_cast<double>(-cam_fwd_v.z) : std::cos(hdg_rad),
    pack_.anchor_lat(), pack_.anchor_lon()
);
profiler_.end(FlightProfiler::Terrain);
const double t_p2 = PlatformWindow::now_sec();

profiler_.begin(FlightProfiler::Sky);
sky_clouds_.draw_sky_background(inv_vp);
profiler_.end(FlightProfiler::Sky);

// 3. Static world geometry (settlements, hangars, roads & volumetric airfield trees) BEFORE cloud depth capture
// so high-altitude airfields & city towers properly occlude clouds behind them, while moving aircraft/ships
// draw after the copy so moving silhouettes never leave holes in cloud temporal history.
profiler_.begin(FlightProfiler::World);
if (!cfg_.cockpit_qa) {
    objects_.update_and_render(
        vp, frustum, cam_e, cam_n, cam_alt,
        sky_clouds_.atmo(), static_cast<float>(sim_time_), local_wind_en, sky_clouds_.refl_env_tex(), quality_,
        max_new_tree_cells, eff_world_q, budget_dec.city_dist_scale, base_world_q, budget_dec.city_detail_headroom,
        ac_hud_.ground_wetness()
    );
    if (cfg_.topdown_dir.empty()) {
        const Vec4 cam_fwd = cam_rot.mul({0.0f, 0.0f, -1.0f, 0.0f});
        const float veg_fwd_e = walking ? cam_fwd.x : static_cast<float>(std::sin(st.heading_deg * DEG2RAD_D));
        const float veg_fwd_n = walking ? -cam_fwd.z : static_cast<float>(std::cos(st.heading_deg * DEG2RAD_D));
        const Vec3 veg_cam{static_cast<float>(cam_e), static_cast<float>(cam_alt), static_cast<float>(cam_n)};
        vegetation_.update_around(pack_, lat, lon, static_cast<float>(cam_agl), eff_veg_q, veg_fwd_e, veg_fwd_n);
        const double sway_t = promo_sway_time_ >= 0.0 ? promo_sway_time_ : sim_time_;
        vegetation_.draw(
            vp, veg_cam,
            sky_clouds_.atmo(), static_cast<float>(cam_agl),
            static_cast<float>(std::fmod(sway_t * 1.1, 2.0 * PI_D)),
            streamer_.transition_time(), scenery_wind_en_, reg_atmo_.weather().season, reg_atmo_.weather().snowline_m, eff_veg_q,
            budget_dec.veg_density_scale, objects_.mtn_gi_tex(), objects_.mtn_gi_bounds(),
            quality_ == 2 ? objects_.dem_tex() : 0, objects_.dem_bounds(),
            &frustum,
            objects_.sun_shadow_tex(), &objects_.sun_shadow_vp(), objects_.sun_shadow_bounds()
        );
        const Vec3 ac_rel_grass = walking
            ? Vec3{static_cast<float>((frontend_.parking_spot().lon - lon) * pack_.anchor_m_lon()),
                   static_cast<float>(frontend_.parking_spot().alt - cam_alt),
                   static_cast<float>((lat - frontend_.parking_spot().lat) * pack_.anchor_m_lat())}
            : Vec3{0.0f, 0.0f, 0.0f};
        const float propwash = (!walking && cam_agl < 18.0) ? static_cast<float>((1.0 - cam_agl / 18.0) * 0.85) : 0.0f;
        ground_veg_.draw(
            pack_, streamer_, terrain_.visible_nodes(), vp, frustum,
            veg_cam, static_cast<float>(cam_agl), static_cast<float>(sway_t),
            scenery_wind_en_, sky_clouds_.atmo(), reg_atmo_.weather().season, reg_atmo_.weather().snowline_m,
            eff_veg_q, grass_zone, ac_rel_grass, propwash,
            objects_.mtn_gi_tex(), objects_.mtn_gi_bounds(),
            objects_.sun_shadow_tex(), &objects_.sun_shadow_vp(), objects_.sun_shadow_bounds()
        );
    }
}
profiler_.end(FlightProfiler::World);
const double t_p3 = PlatformWindow::now_sec();

profiler_.begin(FlightProfiler::CloudDepth);
sky_clouds_.capture_cloud_occlusion_depth();
profiler_.end(FlightProfiler::CloudDepth);
const double t_p4 = PlatformWindow::now_sec();

// 4. Living AI aircraft/maritime traffic + C172S interior/exterior GLBs (after CloudDepth so moving silhouettes never ghost in cloud history).
profiler_.begin(FlightProfiler::Aircraft);
if (!cfg_.cockpit_qa) {
    living_traffic_.update_and_render(vp, cam_e, cam_n, cam_alt, sky_clouds_.atmo(), static_cast<float>(sim_time_),
                                      eff_world_q, scenery_wind_en_);
}
const bool native_cockpit = !walking && st.view_mode == 0 && render_settings.cockpit_native;
const bool use_ext_ssr = (quality_ == 2 && sky_clouds_.post_history_valid());
const Mat4 ext_refl_vp = use_ext_ssr
    ? (sky_clouds_.prev_vp() * Mat4::translate(sky_clouds_.prev_cam_delta(cam_e, cam_n, cam_alt)))
    : Mat4{};
const GLuint ext_hdr_tex = use_ext_ssr ? sky_clouds_.world_hdr_tex() : 0;
const Mat4 *ext_refl_vp_ptr = use_ext_ssr ? &ext_refl_vp : nullptr;
if (walking) {
    const auto &p = frontend_.parking_spot();
    const Vec3 offset{float((p.lon - lon) * pack_.anchor_m_lon()), float(p.alt - cam_alt),
                      float((lat - p.lat) * pack_.anchor_m_lat())};
    ac_hud_.sync_walkaround_damage(frontend_.care());
    ac_hud_.render_parked_aircraft(vp, offset, float(p.heading), sky_clouds_.atmo(), sky_clouds_.refl_env_tex(),
                                  0, ext_hdr_tex, ext_refl_vp_ptr);
} else if (!native_cockpit && !cfg_.weather_model_video && !weather_overhead_capture_)
    ac_hud_.render_aircraft_3d(vp, cam_off, sky_clouds_.atmo(), sky_clouds_.refl_env_tex(), static_cast<float>(sim_time_),
                              false, 0, 0, ext_hdr_tex, ext_refl_vp_ptr);
// 4b. Lightweight 3D exterior precipitation streaks (skip static close-up needle artifacts in multi-hour timelapse)
if (cfg_.topdown_dir.empty() && !(walking && promo_sway_time_ >= 0.0)) {
    ac_hud_.render_precip_streaks(
        vp, Vec3{static_cast<float>(cam_e), static_cast<float>(cam_alt), static_cast<float>(-cam_n)},
        Vec3{cam_rot.m[0], cam_rot.m[1], cam_rot.m[2]},
        Vec3{cam_rot.m[4], cam_rot.m[5], cam_rot.m[6]},
        sky_clouds_.atmo(), static_cast<float>(sim_time_), walking);
}
profiler_.end(FlightProfiler::Aircraft);
const double t_p5 = PlatformWindow::now_sec();

// 5. Quarter-Res Temporally Reprojected Physics-Coupled 3D Volumetric Clouds + Valley Fog + Rain Shafts + AgX/LUT Post
profiler_.begin(FlightProfiler::CloudsPost);
const float valley_fog = (reg_atmo_.regime() == WindRegime::KATABATIC_DAWN) ? 0.92f
    : ((reg_atmo_.regime() == WindRegime::WINTER_ICING || reg_atmo_.regime() == WindRegime::CONVECTIVE_STORM) ? 0.34f
    : (air_now.relative_humidity > 0.86 ? static_cast<float>((air_now.relative_humidity - 0.86) * 4.0) : 0.0f));
const Vec4 cloud_wx_fx{valley_fog, air_now.snow_factor, air_now.lightning_flash, reg_atmo_.weather().storm_int};
sky_clouds_.render_clouds_and_post(
    vp, inv_vp, native_cockpit_vp, Vec3{cam_rot.m[8], cam_rot.m[9], cam_rot.m[10]}, cam_e, cam_n, cam_alt,
    terrain_.cloud_noise_tex(), terrain_.cloud_vol_tex(), terrain_.cloud_detail_tex(), terrain_.lut_tex(),
    reg_atmo_.field_tex(), reg_atmo_.terrain_field_tex(), reg_atmo_.domain_bounds(),
    reg_atmo_.local_field_tex(), reg_atmo_.local_terrain_tex(), reg_atmo_.local_domain_bounds(),
    static_cast<float>(sim_time_), cloud_wx_fx, budget_dec.cloud_step_scale,
    reg_atmo_.previous_field_tex(), reg_atmo_.previous_local_field_tex(), reg_atmo_.field_blend(sim_time_),
    reg_atmo_.max_domain_precip_mm_hr()
);
profiler_.end(FlightProfiler::CloudsPost);

// The cockpit bypasses scene downscaling and TAA jitter. It is rendered
// at output resolution over the reconstructed terrain/sky, with a small
// reverse-Z depth attachment and the same AgX/Spain LUT transform.
if (native_cockpit) {
    profiler_.begin(FlightProfiler::NativeCockpit);
    sky_clouds_.begin_native_cockpit_pass();
    ac_hud_.render_aircraft_3d(native_cockpit_vp, cam_off, sky_clouds_.atmo(),
                              sky_clouds_.refl_env_tex(), static_cast<float>(sim_time_),
                              true, terrain_.lut_tex(), sky_clouds_.world_hdr_tex());
    glDepthMask(GL_TRUE);
    glDisable(GL_DEPTH_TEST);
    profiler_.end(FlightProfiler::NativeCockpit);
}

// 6. Crisp Aviation HUD & Live Streaming + Mesoscale Wind Profiler
profiler_.begin(FlightProfiler::Hud);
const StreamStats stream = (draw_hud || profiler_.enabled() || adaptive) ? streamer_.stats() : StreamStats{};
last_queued_jobs_ = stream.queued_jobs;
if (draw_hud && walking) frontend_.draw_walk(ac_hud_, win_, &reg_atmo_);
else if (draw_hud) {
    const bool debug_active = profiler_.overlay() || weather_debug_level_ >= 0 || physics_debug_ ||
                              promo_inspect_mode_ != PromoInspectMode::None;
    DebugOverlayView debug{};
    debug.profiler = profiler_.overlay() ? &profiler_ : nullptr;
    debug.weather_level = weather_debug_level_;
    debug.physics = physics_debug_;
    debug.projection_view = vp;
    debug.aircraft_rotation = ac_rot;
    debug.east_m = cam_e;
    debug.north_m = cam_n;
    debug.simulation_time_s = sim_time_;
    debug.weather_volume_3d = weather_model_overlay;
    debug.promo_mode = promo_inspect_mode_;
    debug.promo_stage = promo_inspect_stage_;
    debug.budget = &budget_dec;
    debug.quality = quality_;
    debug.scene_w = sky_clouds_.scene_w();
    debug.scene_h = sky_clouds_.scene_h();
    debug.out_w = output_w_;
    debug.out_h = output_h_;
    debug.total_bldgs = objects_.total_buildings();
    debug.active_cars = objects_.active_cars();
    debug.city_regions = objects_.active_city_regions();
    debug.city_chunks = objects_.streamed_city_chunks();
    debug.pnoa_hits = pack_.online_tiles_used();
    debug.pnoa_new = pack_.online_tiles_fetched();
    debug.cur_fps = cur_fps_;
    debug.cur_avg_ms = cur_avg_ms_;
    debug.cur_p95_ms = cur_p95_ms_;
    const auto *reg_now = pack_.find_region_at(lat, lon);
    debug.region_id = reg_now ? reg_now->region_id.c_str() : "es_aragon_pyrenees";
    debug.stream = stream;
    debug.cdlod = terrain_.last_stats();
    debug.cdlod_debug_alpha = promo_cdlod_debug_alpha_;
    if (promo_inspect_mode_ == PromoInspectMode::TileStreaming) {
        promo_resident_keys_ = streamer_.resident_keys_snapshot();
        debug.resident_keys = &promo_resident_keys_;
    }
    ac_hud_.render_hud(
        output_w_, output_h_, sky_clouds_.atmo(), reg_atmo_,
        stream, terrain_.last_stats(),
        quality_, objects_.total_buildings(),
        cur_fps_, cur_avg_ms_, cur_p95_ms_,
        (reg_atmo_.has_weather() && !reg_atmo_.manual_weather_override()) ? &reg_atmo_.weather() : nullptr,
        reg_atmo_.regime_name(), weather_source_label(reg_atmo_.model_source()),
        show_diagnostics_, debug_active ? &debug : nullptr
    );
    if (promo_inspect_mode_ == PromoInspectMode::None)
        frontend_.draw_navigation(ac_hud_, win_);
}
if (!walking && st.view_mode == 0 && !st.menu_open && !route_play_.active) {
    const PixelRect pr = win_.presentation_rect(GAME_OUTPUT_W, GAME_OUTPUT_H);
    const float ux = (static_cast<float>(win_.mouse_x() - pr.x)) * (static_cast<float>(GAME_OUTPUT_W) / std::max(1, pr.w));
    const float uy = (static_cast<float>(win_.mouse_y() - pr.y)) * (static_cast<float>(GAME_OUTPUT_H) / std::max(1, pr.h));
    const bool ui_blk = draw_hud && frontend_.tutorial_open() &&
                        ux >= 1340 && ux <= 1900 && uy >= 24 && uy <= 400;
    ac_hud_.render_cockpit_interaction(output_w_, output_h_, win_, static_cast<float>(sim_time_), true, ui_blk);
} else if (replay_hud && route_play_.active) {
    route_play_.last_action = frontend_.draw_replay_bar(
        ac_hud_, win_, route_play_.active_rec.title,
        route_play_.cur_t, route_play_.dur_t,
        route_play_.playing, route_play_.speed, ac_hud_.state().view_mode,
        &route_play_.seek_t);
}
if ((weather_model_overlay || cfg_.weather_model_debug) && promo_inspect_mode_ == PromoInspectMode::None)
    ac_hud_.render_weather_model_overlay(output_w_, output_h_, reg_atmo_, vp, cam_e, cam_n, sim_time_);
profiler_.end(FlightProfiler::Hud);
const double t_p6 = PlatformWindow::now_sec();
last_cpu_work_ms_ = (t_p6 - t_p0) * 1000.0;
if (last_cpu_work_ms_ > 45.0) {
    std::printf("[SLOW-FRAME F%llu] total=%.1fms (sky=%.1f terr=%.1f world=%.1f cdepth=%.1f air+tr=%.1f cld+ckpt+hud=%.1f)\n",
                static_cast<unsigned long long>(frame_idx_), (t_p6 - t_p0) * 1000.0,
                (t_p1 - t_p0) * 1000.0, (t_p2 - t_p1) * 1000.0, (t_p3 - t_p2) * 1000.0,
                (t_p4 - t_p3) * 1000.0, (t_p5 - t_p4) * 1000.0, (t_p6 - t_p5) * 1000.0);
}
if (cfg_.promo_only) {
    frame_budget_.finish();
    if (adaptive) frame_budget_.presented(PlatformWindow::now_sec());
    double gpu_sum_ms = 0.0;
    if (profiler_.enabled()) {
        const auto &gms = profiler_.latest_gpu_ms();
        for (int pi = 0; pi < FlightProfiler::PassCount; ++pi) {
            if (gms[pi] > 0.0) gpu_sum_ms += gms[pi];
        }
    }
    const double meas_ms = (adaptive && budget_dec.gpu_ema_ms > 0.2) ? budget_dec.gpu_ema_ms : gpu_sum_ms;
    if (meas_ms > 0.2) {
        cur_avg_ms_ = cur_avg_ms_ * 0.72 + meas_ms * 0.28;
        cur_fps_ = std::clamp(1000.0 / cur_avg_ms_, 1.0, 60.0);
        cur_p95_ms_ = std::max(cur_avg_ms_ * 1.04, meas_ms);
    }
}
if (!save_png.empty()) {
    if (!PlatformWindow::save_framebuffer_png(save_png, output_w_, output_h_))
        std::fprintf(stderr, "[CAPTURE] Could not save %s\n", save_png.c_str());
}
if (cfg_.promo_only) {
    // Keep capture frames on the GPU without presenting a desktop window.
    glFlush();
} else {
    const PixelRect viewport = win_.presentation_rect(output_w_, output_h_);
    const double blit_start = profiler_.cpu_start();
    sky_clouds_.present(viewport.x, viewport.y, viewport.w, viewport.h, win_.width(), win_.height());
    profiler_.cpu_end(FlightProfiler::Present, blit_start);
    frame_budget_.finish();
    if (cfg_.interactive_run) pace_present(render_settings.fps_limit);
    if (cfg_.quick_profile && !cfg_.uncapped_profile) pace_present(60);
    const double present_start = profiler_.cpu_start();
    if (cfg_.offscreen) glFlush();
    else win_.swap_buffers();
    if (adaptive) frame_budget_.presented(PlatformWindow::now_sec());
    profiler_.cpu_end(FlightProfiler::Present, present_start);
}
if (profiler_.enabled()) {
    profiler_.end_frame(stream, reg_atmo_.work_stats(), pack_, terrain_.last_stats().max_active_lod,
                       sky_clouds_.scene_w(), sky_clouds_.scene_h(), terrain_workers_limited_);
}
if (!first_presented_) {
    profiler_.startup_stage("first_present");
    first_presented_ = true;
}
}

void SimApp::capture_frame(double elapsed, bool draw_hud, int tree_budget, const std::string &png, float fov, bool weather_model_overlay) {
sim_time_ += elapsed;
update_environment();
render_one_frame(draw_hud, tree_budget, png, fov, false, weather_model_overlay);
}

void SimApp::enter_region(const AirportInfo &airport) {
char title[128];
std::snprintf(title, sizeof(title), "Loading %s - %s", airport.id.c_str(), airport.name.c_str());
const auto *from = pack_.find_region_at(pack_.anchor_lat(), pack_.anchor_lon());
const auto *to = pack_.find_region_by_id(airport.region_id);
const double distance = nspain::haversine_m(airport.lat, airport.lon, pack_.anchor_lat(), pack_.anchor_lon());
if (from != to || distance > 50000.0) {
    transition_world(airport.lat, airport.lon, title);
} else {
    show_loading(title, "Clearing queued pages & syncing local ramp...", 0.55f);
    streamer_.clear_pending_requests();
}
show_loading(title, "Preparing airfield ramp & vegetation...", 0.90f);
const int vg_q = ac_hud_.graphics_settings().vegetation_detail == 0
    ? ((quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3))
    : std::clamp(ac_hud_.graphics_settings().vegetation_detail - 1, 0, 3);
vegetation_.prepare(pack_, airport, vg_q);
reg_atmo_.sync_region(airport.lat, airport.lon);
sky_clouds_.reset_temporal_history();
}

void SimApp::prepare_airfield(const AirportInfo &ap) {
airfield_pages_.clear();
std::unordered_set<uint64_t> unique;
auto cover = [&](double lat, double lon) {
    constexpr double span = AsyncTerrainStreamer::WORLD_SPAN_M;
    const double x = (lon - pack_.anchor_lon()) * pack_.anchor_m_lon() / span + .5;
    const double y = (lat - pack_.anchor_lat()) * pack_.anchor_m_lat() / span + .5;
    // CDLOD splits four siblings together. Queue the whole path up front (F1 stays <= L9).
    const int ap_max_lod = (quality_ >= 1) ? AsyncTerrainStreamer::MAX_LOD : std::min(AsyncTerrainStreamer::MAX_LOD, 9);
    for (int lod = 1; lod <= ap_max_lod; ++lod) {
        int width = 1 << lod;
        int qx = std::clamp(int(x * width), 0, width - 1) & ~1;
        int qy = std::clamp(int(y * width), 0, width - 1) & ~1;
        for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) {
            QuadKey key{uint8_t(lod), uint16_t(qx + dx), uint16_t(qy + dy)};
            if (unique.insert(key.pack()).second) airfield_pages_.push_back(key.pack());
        }
    }
};
const auto &spot = frontend_.parking_spot();
for (double east : {-180.0, 0.0, 180.0})
    for (double north : {-180.0, 0.0, 180.0})
        cover(spot.lat + north / pack_.anchor_m_lat(), spot.lon + east / pack_.anchor_m_lon());
cover(ap.rwy_lat_a, ap.rwy_lon_a);
cover(ap.rwy_lat_b, ap.rwy_lon_b);
pack_.set_online_camera(spot.lat, spot.lon);
}

void SimApp::push_audio_state(double dt_sec, bool menu_or_paused) {
if (!audio_.is_active()) return;
AudioState as{};
as.paused = menu_or_paused;
as.walking = frontend_.walking();
as.master_volume = std::clamp(ac_hud_.graphics_settings().audio_volume_percent * 0.01f, 0.0f, 1.0f);
const auto &st = ac_hud_.state();
const auto &jsb = ac_hud_.jsb_state();
const auto &sys = ac_hud_.systems();
const auto &air = ac_hud_.last_air();
as.in_cockpit = !as.walking && st.view_mode == 0;
as.engine_running = sys.is_engine_running() && jsb.rpm > 120.0;
as.starter_cranking = sys.is_starter_cranking();
as.geared_rotax = sys.is_rotax_912();
as.sputtering = sys.is_sputtering() || sys.is_fuel_starved();
as.rpm = static_cast<float>(jsb.rpm);
as.crank_rpm = static_cast<float>(jsb.engine_rpm);
as.throttle = static_cast<float>(st.throttle);
as.ias_kt = static_cast<float>(jsb.ias_kt);
as.ground_speed_mps = static_cast<float>(jsb.ground_speed_mps);
as.on_ground = jsb.on_ground;
as.stall_warn = jsb.stall_warn || jsb.stalled;
as.flaps_moving = sys.is_flaps_moving();
as.avionics_powered = sys.is_avionics_bus_powered(0) || sys.is_avionics_bus_powered(1);
as.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
as.turb_rms = static_cast<float>(air.turb_rms);
as.precip_mm_hr = static_cast<float>(air.precipitation_mm_hr);
as.snow_factor = air.snow_factor;
as.lightning_flash = air.lightning_flash;
as.brake_amount = (st.service_brake || st.parking_brake) ? 0.8f : 0.0f;
if (const AirportInfo *ap = pack_.find_nearest_airport(st.lat_deg, st.lon_deg)) {
    as.ground_roughness = (ap->surface.find("grass") != std::string::npos ||
                           ap->surface.find("turf") != std::string::npos) ? 0.24f : 0.06f;
}
if (!as.walking && !menu_or_paused && !prev_audio_grounded_ && jsb.on_ground) {
    ++audio_td_seq_;
    as.touchdown_sink_mps = static_cast<float>(std::max(0.4, -jsb.vsi_mps));
}
prev_audio_grounded_ = jsb.on_ground;
as.touchdown_seq = audio_td_seq_;
as.wheel_bias = static_cast<float>(std::clamp(st.roll_deg / 12.0 + st.aileron * 0.25, -0.5, 0.5));

const Mat4 ac_rot = Mat4::rotate_yxz(
    static_cast<float>(-st.heading_deg * DEG2RAD_D),
    static_cast<float>(st.pitch_deg * DEG2RAD_D),
    static_cast<float>(-st.roll_deg * DEG2RAD_D)
);
Mat4 ear_rot = ac_rot;
double listener_lat = st.lat_deg, listener_lon = st.lon_deg, listener_alt = st.alt_msl_m;
Vec3 listener_vel_enu{static_cast<float>(jsb.vel_east_mps), static_cast<float>(jsb.vsi_mps), -static_cast<float>(jsb.vel_north_mps)};

if (as.walking) {
        const auto &w = frontend_.walker();
        const auto &p = frontend_.parking_spot();
        const double de = (p.lon - w.lon) * pack_.anchor_m_lon();
        const double dn = (p.lat - w.lat) * pack_.anchor_m_lat();
        const double du = p.alt - w.alt;
        const Vec3 to_ac{static_cast<float>(de), static_cast<float>(du), static_cast<float>(-dn)};
        const float dist = length(to_ac);
        as.aircraft_dist_m = dist;
        ear_rot = Mat4::rotate_yxz(float(-w.heading * DEG2RAD_D), float(w.pitch * DEG2RAD_D), 0.0f);
        const Vec3 r_ear{ear_rot.m[0], ear_rot.m[1], ear_rot.m[2]};
        const Vec3 u_ear{ear_rot.m[4], ear_rot.m[5], ear_rot.m[6]};
        const Vec3 f_ear{-ear_rot.m[8], -ear_rot.m[9], -ear_rot.m[10]};
        const Vec3 dir = (dist > 0.2f) ? (to_ac / dist) : f_ear;
        as.aircraft_pan = std::clamp(dot(dir, r_ear), -1.0f, 1.0f);
        as.aircraft_elev = std::clamp(dot(dir, u_ear), -1.0f, 1.0f);
        as.aircraft_front = std::clamp(dot(dir, f_ear), -1.0f, 1.0f);
        listener_lat = w.lat;
        listener_lon = w.lon;
        listener_alt = w.alt;
        if (prev_walk_valid_ && dt_sec > 1e-4) {
            const double we = (w.lon - prev_walk_lon_) * pack_.anchor_m_lon();
            const double wn = (w.lat - prev_walk_lat_) * pack_.anchor_m_lat();
            const Vec3 w_vel{static_cast<float>(we / dt_sec), 0.0f, static_cast<float>(-wn / dt_sec)};
            as.walk_speed_mps = length(w_vel);
            as.aircraft_rel_speed_mps = dot(w_vel, dir);
            listener_vel_enu = w_vel;
        }
        prev_walk_lat_ = w.lat;
        prev_walk_lon_ = w.lon;
        prev_walk_valid_ = true;
    } else {
        prev_walk_valid_ = false;
        const Vec3 look_feel = (st.view_mode == 0 && !st.paused && ac_hud_.graphics_settings().head_motion_mode > 0)
            ? ac_hud_.cockpit_look_feel() : Vec3{0.0f, 0.0f, 0.0f};
        const Mat4 look_rot = Mat4::rotate_yxz(
            (st.look_yaw_deg + look_feel.x) * DEG2RAD_F,
            (st.look_pitch_deg + look_feel.y) * DEG2RAD_F,
            0.0f
        );
        ear_rot = ac_rot * look_rot;
        if (st.view_mode == 0) {
            as.aircraft_dist_m = 0.0f;
            const Vec3 r_h{look_rot.m[0], look_rot.m[1], look_rot.m[2]};
            const Vec3 u_h{look_rot.m[4], look_rot.m[5], look_rot.m[6]};
            const Vec3 f_h{-look_rot.m[8], -look_rot.m[9], -look_rot.m[10]};
            const Vec3 nose_dir = normalize(Vec3{0.0f, -0.18f, -1.0f});
            as.aircraft_pan = std::clamp(dot(nose_dir, r_h), -1.0f, 1.0f);
            as.aircraft_elev = std::clamp(dot(nose_dir, u_h), -1.0f, 1.0f);
            as.aircraft_front = std::clamp(dot(nose_dir, f_h), -1.0f, 1.0f);
            as.cockpit_stall_pan = std::clamp(dot(normalize(Vec3{-0.10f, 0.85f, -0.52f}), r_h), -1.0f, 1.0f);
            as.cockpit_avionics_pan = std::clamp(dot(normalize(Vec3{0.38f, -0.15f, -0.91f}), r_h), -1.0f, 1.0f);
            as.cockpit_flaps_pan = std::clamp(dot(normalize(Vec3{0.20f, 0.70f, 0.68f}), r_h), -1.0f, 1.0f);
            as.aircraft_rel_speed_mps = 0.0f;
        } else {
            const Vec4 cam_off4 = (st.view_mode == 1)
                ? ear_rot.mul({0.0f, 1.65f, st.chase_dist_m, 0.0f})
                : ac_rot.mul({st.free_cam_off_m.x, st.free_cam_off_m.y, st.free_cam_off_m.z, 0.0f});
            const Vec4 nose_w4 = ac_rot.mul({0.0f, -0.05f, -1.8f, 0.0f});
            const Vec3 to_nose{nose_w4.x - cam_off4.x, nose_w4.y - cam_off4.y, nose_w4.z - cam_off4.z};
            const float d_ext = length(to_nose);
            as.aircraft_dist_m = d_ext;
            const Vec3 r_e{ear_rot.m[0], ear_rot.m[1], ear_rot.m[2]};
            const Vec3 u_e{ear_rot.m[4], ear_rot.m[5], ear_rot.m[6]};
            const Vec3 f_e{-ear_rot.m[8], -ear_rot.m[9], -ear_rot.m[10]};
            const Vec3 dir = (d_ext > 0.2f) ? (to_nose / d_ext) : f_e;
            as.aircraft_pan = std::clamp(dot(dir, r_e), -1.0f, 1.0f);
            as.aircraft_elev = std::clamp(dot(dir, u_e), -1.0f, 1.0f);
            as.aircraft_front = std::clamp(dot(dir, f_e), -1.0f, 1.0f);
            // Free-camera stays world-anchored relative to flight velocity at flyby offset.
            if (st.view_mode == 2) {
                as.aircraft_rel_speed_mps = std::clamp(dot(listener_vel_enu, -dir), -90.0f, 90.0f);
            } else {
                as.aircraft_rel_speed_mps = 0.0f;
            }
        }
    }
    // Wind direction across listener ears + nearest AI aircraft 3D spatial flyby.
    const Vec3 r_ear_w{ear_rot.m[0], ear_rot.m[1], ear_rot.m[2]};
    const Vec3 f_ear_w{-ear_rot.m[8], -ear_rot.m[9], -ear_rot.m[10]};
    const Vec3 wind_enu{static_cast<float>(air.wind_east_mps), 0.0f, static_cast<float>(-air.wind_north_mps)};
    const float w_mag = length(wind_enu);
    as.wind_pan = (w_mag > 0.4f) ? std::clamp(-dot(wind_enu / w_mag, r_ear_w), -1.0f, 1.0f) : 0.0f;

    if (!cfg_.cockpit_qa) {
        const auto tr = living_traffic_.nearest_aircraft(listener_lat, listener_lon, listener_alt);
        if (tr.valid) {
            const Vec3 to_tr{tr.rel_east_m, tr.rel_up_m, -tr.rel_north_m};
            const float td = std::max(1.0f, tr.dist_m);
            const Vec3 tr_dir = to_tr / td;
            const Vec3 tr_vel{tr.vel_east_mps, tr.vel_up_mps, -tr.vel_north_mps};
            as.traffic_dist_m = td;
            as.traffic_pan = std::clamp(dot(tr_dir, r_ear_w), -1.0f, 1.0f);
            as.traffic_front = std::clamp(dot(tr_dir, f_ear_w), -1.0f, 1.0f);
            as.traffic_rel_speed_mps = std::clamp(dot(tr_vel - listener_vel_enu, -tr_dir), -120.0f, 120.0f);
            as.traffic_rpm = tr.rpm_hint;
            as.traffic_is_airliner = tr.is_airliner;
        }
    }
    audio_.update_state(as);
}

int SimApp::run(const AppConfig &cfg, const std::string &aircraft_load_error) {
    cfg_ = cfg;
const std::string root = ".";
std::vector<std::string> packs_dirs;
if (cfg_.packs_dir_explicit) {
    packs_dirs.push_back(cfg_.packs_dir);
} else {
    // User-installed regions are loaded first, so they can override a shipped region with the same id.
    packs_dirs.push_back((opensky_data_dir() / "packs").string());
    packs_dirs.push_back(cfg_.packs_dir);
}
// The profiler owns GL queries, so it is a member declared before win_.
const std::string &trace_dir = cfg_.profile_dir.empty() && !cfg_.cockpit_qa ? cfg_.autotest_dir : cfg_.profile_dir;
if (!trace_dir.empty() && !profiler_.open(trace_dir)) {
    std::fprintf(stderr, "[PROFILE] Unable to open output directory %s\n", trace_dir.c_str());
    return 1;
}
const auto aircraft_roots = std::vector<std::filesystem::path>{
    std::filesystem::path(root) / "game/aircraft",
    graphics_settings_path().parent_path() / "aircraft"
};
auto aircraft_catalog = discover_aircraft_packages(aircraft_roots);
for (const auto &warning : aircraft_catalog.warnings)
    std::fprintf(stderr, "[AIRCRAFT] Skipping package: %s\n", warning.c_str());
if (cfg_.list_aircraft) {
    for (const auto &item : aircraft_catalog.packages)
        std::printf("%s\t%s\t%s\n", item.id.c_str(), item.name.c_str(), item.systems_profile.c_str());
    return aircraft_catalog.packages.empty() ? 1 : 0;
}

if (!pack_.load_packs_dirs(packs_dirs, cfg_.only_region ? cfg_.req_region : "", cfg_.req_region)) {
    if (cfg_.interactive_run) {
        std::string dirs_s;
        for (size_t i = 0; i < packs_dirs.size(); ++i) {
            if (i) dirs_s += "\n  - ";
            else dirs_s += "  - ";
            dirs_s += packs_dirs[i];
        }
        nsim::show_fatal_error(
            "OpenSky VFR - Scenery Pack Missing",
            "No installed .nspack scenery pack was found in:\n" + dirs_s +
            "\n\nPlace at least one region pack (for example es_aragon_pyrenees.nspack) in the packs folder next to OpenSky and restart.");
    }
    return 1;
}
profiler_.startup_stage("pack_load_and_corridor_bake");
if (!cfg_.req_region.empty() && !pack_.find_region_by_id(cfg_.req_region)) {
    std::fprintf(stderr, "[OPENSKY] Region '%s' is not installed. Open the World Editor to build or install it.\n", cfg_.req_region.c_str());
    return 1;
}
    if (!cfg_.weather_map_export_dir.empty()) return run_weather_map_export();
GraphicsSettings graphics_settings = load_graphics_settings();
if (cfg_.graphics_profile_override >= 0) apply_graphics_profile(graphics_settings, cfg_.graphics_profile_override);
if (cfg_.promo_only) {
    if (cfg_.scenic_stills) {
        apply_graphics_profile(graphics_settings, 2);
        graphics_settings.terrain_lod_percent = 450;
        cfg_.graphics_profile_override = 2;
    } else if (cfg_.promo_clip == "engine_load_balancing") {
        // Start in Ultra (F3) to expose heavy urban GPU load before switching live to High (F2) & Balanced (F1)!
        apply_graphics_profile(graphics_settings, 2);
        graphics_settings.fps_limit = 60;
    } else if (cfg_.graphics_profile_override < 0) {
        // Promotional captures default to Ultra quality and the 450% terrain radius
        // without changing the user's saved settings.
        apply_graphics_profile(graphics_settings, 2);
        graphics_settings.pixel_percent = 100;
        graphics_settings.terrain_lod_percent = 450;
    } else {
        if (cfg_.graphics_profile_override >= 2 && cfg_.promo_clip != "engine_load_balancing") {
            graphics_settings.pixel_percent = std::min(graphics_settings.pixel_percent, 100);
        }
        graphics_settings.terrain_lod_percent = 450;
    }
}
if (cfg_.windshield_fx_override >= 0) graphics_settings.windshield_fx_quality = cfg_.windshield_fx_override;
const auto legacy_profile_file_ = cfg_.interactive_run
    ? graphics_settings_path().parent_path() / "fleet.ini" : std::filesystem::path{};
FleetProfile legacy_profile;
const auto legacy_status = read_fleet_profile(legacy_profile_file_, legacy_profile);
const auto find_aircraft = [&](const std::string &id) {
    return std::find_if(aircraft_catalog.packages.begin(), aircraft_catalog.packages.end(),
        [&](const AircraftPackage &item) { return item.id == id; });
};
std::string selected_aircraft_id = cfg_.req_aircraft;
if (selected_aircraft_id.empty() && legacy_status == ProfileLoad::Loaded &&
    find_aircraft(legacy_profile.aircraft_id_) != aircraft_catalog.packages.end()) {
    selected_aircraft_id = legacy_profile.aircraft_id_;
}
if (selected_aircraft_id.empty()) selected_aircraft_id = "c172s";
const auto selected_aircraft = find_aircraft(selected_aircraft_id);
if (selected_aircraft == aircraft_catalog.packages.end()) {
    std::string msg = "Aircraft package '" + selected_aircraft_id + "' is not installed. Expected under game/aircraft or " +
                      graphics_settings_path().parent_path().string() + "/aircraft.";
    std::fprintf(stderr, "[AIRCRAFT] %s\n", msg.c_str());
    if (cfg_.interactive_run) nsim::show_fatal_error("OpenSky VFR - Aircraft Package Missing", msg);
    return 1;
}
const AircraftPackage aircraft_package = *selected_aircraft;
const bool preserve_factory_path = aircraft_package.id == "c172s" &&
    (legacy_status != ProfileLoad::Loaded || legacy_profile.aircraft_id_ == "c172s");
profile_file_ = legacy_profile_file_.empty() || preserve_factory_path ? legacy_profile_file_
    : legacy_profile_file_.parent_path() / "aircraft-profiles" / ("pack-" + aircraft_package.id) / "fleet.ini";
if ((cfg_.promo_only || !cfg_.promo_clip.empty()) && !cfg_.ortho_explicit) {
    cfg_.init_online = OnlineOrthoProvider::PNOA;
    graphics_settings.terrain_streaming = true;
}
if (cfg_.ortho_explicit) graphics_settings.terrain_streaming = cfg_.init_online == OnlineOrthoProvider::PNOA;
else if (!graphics_settings.terrain_streaming) cfg_.init_online = OnlineOrthoProvider::OFF;
pack_.set_online_provider(cfg_.init_online);

start_ap_ = nullptr;
if (!cfg_.req_airport.empty()) {
    start_ap_ = pack_.find_airport(cfg_.req_airport);
    if (!start_ap_) {
        std::fprintf(stderr, "[OPENSKY] Airfield '%s' is not present in the selected region.\n", cfg_.req_airport.c_str());
        return 1;
    }
} else if (!cfg_.req_region.empty()) {
    if (cfg_.req_region == "es_aragon_pyrenees") start_ap_ = pack_.find_airport("ES-0205");
    if (!start_ap_) {
        for (const auto &ap : pack_.airports()) {
            if (ap.region_id == cfg_.req_region) { start_ap_ = &ap; break; }
        }
    }
} else {
    start_ap_ = pack_.find_airport("ES-0205");
    if (!start_ap_ && !pack_.airports().empty()) start_ap_ = &pack_.airports().front();
}

if (start_ap_ && cfg_.world_qa_png.empty()) {
    const double distance = nspain::haversine_m(start_ap_->lat, start_ap_->lon, pack_.anchor_lat(), pack_.anchor_lon());
    if (!cfg_.req_airport.empty() || distance > 65000.0) pack_.reanchor_to(start_ap_->lat, start_ap_->lon);
}
if (cfg_.selftest_only) return run_selftest(pack_);
if (cfg_.runtime_check) {
    if (cfg_.runtime_check_gpu && !win_.create("OpenSky runtime check", 960, 540)) return 1;
    return run_runtime_checks(pack_, cfg_.runtime_check_gpu, cfg_.outlook_check);
}
if (!cfg_.record_crossing_path.empty()) {
    return record_castejon_catalonia_flight(pack_, cfg_.record_crossing_path) ? 0 : 1;
}
if (!cfg_.replay_flight_path.empty() && cfg_.replay_headless) {
    return replay_flight_headless(pack_, cfg_.replay_flight_path) ? 0 : 1;
}
profiler_.startup_stage("spawn_anchor");

iberia_map_capture_ = cfg_.promo_clip == "weather_iberia_map_035";
const bool landscape_ui_promo = cfg_.promo_clip == "world_menu_ui" || iberia_map_capture_;
output_w_ = cfg_.scenic_stills ? 3840 : (!cfg_.topdown_dir.empty() ? 1024 : (cfg_.portrait_promo && !landscape_ui_promo ? 1080 : GAME_OUTPUT_W));
output_h_ = cfg_.scenic_stills ? 2160 : (!cfg_.topdown_dir.empty() ? 1024 : (cfg_.portrait_promo && !landscape_ui_promo ? 1920 : GAME_OUTPUT_H));
const auto display_mode = cfg_.profile_windowed ? DisplayMode::Windowed : static_cast<DisplayMode>(graphics_settings.display_mode);
if (!win_.create(cfg_.profile_windowed ? "OpenSky Performance Preview" : "OpenSky VFR Simulator", output_w_, output_h_,
                display_mode, !(cfg_.promo_only || cfg_.offscreen), cfg_.profile_windowed)) {
    if (cfg_.interactive_run) {
        nsim::show_fatal_error(
            "OpenSky VFR - Graphics Initialization Failed",
            "Could not create an OpenGL 4.5+ graphics context/window.\n"
            "Update your GPU drivers and ensure OpenSky is running on a GPU that supports OpenGL 4.5 or 4.6.");
    }
    return 1;
}
requested_vsync_ = (cfg_.interactive_run && graphics_settings.vsync) || cfg_.vsync_profile;
active_vsync_ = requested_vsync_ && win_.set_vsync(true);
std::printf("[OPENSKY] OpenGL %s | Renderer: %s | %dx%d output, %dx%d window (%.0f Hz, limit %d FPS, VSync %s) | %zu region(s) | %d tiles | %zu airfields | %zu OSM bldgs | %zu OSM roads\n",
            reinterpret_cast<const char *>(glGetString(GL_VERSION)),
            reinterpret_cast<const char *>(glGetString(GL_RENDERER)),
            output_w_, output_h_, win_.width(), win_.height(), win_.refresh_hz(),
            graphics_settings.fps_limit, active_vsync_ ? "on" : "off",
            pack_.regions().size(), pack_.tile_count(), pack_.airports().size(), pack_.buildings().size(), pack_.roads().size());

profiler_.init_gpu();
profiler_.set_overlay(cfg_.debug_overlays);
profiler_.startup_stage("window_and_gl");

quality_ = (cfg_.interactive_run || cfg_.graphics_profile_override >= 0 || cfg_.promo_clip == "engine_load_balancing") ? graphics_settings.quality_preset : 1;
if (cfg_.promo_only && cfg_.promo_clip != "engine_load_balancing" && cfg_.graphics_profile_override < 0) quality_ = 2;
cloud_structure_capture_ = cfg_.promo_clip == "weather_cloud_structure_035";
weather_overhead_capture_ = cfg_.promo_clip == "weather_overhead_035";
wind_only_capture_ = cfg_.promo_clip == "weather_wind_035";
weather_release_capture_ =
    cfg_.promo_clip == "weather_release_035" || cloud_structure_capture_ || weather_overhead_capture_ ||
    wind_only_capture_ || iberia_map_capture_;
tod_slot_ = !weather_release_capture_ &&
    (cfg_.quick_profile || !cfg_.autotest_dir.empty() || !cfg_.topdown_dir.empty() || !cfg_.airport_qa_dir.empty()) ? 2 : -1;
// QA and replay can provide a fixed weather intensity.
wx_advance_ = 0.28f;
show_diagnostics_ = !cfg_.autotest_dir.empty();
weather_debug_level_ = cfg_.debug_overlays ? 1 : -1;
physics_debug_ = cfg_.debug_overlays;

if (cfg_.update_check_enabled) update_checker_.start();

const unsigned cpu_threads = std::thread::hardware_concurrency();
const int terrain_workers = cfg_.promo_only ? std::clamp(static_cast<int>(cpu_threads / 2), 3, 8)
                                       : ((quality_ >= 2 && cpu_threads >= 8) ? 4
                                          : ((quality_ == 1 && cpu_threads >= 8) ? 3 : 2));
const int page_capacity = cfg_.promo_only ? 1024 : AsyncTerrainStreamer::MAX_PAGES;
if (!streamer_.init(&pack_, terrain_workers, cfg_.ortho_format, page_capacity)) return 1;
profiler_.startup_stage("terrain_streamer_allocate");
const char *format_name = cfg_.ortho_format == OrthoFormat::BC7 ? "bc7"
                       : cfg_.ortho_format == OrthoFormat::BC7Fast ? "bc7-fast" : "rgba8";
profiler_.metadata(output_w_, output_h_, format_name,
                  pack_.online_provider_name(), streamer_.worker_count(), streamer_.stats().gpu_page_bytes * page_capacity);
std::printf("[MULTICORE] AsyncTerrainStreamer: %d parallel workers | PackReader 10-TOD DEM: parallelized\n", streamer_.worker_count());
if (!terrain_.init(root + "/game/assets", root + "/sim_engine/shaders")) return 1;
profiler_.startup_stage("terrain_resources");
if (!sky_clouds_.init(root + "/sim_engine/shaders", output_w_, output_h_, quality_,
                     graphics_settings.pixel_percent, graphics_settings.aa_mode,
                     graphics_settings.weather_detail, graphics_settings.cloud_res_percent)) return 1;
profiler_.startup_stage("sky_cloud_resources");
if (iberia_map_capture_) reg_atmo_.configure_map_export(true);
if (!cfg_.interactive_run) reg_atmo_.set_solver_seed(0x1725, !cfg_.weather_map_timelapse_dir.empty() || iberia_map_capture_);
if (!reg_atmo_.init(&pack_, true)) return 1;
if (cfg_.weather_arg != "auto") {
    reg_atmo_.set_manual_weather_override(true);
    if (cfg_.weather_arg == "thermal" || cfg_.weather_arg == "clear") {
        reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
        wx_advance_ = 0.25f;
    } else if (cfg_.weather_arg == "cierzo") {
        reg_atmo_.set_regime(WindRegime::CIERZO_NW);
        wx_advance_ = 0.28f;
    } else if (cfg_.weather_arg == "foehn") {
        reg_atmo_.set_regime(WindRegime::FOEHN_SUR);
        wx_advance_ = 0.45f;
    } else if (cfg_.weather_arg == "fog") {
        reg_atmo_.set_regime(WindRegime::KATABATIC_DAWN);
        wx_advance_ = 0.42f;
    } else if (cfg_.weather_arg == "storm") {
        reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
        wx_advance_ = 0.90f;
    } else if (cfg_.weather_arg == "icing") {
        reg_atmo_.set_regime(WindRegime::WINTER_ICING);
        wx_advance_ = 0.80f;
        if (cfg_.season_override < 0) cfg_.season_override = 0;
    } else {
        std::fprintf(stderr, "[WEATHER] --weather expects auto, thermal, cierzo, foehn, fog, storm, or icing\n");
        return 2;
    }
}
if (cfg_.season_override >= 0) reg_atmo_.set_season(cfg_.season_override);
const double initial_lat = start_ap_ ? start_ap_->lat : pack_.anchor_lat();
const double initial_lon = start_ap_ ? start_ap_->lon : pack_.anchor_lon();
reg_atmo_.update_refinement_center(initial_lat, initial_lon);
if (cfg_.weather_ic.active) reg_atmo_.set_initial_condition(cfg_.weather_ic);
const auto initial_time = simulation_date_time(0.0, cfg_.season_override);
const auto initial_sun = simulation_sun(initial_time, initial_lat, initial_lon, tod_slot_);
if (cfg_.weather_arg != "auto" || cfg_.weather_ic.active || cfg_.season_override >= 0 || tod_slot_ >= 0)
    reg_atmo_.update_field(initial_sun.direction, 0.0, true, wx_advance_);
profiler_.startup_stage("weather_init");
if (!cfg_.cockpit_qa && !objects_.init(&pack_, root + "/game/assets", root + "/sim_engine/shaders", cfg_.packs_dir)) return 1;
if (!cfg_.cockpit_qa && !living_traffic_.init(&pack_, root + "/sim_engine/shaders")) {
    std::fprintf(stderr, "[LIVING-TRAFFIC] Warning: aerial/maritime traffic failed to initialize.\n");
}
if (!cfg_.cockpit_qa && cfg_.topdown_dir.empty() && !vegetation_.init(root + "/game/assets", root + "/sim_engine/shaders")) {
    std::fprintf(stderr, "[VEG] Warning: volumetric airfield vegetation failed to initialize.\n");
}
if (!cfg_.cockpit_qa && cfg_.topdown_dir.empty()) {
    ground_veg_.init(root + "/sim_engine/shaders");
}
profiler_.startup_stage("world_resources");
ac_hud_.set_graphics_settings(graphics_settings);
if (!ac_hud_.init(&pack_, root + "/game/assets", aircraft_package, root + "/sim_engine/shaders")) return 1;
active_aniso_ = graphics_settings.anisotropy;
streamer_.set_anisotropy(active_aniso_);
terrain_.set_anisotropy(active_aniso_);
objects_.set_anisotropy(active_aniso_);
profiler_.startup_stage("aircraft_resources");
const bool interactive = cfg_.interactive_run;
audio_.init(interactive && !cfg_.no_audio);
// An empty path gives scripted runs an in-memory profile with no read/write access.
if ((interactive || !cfg_.airport_qa_dir.empty() || !cfg_.world_qa_png.empty() || !cfg_.weather_map_timelapse_dir.empty() || !cfg_.promo_clip.empty()) &&
    !frontend_.init(pack_, root + "/sim_engine/shaders", root + "/game/assets", profile_file_,
                   aircraft_package, legacy_profile_file_)) return 1;
if (interactive) frontend_.set_aircraft_choices(aircraft_catalog.packages, aircraft_load_error);
show_loading("OpenSky VFR - Starting Up", "Initializing flight & atmosphere...", 0.25f);
if (!cfg_.autotest_dir.empty() || !cfg_.topdown_dir.empty() || !cfg_.airport_qa_dir.empty() || cfg_.quick_profile || !cfg_.replay_flight_path.empty()) {
    ac_hud_.state().menu_open = false;
    ac_hud_.state().paused = false;
}
    if (iberia_map_capture_) return run_iberia_map_capture();
    if (!cfg_.weather_map_timelapse_dir.empty() && !cfg_.paired_weather_timelapse) return run_weather_map_timelapse();
    if (!cfg_.world_qa_png.empty()) return run_world_qa();
if (start_ap_) {
    reg_atmo_.sync_region(start_ap_->lat, start_ap_->lon);
    if (!interactive) ac_hud_.teleport_to_airport(*start_ap_, 1200.0, 145.0);
} else if (!cfg_.req_region.empty()) {
    const auto *reg = pack_.find_region_by_id(cfg_.req_region);
    const double lat = 0.5 * (reg->hdr.lat_min + reg->hdr.lat_max);
    const double lon = 0.5 * (reg->hdr.lon_min + reg->hdr.lon_max);
    reg_atmo_.sync_region(lat, lon);
    ac_hud_.reset_flight(lat, lon, pack_.sample_elevation(lat, lon) + 1200.0, 0.0, 80.0, false);
    std::printf("[OPENSKY] Region '%s' has no runway; starting at its center.\n", cfg_.req_region.c_str());
}
reg_atmo_.update_refinement_center(ac_hud_.state().lat_deg, ac_hud_.state().lon_deg);
profiler_.startup_stage("initialize_flight");
const auto &spawn = ac_hud_.state();
const WeatherSnapshot *baked0 = reg_atmo_.has_weather() ? &reg_atmo_.weather() : nullptr;
const auto spawn_sun = simulation_sun(initial_time, spawn.lat_deg, spawn.lon_deg, tod_slot_);
sky_clouds_.update_solar_and_weather(spawn.ground_m, tod_slot_, 0.0, initial_time, spawn_sun,
                                  1.0f, wx_advance_, baked0, nullptr, nullptr, reg_atmo_.model_source());
show_loading("OpenSky VFR - Starting Up", "Warming nearby terrain...", 0.82f);
streamer_.prewarm_coarse(sky_clouds_.atmo().sun_dir, spawn.lat_deg, spawn.lon_deg);
show_loading("OpenSky VFR - Starting Up", "Ready for flight.", 1.0f);
last_stream_sun_ = sky_clouds_.atmo().sun_dir;
profiler_.startup_stage("terrain_coarse_prewarm");

sim_time_ = 0.0;
last_scenery_wind_time_ = -1.0;
scenery_wind_en_ = {};
scenery_rain_mm_hr_ = 0.0f;
frame_idx_ = 1;
    if (cfg_.paired_weather_timelapse) return run_paired_weather_timelapse();
    if (cfg_.quick_profile) return run_quick_profile();
    if (!cfg_.region_test_dir.empty()) return run_region_test();
    if (!cfg_.replay_flight_path.empty()) return run_gpu_replay();
    if (!cfg_.topdown_dir.empty()) return run_topdown_qa();
    if (!cfg_.airport_qa_dir.empty()) return run_airport_qa();
    if (!cfg_.autotest_dir.empty()) return run_autotest_suite();
    return run_interactive_loop();
}

int SimApp::run_interactive_loop() {

const std::filesystem::path route_video_path = profile_file_.empty()
    ? std::filesystem::path{} : (profile_file_.parent_path() / "last_flight.nsroute");
RouteVideoRecording recorded_route;
double last_record_sim_t = -1.0;
{
    RouteVideoRecording probe;
    if (!route_video_path.empty() && load_route_video(route_video_path, probe) && probe.frames.size() >= 2) {
        frontend_.set_replay_available(true);
    }
}
auto exit_route_replay = [&]() {
    if (!route_play_.active) return;
    route_play_.active = false;
    ac_hud_.state() = route_play_.saved_state;
    ac_hud_.state().menu_open = route_play_.saved_menu_open;
    sim_time_ = route_play_.saved_sim_time;
    if (nspain::haversine_m(ac_hud_.state().lat_deg, ac_hud_.state().lon_deg, pack_.anchor_lat(), pack_.anchor_lon()) > 35000.0) {
        transition_world(ac_hud_.state().lat_deg, ac_hud_.state().lon_deg);
    }
    sky_clouds_.reset_temporal_history();
};

SimulationClock clock;
int time_scale = 1;
bool update_delivered = false;
while (!win_.should_close()) {
    double now = PlatformWindow::now_sec();
    const double frame_sec = now - last_t_;
    double dt = std::clamp(frame_sec, 0.001, 0.05);
    last_t_ = now;

    frame_hist_[hist_pos_] = frame_sec * 1000.0;
    hist_pos_ = (hist_pos_ + 1) % static_cast<int>(frame_hist_.size());
    std::vector<double> tmp = frame_hist_;
    std::sort(tmp.begin(), tmp.end());
    cur_avg_ms_ = std::accumulate(tmp.begin(), tmp.end(), 0.0) / tmp.size();
    cur_p95_ms_ = tmp[static_cast<size_t>(tmp.size() * 0.95)];
    cur_fps_ = 1000.0 / std::max(0.1, cur_avg_ms_);

    // Never warp pointer on X11/XWayland (XWarpPointer without grab causes runaway delta drift on Wayland);
    // mouse yoke uses zero-warp cursor-anchored deflection relative to the last center/click position.
    win_.set_relative_mouse(false);
    win_.poll_events();
    if (!update_delivered && update_checker_.finished()) {
        frontend_.set_update_notice(update_checker_.notice());
        update_delivered = true;
    }
    // Mouse wheel zoom only in the cockpit: narrower FOV inspects instruments,
    // wider FOV restores situational awareness. R or a view change resets it.
    if (win_.wheel_delta() != 0 && !frontend_.walking() && !route_play_.active &&
        !ac_hud_.state().menu_open && ac_hud_.state().view_mode == 0) {
        const float notches = std::clamp(static_cast<float>(win_.wheel_delta()) / 120.0f, -6.0f, 6.0f);
        const float base = ac_hud_.state().cockpit_fov_zoom_deg >= 0.0f
            ? ac_hud_.state().cockpit_fov_zoom_deg
            : static_cast<float>(ac_hud_.graphics_settings().cockpit_fov_deg);
        ac_hud_.state().cockpit_fov_zoom_deg = std::clamp(base - notches * 3.0f, 16.0f, 72.0f);
    }
    const auto request = frontend_.take_request();
    switch (request) {
        case GameFrontend::Request::Walk:
            if (const auto *airport = frontend_.parked_airport()) {
                enter_region(*airport);
                const float wx_est = std::clamp((sky_clouds_.atmo().cloud_cov - 0.16f) / 0.78f, 0.0f, 1.0f);
                const LocalAirSample park_wx = reg_atmo_.sample_at(airport->lat, airport->lon, airport->elev_m + 2.0,
                                                                  sky_clouds_.atmo().sun_dir, sim_time_, wx_est);
                frontend_.open_airport(*airport, &park_wx);
                prepare_airfield(*airport);
            }
            break;
        case GameFrontend::Request::Board: {
            const float wx_est = std::clamp((sky_clouds_.atmo().cloud_cov - 0.16f) / 0.78f, 0.0f, 1.0f);
            const auto &ps = frontend_.parking_spot();
            const LocalAirSample park_wx = reg_atmo_.sample_at(ps.lat, ps.lon, ps.alt,
                                                              sky_clouds_.atmo().sun_dir, sim_time_, wx_est);
            frontend_.board(ac_hud_, park_wx.oat_c);
            ac_hud_.state().cockpit_fov_zoom_deg = -1.0f;
            recorded_route = {};
            if (const auto *ap = frontend_.parked_airport()) recorded_route.title = ap->id + " Flight";
            else recorded_route.title = "OpenSky Flight";
            last_record_sim_t = -1.0;
            sky_clouds_.reset_temporal_history();
            break;
        }
        case GameFrontend::Request::Park:
            if (frontend_.can_park(ac_hud_)) {
                if (const auto *airport = pack_.find_nearest_airport(ac_hud_.state().lat_deg, ac_hud_.state().lon_deg)) {
                    const auto *departure = frontend_.parked_airport();
                    enter_region(*airport);
                    if (!frontend_.park(ac_hud_, *airport)) break;
                    if (recorded_route.frames.size() >= 10 && !route_video_path.empty()) {
                        if (departure) recorded_route.title = departure->id + " -> " + airport->id;
                        if (save_route_video(route_video_path, recorded_route)) frontend_.set_replay_available(true);
                    }
                    prepare_airfield(*airport);
                }
            }
            break;
        case GameFrontend::Request::SelectAircraft:
            if (!frontend_.active_flight() && !frontend_.walking() && !route_play_.active) {
                next_aircraft_ = frontend_.requested_aircraft();
                win_.request_close();
            }
            break;
        case GameFrontend::Request::Editor:
            launch_world_editor();
            break;
        case GameFrontend::Request::WatchReplay: {
            RouteVideoRecording loaded;
            if (recorded_route.frames.size() >= 10) loaded = recorded_route;
            else if (!route_video_path.empty()) load_route_video(route_video_path, loaded);
            if (loaded.frames.size() >= 2) {
                route_play_.saved_state = ac_hud_.state();
                route_play_.saved_sim_time = sim_time_;
                route_play_.saved_walking = frontend_.walking();
                route_play_.saved_menu_open = ac_hud_.state().menu_open;
                route_play_.active_rec = std::move(loaded);
                route_play_.first_t = route_play_.active_rec.frames.front().sim_t;
                route_play_.dur_t = route_play_.active_rec.duration_sec();
                route_play_.cur_t = 0.0;
                route_play_.playing = true;
                route_play_.speed = 1.0f;
                route_play_.seek_t = -1.0;
                route_play_.last_action = GameFrontend::ReplayAction::None;
                route_play_.active = true;
                ac_hud_.state().menu_open = false;
                ac_hud_.state().paused = true;
                ac_hud_.state().view_mode = 1; // Cinematic chase orbit view
                ac_hud_.state().look_yaw_deg = 22.0f;
                ac_hud_.state().look_pitch_deg = -10.0f;
                transition_world(route_play_.active_rec.frames.front().lat_deg,
                                 route_play_.active_rec.frames.front().lon_deg);
                sky_clouds_.reset_temporal_history();
            }
            break;
        }
        case GameFrontend::Request::Quit: win_.request_close(); break;
        case GameFrontend::Request::None: break;
    }
    if (win_.should_close()) break;

    if (route_play_.active) {
        if (win_.key_pressed(KEY_ESC) || route_play_.last_action == GameFrontend::ReplayAction::Exit) {
            exit_route_replay();
            continue;
        }
        if (win_.key_pressed(KEY_SPACE) || route_play_.last_action == GameFrontend::ReplayAction::TogglePlay) {
            if (route_play_.cur_t >= route_play_.dur_t - 0.05 && !route_play_.playing) route_play_.cur_t = 0.0;
            route_play_.playing = !route_play_.playing;
        }
        if (win_.key_pressed(KEY_1) || route_play_.last_action == GameFrontend::ReplayAction::Speed05) route_play_.speed = 0.5f;
        if (win_.key_pressed(KEY_2) || route_play_.last_action == GameFrontend::ReplayAction::Speed1) route_play_.speed = 1.0f;
        if (win_.key_pressed(KEY_3) || route_play_.last_action == GameFrontend::ReplayAction::Speed2) route_play_.speed = 2.0f;
        if (win_.key_pressed(KEY_4) || route_play_.last_action == GameFrontend::ReplayAction::Speed4) route_play_.speed = 4.0f;
        if (win_.key_pressed(KEY_LEFT) || route_play_.last_action == GameFrontend::ReplayAction::Back10) {
            route_play_.cur_t = std::max(0.0, route_play_.cur_t - 10.0);
        }
        if (win_.key_pressed(KEY_RIGHT) || route_play_.last_action == GameFrontend::ReplayAction::Fwd10) {
            route_play_.cur_t = std::min(route_play_.dur_t, route_play_.cur_t + 10.0);
        }
        if (route_play_.seek_t >= 0.0) {
            route_play_.cur_t = std::clamp(route_play_.seek_t, 0.0, route_play_.dur_t);
            route_play_.seek_t = -1.0;
        }
        if (win_.key_pressed(KEY_C) || route_play_.last_action == GameFrontend::ReplayAction::SwitchView) {
            ac_hud_.state().view_mode = (ac_hud_.state().view_mode == 1) ? 0 : 1;
        }
        if (win_.key_pressed(KEY_R)) {
            ac_hud_.state().look_yaw_deg = 0.0f;
            ac_hud_.state().look_pitch_deg = 0.0f;
        }
        if (win_.mouse_right_down()) {
            ac_hud_.state().look_yaw_deg = std::clamp(ac_hud_.state().look_yaw_deg - win_.mouse_dx() * 0.22f, -175.0f, 175.0f);
            ac_hud_.state().look_pitch_deg = std::clamp(ac_hud_.state().look_pitch_deg - win_.mouse_dy() * 0.18f, -75.0f, 75.0f);
        }
        route_play_.last_action = GameFrontend::ReplayAction::None;
        if (route_play_.playing) {
            route_play_.cur_t += dt * static_cast<double>(route_play_.speed);
            if (route_play_.cur_t >= route_play_.dur_t) {
                route_play_.cur_t = route_play_.dur_t;
                route_play_.playing = false;
            }
        }
        const double sample_t = route_play_.first_t + route_play_.cur_t;
        const RouteVideoFrame rf = sample_route_video(route_play_.active_rec, sample_t);
        const RouteVideoFrame rf2 = sample_route_video(route_play_.active_rec,
                                                       std::min(route_play_.first_t + route_play_.dur_t, sample_t + 0.5));
        const double vel_dt = std::max(0.05, rf2.sim_t - rf.sim_t);
        double r_mlat = 111132.0, r_mlon = 82600.0;
        nspain::meters_per_degree(rf.lat_deg, r_mlat, r_mlon);
        FlightSimState &rs = ac_hud_.state();
        rs.lat_deg = rf.lat_deg;
        rs.lon_deg = rf.lon_deg;
        rs.alt_msl_m = rf.alt_msl_m;
        rs.ground_m = pack_.sample_elevation(rf.lat_deg, rf.lon_deg);
        rs.heading_deg = rf.heading_deg;
        rs.pitch_deg = rf.pitch_deg;
        rs.roll_deg = rf.roll_deg;
        rs.throttle = rf.throttle;
        rs.aileron = rf.aileron;
        rs.elevator = rf.elevator;
        rs.rudder = rf.rudder;
        rs.speed_mps = rf.ias_kt * 0.514444;
        rs.vel_east_mps = (rf2.lon_deg - rf.lon_deg) * r_mlon / vel_dt;
        rs.vel_north_mps = (rf2.lat_deg - rf.lat_deg) * r_mlat / vel_dt;
        rs.visual_rpm_override = rf.rpm;
        rs.visual_flaps_deg = rf.flaps_deg;
        sim_time_ = sample_t;
        update_environment(false);
        step_flight_world_transition(rs.lat_deg, rs.lon_deg, rs.vel_east_mps, rs.vel_north_mps);
        render_one_frame(false, 1, "", 50.0f, true);
        push_audio_state(dt, true);
        continue;
    }

    if (frontend_.walking() && win_.key_pressed(KEY_ESC) && !airfield_pages_.empty()) airfield_pages_.clear();
    if (frontend_.walking() && airfield_pages_.empty()) frontend_.step_walk(win_, dt);
    if (frontend_.walking() && !airfield_pages_.empty()) {
        streamer_.begin_frame(++frame_idx_);
        streamer_.pump_gpu_uploads(-10.0f, 2, 0.8);
        bool ready = true;
        for (uint64_t key : airfield_pages_) {
            if (streamer_.find_resident(key, float(sim_time_)) >= 0) continue;
            streamer_.request_page(key, 20000.0f - QuadKey::unpack(key).lod * 500.0f);
            ready = false;
        }
        if (ready) airfield_pages_.clear();
    }
    if (ac_hud_.state().menu_open && (!frontend_.walking() || !airfield_pages_.empty())) {
        clock.pause();
        if (now - menu_weather_poll_ >= 0.5) {
            update_environment();
            menu_weather_poll_ = now;
        }
        frontend_.draw_menu(ac_hud_, sky_clouds_, win_, !airfield_pages_.empty(), tod_slot_, &reg_atmo_, sim_time_);
        quality_ = ac_hud_.graphics_settings().quality_preset;
        set_vsync(ac_hud_.graphics_settings().vsync);
        const auto viewport = win_.presentation_rect(output_w_, output_h_);
        sky_clouds_.present(viewport.x, viewport.y, viewport.w, viewport.h, win_.width(), win_.height());
        const int limit = ac_hud_.graphics_settings().fps_limit;
        pace_present(limit > 0 ? std::min(limit, 60) : 60);
        win_.swap_buffers();
        const auto provider = ac_hud_.graphics_settings().terrain_streaming ? OnlineOrthoProvider::PNOA : OnlineOrthoProvider::OFF;
        if (pack_.online_provider() != provider) {
            pack_.set_online_provider(provider);
            streamer_.invalidate_close_pages();
        }
        push_audio_state(dt, true);
        continue;
    }
    // Time is monotonic: Esc opens the menu and pauses, P only accelerates
    // forward. There is no time-of-day scrub or weather override in gameplay.
    if (win_.key_pressed(KEY_P)) {
        static constexpr int kTimeScales[] = {1, 2, 4, 8};
        int idx = 0;
        while (idx < 3 && time_scale > kTimeScales[idx]) ++idx;
        time_scale = kTimeScales[(idx + 1) % 4];
        std::printf("[TIME] Simulation speed %dx\n", time_scale);
    }
    if (frontend_.walking()) {
        if (win_.key_pressed(KEY_U)) audio_.set_muted(!audio_.is_muted());
        sim_time_ += clock.consume(frame_sec, time_scale);
        update_environment();
        render_one_frame(true);
        push_audio_state(dt, false);
        continue;
    }

    if (win_.key_pressed(KEY_T)) frontend_.toggle_tutorial();
    auto set_quality_preset = [&](int q) {
        auto s = ac_hud_.graphics_settings();
        apply_graphics_profile(s, q);
        quality_ = s.quality_preset;
        set_vsync(s.vsync);
        ac_hud_.set_graphics_settings(s);
        save_graphics_settings(s);
    };
    if (win_.key_pressed(KEY_F1)) set_quality_preset(0);
    if (win_.key_pressed(KEY_F2)) set_quality_preset(1);
    if (win_.key_pressed(KEY_F3)) set_quality_preset(2);
    if (win_.key_pressed(KEY_F5)) profiler_.set_overlay(!profiler_.overlay());
    if (win_.key_pressed(KEY_F7)) physics_debug_ = !physics_debug_;
    if (win_.key_pressed(KEY_O)) { // Toggle distance-tiered PNOA online ortho streaming.
        auto settings = ac_hud_.graphics_settings();
        settings.terrain_streaming = !settings.terrain_streaming;
        ac_hud_.set_graphics_settings(settings);
        save_graphics_settings(settings);
        pack_.set_online_provider(settings.terrain_streaming ? OnlineOrthoProvider::PNOA : OnlineOrthoProvider::OFF);
        streamer_.invalidate_close_pages();
    }
    if (win_.key_pressed(KEY_H)) show_diagnostics_ = !show_diagnostics_;
    if (win_.key_pressed(KEY_U)) {
        audio_.set_muted(!audio_.is_muted());
        std::printf("[AUDIO] %s\n", audio_.is_muted() ? "Muted" : "Unmuted");
    }
    if (!ac_hud_.state().menu_open && (win_.key_pressed(KEY_ESC) || win_.key_pressed(KEY_SPACE))) {
        ac_hud_.state().menu_open = ac_hud_.state().paused = true;
        clock.pause();
        continue;
    }
    // The simulation clock is monotonic: pause halts it and acceleration only
    // adds forward time. Physics is stepped in <=50 ms blocks so JSBSim keeps
    // its fixed 120 Hz integration rate at every speed.
    const bool time_running = !ac_hud_.state().paused && !ac_hud_.state().menu_open && !route_play_.active;
    double simulated = 0.0;
    if (time_running) {
        int ticks = clock.consume_ticks(frame_sec, time_scale);
        while (ticks > 0) {
            const int block_ticks = std::min(ticks, 6);
            const double block = block_ticks * nspain::FlightModel::step_sec;
            sim_time_ += block;
            simulated += block;
            step_flight(block);
            if (ac_hud_.state().paused) break;
            ticks -= block_ticks;
        }
    } else {
        clock.pause();
    }
    update_environment();
    frontend_.step_flight(ac_hud_, simulated);
    if (!ac_hud_.state().menu_open && !ac_hud_.state().paused && simulated > 0.0 &&
        (last_record_sim_t < 0.0 || sim_time_ - last_record_sim_t >= 0.20) &&
        recorded_route.frames.size() < 72000) {
        const auto &fs_rec = ac_hud_.jsb_state();
        const auto &st_rec = ac_hud_.state();
        recorded_route.frames.push_back({
            sim_time_, fs_rec.lat_deg, fs_rec.lon_deg, fs_rec.alt_msl_m,
            fs_rec.heading_deg, fs_rec.pitch_deg, fs_rec.roll_deg,
            fs_rec.ias_kt, fs_rec.rpm, ac_hud_.systems().get_flaps_actual_deg(),
            st_rec.throttle, st_rec.aileron, st_rec.elevator, st_rec.rudder
        });
        last_record_sim_t = sim_time_;
        if (recorded_route.frames.size() >= 10) frontend_.set_replay_available(true);
    }
    // Asynchronously stage & swap local terrain anchor on long cross-country legs with NO main-thread freeze.
    if (step_flight_world_transition(ac_hud_.state().lat_deg, ac_hud_.state().lon_deg,
                                     ac_hud_.state().vel_east_mps, ac_hud_.state().vel_north_mps)) {
        last_t_ = PlatformWindow::now_sec();
    }
    const bool show_flight_overlays = frontend_.walking() || route_play_.active ||
        ac_hud_.graphics_settings().show_flight_hud || frontend_.tutorial_open();
    render_one_frame(show_flight_overlays);
    push_audio_state(dt, ac_hud_.state().paused || ac_hud_.state().menu_open);
}

cancel_async_crossing();
if (recorded_route.frames.size() >= 10 && !route_video_path.empty()) {
    save_route_video(route_video_path, recorded_route);
}
audio_.shutdown();
frontend_.save_profile();
profiler_.finish();
return 0;
}

} // namespace nsim
