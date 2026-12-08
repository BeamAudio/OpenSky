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

int SimApp::run_weather_model_video() {
struct WeatherVideoLocation {
    const char *id;
    double lat, lon;
    WindRegime regime;
    float weather;
    int season;
};
static constexpr int kVideoFps = 24;
static constexpr WeatherVideoLocation kLocations[] = {
    {"pyrenees", 42.53131, 0.47676, WindRegime::CONVECTIVE_STORM, 0.94f, 2},
    {"mediano", 42.31200, 0.19400, WindRegime::FOEHN_SUR, 0.62f, 2},
    {"barcelona", 41.36400, 2.19900, WindRegime::CIERZO_NW, 0.48f, 2},
    {"costa-brava", 41.95450, 3.24200, WindRegime::PYRENEAN_THERMAL, 0.48f, 2},
    {"catalan-pyrenees", 42.33870, 1.40920, WindRegime::WINTER_ICING, 0.80f, 0},
    {"zaragoza", 41.65000, -0.88000, WindRegime::CIERZO_NW, 0.52f, 2}
};
const auto location = std::find_if(std::begin(kLocations), std::end(kLocations),
    [&](const WeatherVideoLocation &candidate) { return cfg_.weather_video_location == candidate.id; });
if (location == std::end(kLocations)) {
    std::fprintf(stderr, "[WEATHER-VIDEO] Unknown location '%s'; choose pyrenees, mediano, barcelona, costa-brava, catalan-pyrenees, or zaragoza\n",
                 cfg_.weather_video_location.c_str());
    return 2;
}
const int kWeatherFrames = cfg_.weather_video_seconds * kVideoFps;
const double lat = location->lat, lon = location->lon;
const double ground = pack_.sample_elevation(lat, lon);
transition_world(lat, lon);
pack_.set_online_camera(lat, lon);
cfg_.season_override = location->season;
reg_atmo_.set_season(cfg_.season_override);
reg_atmo_.set_manual_weather_override(true);
reg_atmo_.set_regime(location->regime);
reg_atmo_.set_solver_seed(0x4F50534Bu, true);
wx_advance_ = location->weather;
reg_atmo_.update_refinement_center(lat, lon);

FlightSimState &state = ac_hud_.state();
const double cam_agl_m = 6500.0;
ac_hud_.reset_flight(lat, lon, ground + cam_agl_m, 0.0, 0.0, false);
state.paused = true;
state.slew_fast = false;
state.view_mode = 2;
state.ground_m = ground;
state.pitch_deg = -89.95;
state.roll_deg = 0.0;
state.heading_deg = 0.0;
state.look_yaw_deg = 0.0f;
state.look_pitch_deg = 0.0f;
state.free_cam_off_m = {0.0f, 0.0f, 0.0f};
state.speed_mps = 0.0;
state.vel_east_mps = state.vel_north_mps = 0.0;
sim_time_ = 0.0;
sim_time_ += 1.0;
reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
sky_clouds_.reset_temporal_history();

const auto frames_dir = std::filesystem::path(cfg_.autotest_dir) / "frames";
std::filesystem::create_directories(frames_dir);
profiler_.set_scene(std::string("top-down weather-model time-lapse ") + location->id);
for (int i = 0; i < 120 && !win_.should_close(); ++i) {
    win_.poll_events();
    step_flight(1.0 / 60.0);
    capture_frame(1.0 / 60.0, false, 128, "", 50.0f, true);
    streamer_.flush_pending_sync(16, 0.035);
}

std::vector<AudioState> audio_timeline;
audio_timeline.reserve(kWeatherFrames);
for (int f = 0; f < kWeatherFrames && !win_.should_close(); ++f) {
    win_.poll_events();
    const double t = static_cast<double>(f) / static_cast<double>(kWeatherFrames - 1);
    state.heading_deg = 7.0 * std::sin(2.0 * PI_D * t);
    // The weather solver advances 0.75 simulation seconds per output frame.
    sim_time_ += 0.75 - (1.0 / static_cast<double>(kVideoFps));
    step_flight(1.0 / static_cast<double>(kVideoFps));
    char frame_path[512];
    std::snprintf(frame_path, sizeof(frame_path), "%s/frame_%05d.png",
                  frames_dir.string().c_str(), f);
    capture_frame(1.0 / static_cast<double>(kVideoFps), false, 128,
                  frame_path, 50.0f, true);

    const LocalAirSample &air = ac_hud_.last_air();
    AudioState sound{};
    sound.paused = false;
    sound.engine_running = true;
    sound.in_cockpit = true;
    sound.on_ground = false;
    sound.master_volume = 0.78f;
    sound.rpm = 2380.0f + 90.0f * static_cast<float>(std::sin(2.0 * PI_D * t));
    sound.throttle = 0.70f + 0.08f * static_cast<float>(std::sin(2.0 * PI_D * t));
    sound.ias_kt = 78.0f;
    sound.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
    sound.turb_rms = air.turb_rms;
    sound.precip_mm_hr = air.precipitation_mm_hr;
    sound.snow_factor = air.snow_factor;
    sound.lightning_flash = air.lightning_flash;
    audio_timeline.push_back(sound);
}
const std::string audio_path = (std::filesystem::path(cfg_.autotest_dir) / "cockpit_audio.wav").string();
if (!audio_timeline.empty() && !AudioEngine::write_wav(audio_path, audio_timeline,
                                                       1.0 / static_cast<double>(kVideoFps)))
    std::fprintf(stderr, "[WEATHER-VIDEO] Failed to write cockpit audio: %s\n", audio_path.c_str());
const auto center_slice = reg_atmo_.debug_slice(
    (lon - pack_.anchor_lon()) * pack_.anchor_m_lon(),
    (lat - pack_.anchor_lat()) * pack_.anchor_m_lat(), 1, 2);
profiler_.finish();
std::printf("[WEATHER-VIDEO] %s | %zu frames at %d FPS (%d s); model time advanced %.0f s, snapshot %llu -> %s/frames\n",
            location->id,
            audio_timeline.size(), kVideoFps,
            cfg_.weather_video_seconds,
            audio_timeline.size() * 0.75,
            static_cast<unsigned long long>(center_slice.generation), cfg_.autotest_dir.c_str());
return win_.should_close() ? 1 : 0;
}

int SimApp::run_promo_clip() {
static constexpr int kVideoFps = 60;
static constexpr double kFrameDt = 1.0 / static_cast<double>(kVideoFps);
static constexpr int kSubsteps = 2; // Exact 120 Hz JSBSim physics at silky-smooth 60 FPS!
const auto frames_dir = std::filesystem::path(cfg_.autotest_dir) / "frames";
std::filesystem::create_directories(frames_dir);
std::vector<AudioState> audio_timeline;
int video_frame = 0;

auto push_audio = [&](bool in_ckpt) {
    const auto &fs = ac_hud_.jsb_state();
    const auto &sys = ac_hud_.systems();
    const LocalAirSample &air = ac_hud_.last_air();
    AudioState sound{};
    sound.paused = false;
    sound.engine_running = sys.is_engine_running();
    sound.starter_cranking = sys.is_starter_cranking();
    sound.geared_rotax = sys.is_rotax_912();
    sound.sputtering = sys.is_sputtering();
    sound.in_cockpit = in_ckpt;
    sound.on_ground = fs.on_ground;
    sound.master_volume = 0.80f;
    sound.rpm = static_cast<float>(fs.rpm);
    sound.crank_rpm = static_cast<float>(fs.engine_rpm);
    sound.throttle = static_cast<float>(ac_hud_.state().throttle);
    sound.ias_kt = static_cast<float>(fs.ias_kt);
    sound.ground_speed_mps = static_cast<float>(fs.ground_speed_mps);
    sound.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
    sound.turb_rms = air.turb_rms;
    sound.precip_mm_hr = air.precipitation_mm_hr;
    sound.snow_factor = air.snow_factor;
    sound.lightning_flash = air.lightning_flash;
    audio_timeline.push_back(sound);
};

auto warm_scene = [&](double lat, double lon, double alt_agl = 400.0,
                      double hdg_deg = 0.0, double leg_dist_m = 1800.0,
                      bool preserve_weather = false) {
    const bool wants_online = (pack_.online_provider() == OnlineOrthoProvider::PNOA);
    double mlat = 111132.0, mlon = 82000.0;
    nspain::meters_per_degree(lat, mlat, mlon);
    const double hr = hdg_deg * DEG2RAD_D;
    const double mid_lat = lat + std::cos(hr) * (leg_dist_m * 0.45) / mlat;
    const double mid_lon = lon + std::sin(hr) * (leg_dist_m * 0.45) / mlon;
    const double end_lat = lat + std::cos(hr) * (leg_dist_m * 0.85) / mlat;
    const double end_lon = lon + std::sin(hr) * (leg_dist_m * 0.85) / mlon;

    // Pre-fetch multi-tier IGN PNOA corridor tiles BEFORE building terrain pages so 100% of frames render sharp PNOA ortho with zero pop-in.
    if (wants_online) {
        pack_.prefetch_online_box(mid_lat, mid_lon, 11000.0, 14);
        pack_.prefetch_online_box(mid_lat, mid_lon,  3600.0, 16);
        pack_.prefetch_online_box(lat, lon,          1300.0, 18);
        pack_.prefetch_online_box(mid_lat, mid_lon,  1300.0, 18);
        pack_.prefetch_online_box(end_lat, end_lon,  1100.0, 18);
        if (alt_agl < 420.0) {
            pack_.prefetch_online_box(lat, lon, 450.0, 19);
            pack_.prefetch_online_box(lat, lon, 240.0, 20);
        }
    }

    transition_world(lat, lon, nullptr, preserve_weather);
    pack_.set_online_camera(lat, lon);
    ac_hud_.reset_flight(lat, lon, pack_.sample_elevation(lat, lon) + alt_agl, hdg_deg, 95.0, false);
    ac_hud_.state().paused = true;
    sky_clouds_.reset_temporal_history();
    if (wants_online) streamer_.invalidate_close_pages();

    const double t0 = PlatformWindow::now_sec();
    scenic_preparing_ = true;
    for (int w = 0; !win_.should_close(); ++w) {
        win_.poll_events();
        if (wants_online) {
            const double u_fwd = (w & 1) ? 0.45 : 0.0;
            pack_.set_online_camera(lat + std::cos(hr) * (leg_dist_m * u_fwd) / mlat,
                                   lon + std::sin(hr) * (leg_dist_m * u_fwd) / mlon);
        }
        streamer_.flush_pending_sync(64, 0.22);
        capture_frame(1.0 / 60.0, false, 128, "", 56.0f, false);
        const StreamStats st_s = streamer_.stats();
        const int ztot = st_s.z20_tiles_ready + st_s.z20_tiles_missing;
        const bool z_ok = !wants_online || alt_agl >= 420.0 ||
                          (ztot > 0 && st_s.z20_tiles_ready * 100 >= ztot * 95);
        const bool cache_ready = (st_s.queued_jobs == 0) || (st_s.resident_pages >= st_s.max_pages - 32);
        const double elapsed = PlatformWindow::now_sec() - t0;
        if (elapsed >= 16.0 || (w >= 14 && z_ok && cache_ready && terrain_.last_stats().max_active_lod >= 8)) break;
    }
    scenic_preparing_ = false;
    const int vg_q = ac_hud_.graphics_settings().vegetation_detail == 0
        ? ((quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3))
        : std::clamp(ac_hud_.graphics_settings().vegetation_detail - 1, 0, 3);
    const double veg_off = std::min(leg_dist_m * 0.38, 300.0);
    vegetation_.prepare_near(pack_, lat + std::cos(hr) * veg_off / mlat,
                             lon + std::sin(hr) * veg_off / mlon, vg_q);
    std::printf("[PROMO-WARM] pnoa=%s used=%d fetched=%d max_lod=%d\n",
                pack_.online_provider_name(), pack_.online_tiles_used(),
                pack_.online_tiles_fetched(), terrain_.last_stats().max_active_lod);
};

auto next_frame_path = [&] {
    char fp[512];
    std::snprintf(fp, sizeof(fp), "%s/frame_%05d.%s", frames_dir.string().c_str(), video_frame++,
                  cfg_.lossless_promo_frames ? "png" : "ppm");
    return std::string(fp);
};
auto save_sim_frame = [&](bool draw_hud_flag = false, bool wx_overlay = false) {
    const float fov = (ac_hud_.state().view_mode == 0 && cfg_.portrait_promo) ? 62.0f
                    : (ac_hud_.state().view_mode == 0 ? 54.0f : 50.0f);
    capture_frame(kFrameDt, draw_hud_flag, 96, next_frame_path(), fov, wx_overlay);
};

auto step_physics_frame = [&](double roll_c, double pitch_c, double thr_t, double brk_c) {
    const double sdt = kFrameDt / static_cast<double>(kSubsteps);
    for (int k = 0; k < kSubsteps; ++k) {
        ac_hud_.step_autonomous_assist(sdt, roll_c, pitch_c, thr_t, brk_c,
                                      sky_clouds_.atmo(), reg_atmo_, sim_time_ + k * sdt);
    }
    double mlat, mlon;
    nspain::meters_per_degree(ac_hud_.state().lat_deg, mlat, mlon);
    const double hr = ac_hud_.state().heading_deg * DEG2RAD_D;
    const double ahead = std::max(150.0, ac_hud_.state().alt_msl_m - ac_hud_.state().ground_m);
    pack_.set_online_camera(ac_hud_.state().lat_deg + std::cos(hr) * ahead / mlat,
                           ac_hud_.state().lon_deg + std::sin(hr) * ahead / mlon);
    streamer_.flush_pending_sync(8, 0.015);
};

// The weather showcase exercises the same Dynamic model as gameplay;
// other scripted promos may use Manual input for deterministic QA scenes.
const bool cloud_manual_capture = cloud_structure_capture_ && cfg_.weather_arg != "auto";
const bool catalan_delta_capture = cfg_.promo_clip == "catalan_delta";
const bool catalan_scenery_capture = catalan_delta_capture || cfg_.promo_clip == "catalan_scenery" ||
                                     cfg_.promo_clip == "catalan_scenery_qa";
reg_atmo_.set_manual_weather_override(cloud_manual_capture ||
    (cfg_.promo_clip != "engine_weather_cloud_terrain" &&
     cfg_.promo_clip != "regional_scenery_035" && cfg_.promo_clip != "release_036" &&
     cfg_.promo_clip != "release_037" && cfg_.promo_clip != "scout_037" && cfg_.promo_clip != "northern_spain_10" &&
     cfg_.promo_clip != "aircraft_showcase" &&
     !catalan_scenery_capture && !weather_release_capture_));

if (weather_overhead_capture_) {
    struct Site {
        const char *name;
        double latitude, longitude, height_agl;
    };
    constexpr Site sites[] = {
        {"Castejon de Sos", 42.53131, 0.47676, 3850.0},
        {"Embalse de Mediano", 42.31200, 0.19400, 4200.0},
        {"Costa Brava", 41.95450, 3.24200, 4200.0},
        {"Hondarribia", 43.3690, -1.7920, 1200.0},
        {"Taull", 42.5209, 0.8464, 1050.0},
    };
    constexpr int shot_frames = 150;
    constexpr int solve_batches_per_frame = 2;
    constexpr double model_duration = 900.0;
    constexpr double batch_dt = model_duration /
        (std::size(sites) * shot_frames * solve_batches_per_frame);
    std::ofstream trace(std::filesystem::path(cfg_.autotest_dir) / "overhead.csv");
    if (!trace) return 1;
    trace << "site,frame,simulation_seconds,utc_minute,generation\n";
    reg_atmo_.set_solver_seed(0x1725, true);
    show_diagnostics_ = false;
    auto &state = ac_hud_.state();
    for (const auto &site : sites) {
        const double lat = site.latitude, lon = site.longitude;
        if (!pack_.find_region_at(lat, lon)) {
            std::fprintf(stderr, "[WX-OVERHEAD] No scenery for %s\n", site.name);
            return 1;
        }
        pack_.prefetch_online_box(lat, lon, 6100.0, 14);
        pack_.prefetch_online_box(lat, lon, 1700.0, 16);
        transition_world(lat, lon, nullptr, true);
        pack_.set_online_camera(lat, lon);
        const double ground = pack_.sample_elevation(lat, lon);
        ac_hud_.reset_flight(lat, lon, ground + site.height_agl, 0.0, 0.0, false);
        state.paused = true;
        state.view_mode = 2;
        state.pitch_deg = -88.0;
        state.roll_deg = 0.0;
        state.heading_deg = -11.0;
        state.look_yaw_deg = state.look_pitch_deg = 0.0f;
        state.free_cam_off_m = {};
        sky_clouds_.reset_temporal_history();
        update_environment();
        for (int warm = 0; warm < 48 && !win_.should_close(); ++warm) {
            win_.poll_events();
            render_one_frame(false, 32, "", 50.0f);
            streamer_.flush_pending_sync(16, 0.04);
            if (warm > 24 && streamer_.stats().queued_jobs == 0) break;
        }
        std::printf("[WX-OVERHEAD] %s | %s used=%d | gen=%llu\n", site.name,
                    pack_.online_provider_name(), pack_.online_tiles_used(),
                    static_cast<unsigned long long>(reg_atmo_.model_generation()));
        std::fflush(stdout);
        for (int f = 0; f < shot_frames && !win_.should_close(); ++f) {
            win_.poll_events();
            state.heading_deg = std::lerp(-11.0, 11.0, f / double(shot_frames - 1));
            // Keep each update within the solver's normal catch-up window.
            for (int batch = 1; batch <= solve_batches_per_frame; ++batch) {
                sim_time_ = (video_frame * solve_batches_per_frame + batch) * batch_dt;
                update_environment();
            }
            render_one_frame(false, 32, next_frame_path(), 50.0f, false, true);
            const auto date_time = simulation_date_time(sim_time_);
            trace << site.name << ',' << video_frame - 1 << ',' << sim_time_ << ','
                  << date_time.utc_minute() << ',' << reg_atmo_.model_generation() << '\n';
        }
        trace.flush();
    }
} else if (weather_release_capture_) {
    if (!start_ap_) return 1;
    constexpr double lat = 42.536, lon = 0.479, heading = 340.0;
    constexpr double altitude = 2800.0;
    auto &st = ac_hud_.state();
    show_diagnostics_ = false;
    if (!cloud_structure_capture_) {
        const auto output = std::filesystem::path(cfg_.autotest_dir);
        const auto map_dir = output / "world";
        std::filesystem::create_directories(map_dir);
        std::ofstream trace(output / "weather.csv");
        if (!trace) return 1;
        trace << "sample,sim_s,generation,cloud_percent,mean_rain_mm_h,wet_cells_percent,"
                 "wind_e_m_s,wind_n_m_s\n";
        warm_scene(lat, lon, altitude - pack_.sample_elevation(lat, lon), heading, 1000.0);
        ac_hud_.systems().reset_to_running_default();
        ac_hud_.reset_flight(lat, lon, altitude, heading, 90.0, false);
        st.menu_open = st.paused = false;
        st.view_mode = 1;
        st.chase_dist_m = 14.0f;
        constexpr int wind_frames = 300;
        for (int f = 0; f < wind_frames && !win_.should_close(); ++f) {
            win_.poll_events();
            constexpr int overhead_start = 120;
            if (wind_only_capture_ && f >= overhead_start) {
                if (f == overhead_start) {
                    ac_hud_.reset_flight(lat, lon, pack_.sample_elevation(lat, lon) + 3600.0,
                                        0.0, 95.0, false);
                    st.paused = true;
                    st.view_mode = 2;
                    st.pitch_deg = -88.0;
                    st.roll_deg = 0.0;
                    st.look_yaw_deg = st.look_pitch_deg = 0.0f;
                    st.free_cam_off_m = {};
                    sky_clouds_.reset_temporal_history();
                }
                st.heading_deg = std::lerp(-8.0, 12.0, (f - overhead_start) / double(wind_frames - overhead_start - 1));
                sim_time_ += kFrameDt;
                update_environment();
                render_one_frame(false, 32, next_frame_path(), 50.0f, false, true);
            } else {
                st.look_yaw_deg = std::lerp(22.0f, -23.0f, f / float(wind_frames - 1));
                st.look_pitch_deg = -11.0f;
                step_physics_frame(0.0, 0.03, 0.70, 0.0);
                save_sim_frame(false, true);
            }
            push_audio(false);
        }
        if (wind_only_capture_) {
            if (!AudioEngine::write_wav((output / "cockpit_audio.wav").string(), audio_timeline, kFrameDt))
                return 1;
            std::printf("[WX-WIND] Captured %d frames at %d FPS\n", video_frame, kVideoFps);
            return win_.should_close() ? 1 : 0;
        }

        // Integrate the full adaptive grids between map samples.
        // Hold the aircraft while recording map views from the publication.
        st.menu_open = st.paused = true;
        reg_atmo_.set_solver_seed(0x1725, true);
        sky_clouds_.resize_if_needed(GAME_OUTPUT_W, GAME_OUTPUT_H, quality_, 100,
                                    ac_hud_.graphics_settings().aa_mode, ac_hud_.graphics_settings().weather_detail);
        frontend_.set_demo_view(0, lat, lon, 32.0f, start_ap_->id, true);
        frontend_.focus_weather(reg_atmo_.map_grid().geo);
        constexpr int samples = 9;
        constexpr int updates_per_sample = 8;
        const double map_start = sim_time_;
        for (int frame = 0; frame < samples && !win_.should_close(); ++frame) {
            for (int tick = 1; frame > 0 && tick <= updates_per_sample; ++tick) {
                sim_time_ = map_start + ((frame - 1) * updates_per_sample + tick) * 0.75;
                update_environment();
            }
            char filename[32];
            std::snprintf(filename, sizeof(filename), "map_%03d.png", frame);
            if (!frontend_.capture_world(ac_hud_, sky_clouds_, win_, tod_slot_, &reg_atmo_,
                                        (map_dir / filename).string(), sim_time_)) return 1;
            const auto &map = reg_atmo_.map_grid();
            size_t wet = 0;
            for (size_t i = 3; i < map.pixels.size(); i += 4)
                wet += map.pixels[i] > 0x3266; // rain above 0.2 mm/h
            const double wet_pct = map.pixels.empty() ? 0.0 : 400.0 * wet / map.pixels.size();
            const auto air = reg_atmo_.sample_published_at(lat, lon, altitude);
            trace << frame << ',' << sim_time_ << ',' << reg_atmo_.model_generation() << ','
                  << 100.0f * map.mean_cloud << ',' << map.mean_precip_mm_hr << ',' << wet_pct << ','
                  << (air ? air->wind_east_mps : 0.0) << ','
                  << (air ? air->wind_north_mps : 0.0) << std::endl;
            std::printf("[WX-PROMO] Map %d/%d T+%.1fs, %.3f mm/h mean rain\n",
                        frame + 1, samples, sim_time_ - map_start, map.mean_precip_mm_hr);
            std::fflush(stdout);
        }
        reg_atmo_.set_solver_seed(0x1725, false);
    }
    // Scout the published cloud field for a dense column over scenery.
    // Moving the QA aircraft here keeps the weather solve intact.
    const auto &map = reg_atmo_.map_grid();
    double cloud_lat = cloud_manual_capture ? 42.34 : lat;
    double cloud_lon = cloud_manual_capture ? 0.22 : lon;
    float best_cloud = -1.0f;
    for (int row = 2; !cloud_manual_capture && row < map.height - 2; row += 3) {
        const double y = map.geo.y + double(row) / ((map.height - 1) * map.geo.w);
        for (int col = 2; col < map.width - 2; col += 3) {
            const double x = map.geo.x + double(col) / ((map.width - 1) * map.geo.z);
            if (!pack_.find_region_at(y, x)) continue;
            const auto column = reg_atmo_.map_cloud_rain_at(y, x);
            if (column && column->x > best_cloud) {
                best_cloud = column->x;
                cloud_lat = y;
                cloud_lon = x;
            }
        }
    }
    if (cloud_manual_capture) {
        const auto column = reg_atmo_.map_cloud_rain_at(cloud_lat, cloud_lon);
        if (column) best_cloud = column->x;
    }
    const double ground = pack_.sample_elevation(cloud_lat, cloud_lon);
    const auto &deck = reg_atmo_.weather();
    const double deck_offset = cloud_manual_capture ? deck.cloud_thick_m + 500.0 :
        cloud_structure_capture_ ? deck.cloud_thick_m + 230.0 : 180.0;
    const double cloud_alt = std::max(ground + 750.0, deck.cloud_base_m + deck_offset);
    std::printf("[WX-PROMO] Cloud column at %.4f, %.4f, %.0f%% cloud; flight altitude %.0f m\n",
                cloud_lat, cloud_lon, 100.0f * best_cloud, cloud_alt);
    std::fflush(stdout);
    warm_scene(cloud_lat, cloud_lon, cloud_alt - ground, 270.0, 1000.0, true);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.reset_flight(cloud_lat, cloud_lon, cloud_alt, 270.0, 90.0, false);
    st.menu_open = st.paused = false;
    sky_clouds_.reset_temporal_history();
    const int cloud_frames = cloud_structure_capture_ ? 300 : 420;
    for (int f = 0; f < cloud_frames && !win_.should_close(); ++f) {
        win_.poll_events();
        st.view_mode = cloud_structure_capture_ || f < 210 ? 1 : 0;
        st.look_yaw_deg = st.view_mode == 1
            ? std::lerp(-38.0f, 18.0f, f / float(cloud_structure_capture_ ? cloud_frames - 1 : 209)) : 0.0f;
        st.look_pitch_deg = cloud_manual_capture ? -31.0f :
            cloud_structure_capture_ ? -22.0f : f < 210 ? -8.0f : -4.0f;
        step_physics_frame(0.0, 0.08, 0.72, 0.0);
        save_sim_frame();
        push_audio(st.view_mode == 0);
    }
} else if (cfg_.promo_clip == "regional_scenery_035" || catalan_scenery_capture) {
    struct Flyby {
        const char *name;
        double lat, lon, heading, agl;
        int frames;
    };
    constexpr Flyby flybys[] = {
        {"Hondarribia", 43.36920, -1.78980, 259.0, 130.0, 156},
        {"Taull", 42.52065, 0.84453, 78.0, 150.0, 150},
    };
    constexpr Flyby catalan_flybys[] = {
        {"Calella de Palafrugell", 41.88805, 3.18722, 294.0, 102.0, 240},
        {"Peratallada", 41.97620, 3.09180, 315.0, 94.0, 240},
        {"Barcelona Eixample", 41.39910, 2.16950, 43.0, 132.0, 216},
        {"Poblenou del Delta", 40.64360, 0.68550, 25.0, 96.0, 216},
        {"Taull", 42.51795, 0.84420, 72.0, 112.0, 240},
    };
    show_diagnostics_ = false;
    auto &st = ac_hud_.state();
    const auto *shots = catalan_scenery_capture ? catalan_flybys : flybys;
    const size_t first_shot = catalan_delta_capture ? 3 : 0;
    const size_t end_shot = catalan_delta_capture ? first_shot + 1 :
        (catalan_scenery_capture ? std::size(catalan_flybys) : std::size(flybys));
    for (size_t shot_index = first_shot; shot_index < end_shot; ++shot_index) {
        const Flyby &shot = shots[shot_index];
        if (!pack_.find_region_at(shot.lat, shot.lon)) {
            std::fprintf(stderr, "[SCENERY-PROMO] No installed pack for %s\n", shot.name);
            return 1;
        }
        profiler_.set_scene(std::string(shot.name) + " warmup");
        warm_scene(shot.lat, shot.lon, shot.agl, shot.heading, 450.0, true);
        const double altitude = pack_.sample_elevation(shot.lat, shot.lon) + shot.agl;
        auto stage_flyby = [&] {
            ac_hud_.systems().reset_to_running_default();
            ac_hud_.reset_flight(shot.lat, shot.lon, altitude, shot.heading, 76.0, false);
            st.paused = false;
            st.view_mode = 1;
            st.chase_dist_m = 11.0f;
            st.look_pitch_deg = -25.0f;
            st.look_yaw_deg = 11.0f;
            sky_clouds_.reset_temporal_history();
        };
        auto advance_flyby = [&](int f) {
            if (catalan_scenery_capture && f == shot.frames / 2) {
                // Move ahead of the aircraft for a clean, closer look at the scenery.
                st.view_mode = 2;
                st.free_cam_off_m = {0.0f, 4.0f, -12.0f};
                st.look_pitch_deg = -38.0f;
                sky_clouds_.reset_temporal_history();
            }
            st.look_yaw_deg = std::lerp(11.0f, -12.0f, f / float(shot.frames - 1));
            step_physics_frame(0.0, 0.03, 0.50, 0.0);
        };

        // The generic warm-up uses the cockpit. Rehearse the actual chase
        // camera so its terrain and imagery are resident before frame zero.
        stage_flyby();
        for (int f = 0; f < shot.frames && !win_.should_close(); ++f) {
            win_.poll_events();
            advance_flyby(f);
            if (f % 3 == 0 || f == shot.frames - 1)
                capture_frame(3.0 * kFrameDt, false, 96);
        }
        stage_flyby();
        streamer_.flush_pending_sync(96, 0.25);
        int quiet_frames = 0;
        StreamStats stream = streamer_.stats();
        // Give the opening camera one full texture fade after the last upload.
        constexpr int fade_frames = 48;
        constexpr int max_settle_frames = 240;
        for (int f = 0; f < max_settle_frames && quiet_frames < fade_frames && !win_.should_close(); ++f) {
            win_.poll_events();
            capture_frame(kFrameDt, false, 96);
            streamer_.flush_pending_sync(24, 0.04);
            const StreamStats current = streamer_.stats();
            if (current.queued_jobs == 0 && current.total_uploads == stream.total_uploads)
                ++quiet_frames;
            else
                quiet_frames = 0;
            stream = current;
        }
        std::printf("[SCENERY-PRELOAD] %s | resident=%d queued=%d quiet=%d/%d lod=%d\n",
                    shot.name, stream.resident_pages, stream.queued_jobs, quiet_frames,
                    fade_frames, terrain_.last_stats().max_active_lod);
        std::fflush(stdout);
        profiler_.set_scene(shot.name);
        const int recorded_frames = cfg_.promo_clip == "catalan_scenery_qa" ? 60 : shot.frames;
        for (int f = 0; f < recorded_frames && !win_.should_close(); ++f) {
            win_.poll_events();
            advance_flyby(f);
            save_sim_frame();
            push_audio(false);
        }
        std::printf("[SCENERY-PROMO] %s | %s used=%d | total=%d frames\n",
                    shot.name, pack_.online_provider_name(), pack_.online_tiles_used(), video_frame);
    }
} else if (cfg_.promo_clip == "release_036") {
    struct Shot036 {
        const char *name;
        double lat, lon, heading, agl;
        float chase_dist, yaw0, yaw1, pitch0, pitch1;
        int frames;
    };
    const bool has_costa = (pack_.find_region_at(41.8872, 3.1878) != nullptr);
    const Shot036 shots[] = {
        {"Zaragoza", 41.6540, -0.8810, 65.0, 105.0, 10.5f, -28.0f, 34.0f, -16.0f, -24.0f, 300},
        {"Pyrenees", 42.5125, 0.4890, 24.0, 90.0, 11.5f, 20.0f, -18.0f, -18.0f, -18.0f, 300},
        {"Mediano", 42.3130, 0.2015, 18.0, 95.0, 10.0f, -35.0f, 25.0f, -14.0f, -16.0f, 300},
        {has_costa ? "Costa Brava" : "Huesca",
         has_costa ? 41.8872 : 42.1404, has_costa ? 3.1878 : -0.4086,
         has_costa ? 294.0 : -12.0, 100.0, 11.5f, 14.0f, -18.0f, -24.0f, -22.0f, 300},
    };
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.22f;
    reg_atmo_.set_season(2);
    reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    show_diagnostics_ = false;
    auto &st = ac_hud_.state();
    for (const Shot036 &shot : shots) {
        profiler_.set_scene(std::string(shot.name) + " warmup");
        warm_scene(shot.lat, shot.lon, shot.agl, shot.heading, 450.0, true);
        const double altitude = pack_.sample_elevation(shot.lat, shot.lon) + shot.agl;
        auto stage_shot = [&] {
            ac_hud_.systems().reset_to_running_default();
            ac_hud_.reset_flight(shot.lat, shot.lon, altitude, shot.heading, 78.0, false);
            st.paused = false;
            st.view_mode = 1;
            st.chase_dist_m = shot.chase_dist;
            st.look_pitch_deg = shot.pitch0;
            st.look_yaw_deg = shot.yaw0;
            sky_clouds_.reset_temporal_history();
        };
        auto advance_shot = [&](int f) {
            const float u = f / float(shot.frames - 1);
            const float sm = u * u * (3.0f - 2.0f * u);
            st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
            st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
            step_physics_frame(0.0, 0.02, 0.56, 0.0);
        };
        stage_shot();
        scenic_preparing_ = true;
        const int rehearse_step = std::max(1, shot.frames / 8);
        for (int f = 0; f < shot.frames && !win_.should_close(); f += rehearse_step) {
            win_.poll_events();
            advance_shot(f);
            streamer_.flush_pending_sync(64, 0.18);
            capture_frame(rehearse_step * kFrameDt, false, 96);
        }
        stage_shot();
        streamer_.flush_pending_sync(96, 0.25);
        int quiet_frames = 0;
        StreamStats stream = streamer_.stats();
        constexpr int fade_frames = 22;
        constexpr int max_settle_frames = 56;
        for (int f = 0; f < max_settle_frames && !win_.should_close(); ++f) {
            win_.poll_events();
            streamer_.flush_pending_sync(48, 0.10);
            capture_frame(kFrameDt, false, 96);
            const StreamStats current = streamer_.stats();
            if (current.total_uploads == stream.total_uploads)
                ++quiet_frames;
            else
                quiet_frames = 0;
            stream = current;
            if (quiet_frames >= fade_frames && terrain_.last_stats().max_active_lod >= 8) break;
        }
        scenic_preparing_ = false;
        for (int f = 0; f < 6 && !win_.should_close(); ++f) {
            win_.poll_events();
            capture_frame(kFrameDt, false, 96);
        }
        std::printf("[PROMO-036] %s | resident=%d queued=%d quiet=%d/%d lod=%d\n",
                    shot.name, stream.resident_pages, stream.queued_jobs, quiet_frames,
                    fade_frames, terrain_.last_stats().max_active_lod);
        std::fflush(stdout);
        profiler_.set_scene(shot.name);
        for (int f = 0; f < shot.frames && !win_.should_close(); ++f) {
            win_.poll_events();
            advance_shot(f);
            save_sim_frame();
            push_audio(false);
        }
        std::printf("[PROMO-036] %s | %s used=%d | total=%d frames\n",
                    shot.name, pack_.online_provider_name(), pack_.online_tiles_used(), video_frame);
    }
} else if (cfg_.promo_clip == "release_037" || cfg_.promo_clip == "scout_037") {
    const bool is_scout = (cfg_.promo_clip == "scout_037");
    const AirportInfo *es_ap = pack_.find_airport("ES-0205");
    if (!es_ap) es_ap = pack_.find_airport("LESU");
    if (!es_ap) { std::fprintf(stderr, "[PROMO-037] ES-0205/LESU missing\n"); return 1; }
    const int total_frames = (cfg_.promo_seconds > 0 ? cfg_.promo_seconds : 60) * kVideoFps;
    // Proportional beat counts summing to total_frames (default 3600 = 60s, Beat 4 exact 600 = 10s).
    const int f_b4 = std::min(600, total_frames);
    const int rem = std::max(0, total_frames - f_b4);
    const int f_b1 = (rem * 720) / 3000;
    const int f_b2 = (rem * 660) / 3000;
    const int f_b3 = (rem * 720) / 3000;
    const int f_b5 = rem - f_b1 - f_b2 - f_b3;
    const int vg_q = ac_hud_.graphics_settings().vegetation_detail == 0
        ? ((quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3))
        : std::clamp(ac_hud_.graphics_settings().vegetation_detail - 1, 0, 3);
    auto &st = ac_hud_.state();
    auto smooth01 = [](double t) {
        t = std::clamp(t, 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    };
    auto reset_dynamic_wx = [&](double start_sim_s) {
        sim_time_ = start_sim_s;
        cfg_.season_override = -1;
        tod_slot_ = -1;
        wx_advance_ = 0.28f;
        reg_atmo_.clear_initial_condition();
        reg_atmo_.set_manual_weather_override(false);
        reg_atmo_.set_season(-1);
        reg_atmo_.set_slot(-1.0f);
        const auto dt_now = simulation_date_time(sim_time_, -1);
        const auto sun_now = simulation_sun(dt_now, pack_.anchor_lat(), pack_.anchor_lon(), -1);
        reg_atmo_.update_field(sun_now.direction, sim_time_, true, wx_advance_);
    };
    auto settle_camera = [&](const char *label, const std::function<void()> &stage_fn,
                             const std::function<void(int)> &step_fn, int n_frames) {
        stage_fn();
        scenic_preparing_ = true;
        const int rstep = std::max(1, n_frames / 8);
        for (int f = 0; f < n_frames && !win_.should_close(); f += rstep) {
            win_.poll_events();
            step_fn(f);
            streamer_.flush_pending_sync(64, 0.18);
            capture_frame(rstep * kFrameDt, false, 96);
        }
        stage_fn();
        streamer_.flush_pending_sync(96, 0.25);
        int quiet = 0;
        StreamStats stream = streamer_.stats();
        for (int f = 0; f < 56 && !win_.should_close(); ++f) {
            win_.poll_events();
            streamer_.flush_pending_sync(48, 0.10);
            capture_frame(kFrameDt, false, 96);
            const StreamStats cur = streamer_.stats();
            quiet = (cur.total_uploads == stream.total_uploads) ? (quiet + 1) : 0;
            stream = cur;
            if (quiet >= 22 && terrain_.last_stats().max_active_lod >= 8) break;
        }
        scenic_preparing_ = false;
        for (int f = 0; f < 6 && !win_.should_close(); ++f) {
            win_.poll_events();
            capture_frame(kFrameDt, false, 96);
        }
        std::printf("[PROMO-037] %s | resident=%d queued=%d quiet=%d lod=%d\n",
                    label, stream.resident_pages, stream.queued_jobs, quiet, terrain_.last_stats().max_active_lod);
        std::fflush(stdout);
    };
    auto save_scout = [&](const char *fname, float fov = 50.0f) {
        capture_frame(kFrameDt, false, 96, (std::filesystem::path(cfg_.autotest_dir) / fname).string(), fov, false);
    };

    show_diagnostics_ = false;
    promo_max_advect_dt_ = 2.0f;
    promo_sway_time_ = -1.0;

    // -------------------------------------------------------------------------
    // Beat 1 (0..12s): New P2002 Sierra — Grass Departure & Glass Bubble Cockpit
    // -------------------------------------------------------------------------
    reset_dynamic_wx(12.0);
    {
        const double dn1 = (es_ap->rwy_lat_b - es_ap->rwy_lat_a) * 111132.0;
        const double de1 = (es_ap->rwy_lon_b - es_ap->rwy_lon_a) * 111320.0 * std::cos(es_ap->lat * DEG2RAD_D);
        const double es_hdg = std::fmod(std::atan2(de1, dn1) * RAD2DEG_D + 360.0, 360.0);
        const double es_rad = es_hdg * DEG2RAD_D;
        double mlat = 111132.0, mlon = 82000.0;
        nspain::meters_per_degree(es_ap->rwy_lat_a, mlat, mlon);
        const double start_lat = es_ap->rwy_lat_a + std::cos(es_rad) * 5.0 / mlat;
        const double start_lon = es_ap->rwy_lon_a + std::sin(es_rad) * 5.0 / mlon;
        const double start_gnd = std::max(es_ap->rwy_elev_a, pack_.sample_elevation(start_lat, start_lon));
        warm_scene(start_lat, start_lon, 120.0, es_hdg, 950.0, true);
        frontend_.open_airport(*es_ap);
        frontend_.board(ac_hud_, 14.0);
        ac_hud_.clear_owned_restraints();
        prepare_airfield(*es_ap);
        vegetation_.prepare(pack_, *es_ap, vg_q);
        const int b1_ext = (f_b1 * 340) / 720;
        auto track_rwy_rcmd = [&] {
            const auto &fs = ac_hud_.jsb_state();
            const double rel_n = (fs.lat_deg - es_ap->rwy_lat_a) * mlat;
            const double rel_e = (fs.lon_deg - es_ap->rwy_lon_a) * mlon;
            const double xtrack = rel_e * std::cos(es_rad) - rel_n * std::sin(es_rad);
            const double aim_hdg = es_hdg - std::atan2(xtrack, 65.0) * RAD2DEG_D;
            const double hdg_err = std::remainder(aim_hdg - fs.heading_deg, 360.0);
            return std::clamp(hdg_err * 0.04 - fs.r_rps * 0.20, -0.18, 0.18);
        };
        auto stage_b1 = [&] {
            sim_time_ = std::max(sim_time_, 14.0);
            reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, 0.24f);
            ac_hud_.clear_owned_restraints();
            ac_hud_.systems().reset_to_running_default();
            ac_hud_.systems().set_ignition_circuit(true, true);
            ac_hud_.systems().set_ignition_circuit(false, true);
            ac_hud_.systems().set_flaps_immediate_deg(10.0);
            ac_hud_.systems().set_avionics_master(true);
            ac_hud_.systems().set_xpdr_mode(3);
            ac_hud_.systems().set_xpdr_vfr_7000();
            ac_hud_.systems().set_light_switch(1, true);
            ac_hud_.systems().set_light_switch(2, true);
            ac_hud_.systems().set_light_switch(3, true);
            ac_hud_.reset_flight(start_lat, start_lon, start_gnd + 0.15, es_hdg, 0.0, true);
            st.paused = false; st.parking_brake = false; st.view_mode = 1; st.chase_dist_m = 7.8f;
            st.throttle = 1.0; st.ap_master = false; st.wiper_mode = 0;
            st.look_yaw_deg = -16.0f; st.look_pitch_deg = -10.5f;
            // Pre-roll 18.0s on ES-0205 grass centerline so Beat 1 opens ~40 kt and lifts off cleanly mid-exterior!
            for (int r = 0; r < 1080; ++r) {
                step_physics_frame(track_rwy_rcmd(), 0.0, 1.0, 0.0);
                sim_time_ += kFrameDt;
            }
            sky_clouds_.reset_temporal_history();
        };
        auto step_b1 = [&](int f) {
            const auto &fs = ac_hud_.jsb_state();
            if (f == b1_ext) {
                st.view_mode = 0;
                st.ap_hdg_deg = std::fmod(es_hdg + 16.0, 360.0);
                st.ap_alt_ft = std::round((fs.alt_msl_m * 3.28084 + 450.0) / 100.0) * 100.0;
                st.ap_hdg_hold = true; st.ap_vs_hold = true; st.ap_vs_fpm = 550.0;
                st.ap_alt_arm = true;
                sky_clouds_.reset_temporal_history();
            }
            if (!st.ap_master && f >= b1_ext && !fs.on_ground && fs.ias_kt >= 56.0 && fs.agl_m >= 25.0) {
                st.ap_master = true;
            }
            if (f == 250 || (!fs.on_ground && fs.agl_m > 28.0)) ac_hud_.systems().set_flaps_target_deg(0.0);
            const double pcmd = (fs.ias_kt >= 42.0) ? (fs.agl_m > 85.0 ? 0.32 : 0.88) : 0.0;
            if (f < b1_ext) {
                const double rcmd = fs.on_ground ? track_rwy_rcmd() : 0.0;
                const double sm = smooth01(double(f) / std::max(1, b1_ext - 1));
                st.look_yaw_deg = static_cast<float>(std::lerp(-16.0, 28.0, sm));
                st.look_pitch_deg = static_cast<float>(std::lerp(-10.5, -8.0, sm));
                step_physics_frame(rcmd, pcmd, 1.0, 0.0);
            } else {
                const double sm = smooth01(double(f - b1_ext) / std::max(1, f_b1 - b1_ext - 1));
                st.look_yaw_deg = static_cast<float>(std::lerp(-18.0, -5.0, sm));
                st.look_pitch_deg = static_cast<float>(std::lerp(-12.5, -8.5, sm));
                step_physics_frame(0.0, fs.agl_m < 45.0 ? pcmd : 0.0, 0.96, 0.0);
            }
            if (is_scout) sim_time_ += kFrameDt;
        };
        settle_camera("Beat 1: P2002 Sierra ES-0205", stage_b1, step_b1, f_b1);
        const double b1_wx_t0 = sim_time_;
        stage_b1();
        for (int f = 0; f < f_b1 && !win_.should_close(); ++f) {
            win_.poll_events();
            step_b1(f);
            if (f == 0 || f == (f_b1 * 210) / 720 || f == (f_b1 * 540) / 720) {
                const auto &fs = ac_hud_.jsb_state();
                std::printf("[BEAT1-STATE] f=%d on_gnd=%d ias=%.1f agl=%.1f rpm=%.0f eng_rpm=%.0f avn=%d\n",
                            f, fs.on_ground ? 1 : 0, fs.ias_kt, fs.agl_m, fs.rpm, fs.engine_rpm,
                            ac_hud_.systems().is_avionics_bus_powered(1) ? 1 : 0);
            }
            if (is_scout) {
                if (f == (f_b1 * 210) / 720) save_scout("beat1_ext_takeoff.png");
                if (f == (f_b1 * 540) / 720) save_scout("beat1_cockpit_glass.png", cfg_.portrait_promo ? 62.0f : 54.0f);
            } else {
                save_sim_frame();
                push_audio(st.view_mode == 0);
            }
        }
        std::printf("[PROMO-WX-WINDOW] location=Beat1 ES-0205 source=%s start_sim_s=%.3f end_sim_s=%.3f frames=%d\n",
                    weather_source_label(reg_atmo_.model_source()), b1_wx_t0, sim_time_, f_b1);
    }

    // -------------------------------------------------------------------------
    // Beat 2 (12..23s): New 3D Trees, Real-Time Sun Shadows & Ground Flora
    // -------------------------------------------------------------------------
    {
        auto run_forest_shot = [&](const char *label, double lat, double lon, double hdg, double agl,
                                   const char *scout_png, bool record_it) {
            if (!pack_.find_region_at(lat, lon)) {
                std::fprintf(stderr, "[PROMO-037] Pack missing for %s\n", label);
                return;
            }
            sim_time_ = std::max(sim_time_, 45.0);
            tod_slot_ = 1; // Golden ~20 deg morning sun for long real-time tree shadows & leaf SSS
            reg_atmo_.set_slot(1.0f);
            warm_scene(lat, lon, agl, hdg, 450.0, true);
            const double alt0 = pack_.sample_elevation(lat, lon) + agl;
            const int n_f = f_b2;
            const int split = n_f / 2;
            auto stage_b2 = [&] {
                ac_hud_.systems().reset_to_running_default();
                ac_hud_.systems().set_ignition_circuit(true, true);
                ac_hud_.systems().set_ignition_circuit(false, true);
                ac_hud_.systems().set_flaps_immediate_deg(0.0);
                ac_hud_.reset_flight(lat, lon, alt0, hdg, 90.0, false);
                st.paused = false; st.view_mode = 1; st.chase_dist_m = 6.8f; st.ap_master = false;
                st.look_yaw_deg = -18.0f; st.look_pitch_deg = -12.0f;
                sky_clouds_.reset_temporal_history();
            };
            auto step_b2 = [&](int f) {
                const double u = double(f) / std::max(1, n_f - 1);
                if (f < split) {
                    const double sm = smooth01(double(f) / std::max(1, split - 1));
                    st.chase_dist_m = 6.8f;
                    st.look_yaw_deg = static_cast<float>(std::lerp(-18.0, 20.0, sm));
                    st.look_pitch_deg = static_cast<float>(std::lerp(-12.0, -9.0, sm));
                } else {
                    const double sm = smooth01(double(f - split) / std::max(1, n_f - split - 1));
                    st.chase_dist_m = static_cast<float>(std::lerp(6.8, 5.8, sm));
                    st.look_yaw_deg = static_cast<float>(std::lerp(20.0, -24.0, sm));
                    st.look_pitch_deg = static_cast<float>(std::lerp(-9.0, -10.5, sm));
                }
                const double rcmd = -0.18 * std::sin(2.0 * PI_D * u);
                step_physics_frame(rcmd, 0.0, 0.80, 0.0);
                if (is_scout) sim_time_ += kFrameDt;
            };
            settle_camera(label, stage_b2, step_b2, n_f);
            const double b2_wx_t0 = sim_time_;
            stage_b2();
            const int frames_run = record_it ? n_f : 90;
            for (int f = 0; f < frames_run && !win_.should_close(); ++f) {
                win_.poll_events();
                step_b2(f);
                if (is_scout) {
                    if (f == 45 && scout_png) save_scout(scout_png);
                } else if (record_it) {
                    save_sim_frame();
                    push_audio(false);
                }
            }
            if (record_it) {
                std::printf("[PROMO-WX-WINDOW] location=%s source=%s start_sim_s=%.3f end_sim_s=%.3f frames=%d\n",
                            label, weather_source_label(reg_atmo_.model_source()), b2_wx_t0, sim_time_, n_f);
            }
        };
        if (is_scout) {
            run_forest_shot("Scout 2C Demanda Low", 42.34200, -2.91600, 355.0, 32.0, "beat2c_demanda_trees.png", false);
        } else {
            run_forest_shot("Beat 2: Sierra de la Demanda 3D Forest", 42.34200, -2.91600, 355.0, 32.0, nullptr, true);
        }
        tod_slot_ = -1;
        reg_atmo_.set_slot(-1.0f);
    }

    // -------------------------------------------------------------------------
    // Beat 3 (23..35s): Volumetric Rain Shafts & Sun Shafts (Labeled Manual QA Cell)
    // -------------------------------------------------------------------------
    {
        const double b3_lat = 42.3100, b3_lon = 0.2050, b3_hdg = 304.0, b3_agl = 360.0;
        sim_time_ = 9950.0; // ~18:35 UTC: ~16 deg golden low sun (~280 deg) 24 deg left -> vivid rays + dark shafts
        tod_slot_ = -1;
        reg_atmo_.set_slot(-1.0f);
        reg_atmo_.set_manual_weather_override(true);
        // Clear valley air outside compact R1 convective rain columns so sun shafts & dark rain curtains contrast starkly!
        reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
        wx_advance_ = 0.42f;
        WeatherInitialCondition ic{};
        ic.active = true;
        ic.cloud_cov = 0.16f;
        ic.cloud_base_m = 1650.0f;
        ic.cloud_thick_m = 1900.0f;
        ic.wind_dir_from_deg = 275.0f;
        ic.wind_speed_mps = 8.5f;
        ic.precip_mm_hr = 0.0f;
        auto add_cell = [&](float dist_m, float brg_deg, float rad_m, float rain, float cld_f, bool rel) {
            const float rad = brg_deg * DEG2RAD_F;
            ic.cells.push_back(WeatherCellSeed{dist_m * std::sin(rad), dist_m * std::cos(rad),
                                               rad_m, rain, cld_f, 5.5f, rel});
        };
        add_cell(2900.0f, 307.0f, 800.0f, 95.0f, 0.98f, true); // Towering dark pouring storm shaft on right-center
        reg_atmo_.set_initial_condition(ic);
        reg_atmo_.update_refinement_center(b3_lat, b3_lon);
        const auto sun3 = simulation_sun(simulation_date_time(sim_time_, -1), b3_lat, b3_lon, -1);
        reg_atmo_.update_field(sun3.direction, sim_time_, true, wx_advance_);
        for (int s = 0; s < 30; ++s) {
            sim_time_ += 0.5;
            reg_atmo_.update_field(sun3.direction, sim_time_, false, wx_advance_);
        }
        warm_scene(b3_lat, b3_lon, b3_agl, b3_hdg, 900.0, true);
        const double b3_alt = pack_.sample_elevation(b3_lat, b3_lon) + b3_agl;
        const int b3_ext = (f_b3 * 450) / 720;
        auto stage_b3 = [&] {
            ac_hud_.systems().reset_to_running_default();
            ac_hud_.systems().set_ignition_circuit(true, true);
            ac_hud_.systems().set_ignition_circuit(false, true);
            ac_hud_.systems().set_flaps_immediate_deg(0.0);
            ac_hud_.systems().set_light_switch(1, true);
            ac_hud_.systems().set_light_switch(2, true);
            ac_hud_.systems().set_light_switch(3, true);
            ac_hud_.reset_flight(b3_lat, b3_lon, b3_alt, b3_hdg, 96.0, false);
            st.paused = false; st.view_mode = 1; st.chase_dist_m = 8.4f; st.ap_master = false;
            st.look_yaw_deg = -12.0f; st.look_pitch_deg = -2.5f;
            sky_clouds_.reset_temporal_history();
        };
        auto step_b3 = [&](int f) {
            if (f == b3_ext) {
                st.view_mode = 0;
                sky_clouds_.reset_temporal_history();
            }
            if (f < b3_ext) {
                const double sm = smooth01(double(f) / std::max(1, b3_ext - 1));
                st.look_yaw_deg = static_cast<float>(std::lerp(-18.0, -5.0, sm));
                st.look_pitch_deg = static_cast<float>(std::lerp(-2.5, -0.5, sm));
                step_physics_frame(-0.18 * std::sin(PI_D * sm), 0.0, 0.80, 0.0);
            } else {
                const double sm = smooth01(double(f - b3_ext) / std::max(1, f_b3 - b3_ext - 1));
                st.look_yaw_deg = static_cast<float>(std::lerp(-12.0, 2.0, sm));
                st.look_pitch_deg = -2.0f;
                step_physics_frame(0.12 * std::sin(PI_D * sm), 0.0, 0.82, 0.0);
            }
            if (is_scout) sim_time_ += kFrameDt;
        };
        settle_camera("Beat 3: Volumetric Rain & Sun Shafts", stage_b3, step_b3, f_b3);
        const double b3_wx_t0 = sim_time_;
        stage_b3();
        for (int f = 0; f < f_b3 && !win_.should_close(); ++f) {
            win_.poll_events();
            step_b3(f);
            if (is_scout) {
                if (f == 90) save_scout("beat3_rain_sun_shafts_ext.png");
                if (f == b3_ext + 140) save_scout("beat3_canopy_rain_shafts.png", cfg_.portrait_promo ? 62.0f : 54.0f);
            } else {
                save_sim_frame();
                push_audio(st.view_mode == 0);
            }
        }
        std::printf("[PROMO-WX-WINDOW] location=Beat3 Mediano Manual QA storm cell source=%s start_sim_s=%.3f end_sim_s=%.3f frames=%d\n",
                    weather_source_label(reg_atmo_.model_source()), b3_wx_t0, sim_time_, f_b3);
    }

    // -------------------------------------------------------------------------
    // Beat 4 (35..45s, exact 10s = 600 frames): Ground Weather Timelapse (Dynamic Climate)
    // -------------------------------------------------------------------------
    {
        auto run_ground_timelapse = [&](const char *label, double g_lat, double g_lon, float g_hdg, float g_pitch,
                                        bool scout_only_snap, bool quick_horizon_check) {
            if (!pack_.find_region_at(g_lat, g_lon)) return;
            reset_dynamic_wx(0.0);
            reg_atmo_.set_solver_seed(0x1725u, true);
            reg_atmo_.configure_timelapse(0.0f);
            warm_scene(g_lat, g_lon, 35.0, g_hdg, 400.0, true);
            frontend_.open_airport(*es_ap);
            const double g_alt = pack_.sample_elevation(g_lat, g_lon) + 18.0;
            frontend_.set_demo_walk(g_lat, g_lon, g_alt, g_hdg, g_pitch, false);
            reg_atmo_.update_refinement_center(g_lat, g_lon);
            reset_dynamic_wx(0.0);
            reg_atmo_.configure_timelapse(95.0f);
            for (int w = 0; w < 65; ++w) {
                sim_time_ += 95.0;
                const auto sun_w = simulation_sun(simulation_date_time(sim_time_, -1), g_lat, g_lon, -1);
                reg_atmo_.update_field(sun_w.direction, sim_time_, false, 1.0f);
            }
            vegetation_.prepare_near(pack_, g_lat, g_lon, vg_q);
            sky_clouds_.reset_temporal_history();

            scenic_preparing_ = true;
            for (int w = 0; w < 24 && !win_.should_close(); ++w) {
                win_.poll_events();
                streamer_.flush_pending_sync(64, 0.18);
                capture_frame(0.0, false, 96, "", 58.0f, false);
            }
            scenic_preparing_ = false;
            for (int w = 0; w < 6 && !win_.should_close(); ++w) {
                win_.poll_events();
                capture_frame(0.0, false, 96, "", 58.0f, false);
            }

            static constexpr double kTlStepS = 7.15; // ~15:10 UTC -> ~19:04 UTC (~3.9h convection to warm golden clouds)
            reg_atmo_.configure_timelapse(static_cast<float>(kTlStepS));
            promo_max_advect_dt_ = 8.0f;
            promo_sway_time_ = 0.0;
            char utc_start[40]{}, utc_end[40]{};
            simulation_date_time(sim_time_, -1).format_utc(utc_start, sizeof(utc_start));
            const double tl_t0 = sim_time_;
            float peak_rain_mmh = 0.0f;
            float min_cov = 1.0f, max_cov = 0.0f;

            if (quick_horizon_check) {
                update_environment(true);
                save_scout("beat4b_es0205_morning.png", 58.0f);
                sim_time_ = 10450.0;
                update_environment(true);
                save_scout("beat4b_es0205_evening.png", 58.0f);
            } else {
                for (int f = 0; f < f_b4 && !win_.should_close(); ++f) {
                    win_.poll_events();
                    if (f > 0) {
                        sim_time_ += kTlStepS;
                        promo_sway_time_ += 2.5 * kFrameDt;
                    }
                    update_environment(true);
                    sky_clouds_.reset_temporal_history();
                    if (scout_only_snap) {
                        streamer_.flush_pending_sync(24, 0.08);
                        if (f == 0) save_scout("beat4_tl_000_morning.png", 58.0f);
                        else if (f == 210) save_scout("beat4_tl_210_midday.png", 58.0f);
                        else if (f == 420) save_scout("beat4_tl_420_afternoon.png", 58.0f);
                        else if (f == f_b4 - 1) save_scout("beat4_tl_599_evening.png", 58.0f);
                        else if (f % 30 == 0) capture_frame(0.0, false, 96, "", 58.0f, false);
                    } else {
                        streamer_.flush_pending_sync(20, 0.04);
                        render_one_frame(false, 96, next_frame_path(), 58.0f, false, false);
                        AudioState ground_snd{};
                        ground_snd.paused = false;
                        ground_snd.walking = true;
                        ground_snd.in_cockpit = false;
                        ground_snd.on_ground = true;
                        ground_snd.master_volume = 0.55f;
                        const auto air_g = reg_atmo_.sample_published_at(g_lat, g_lon, g_alt);
                        ground_snd.wind_speed_mps = air_g ? static_cast<float>(std::hypot(air_g->wind_east_mps, air_g->wind_north_mps)) : 4.5f;
                        ground_snd.precip_mm_hr = air_g ? air_g->precipitation_mm_hr : 0.0f;
                        audio_timeline.push_back(ground_snd);
                    }
                    const auto &mp = reg_atmo_.map_grid();
                    min_cov = std::min(min_cov, mp.mean_cloud);
                    max_cov = std::max(max_cov, mp.mean_cloud);
                    peak_rain_mmh = std::max(peak_rain_mmh, mp.max_precip_mm_hr);
                }
            }
            simulation_date_time(sim_time_, -1).format_utc(utc_end, sizeof(utc_end));
            std::printf("[PROMO-TIMELAPSE] %s | source=%s | %s -> %s (sim_s %.0f -> %.0f, %.2fs/frame x %d) | cloud %.0f%%..%.0f%% | peak_rain=%.1f mm/h\n",
                        label, weather_source_label(reg_atmo_.model_source()),
                        utc_start, utc_end, tl_t0, sim_time_, kTlStepS, f_b4,
                        min_cov * 100.0f, max_cov * 100.0f, peak_rain_mmh);
            std::fflush(stdout);
            reg_atmo_.configure_timelapse(0.0f);
            promo_max_advect_dt_ = 2.0f;
            promo_sway_time_ = -1.0;
            frontend_.board(ac_hud_, 16.0);
            ac_hud_.clear_owned_restraints();
        };
        run_ground_timelapse("Beat 4 Sobrarbe Valley Mediano", 42.3118, 0.1844, 302.0f, 20.0f, is_scout, false);
    }

    // -------------------------------------------------------------------------
    // Beat 5 (45..60s): P2002 Sierra Golden-Hour Finale — 450% Ultra Vista
    // -------------------------------------------------------------------------
    {
        auto run_finale_shot = [&](const char *label, double lat, double lon, double hdg, double agl,
                                   double sun_t, const char *scout_png, bool record_it) {
            if (!pack_.find_region_at(lat, lon)) return;
            warm_scene(lat, lon, agl, hdg, 900.0, true);
            reg_atmo_.set_solver_seed(0x1725u, false);
            reset_dynamic_wx(sun_t);
            const double alt0 = pack_.sample_elevation(lat, lon) + agl;
            auto stage_b5 = [&] {
                ac_hud_.systems().reset_to_running_default();
                ac_hud_.systems().set_ignition_circuit(true, true);
                ac_hud_.systems().set_ignition_circuit(false, true);
                ac_hud_.systems().set_flaps_immediate_deg(0.0);
                ac_hud_.systems().set_light_switch(2, true);
                ac_hud_.systems().set_light_switch(3, true);
                ac_hud_.reset_flight(lat, lon, alt0, hdg, 94.0, false);
                st.paused = false; st.view_mode = 1; st.chase_dist_m = 8.4f; st.ap_master = false;
                st.look_yaw_deg = 32.0f; st.look_pitch_deg = -11.0f;
                sky_clouds_.reset_temporal_history();
            };
            auto step_b5 = [&](int f) {
                const double u = double(f) / std::max(1, f_b5 - 1);
                const double sm = smooth01(u);
                st.look_yaw_deg = static_cast<float>(std::lerp(32.0, -28.0, sm));
                st.look_pitch_deg = static_cast<float>(std::lerp(-17.5, -21.0, sm));
                const double roll_c = -0.30 * std::sin(2.0 * PI_D * u);
                step_physics_frame(roll_c, 0.01, 0.86, 0.0);
                if (is_scout) sim_time_ += kFrameDt;
            };
            settle_camera(label, stage_b5, step_b5, f_b5);
            const double b5_wx_t0 = sim_time_;
            stage_b5();
            const int frames_run = record_it ? f_b5 : 80;
            for (int f = 0; f < frames_run && !win_.should_close(); ++f) {
                win_.poll_events();
                step_b5(f);
                if (is_scout) {
                    if (f == 60 && scout_png) save_scout(scout_png);
                } else if (record_it) {
                    save_sim_frame();
                    push_audio(false);
                }
            }
            if (record_it) {
                std::printf("[PROMO-WX-WINDOW] location=%s source=%s start_sim_s=%.3f end_sim_s=%.3f frames=%d\n",
                            label, weather_source_label(reg_atmo_.model_source()), b5_wx_t0, sim_time_, f_b5);
            }
        };
        if (is_scout) {
            run_finale_shot("Scout 5E High Pyrenees Benasque", 42.5850, 0.4950, 322.0, 460.0, 10420.0, "beat5e_pyrenees_finale.png", false);
        } else {
            run_finale_shot("Beat 5: High Pyrenees Golden Finale", 42.5850, 0.4950, 322.0, 460.0, 10420.0, nullptr, true);
        }
    }
} else if (cfg_.promo_clip == "northern_spain_10") {
    enum class ShotKind { CliffBank, WaterWaves, PrefetchScan, ApTurnWeather, StripLanding, CoastalBank };
    struct Shot037 {
        const char *name;
        double lat, lon, heading, agl, ias_kt;
        float chase_dist, yaw0, yaw1, pitch0, pitch1, wx0, wx1;
        bool cockpit;
        ShotKind kind;
        int frames;
    };
    static constexpr Shot037 kShotsNSpain[] = {
        {"Santander — Cantabria",         43.46917, -3.76621, 245.0, 360.0,  90.0,  9.6f,  24.0f, -20.0f, -14.0f, -20.0f, 0.28f, 0.34f, false, ShotKind::CoastalBank,  600},
        {"San Sebastian — Basque Coast",  43.32100, -1.98500, 260.0, 390.0,  90.0,  9.8f, -22.0f,  18.0f, -15.0f, -19.0f, 0.30f, 0.36f, false, ShotKind::CoastalBank,  600},
        {"Picos de Europa — Covadonga",   43.26500, -4.96000, 140.0, 420.0,  92.0,  9.4f,  24.0f, -22.0f, -13.0f, -18.0f, 0.32f, 0.38f, false, ShotKind::CliffBank,    600},
        {"Rias Baixas — Galicia",         42.24000, -8.72000, 310.0, 340.0,  90.0, 10.5f, -12.0f,  12.0f,  -7.0f,  -9.0f, 0.42f, 0.88f, true,  ShotKind::WaterWaves,   600},
        {"Segovia — Castilla y Leon",     40.94800, -4.11800,  45.0, 400.0,  92.0,  9.8f,  22.0f, -18.0f, -14.0f, -19.0f, 0.28f, 0.32f, false, ShotKind::CoastalBank,  600},
    };
    const Shot037 *shots = kShotsNSpain;
    const size_t n_shots = std::size(kShotsNSpain);
    const AirportInfo *es_ap = pack_.find_airport("LESU");
    if (!es_ap) es_ap = pack_.find_airport("ES-0205");
    // Preserve July 2026 simulation clock & emergent Dynamic climate across every beat.
    cfg_.season_override = -1; tod_slot_ = -1; wx_advance_ = 0.28f;
    reg_atmo_.set_manual_weather_override(false);
    reg_atmo_.set_season(-1);
    reg_atmo_.set_slot(-1.0f);
    show_diagnostics_ = false;
    auto &st = ac_hud_.state();
    for (size_t si = 0; si < n_shots; ++si) {
        Shot037 shot = shots[si];
        if (cfg_.promo_seconds > 0) {
            const int start = (si * cfg_.promo_seconds * kVideoFps) / n_shots;
            const int end = ((si + 1) * cfg_.promo_seconds * kVideoFps) / n_shots;
            shot.frames = end - start;
        }
        double shot_lat = shot.lat, shot_lon = shot.lon, shot_hdg = shot.heading;
        double rwy_elev_a = 0.0, rwy_elev_b = 0.0, rwy_len_m = 600.0;
        if (shot.kind == ShotKind::StripLanding && es_ap) {
            const double dn = (es_ap->rwy_lat_b - es_ap->rwy_lat_a) * 111132.0;
            const double de = (es_ap->rwy_lon_b - es_ap->rwy_lon_a) * 111320.0 * std::cos(es_ap->lat * DEG2RAD_D);
            shot_hdg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
            rwy_len_m = std::max(300.0, std::hypot(de, dn));
            rwy_elev_a = es_ap->rwy_elev_a;
            rwy_elev_b = es_ap->rwy_elev_b;
            double mlat = 111132.0, mlon = 82000.0;
            nspain::meters_per_degree(es_ap->rwy_lat_a, mlat, mlon);
            shot_lat = es_ap->rwy_lat_a + std::cos(shot_hdg * DEG2RAD_D) * 35.0 / mlat;
            shot_lon = es_ap->rwy_lon_a + std::sin(shot_hdg * DEG2RAD_D) * 35.0 / mlon;
        }
        if (!pack_.find_region_at(shot_lat, shot_lon)) {
            std::fprintf(stderr, "[PROMO-037] No installed pack for %s (%.4f, %.4f)\n",
                         shot.name, shot_lat, shot_lon);
            return 1;
        }
        profiler_.set_scene(std::string(shot.name) + " warmup");
        warm_scene(shot_lat, shot_lon, shot.agl, shot_hdg, 450.0, true);
        if (shot.kind == ShotKind::StripLanding && es_ap) {
            prepare_airfield(*es_ap);
        }
        const double altitude = (shot.kind == ShotKind::StripLanding && es_ap)
            ? (rwy_elev_a + shot.agl)
            : (pack_.sample_elevation(shot_lat, shot_lon) + shot.agl);
        auto smooth01 = [](double t) {
            t = std::clamp(t, 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        };
        bool touched_down = false;
        auto stage_shot = [&] {
            touched_down = false;
            wx_advance_ = shot.wx0;
            reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
            ac_hud_.systems().reset_to_running_default();
            st.wiper_mode = 0;
            st.parking_brake = false;
            ac_hud_.reset_flight(shot_lat, shot_lon, altitude, shot_hdg, shot.ias_kt, false);
            st.paused = false;
            st.view_mode = shot.cockpit ? 0 : 1;
            st.chase_dist_m = shot.chase_dist;
            st.look_pitch_deg = shot.pitch0;
            st.look_yaw_deg = shot.yaw0;
            if (shot.kind == ShotKind::ApTurnWeather || shot.kind == ShotKind::PrefetchScan) {
                ac_hud_.systems().set_avionics_master(true);
                st.ap_hdg_deg = shot_hdg;
                st.ap_alt_ft = std::round((altitude * 3.28084 + (shot.kind == ShotKind::PrefetchScan ? 80.0 : 250.0)) / 100.0) * 100.0;
                st.ap_hdg_hold = true;
                st.ap_vs_hold = true;
                st.ap_vs_fpm = (shot.kind == ShotKind::PrefetchScan) ? 150.0 : 350.0;
                st.ap_alt_arm = true;
                st.ap_alt_hold = false;
                st.ap_master = true;
            } else {
                st.ap_master = false;
            }
            if (shot.kind == ShotKind::StripLanding) {
                ac_hud_.systems().set_flaps_immediate_deg(20.0);
                ac_hud_.systems().set_light_switch(1, true);
                st.throttle = 0.14;
            }
            sky_clouds_.reset_temporal_history();
        };
        auto advance_shot = [&](int f, bool /*live_env*/) {
            const float u = f / float(std::max(1, shot.frames - 1));
            const float sm = static_cast<float>(smooth01(u));
            wx_advance_ = std::lerp(shot.wx0, shot.wx1, sm);
            double roll_c = 0.0, pitch_c = 0.02, thr = 0.58, brk = 0.0;
            if (shot.kind == ShotKind::CliffBank) {
                roll_c = -0.34 * std::sin(2.0 * PI_D * u);
                pitch_c = 0.03;
                thr = 0.64;
                st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
                st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
            } else if (shot.kind == ShotKind::CoastalBank) {
                roll_c = (si % 2 == 0 ? -0.26 : 0.24) * std::sin(PI_D * u);
                pitch_c = 0.04;
                thr = 0.62;
                st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
                st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
            } else if (shot.kind == ShotKind::WaterWaves) {
                roll_c = 0.20 * std::sin(PI_D * u);
                pitch_c = 0.01;
                thr = 0.60;
                st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
                st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
            } else if (shot.kind == ShotKind::PrefetchScan) {
                thr = 0.78;
                if (f == shot.frames / 4) {
                    st.ap_hdg_deg = std::fmod(shot_hdg + 28.0, 360.0);
                }
                if (ac_hud_.last_air().precipitation_mm_hr > 0.05f) {
                    st.wiper_mode = 3;
                }
                if (u < 0.34f) {
                    const float p = static_cast<float>(smooth01(u / 0.34));
                    st.look_yaw_deg = std::lerp(-6.0f, 4.0f, p);
                    st.look_pitch_deg = std::lerp(-20.0f, -22.0f, p);
                } else if (u < 0.54f) {
                    const float p = static_cast<float>(smooth01((u - 0.34) / 0.20));
                    st.look_yaw_deg = std::lerp(4.0f, -2.0f, p);
                    st.look_pitch_deg = std::lerp(-22.0f, -6.0f, p);
                } else {
                    const float p = static_cast<float>(smooth01((u - 0.54) / 0.46));
                    st.look_yaw_deg = std::lerp(-2.0f, 12.0f, p);
                    st.look_pitch_deg = std::lerp(-6.0f, -7.5f, p);
                }
            } else if (shot.kind == ShotKind::ApTurnWeather) {
                thr = st.ap_alt_hold ? 0.66 : 0.78;
                if (f == shot.frames / 6) {
                    st.ap_hdg_deg = std::fmod(shot_hdg + 36.0, 360.0);
                }
                if (ac_hud_.last_air().precipitation_mm_hr > 0.05f) {
                    st.wiper_mode = 3;
                }
                st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
                st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
            } else if (shot.kind == ShotKind::StripLanding && es_ap) {
                const auto &fs = ac_hud_.jsb_state();
                if (fs.on_ground) touched_down = true;
                const double rwy_rad = shot_hdg * DEG2RAD_D;
                const double rel_n = (fs.lat_deg - es_ap->rwy_lat_a) * 111132.0;
                const double rel_e = (fs.lon_deg - es_ap->rwy_lon_a) * 111320.0 * std::cos(es_ap->rwy_lat_a * DEG2RAD_D);
                const double along = rel_e * std::sin(rwy_rad) + rel_n * std::cos(rwy_rad);
                const double hdg_err = std::remainder(shot_hdg - fs.heading_deg, 360.0);
                if (!touched_down) {
                    const double rwy_frac = std::clamp(along / rwy_len_m, 0.0, 1.0);
                    const double rwy_msl = rwy_elev_a * (1.0 - rwy_frac) + rwy_elev_b * rwy_frac + 0.35;
                    const double h_rwy = fs.alt_msl_m - rwy_msl;
                    thr = (h_rwy < 5.0) ? 0.0 : 0.12;
                    const double tgt_vsi = (h_rwy < 4.5) ? -0.60 : -2.20;
                    pitch_c = std::clamp((tgt_vsi - fs.vsi_mps) * 0.14, -0.30, 0.45);
                    roll_c = std::clamp(hdg_err * 0.03, -0.22, 0.22);
                } else {
                    thr = 0.0;
                    brk = (fs.ground_speed_mps > 5.0) ? 0.60 : 0.95;
                    pitch_c = 0.05;
                    roll_c = std::clamp(hdg_err * 0.05, -0.25, 0.25);
                }
                st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
                st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
            }
            step_physics_frame(roll_c, pitch_c, thr, brk);
        };
        stage_shot();
        scenic_preparing_ = true;
        const int rehearse_step = std::max(1, shot.frames / 8);
        for (int f = 0; f < shot.frames && !win_.should_close(); f += rehearse_step) {
            win_.poll_events();
            advance_shot(f, false);
            streamer_.flush_pending_sync(64, 0.18);
            capture_frame(rehearse_step * kFrameDt, false, 96);
        }
        stage_shot();
        streamer_.flush_pending_sync(96, 0.25);
        int quiet_frames = 0;
        StreamStats stream = streamer_.stats();
        constexpr int fade_frames = 22;
        constexpr int max_settle_frames = 56;
        for (int f = 0; f < max_settle_frames && !win_.should_close(); ++f) {
            win_.poll_events();
            streamer_.flush_pending_sync(48, 0.10);
            capture_frame(kFrameDt, false, 96);
            const StreamStats current = streamer_.stats();
            if (current.total_uploads == stream.total_uploads)
                ++quiet_frames;
            else
                quiet_frames = 0;
            stream = current;
            if (quiet_frames >= fade_frames && terrain_.last_stats().max_active_lod >= 8) break;
        }
        scenic_preparing_ = false;
        for (int f = 0; f < 6 && !win_.should_close(); ++f) {
            win_.poll_events();
            capture_frame(kFrameDt, false, 96);
        }
        std::printf("[PROMO-037] %s | resident=%d queued=%d quiet=%d/%d lod=%d\n",
                    shot.name, stream.resident_pages, stream.queued_jobs, quiet_frames,
                    fade_frames, terrain_.last_stats().max_active_lod);
        std::fflush(stdout);
        profiler_.set_scene(shot.name);
        const double capture_start_sim_s = sim_time_;
        for (int f = 0; f < shot.frames && !win_.should_close(); ++f) {
            win_.poll_events();
            advance_shot(f, true);
            const bool inside = shot.cockpit;
            const int shot_view = inside ? 0 : 1;
            if (st.view_mode != shot_view) {
                st.view_mode = shot_view;
                sky_clouds_.reset_temporal_history();
            }
            save_sim_frame();
            push_audio(inside);
        }
        std::printf("[PROMO-WX-WINDOW] location=%s source=%s start_sim_s=%.3f end_sim_s=%.3f frames=%d\n",
                    shot.name, weather_source_label(reg_atmo_.model_source()),
                    capture_start_sim_s, sim_time_, shot.frames);
        std::printf("[PROMO-037] %s | %s used=%d | total=%d frames\n",
                    shot.name, pack_.online_provider_name(), pack_.online_tiles_used(), video_frame);
    }
} else if (cfg_.promo_clip == "galicia_coast") {
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.04f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    const double lat0 = 43.3860, lon0 = -8.4060; // A Coruna Peninsula, Tower of Hercules & Coast
    warm_scene(lat0, lon0, 260.0, 158.0, 900.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().tune_nav_standby(1, 116.40); ac_hud_.systems().swap_nav(1); // STG Santiago VOR
    ac_hud_.systems().set_nav_obs_deg(1, 158);
    ac_hud_.reset_flight(lat0, lon0, pack_.sample_elevation(lat0, lon0) + 260.0, 158.0, 98.0, false);
    auto &st = ac_hud_.state();
    st.paused = false; st.view_mode = 0; st.throttle = 0.78; st.mixture = 0.90;
    st.ap_master = true; st.ap_hdg_hold = true; st.ap_alt_hold = true;
    st.ap_hdg_deg = 158.0; st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084) / 100.0) * 100.0;
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f >= 60 && f <= 210) {
            const double t = (f - 60) / 150.0;
            st.ap_hdg_deg = std::lerp(158.0, 134.0, t * t * (3.0 - 2.0 * t));
        }
        if (f == 240) { st.view_mode = 1; st.chase_dist_m = 12.5f; sky_clouds_.reset_temporal_history(); }
        if (st.view_mode == 0) {
            const double t = f / 239.0;
            st.look_yaw_deg = static_cast<float>(9.0 * std::sin(PI_D * t));
            st.look_pitch_deg = static_cast<float>(std::lerp(-11.5, -7.5, t * t * (3.0 - 2.0 * t)));
        } else {
            const double u = (f - 240) / 359.0;
            const double sm = u * u * (3.0 - 2.0 * u);
            st.look_yaw_deg = static_cast<float>(std::lerp(-42.0, 50.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-11.0, -5.0, sm));
        }
        step_physics_frame(0.0, 0.0, 0.78, 0.0);
        save_sim_frame(false);
        push_audio(st.view_mode == 0);
    }
} else if (cfg_.promo_clip == "picos_weather") {
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.78f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
    const double lat0 = 43.2260, lon0 = -4.8420; // Picos de Europa Limestone Crags & Valley
    sim_time_ += 45.0;
    warm_scene(lat0, lon0, 420.0, 28.0, 900.0);
    reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_pitot_heat_switch(true);
    ac_hud_.systems().set_light_switch(1, true);
    ac_hud_.systems().tune_nav_standby(1, 112.50); ac_hud_.systems().swap_nav(1); // ASN Asturias VOR
    ac_hud_.reset_flight(lat0, lon0, pack_.sample_elevation(lat0, lon0) + 420.0, 28.0, 96.0, false);
    auto &st = ac_hud_.state();
    st.paused = false; st.view_mode = 0; st.throttle = 0.82; st.mixture = 0.85;
    st.ap_master = true; st.ap_hdg_hold = true; st.ap_alt_hold = true;
    st.ap_hdg_deg = 28.0; st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084) / 100.0) * 100.0;
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f >= 120 && f <= 260) {
            const double t = (f - 120) / 140.0;
            st.ap_hdg_deg = std::lerp(28.0, 8.0, t * t * (3.0 - 2.0 * t));
        }
        if (f == 420) { st.view_mode = 1; st.chase_dist_m = 13.5f; sky_clouds_.reset_temporal_history(); }
        if (st.view_mode == 0) {
            st.look_yaw_deg = static_cast<float>(7.5 * std::sin(2.0 * PI_D * f / 420.0));
            st.look_pitch_deg = -6.0f;
        } else {
            const double u = (f - 420) / 179.0;
            const double sm = u * u * (3.0 - 2.0 * u);
            st.look_yaw_deg = static_cast<float>(std::lerp(-30.0, 44.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-11.0, -5.5, sm));
        }
        step_physics_frame(0.0, 0.0, 0.82, 0.0);
        save_sim_frame(false);
        push_audio(st.view_mode == 0);
    }
} else if (cfg_.promo_clip == "basque_takeoff") {
    const AirportInfo *lebb = pack_.find_airport("LEBB");
    if (!lebb) { std::fprintf(stderr, "[PROMO-CLIP] LEBB not found\n"); return 1; }
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.22f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    const double dn = (lebb->rwy_lat_b - lebb->rwy_lat_a) * 111132.0;
    const double de = (lebb->rwy_lon_b - lebb->rwy_lon_a) * 111320.0 * std::cos(lebb->lat * DEG2RAD_D);
    const double rwy_hdg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
    warm_scene(lebb->rwy_lat_a, lebb->rwy_lon_a, 80.0, rwy_hdg, 1600.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_light_switch(1, true);
    ac_hud_.systems().set_flaps_immediate_deg(10.0);
    ac_hud_.systems().tune_nav_standby(1, 115.90); ac_hud_.systems().swap_nav(1); // BLB Bilbao VOR
    auto &st = ac_hud_.state();
    st.parking_brake = false;
    ac_hud_.reset_flight(lebb->rwy_lat_a, lebb->rwy_lon_a, pack_.sample_elevation(lebb->rwy_lat_a, lebb->rwy_lon_a) + 1.5, rwy_hdg, 46.0, true);
    st.paused = false; st.parking_brake = false; st.view_mode = 0; st.throttle = 1.0; st.mixture = 1.0;
    for (int f = 0; f < 720 && !win_.should_close(); ++f) {
        win_.poll_events();
        const auto &fs = ac_hud_.jsb_state();
        double pitch_c = 0.0, roll_c = 0.0, thr = 1.0;
        if (fs.on_ground) {
            thr = 1.0;
            if (fs.ias_kt >= 55.0) pitch_c = 0.46;
        } else {
            if (fs.agl_m > 90.0) ac_hud_.systems().set_flaps_target_deg(0.0);
            if (f < 500) {
                pitch_c = (fs.ias_kt < 74.0) ? 0.36 : 0.46;
                thr = 0.96;
            } else {
                if (!st.ap_master) {
                    st.ap_master = true; st.ap_hdg_hold = true; st.ap_nav_hold = false;
                    st.ap_hdg_deg = std::fmod(rwy_hdg + 26.0, 360.0);
                    st.ap_vs_hold = true; st.ap_alt_hold = false; st.ap_vs_fpm = 500.0;
                    st.ap_alt_arm = true; st.ap_alt_ft = std::round((st.ind_alt_ft + 400.0) / 100.0) * 100.0;
                }
                thr = 0.90;
            }
        }
        if (f == 280) { st.view_mode = 1; st.chase_dist_m = 13.0f; sky_clouds_.reset_temporal_history(); }
        if (f == 500) { st.view_mode = 0; sky_clouds_.reset_temporal_history(); }
        if (st.view_mode == 0) {
            if (f >= 500) {
                const double u = (f - 500) / 219.0;
                const double sm = u * u * (3.0 - 2.0 * u);
                st.look_yaw_deg = static_cast<float>(std::lerp(-2.0, -11.0, sm));
                st.look_pitch_deg = static_cast<float>(std::lerp(-8.0, -14.0, sm));
            } else {
                st.look_yaw_deg = 0.0f;
                st.look_pitch_deg = -7.0f;
            }
        } else {
            const double u = (f - 280) / 219.0;
            const double sm = u * u * (3.0 - 2.0 * u);
            st.look_yaw_deg = static_cast<float>(std::lerp(-36.0, 44.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-11.0, -7.0, sm));
        }
        step_physics_frame(roll_c, pitch_c, thr, 0.0);
        save_sim_frame(false);
        push_audio(st.view_mode == 0);
    }
} else if (cfg_.promo_clip == "castilla_autopilot") {
    cfg_.season_override = 3; tod_slot_ = 6; wx_advance_ = 0.05f;
    reg_atmo_.set_season(3); reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    // Part A: Castilla y Leon (Valladolid VOR 117.20 + real VS->ALT ARM capture live on 3D OLED!)
    const double lat_a = 41.6100, lon_a = -4.8700;
    warm_scene(lat_a, lon_a, 460.0, 345.0, 900.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().tune_nav_standby(1, 117.20); ac_hud_.systems().swap_nav(1); // VLL VOR
    ac_hud_.systems().set_nav_obs_deg(1, 10);
    ac_hud_.reset_flight(lat_a, lon_a, pack_.sample_elevation(lat_a, lon_a) + 460.0, 345.0, 98.0, false);
    auto &st = ac_hud_.state();
    st.paused = false; st.view_mode = 0; st.throttle = 0.88; st.mixture = 0.85;
    st.ap_master = true; st.ap_nav_hold = true; st.ap_hdg_hold = false; st.ap_nav_source = 1; // VOR1!
    st.ap_vs_hold = true; st.ap_alt_hold = false; st.ap_vs_fpm = 600.0;
    st.ap_alt_arm = true;
    st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084 + 210.0) / 100.0) * 100.0;
    for (int f = 0; f < 420 && !win_.should_close(); ++f) {
        win_.poll_events();
        const double u = f / 419.0;
        const double sm = u * u * (3.0 - 2.0 * u);
        st.look_yaw_deg = static_cast<float>(std::lerp(-14.0, -4.0, sm));
        st.look_pitch_deg = static_cast<float>(std::lerp(-14.0, -7.0, sm));
        step_physics_frame(0.0, 0.0, st.ap_alt_hold ? 0.74 : 0.90, 0.0);
        save_sim_frame(false);
        push_audio(true);
    }
    // Part B: Southern Aragon / Teruel golden-hour chase flight (TER 112.70)
    const double lat_b = 40.4250, lon_b = -1.2100;
    warm_scene(lat_b, lon_b, 430.0, 255.0, 800.0);
    ac_hud_.systems().tune_nav_standby(1, 112.70); ac_hud_.systems().swap_nav(1);
    ac_hud_.reset_flight(lat_b, lon_b, pack_.sample_elevation(lat_b, lon_b) + 430.0, 255.0, 102.0, false);
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.ap_master = false;
    for (int f = 0; f < 300 && !win_.should_close(); ++f) {
        win_.poll_events();
        const double u = f / 299.0;
        const double sm = u * u * (3.0 - 2.0 * u);
        const double rcmd = -0.35 * std::cos(PI_D * u);
        st.look_yaw_deg = static_cast<float>(std::lerp(-44.0, 52.0, sm));
        st.look_pitch_deg = static_cast<float>(std::lerp(-10.0, -4.0, sm));
        step_physics_frame(rcmd, 0.02, 0.80, 0.0);
        save_sim_frame(false);
        push_audio(false);
    }
} else if (cfg_.promo_clip == "ownership_loop") {
    const AirportInfo *es = pack_.find_airport("ES-0205");
    const AirportInfo *leci = pack_.find_airport("LECI");
    if (!es || !leci) { std::fprintf(stderr, "[PROMO-CLIP] ES-0205/LECI missing\n"); return 1; }
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.16f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);

    // Beat 1 (0..180, 3.0s): Live 3D Walkaround around parked EC-VFR at Castejon de Sos
    transition_world(es->lat, es->lon);
    frontend_.open_airport(*es);
    const int vg_q = ac_hud_.graphics_settings().vegetation_detail == 0
        ? ((quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3))
        : std::clamp(ac_hud_.graphics_settings().vegetation_detail - 1, 0, 3);
    vegetation_.prepare(pack_, *es, vg_q);
    const auto spot = frontend_.parking_spot();
    double mlat = 111132.0, mlon = 82000.0;
    nspain::meters_per_degree(spot.lat, mlat, mlon);
    warm_scene(spot.lat, spot.lon, 25.0, spot.heading, 600.0);
    frontend_.open_airport(*es);
    vegetation_.prepare(pack_, *es, vg_q);
    for (int f = 0; f < 180 && !win_.should_close(); ++f) {
        win_.poll_events();
        const double u = f / 179.0;
        const double sm = u * u * (3.0 - 2.0 * u);
        const double ang = std::lerp(-1.35, 1.05, sm);
        const double rad = std::lerp(7.2, 4.8, sm);
        const double wl = spot.lat + std::cos(ang) * rad / mlat;
        const double wn = spot.lon + std::sin(ang) * rad / mlon;
        const double wa = pack_.sample_elevation(wl, wn) + 1.68;
        const float yaw = static_cast<float>(std::fmod(std::atan2((spot.lon - wn) * mlon, (spot.lat - wl) * mlat) * RAD2DEG_D + 360.0, 360.0));
        frontend_.set_demo_walk(wl, wn, wa, yaw, -8.0f, false);
        save_sim_frame(false);
        AudioState silent{}; silent.paused = false; silent.in_cockpit = false; silent.master_volume = 0.35f;
        silent.wind_speed_mps = 3.5f;
        audio_timeline.push_back(silent);
    }

    // Beat 2 (180..450, 4.5s): Cold-and-Dark Cockpit with Highlighted 3D Startup Sequence Buttons + Real Engine Catch!
    frontend_.board(ac_hud_, 14.0);
    ac_hud_.systems().reset_cold_and_dark();
    ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_OFF);
    auto &st = ac_hud_.state();
    st.paused = false; st.view_mode = 0; st.throttle = 0.0; st.mixture = 0.0; st.parking_brake = true;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 270 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f == 20) ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_BOTH);
        if (f == 40) ac_hud_.systems().set_master_battery(true);
        if (f == 60) ac_hud_.systems().set_master_alternator(true);
        if (f == 80) ac_hud_.systems().set_light_switch(0, true);
        if (f == 100) st.mixture = 1.0;
        if (f == 120) { ac_hud_.systems().actuate_primer(); ac_hud_.systems().actuate_primer(); }
        if (f == 136) st.throttle = 0.14;
        if (f >= 150 && f < 225) ac_hud_.systems().set_magnetos(4); // Crank starter for 1.25s (>0.85s req!)
        if (f == 225) {
            ac_hud_.systems().set_magnetos(3);
            ac_hud_.systems().set_avionics_master(true);
        }
        const double u = f / 269.0;
        const double sm = u * u * (3.0 - 2.0 * u);
        st.look_yaw_deg = static_cast<float>(std::lerp(14.0, -10.0, sm));
        st.look_pitch_deg = static_cast<float>(std::lerp(-20.0, -13.0, sm));
        step_physics_frame(0.0, 0.0, st.throttle, 1.0);
        save_sim_frame(false);
        push_audio(true);
    }

    // Beat 3 (450..690, 4.0s): Real JSBSim Takeoff & Climbout over Castejon de Sos
    const double dn1 = (es->rwy_lat_b - es->rwy_lat_a) * 111132.0;
    const double de1 = (es->rwy_lon_b - es->rwy_lon_a) * 111320.0 * std::cos(es->lat * DEG2RAD_D);
    const double es_hdg = std::fmod(std::atan2(de1, dn1) * RAD2DEG_D + 360.0, 360.0);
    warm_scene(es->rwy_lat_a, es->rwy_lon_a, 60.0, es_hdg, 900.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_flaps_immediate_deg(10.0);
    st.parking_brake = false;
    ac_hud_.reset_flight(es->rwy_lat_a, es->rwy_lon_a, pack_.sample_elevation(es->rwy_lat_a, es->rwy_lon_a) + 1.5, es_hdg, 55.0, true);
    st.paused = false; st.parking_brake = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.throttle = 1.0;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 240 && !win_.should_close(); ++f) {
        win_.poll_events();
        const auto &fs = ac_hud_.jsb_state();
        const double pcmd = (fs.ias_kt >= 55.0) ? 0.50 : 0.0;
        const double u = f / 239.0;
        st.look_yaw_deg = static_cast<float>(std::lerp(-28.0, 36.0, u * u * (3.0 - 2.0 * u)));
        st.look_pitch_deg = -9.0f;
        step_physics_frame(0.0, pcmd, 1.0, 0.0);
        save_sim_frame(false);
        push_audio(false);
    }

    // Beat 4 (690..1170, 8.0s): Real JSBSim Trimmed Approach, Closed-Loop VSI Flare, Rollout & Park at LECI
    const double dn2 = (leci->rwy_lat_b - leci->rwy_lat_a) * 111132.0;
    const double de2 = (leci->rwy_lon_b - leci->rwy_lon_a) * 111320.0 * std::cos(leci->lat * DEG2RAD_D);
    const double leci_hdg = std::fmod(std::atan2(de2, dn2) * RAD2DEG_D + 360.0, 360.0);
    nspain::meters_per_degree(leci->rwy_lat_a, mlat, mlon);
    const double app_lat = leci->rwy_lat_a - std::cos(leci_hdg * DEG2RAD_D) * 90.0 / mlat;
    const double app_lon = leci->rwy_lon_a - std::sin(leci_hdg * DEG2RAD_D) * 90.0 / mlon;
    warm_scene(app_lat, app_lon, 38.0, leci_hdg, 900.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_flaps_immediate_deg(0.0);
    st.parking_brake = false;
    ac_hud_.reset_flight(app_lat, app_lon, pack_.sample_elevation(app_lat, app_lon) + 38.0, leci_hdg, 80.0, false);
    ac_hud_.systems().set_flaps_target_deg(20.0);
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 12.0f; st.throttle = 0.14;
    bool touched_down = false;
    bool did_shutdown = false;
    for (int f = 0; f < 480 && !win_.should_close(); ++f) {
        win_.poll_events();
        const auto &fs = ac_hud_.jsb_state();
        double thr = 0.08, brk = 0.0, pcmd = 0.0, rcmd = 0.0;
        if (fs.on_ground) touched_down = true;
        if (!touched_down) {
            thr = (fs.agl_m < 9.0) ? 0.02 : 0.12;
            const double tgt_vsi = (fs.agl_m < 7.0) ? -0.8 : -2.6;
            pcmd = std::clamp((tgt_vsi - fs.vsi_mps) * 0.14, -0.35, 0.45);
            const double hdg_err = std::remainder(leci_hdg - fs.heading_deg, 360.0);
            rcmd = std::clamp(hdg_err * 0.03, -0.25, 0.25);
        } else {
            thr = 0.0;
            brk = (fs.ground_speed_mps > 2.5) ? 0.72 : 1.0;
            const double hdg_err = std::remainder(leci_hdg - fs.heading_deg, 360.0);
            rcmd = std::clamp(hdg_err * 0.06, -0.35, 0.35);
            if (fs.ground_speed_mps <= 1.5 && !did_shutdown && f > 240) {
                ac_hud_.quick_start_or_shutdown();
                did_shutdown = true;
            }
        }
        const double u = f / 479.0;
        st.look_yaw_deg = static_cast<float>(std::lerp(24.0, -34.0, u * u * (3.0 - 2.0 * u)));
        st.look_pitch_deg = -10.0f;
        step_physics_frame(rcmd, pcmd, thr, brk);
        save_sim_frame(false);
        push_audio(false);
    }
    frontend_.park(ac_hud_, *leci);
} else if (cfg_.promo_clip == "world_menu_ui") {
    // Live interactive 1920x1080 Main Menu & World Map UI with animated GPU streamlines across all 8 packs!
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.46f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
    struct KeyView { double lat, lon; float zoom; int page; const char *ap; };
    const KeyView keys[] = {
        {42.85, -8.35, 11.0f, 0, "LEST"}, // Galicia
        {43.30, -4.85, 15.0f, 0, "LEXJ"}, // Picos de Europa / Asturias
        {43.25, -2.55, 16.0f, 0, "LEBB"}, // Basque Country
        {41.90, -4.40, 12.0f, 0, "LEVD"}, // Castilla y Leon
        {42.52,  0.48, 22.0f, 0, "ES-0205"}, // Aragon Pyrenees home base
        {41.80,  2.15, 14.0f, 0, "LEBL"}, // Catalunya Coast
    };
    bool added_r1 = false, added_r2 = false, added_r3 = false;
    for (int f = 0; f < 720 && !win_.should_close(); ++f) {
        win_.poll_events();
        sim_time_ += kFrameDt;
        if (f < 420) {
            const double s = (f / 419.0) * 5.0;
            const int idx = std::min(4, static_cast<int>(s));
            const double u = s - idx;
            const double sm = u * u * (3.0 - 2.0 * u);
            const double lat = std::lerp(keys[idx].lat, keys[idx + 1].lat, sm);
            const double lon = std::lerp(keys[idx].lon, keys[idx + 1].lon, sm);
            const float zm = std::lerp(keys[idx].zoom, keys[idx + 1].zoom, static_cast<float>(sm));
            frontend_.set_demo_view(0, lat, lon, zm, keys[idx + (sm > 0.5 ? 1 : 0)].ap, true);
            if (f == 270 && !added_r1) { if (auto *a = pack_.find_airport("ES-0205")) frontend_.add_demo_route_airport(*a); added_r1 = true; }
            if (f == 325 && !added_r2) { if (auto *a = pack_.find_airport("LECI")) frontend_.add_demo_route_airport(*a); added_r2 = true; }
            if (f == 380 && !added_r3) { if (auto *a = pack_.find_airport("LEBL")) frontend_.add_demo_route_airport(*a); added_r3 = true; }
        } else if (f < 560) {
            frontend_.set_demo_view(1, 42.52, 0.48, 22.0f, "ES-0205", true); // Logbook & Maintenance
        } else if (f < 640) {
            frontend_.set_demo_view(2, 42.52, 0.48, 22.0f, "ES-0205", true); // Settings
        } else {
            frontend_.set_demo_view(4, 42.52, 0.48, 22.0f, "ES-0205", true); // Credits & Licenses
        }
        frontend_.draw_menu(ac_hud_, sky_clouds_, win_, false, tod_slot_, &reg_atmo_, sim_time_);
        char fp[512];
        std::snprintf(fp, sizeof(fp), "%s/frame_%05d.ppm", frames_dir.string().c_str(), video_frame++);
        PlatformWindow::save_framebuffer_png(fp, output_w_, output_h_);
        glFlush();
    }
} else if (cfg_.promo_clip == "engine_load_balancing") {
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.62f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    profiler_.set_overlay(true);
    show_diagnostics_ = true;
    promo_inspect_mode_ = PromoInspectMode::LoadBalancing;
    // Fly over dense Zaragoza urban core + Ebro bridges + clouds under F4 Ultra -> F2 Balanced -> F1 Low
    const double lat0 = 41.6380, lon0 = -0.9020;
    warm_scene(lat0, lon0, 260.0, 28.0, 1400.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.reset_flight(lat0, lon0, pack_.sample_elevation(lat0, lon0) + 260.0, 28.0, 108.0, false);
    auto &st = ac_hud_.state();
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.5f; st.throttle = 0.86; st.mixture = 0.88;
    st.ap_master = true; st.ap_hdg_hold = true; st.ap_alt_hold = true;
    st.ap_hdg_deg = 28.0; st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084) / 100.0) * 100.0;
    auto set_tier = [&](int tier) {
        GraphicsSettings gs = ac_hud_.graphics_settings();
        apply_graphics_profile(gs, tier);
        gs.fps_limit = 60;
        ac_hud_.set_graphics_settings(gs);
        quality_ = gs.quality_preset;
        sky_clouds_.reset_temporal_history();
    };
    set_tier(2); // F3 Ultra (Heavy 100% Native Zaragoza towers + clouds)
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f < 140) {
            promo_inspect_stage_ = "ULTRA F3 (100% NATIVE STRESS)";
        } else if (f == 140) {
            set_tier(1); // Switch to F2 High
            promo_inspect_stage_ = "HIGH F2 (DEDICATED GPU)";
        } else if (f < 360) {
            promo_inspect_stage_ = "HIGH F2 (DEDICATED GPU)";
        } else if (f == 360) {
            st.view_mode = 0;
            sky_clouds_.reset_temporal_history();
            promo_inspect_stage_ = "SCALED SCENE + 100% COCKPIT";
        } else if (f < 480) {
            promo_inspect_stage_ = "SCALED SCENE + 100% COCKPIT";
        } else if (f == 480) {
            set_tier(0); // Switch to F1 Balanced (FlightFrameBudget engages live!)
            promo_inspect_stage_ = "BALANCED F1 (ADAPTIVE 60 FPS)";
        } else {
            promo_inspect_stage_ = "BALANCED F1 (ADAPTIVE 60 FPS)";
        }
        if (f < 360) {
            const double u = f / 359.0;
            const double sm = u * u * (3.0 - 2.0 * u);
            st.look_yaw_deg = static_cast<float>(std::lerp(-36.0, 44.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-15.0, -7.0, sm));
        } else {
            const double u = (f - 360) / 239.0;
            const double sm = u * u * (3.0 - 2.0 * u);
            st.look_yaw_deg = static_cast<float>(std::lerp(-10.0, 10.0, sm));
            st.look_pitch_deg = -10.5f;
        }
        step_physics_frame(0.0, 0.0, 0.86, 0.0);
        save_sim_frame(true);
        push_audio(st.view_mode == 0);
    }
    promo_inspect_mode_ = PromoInspectMode::None;
    promo_inspect_stage_ = nullptr;
    profiler_.set_overlay(false);
} else if (cfg_.promo_clip == "engine_tile_loading") {
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.24f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::CIERZO_NW);
    profiler_.set_overlay(true);
    show_diagnostics_ = true;
    promo_inspect_mode_ = PromoInspectMode::TileStreaming;
    // Part A (0..260): Castejon Pyrenees PNOA -> Full CDLOD Quadtree LOD & Morph Wireframe inspection
    const double lat_a = 42.5313, lon_a = 0.4768;
    warm_scene(lat_a, lon_a, 340.0, 198.0, 1200.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.reset_flight(lat_a, lon_a, pack_.sample_elevation(lat_a, lon_a) + 340.0, 198.0, 115.0, false);
    auto &st = ac_hud_.state();
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 14.0f;
    for (int f = 0; f < 260 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f < 55) {
            promo_cdlod_debug_alpha_ = 0.0f;
            promo_inspect_stage_ = "PNOA ORTHO + BC7 STREAMING";
        } else if (f < 90) {
            promo_cdlod_debug_alpha_ = static_cast<float>(f - 55) / 35.0f * 0.90f;
            promo_inspect_stage_ = "CDLOD QUADTREE + GEOMORPH";
        } else {
            promo_cdlod_debug_alpha_ = 0.90f;
            promo_inspect_stage_ = "CDLOD QUADTREE + GEOMORPH";
        }
        const double u = f / 259.0;
        st.look_yaw_deg = static_cast<float>(std::lerp(-24.0, 28.0, u * u * (3.0 - 2.0 * u)));
        st.look_pitch_deg = -15.5f;
        step_physics_frame(0.0, 0.04, 0.90, 0.0);
        save_sim_frame(true);
        push_audio(false);
    }
    // Part B (260..600): 350-knot rapid terrain/city/traffic streaming into Zaragoza with quadtree radar & split overlay
    const double lat_b = 41.6120, lon_b = -0.9280;
    warm_scene(lat_b, lon_b, 380.0, 32.0, 2400.0);
    ac_hud_.reset_flight(lat_b, lon_b, pack_.sample_elevation(lat_b, lon_b) + 380.0, 32.0, 350.0, false);
    st.slew_fast = true; st.speed_mps = 180.0; st.view_mode = 1; st.chase_dist_m = 14.0f;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 340 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f < 150) {
            promo_cdlod_debug_alpha_ = 0.82f;
            promo_inspect_stage_ = "350KT QUADTREE + CITY STREAM";
        } else if (f < 210) {
            promo_cdlod_debug_alpha_ = std::lerp(0.82f, 0.0f, static_cast<float>(f - 150) / 60.0f);
            promo_inspect_stage_ = "350KT LIVE PNOA + BUILDINGS";
        } else {
            promo_cdlod_debug_alpha_ = 0.45f * (0.5f + 0.5f * std::sin(static_cast<float>(f - 210) * 0.06f));
            promo_inspect_stage_ = "CITY CHUNKS + PBO RING";
        }
        const double u = f / 339.0;
        st.look_yaw_deg = static_cast<float>(std::lerp(-28.0, 38.0, u * u * (3.0 - 2.0 * u)));
        st.look_pitch_deg = -16.0f;
        step_physics_frame(0.0, 0.0, 0.85, 0.0);
        save_sim_frame(true);
        push_audio(false);
    }
    promo_cdlod_debug_alpha_ = 0.0f;
    promo_inspect_mode_ = PromoInspectMode::None;
    promo_inspect_stage_ = nullptr;
    profiler_.set_overlay(false);
    st.slew_fast = false;
} else if (cfg_.promo_clip == "engine_weather_cloud_terrain" || cfg_.promo_clip == "weather_windshield_035") {
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.50f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
    reg_atmo_.update_refinement_center(42.3400, 0.2200);
    show_diagnostics_ = true;
    promo_inspect_mode_ = PromoInspectMode::WeatherCloudsWindshield;
    auto &st = ac_hud_.state();
    if (cfg_.promo_clip == "engine_weather_cloud_terrain") {
        // Act 1 (0..220): Panoramic 3D weather solver + RK2 streamlines condensing across Pyrenean ridges
        const double lat0 = 42.5150, lon0 = 0.4810;
        warm_scene(lat0, lon0, 320.0, 0.0, 1200.0);
        ac_hud_.systems().reset_to_running_default();
        ac_hud_.reset_flight(lat0, lon0, pack_.sample_elevation(lat0, lon0) + 320.0, 0.0, 95.0, false);
        st.paused = false; st.view_mode = 2; st.free_cam_off_m = {0.0f, 50.0f, 0.0f};
        char solver_stage[96]{};
        for (int f = 0; f < 220 && !win_.should_close(); ++f) {
            win_.poll_events();
            const double u = f / 219.0;
            std::snprintf(solver_stage, sizeof(solver_stage), "R0 %dx%dx%d | R1 %dx%d LOCAL",
                          reg_atmo_.grid_width(), reg_atmo_.grid_height(), kWeatherLevelCount,
                          reg_atmo_.local_grid_width(), reg_atmo_.local_grid_height());
            promo_inspect_stage_ = solver_stage;
            st.look_yaw_deg = static_cast<float>(std::lerp(-18.0, 18.0, u * u * (3.0 - 2.0 * u)));
            st.look_pitch_deg = -5.0f;
            step_physics_frame(0.0, 0.0, 0.78, 0.0);
            save_sim_frame(true, true);
            push_audio(false);
        }
        // Act 2 (220..390): Chase pass entering dense opaque storm cumulus bank (true zero-vis IMC!)
        wx_advance_ = 0.96f;
        warm_scene(42.5360, 0.4790, 1180.0, 340.0, 900.0);
        ac_hud_.reset_flight(42.5360, 0.4790, pack_.sample_elevation(42.5360, 0.4790) + 1180.0, 340.0, 102.0, false);
        st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f;
        sky_clouds_.reset_temporal_history();
        for (int f = 0; f < 170 && !win_.should_close(); ++f) {
            win_.poll_events();
            const double u = f / 169.0;
            promo_inspect_stage_ = "3D RAYMARCHED STORM CLOUDS";
            st.look_yaw_deg = static_cast<float>(std::lerp(-34.0, 30.0, u * u * (3.0 - 2.0 * u)));
            st.look_pitch_deg = -5.5f;
            step_physics_frame(0.08 * std::sin(PI_D * u), 0.02, 0.82, 0.0);
            save_sim_frame(true, true);
            push_audio(false);
        }
    }
    if (cfg_.promo_clip == "weather_windshield_035") {
        show_diagnostics_ = false;
        promo_inspect_mode_ = PromoInspectMode::None;
        promo_inspect_stage_ = nullptr;
        wx_advance_ = 0.08f;
        reg_atmo_.set_season(2);
        reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
        reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
        warm_scene(42.5313, 0.4768, 230.0, 160.0, 1500.0, true);
        ac_hud_.systems().reset_to_running_default();
        ac_hud_.reset_flight(42.5313, 0.4768, pack_.sample_elevation(42.5313, 0.4768) + 230.0, 160.0, 78.0, false);
        st.paused = false; st.view_mode = 0; st.throttle = 0.55; st.wiper_mode = 0;
        sky_clouds_.reset_temporal_history();
        auto smooth_rng = [](int f, int f0, int f1, float a, float b) {
            const float u = std::clamp(float(f - f0) / float(std::max(1, f1 - f0)), 0.0f, 1.0f);
            return std::lerp(a, b, u * u * (3.0f - 2.0f * u));
        };
        for (int f = 0; f < 720 && !win_.should_close(); ++f) {
            win_.poll_events();
            if (f <= 95) wx_advance_ = smooth_rng(f, 0, 95, 0.08f, 0.58f);
            else if (f <= 210) wx_advance_ = smooth_rng(f, 95, 210, 0.58f, 1.00f);
            else wx_advance_ = 1.00f;
            if (f == 370) st.wiper_mode = 3;
            if (f < 110) {
                st.look_yaw_deg = smooth_rng(f, 0, 109, 0.0f, 24.0f);
                st.look_pitch_deg = smooth_rng(f, 0, 109, -5.5f, -3.5f);
            } else if (f < 240) {
                st.look_yaw_deg = smooth_rng(f, 110, 239, 24.0f, 66.0f);
                st.look_pitch_deg = smooth_rng(f, 110, 239, -3.5f, 1.5f);
            } else if (f < 310) {
                st.look_yaw_deg = smooth_rng(f, 240, 309, 66.0f, 58.0f);
                st.look_pitch_deg = 1.5f;
            } else if (f < 400) {
                st.look_yaw_deg = smooth_rng(f, 310, 399, 58.0f, 0.0f);
                st.look_pitch_deg = smooth_rng(f, 310, 399, 1.5f, -6.0f);
            } else if (f < 480) {
                st.look_yaw_deg = smooth_rng(f, 400, 479, 0.0f, -12.0f);
                st.look_pitch_deg = -6.0f;
            } else if (f < 590) {
                st.look_yaw_deg = smooth_rng(f, 480, 589, -12.0f, -60.0f);
                st.look_pitch_deg = smooth_rng(f, 480, 589, -6.0f, -1.0f);
            } else if (f < 655) {
                st.look_yaw_deg = smooth_rng(f, 590, 654, -60.0f, 14.0f);
                st.look_pitch_deg = smooth_rng(f, 590, 654, -1.0f, -5.5f);
            } else {
                st.look_yaw_deg = smooth_rng(f, 655, 719, 14.0f, 0.0f);
                st.look_pitch_deg = -5.5f;
            }
            const double thr = (f >= 400 && f < 590) ? 0.95 : 0.62;
            const double rcmd = (f >= 480 && f < 590) ? 0.22 : 0.0;
            step_physics_frame(rcmd, 0.0, thr, 0.0);
            if ((f <= 260 && (f % 4) == 0) || (f % 10) == 0) {
                update_environment(true);
            }
            if (f == 0 || f == 120 || f == 240 || f == 360 || f == 480 || f == 600 || f == 719) {
                std::printf("[WX-WINDSHIELD] f=%d wx=%.2f rain=%.2f mm/h yaw=%.1f wiper=%d\n",
                            f, wx_advance_, ac_hud_.last_air().precipitation_mm_hr,
                            st.look_yaw_deg, st.wiper_mode);
                std::fflush(stdout);
            }
            save_sim_frame(false, false);
            push_audio(true);
        }
    } else {
        // Storm cockpit with the selected film buffer, wipers and airflow.
        wx_advance_ = 0.96f;
        sim_time_ += 45.0;
        reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
        warm_scene(42.5313, 0.4768, 180.0, 160.0, 900.0);
        ac_hud_.systems().reset_to_running_default();
        ac_hud_.reset_flight(42.5313, 0.4768, pack_.sample_elevation(42.5313, 0.4768) + 180.0, 160.0, 58.0, false);
        st.paused = false; st.view_mode = 0; st.throttle = 0.25; st.wiper_mode = 0;
        sky_clouds_.reset_temporal_history();
        for (int f = 0; f < 300 && !win_.should_close(); ++f) {
            win_.poll_events();
            if (f < 80) promo_inspect_stage_ = "LOW SPEED WET FILM ACCUM";
            else if (f < 185) promo_inspect_stage_ = "3D PANTOGRAPH WIPER SWEEP";
            else promo_inspect_stage_ = "HIGH AIRSPEED + XWIND SHEAR";
            if (f == 75) st.wiper_mode = 3;
            const double thr = (f < 85) ? 0.30 : 1.0;
            const double rcmd = (f >= 150 && f <= 265) ? 0.32 : 0.0;
            st.look_yaw_deg = 0.0f; st.look_pitch_deg = -7.0f;
            step_physics_frame(rcmd, 0.0, thr, 0.0);
            save_sim_frame(true, false);
            push_audio(true);
        }
    }
    promo_inspect_mode_ = PromoInspectMode::None;
    promo_inspect_stage_ = nullptr;
} else if (cfg_.promo_clip == "engine_aircraft_systems") {
    const AirportInfo *es = pack_.find_airport("ES-0205");
    if (!es) return 1;
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.25f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    show_diagnostics_ = true;
    promo_inspect_mode_ = PromoInspectMode::AircraftSystems;
    frontend_.open_airport(*es);
    const auto spot = frontend_.parking_spot();
    warm_scene(spot.lat, spot.lon, 25.0, spot.heading, 500.0);
    frontend_.open_airport(*es);
    frontend_.board(ac_hud_, 14.0);
    ac_hud_.systems().reset_cold_and_dark();
    ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_OFF);
    auto &st = ac_hud_.state();
    st.paused = false; st.view_mode = 0; st.throttle = 0.0; st.mixture = 0.0; st.parking_brake = true;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f < 110) promo_inspect_stage_ = "COLD & DARK -> MASTER BAT";
        else if (f < 255) promo_inspect_stage_ = "PRIME + STARTER BUS SAG";
        else if (f < 425) promo_inspect_stage_ = "LIVE BREAKER FAULT TRIP/RST";
        else promo_inspect_stage_ = "MAG DROP + FLAPS + PITOT";

        if (f == 30)  ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_BOTH);
        if (f == 50)  ac_hud_.systems().set_master_battery(true);
        if (f == 75)  ac_hud_.systems().set_master_alternator(true);
        if (f == 90)  { ac_hud_.systems().set_light_switch(0, true); ac_hud_.systems().set_light_switch(2, true); ac_hud_.systems().set_light_switch(4, true); }
        if (f == 110) ac_hud_.systems().set_avionics_master(true);
        if (f == 125) st.mixture = 1.0;
        if (f == 138 || f == 150) ac_hud_.systems().actuate_primer();
        if (f == 160) st.throttle = 0.16;
        if (f >= 170 && f < 235) ac_hud_.systems().set_magnetos(4); // Starter crank -> bus sags to ~18V
        if (f == 235) ac_hud_.systems().set_magnetos(3);
        if (f == 255) {
            ac_hud_.systems().tune_nav_standby(1, 116.40); ac_hud_.systems().swap_nav(1);
            ac_hud_.systems().set_pitot_heat_switch(true);
            ac_hud_.systems().set_light_switch(1, true);
            ac_hud_.systems().set_light_switch(3, true);
        }
        // Live breaker trip -> GNS430 & Landing Light physically go out on 3D cockpit + schematic!
        if (f == 280) {
            ac_hud_.systems().trip_breaker(nspain::CB_AVIONICS_BUS_1);
            ac_hud_.systems().trip_breaker(nspain::CB_LAND_LIGHT);
        }
        if (f == 370) {
            ac_hud_.systems().set_breaker_pulled(nspain::CB_AVIONICS_BUS_1, false);
            ac_hud_.systems().set_breaker_pulled(nspain::CB_LAND_LIGHT, false);
        }
        // Magneto check (BOTH -> R -> L -> BOTH), Tank Selector LEFT, Flaps 20 deg!
        if (f == 430) { st.throttle = 0.65; ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_LEFT); }
        if (f == 460) ac_hud_.systems().set_magnetos(1); // R mag check
        if (f == 495) ac_hud_.systems().set_magnetos(2); // L mag check
        if (f == 525) { ac_hud_.systems().set_magnetos(3); ac_hud_.systems().set_flaps_target_deg(20.0); }
        const double u = f / 599.0;
        const double sm = u * u * (3.0 - 2.0 * u);
        st.look_yaw_deg = static_cast<float>(std::lerp(12.0, -10.0, sm));
        st.look_pitch_deg = static_cast<float>(std::lerp(-22.0, -14.0, sm));
        step_physics_frame(0.0, 0.0, st.throttle, 1.0);
        save_sim_frame(true, false);
        push_audio(true);
    }
    promo_inspect_mode_ = PromoInspectMode::None;
    promo_inspect_stage_ = nullptr;
} else if (cfg_.promo_clip == "engine_aircraft_physics") {
    const AirportInfo *es = pack_.find_airport("ES-0205");
    const AirportInfo *leci = pack_.find_airport("LECI");
    if (!es || !leci) return 1;
    cfg_.season_override = 2; tod_slot_ = 2; wx_advance_ = 0.36f;
    reg_atmo_.set_season(2); reg_atmo_.set_regime(WindRegime::CIERZO_NW);
    physics_debug_ = true;
    show_diagnostics_ = true;
    promo_inspect_mode_ = PromoInspectMode::AircraftPhysics;
    // Act 1 (0..140): Rough grass strip ES-0205 takeoff roll -> strut unloading WOW 1/1/1 -> 0/0/0 -> climb!
    const double dn1 = (es->rwy_lat_b - es->rwy_lat_a) * 111132.0;
    const double de1 = (es->rwy_lon_b - es->rwy_lon_a) * 111320.0 * std::cos(es->lat * DEG2RAD_D);
    const double es_hdg = std::fmod(std::atan2(de1, dn1) * RAD2DEG_D + 360.0, 360.0);
    warm_scene(es->rwy_lat_a, es->rwy_lon_a, 60.0, es_hdg, 1100.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_flaps_immediate_deg(10.0);
    auto &st = ac_hud_.state();
    st.parking_brake = false;
    ac_hud_.reset_flight(es->rwy_lat_a, es->rwy_lon_a, es->rwy_elev_a + 1.0, es_hdg, 34.0, true);
    st.paused = false; st.parking_brake = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.throttle = 1.0;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 140 && !win_.should_close(); ++f) {
        win_.poll_events();
        const auto &fs = ac_hud_.jsb_state();
        promo_inspect_stage_ = fs.on_ground ? "GRASS ROLLOUT (WOW 1/1/1)" : "ROTATION & CLIMB (WOW 0/0/0)";
        const double pcmd = (fs.ias_kt >= 52.0) ? 0.56 : 0.0;
        const double u = f / 139.0;
        st.look_yaw_deg = static_cast<float>(std::lerp(-34.0, 28.0, u * u * (3.0 - 2.0 * u)));
        st.look_pitch_deg = -10.5f;
        step_physics_frame(0.0, pcmd, 1.0, 0.0);
        save_sim_frame(true, false);
        push_audio(false);
    }
    // Act 2 (140..280): Intentional Power-Off Aerodynamic Stall (CL_max!) & Smooth Nose-Down Recovery
    warm_scene(42.5313, 0.4768, 950.0, 160.0, 1000.0);
    ac_hud_.systems().set_flaps_immediate_deg(0.0);
    ac_hud_.reset_flight(42.5313, 0.4768, pack_.sample_elevation(42.5313, 0.4768) + 950.0, 160.0, 62.0, false);
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 140 && !win_.should_close(); ++f) {
        win_.poll_events();
        const auto &fs = ac_hud_.jsb_state();
        const bool recover = (f >= 90);
        promo_inspect_stage_ = recover ? "STALL RECOVERY (FULL PWR)" : (fs.stalled ? "STALLED AT CL_MAX!" : "APPROACH TO STALL (AoA UP)");
        const double thr = recover ? 1.0 : 0.0;
        const double pcmd = recover ? -0.35 : 0.92;
        const double u = f / 139.0;
        st.look_yaw_deg = static_cast<float>(std::lerp(42.0, -30.0, u * u * (3.0 - 2.0 * u)));
        st.look_pitch_deg = -7.0f;
        step_physics_frame(0.0, pcmd, thr, 0.0);
        save_sim_frame(true, false);
        push_audio(false);
    }
    // Act 3 (280..1100): Stabilized Flapped Approach, Flare & Wet Asphalt Oleo Strut Compression + Braking at LECI!
    wx_advance_ = 0.64f;
    reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
    const double dn2 = (leci->rwy_lat_b - leci->rwy_lat_a) * 111132.0;
    const double de2 = (leci->rwy_lon_b - leci->rwy_lon_a) * 111320.0 * std::cos(leci->lat * DEG2RAD_D);
    const double leci_hdg = std::fmod(std::atan2(de2, dn2) * RAD2DEG_D + 360.0, 360.0);
    const double leci_rad = leci_hdg * DEG2RAD_D;
    const double rwy_len_m = std::max(400.0, std::hypot(de2, dn2));
    double mlat = 111132.0, mlon = 82000.0;
    nspain::meters_per_degree(leci->rwy_lat_a, mlat, mlon);
    const double app_lat = leci->rwy_lat_a + std::cos(leci_rad) * 40.0 / mlat;
    const double app_lon = leci->rwy_lon_a + std::sin(leci_rad) * 40.0 / mlon;
    warm_scene(app_lat, app_lon, 35.0, leci_hdg, 900.0);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_flaps_immediate_deg(0.0);
    st.parking_brake = false;
    ac_hud_.reset_flight(app_lat, app_lon, pack_.sample_elevation(app_lat, app_lon) + 35.0, leci_hdg, 80.0, false);
    ac_hud_.systems().set_flaps_target_deg(20.0);
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.throttle = 0.22;
    bool td = false;
    for (int f = 0; f < 820 && !win_.should_close(); ++f) {
        win_.poll_events();
        const auto &fs = ac_hud_.jsb_state();
        if (fs.on_ground) td = true;
        promo_inspect_stage_ = td ? "ASPHALT STRUT + BRAKE" : "CROSSWIND APPROACH & FLARE";
        const double rel_n = (fs.lat_deg - leci->rwy_lat_a) * 111132.0;
        const double rel_e = (fs.lon_deg - leci->rwy_lon_a) * 111320.0 * std::cos(leci->rwy_lat_a * DEG2RAD_D);
        const double along = rel_e * std::sin(leci_rad) + rel_n * std::cos(leci_rad);
        const double xtrack = rel_e * std::cos(leci_rad) - rel_n * std::sin(leci_rad);
        double thr = 0.20, brk = 0.0, pcmd = 0.0, rcmd = 0.0;
        if (!td) {
            const double aim_hdg = leci_hdg - std::atan2(xtrack, 220.0) * RAD2DEG_D;
            rcmd = std::clamp(std::remainder(aim_hdg - fs.heading_deg, 360.0) * 0.035, -0.25, 0.25);
            const double rwy_frac = std::clamp(along / rwy_len_m, 0.0, 1.0);
            const double rwy_msl_here = leci->rwy_elev_a * (1.0 - rwy_frac) + leci->rwy_elev_b * rwy_frac + 0.35;
            const double h_rwy = fs.alt_msl_m - rwy_msl_here;
            thr = (h_rwy < 7.5) ? 0.0 : std::clamp(0.16 + (64.0 - fs.ias_kt) * 0.025, 0.0, 0.40);
            const double tgt_vsi = std::lerp(-0.85, -3.3, std::clamp((h_rwy - 1.3) / 8.5, 0.0, 1.0));
            pcmd = std::clamp((tgt_vsi - fs.vsi_mps) * 0.20, -0.35, 0.42);
        } else {
            thr = 0.0; pcmd = 0.0;
            brk = (fs.ground_speed_mps > 1.8) ? 0.78 : 1.0;
            const double herr = std::remainder(leci_hdg - fs.heading_deg, 360.0);
            rcmd = std::clamp(herr * 0.06, -0.35, 0.35);
        }
        const double u = f / 819.0;
        st.look_yaw_deg = static_cast<float>(std::lerp(24.0, -32.0, u * u * (3.0 - 2.0 * u)));
        st.look_pitch_deg = -10.0f;
        step_physics_frame(rcmd, pcmd, thr, brk);
        save_sim_frame(true, false);
        push_audio(false);
    }
    promo_inspect_mode_ = PromoInspectMode::None;
    promo_inspect_stage_ = nullptr;
} else if (cfg_.promo_clip == "aircraft_showcase") {
    const AirportInfo *es = pack_.find_airport("ES-0205");
    if (!es) { std::fprintf(stderr, "[PROMO-CLIP] ES-0205 missing\n"); return 1; }
    // Keep July 2026 bright summer morning daylight and emergent Dynamic climate across every beat.
    cfg_.season_override = -1; tod_slot_ = -1; wx_advance_ = 0.22f;
    reg_atmo_.set_manual_weather_override(false);
    reg_atmo_.set_season(-1);
    reg_atmo_.set_slot(-1.0f);
    show_diagnostics_ = false;
    auto smooth01 = [](double t) {
        t = std::clamp(t, 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    };
    const int vg_q = ac_hud_.graphics_settings().vegetation_detail == 0
        ? ((quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3))
        : std::clamp(ac_hud_.graphics_settings().vegetation_detail - 1, 0, 3);
    auto &st = ac_hud_.state();
    const double wx_start_s = sim_time_;

    // Beat 1 (0..600, 10.0 s): Sunlit walkaround -> Fast cold-and-dark Rotax 912 ULS start on ES-0205 ramp
    transition_world(es->lat, es->lon);
    frontend_.open_airport(*es);
    vegetation_.prepare(pack_, *es, vg_q);
    const auto spot = frontend_.parking_spot();
    double mlat = 111132.0, mlon = 82000.0;
    nspain::meters_per_degree(spot.lat, mlat, mlon);
    warm_scene(spot.lat, spot.lon, 25.0, spot.heading, 700.0, true);
    frontend_.open_airport(*es);
    vegetation_.prepare(pack_, *es, vg_q);
    ac_hud_.systems().reset_cold_and_dark();
    ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_OFF);
    for (int f = 0; f < 150 && !win_.should_close(); ++f) {
        win_.poll_events();
        const double sm = smooth01(f / 149.0);
        const double ang = std::lerp(-1.25, 0.55, sm);
        const double rad = std::lerp(5.2, 3.1, sm);
        const double wl = spot.lat + std::cos(ang) * rad / mlat;
        const double wn = spot.lon + std::sin(ang) * rad / mlon;
        const double wa = pack_.sample_elevation(wl, wn) + 1.50;
        const float yaw = static_cast<float>(std::fmod(std::atan2((spot.lon - wn) * mlon, (spot.lat - wl) * mlat) * RAD2DEG_D + 360.0, 360.0));
        frontend_.set_demo_walk(wl, wn, wa, yaw, -6.0f, false);
        save_sim_frame(false);
        AudioState silent{}; silent.paused = false; silent.in_cockpit = false; silent.master_volume = 0.40f;
        silent.wind_speed_mps = 3.2f;
        audio_timeline.push_back(silent);
    }
    frontend_.board(ac_hud_, 14.0);
    ac_hud_.systems().reset_cold_and_dark();
    ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_OFF);
    st.paused = false; st.view_mode = 0; st.throttle = 0.0; st.mixture = 0.0; st.parking_brake = true;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 450 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f == 15)  { ac_hud_.systems().set_fuel_selector(nspain::FUEL_SEL_BOTH); ac_hud_.systems().set_master_battery(true); }
        if (f == 45)  { ac_hud_.systems().set_master_alternator(true); ac_hud_.systems().set_avionics_master(true); ac_hud_.systems().set_light_switch(0, true); ac_hud_.systems().set_light_switch(2, true); }
        if (f == 80)  { st.mixture = 1.0; ac_hud_.systems().set_choke(true); ac_hud_.systems().actuate_primer(); st.throttle = 0.16; ac_hud_.systems().set_ignition_circuit(true, true); ac_hud_.systems().set_ignition_circuit(false, true); ac_hud_.systems().set_magnetos(3); }
        if (f >= 115 && f < 195) { ac_hud_.systems().set_starter_switch(true); ac_hud_.systems().set_magnetos(4); }
        if (f == 195) { ac_hud_.systems().set_starter_switch(false); ac_hud_.systems().set_magnetos(3); }
        if (f == 270) ac_hud_.systems().set_choke(false);
        if (f == 310) st.throttle = 0.38;
        const double sm = smooth01(f / 449.0);
        st.look_yaw_deg = static_cast<float>(std::lerp(2.0, -19.0, sm));
        st.look_pitch_deg = static_cast<float>(std::lerp(-16.0, -11.5, sm));
        step_physics_frame(0.0, 0.0, st.throttle, 1.0);
        save_sim_frame(false);
        push_audio(true);
    }

    // Beat 2 (600..1200, 10.0 s): Clear walkaround restraints, ES-0205 takeoff roll -> climbing valley turn
    ac_hud_.clear_owned_restraints();
    streamer_.invalidate_shadows();
    const double dn1 = (es->rwy_lat_b - es->rwy_lat_a) * 111132.0;
    const double de1 = (es->rwy_lon_b - es->rwy_lon_a) * 111320.0 * std::cos(es->lat * DEG2RAD_D);
    const double es_hdg = std::fmod(std::atan2(de1, dn1) * RAD2DEG_D + 360.0, 360.0);
    warm_scene(es->rwy_lat_a, es->rwy_lon_a, 140.0, es_hdg, 900.0, true);
    prepare_airfield(*es);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_flaps_immediate_deg(10.0);
    ac_hud_.systems().set_light_switch(1, true);
    ac_hud_.systems().set_light_switch(2, true);
    ac_hud_.systems().set_light_switch(3, true);
    ac_hud_.reset_flight(es->rwy_lat_a, es->rwy_lon_a, es->rwy_elev_a + 1.5, es_hdg, 32.0, true);
    st.paused = false; st.parking_brake = false; st.view_mode = 0; st.throttle = 1.0;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        const auto &fs = ac_hud_.jsb_state();
        if (f == 210) { st.view_mode = 1; st.chase_dist_m = 9.0f; sky_clouds_.reset_temporal_history(); }
        if (f == 300 || (!fs.on_ground && fs.agl_m > 40.0)) ac_hud_.systems().set_flaps_target_deg(0.0);
        const double hdg_err = std::remainder(es_hdg - fs.heading_deg, 360.0);
        const double rcmd = fs.on_ground ? std::clamp(hdg_err * 0.04, -0.25, 0.25) : 0.0;
        const double pcmd = (fs.ias_kt >= 48.0) ? (fs.agl_m > 120.0 ? 0.35 : 0.72) : 0.0;
        if (st.view_mode == 0) {
            st.look_yaw_deg = 0.0f;
            st.look_pitch_deg = -7.5f;
        } else {
            const double sm = smooth01((f - 210) / 389.0);
            st.look_yaw_deg = static_cast<float>(std::lerp(-28.0, 42.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-14.0, -9.0, sm));
        }
        step_physics_frame(rcmd, pcmd, 1.0, 0.0);
        save_sim_frame(false);
        push_audio(st.view_mode == 0);
    }

    // Beat 3 (1200..1800, 10.0 s): In-flight AvionicsStack Glass GPS, 2-Axis AP turn & live bus breaker recovery
    const double mid_lat = 42.3850, mid_lon = 1.8600, mid_hdg = 248.0;
    warm_scene(mid_lat, mid_lon, 650.0, mid_hdg, 900.0, true);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_flaps_immediate_deg(0.0);
    ac_hud_.systems().set_avionics_master(true);
    ac_hud_.systems().set_xpdr_mode(3);
    ac_hud_.systems().set_xpdr_vfr_7000();
    const double mid_alt = pack_.sample_elevation(mid_lat, mid_lon) + 650.0;
    ac_hud_.reset_flight(mid_lat, mid_lon, mid_alt, mid_hdg, 112.0, false);
    st.paused = false; st.view_mode = 0; st.throttle = 0.78;
    st.ap_hdg_deg = mid_hdg;
    st.ap_alt_ft = std::round((mid_alt * 3.28084 + 250.0) / 100.0) * 100.0;
    st.ap_hdg_hold = true; st.ap_vs_hold = true; st.ap_vs_fpm = 300.0; st.ap_alt_arm = true; st.ap_master = true;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f == 60)  st.ap_hdg_deg = std::fmod(mid_hdg + 45.0, 360.0);
        if (f == 220) ac_hud_.systems().trip_breaker(nspain::CB_INST_LIGHTS);
        if (f == 360) ac_hud_.systems().set_breaker_pulled(nspain::CB_INST_LIGHTS, false);
        const double sm = smooth01(f / 599.0);
        st.look_yaw_deg = static_cast<float>(std::lerp(-20.0, -7.0, sm));
        st.look_pitch_deg = static_cast<float>(std::lerp(-14.0, -8.5, sm));
        step_physics_frame(0.0, 0.0, 0.76, 0.0);
        save_sim_frame(false);
        push_audio(true);
    }

    // Beat 4 (1800..2400, 10.0 s): Mont-rebei high canyon 45 deg/s S-roll agility -> 360 deg bubble canopy view
    st.ap_master = false;
    const double cr_lat = 42.08400, cr_lon = 0.68200, cr_hdg = 12.0;
    warm_scene(cr_lat, cr_lon, 360.0, cr_hdg, 900.0, true);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_avionics_master(true);
    ac_hud_.reset_flight(cr_lat, cr_lon, pack_.sample_elevation(cr_lat, cr_lon) + 360.0, cr_hdg, 110.0, false);
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 8.8f; st.throttle = 0.82;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        if (f == 300) {
            st.view_mode = 0;
            wx_advance_ = 0.86f;
            sky_clouds_.reset_temporal_history();
        }
        double roll_c = 0.0;
        if (f < 300) {
            const double u = f / 299.0;
            roll_c = 0.58 * std::sin(2.0 * PI_D * u);
            const double sm = smooth01(u);
            st.look_yaw_deg = static_cast<float>(std::lerp(-34.0, 36.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-14.0, -8.0, sm));
        } else {
            const double sm = smooth01((f - 300) / 299.0);
            roll_c = -0.24 * std::sin(PI_D * ((f - 300) / 299.0));
            st.look_yaw_deg = static_cast<float>(std::lerp(-8.0, 46.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-4.0, 8.0, sm));
        }
        step_physics_frame(roll_c, 0.02, 0.82, 0.0);
        save_sim_frame(false);
        push_audio(st.view_mode == 0);
    }

    // Beat 5 (2400..3000, 10.0 s): 118 kt coastal cruise & live rain-filmed canopy over Roses Bay (460 m AGL)
    const double co_lat = 42.25500, co_lon = 3.23500, co_hdg = 225.0;
    warm_scene(co_lat, co_lon, 460.0, co_hdg, 1100.0, true);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.systems().set_flaps_immediate_deg(0.0);
    ac_hud_.systems().set_avionics_master(true);
    ac_hud_.systems().set_light_switch(2, true);
    ac_hud_.systems().set_light_switch(3, true);
    ac_hud_.reset_flight(co_lat, co_lon, pack_.sample_elevation(co_lat, co_lon) + 460.0, co_hdg, 118.0, false);
    st.paused = false; st.view_mode = 1; st.chase_dist_m = 9.2f; st.throttle = 0.88;
    wx_advance_ = 0.38f;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 600 && !win_.should_close(); ++f) {
        win_.poll_events();
        const double u = f / 599.0;
        wx_advance_ = static_cast<float>(std::lerp(0.38, 0.94, smooth01(u)));
        if (f == 300) {
            st.view_mode = 0;
            sky_clouds_.reset_temporal_history();
        }
        double roll_c = -0.22 * std::sin(2.0 * PI_D * u);
        if (f < 300) {
            const double sm = smooth01(f / 299.0);
            st.look_yaw_deg = static_cast<float>(std::lerp(30.0, -28.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-14.0, -9.0, sm));
        } else {
            const double sm = smooth01((f - 300) / 299.0);
            st.look_yaw_deg = static_cast<float>(std::lerp(-10.0, 22.0, sm));
            st.look_pitch_deg = static_cast<float>(std::lerp(-6.0, -10.0, sm));
        }
        step_physics_frame(roll_c, 0.01, 0.88, 0.0);
        save_sim_frame(false);
        push_audio(st.view_mode == 0);
    }
    std::printf("[PROMO-WX-WINDOW] location=ES-0205 / Pyrenees source=%s start_sim_s=%.3f end_sim_s=%.3f frames=%d\n",
                weather_source_label(reg_atmo_.model_source()), wx_start_s, sim_time_, video_frame);
    std::printf("[PROMO-AIRCRAFT] aircraft_showcase | Dynamic weather=%s frames=%d\n",
                weather_source_label(reg_atmo_.model_source()), video_frame);
} else {
    std::fprintf(stderr, "[PROMO-CLIP] Unknown clip '%s'\n", cfg_.promo_clip.c_str());
    return 2;
}

if (!audio_timeline.empty()) {
    const std::string audio_path = (std::filesystem::path(cfg_.autotest_dir) / "cockpit_audio.wav").string();
    AudioEngine::write_wav(audio_path, audio_timeline, kFrameDt);
}
std::printf("[PROMO-CLIP] %s | captured %d frames at %d FPS -> %s/frames\n",
            cfg_.promo_clip.c_str(), video_frame, kVideoFps, cfg_.autotest_dir.c_str());
return win_.should_close() ? 1 : 0;
}

int SimApp::run_promo_video() {
struct PromoVideoScene {
    const char *name;
    double lat0, lon0, lat1, lon1, agl_m, heading_deg;
    int view_mode;
    float look_yaw_deg, look_pitch_deg;
    WindRegime regime;
    float weather;
    int season;
    double warm_advance_s;
    bool model_overlay;
};
static constexpr int kVideoFps = 30;
static constexpr int kFramesPerScene = 75;
const std::array<PromoVideoScene, 6> scenes{{
    {"pyrenees_cockpit", 42.53131, 0.47676, 42.53280, 0.47490, 350.0, 315.0, 0, 0.0f, -5.0f,
     WindRegime::PYRENEAN_THERMAL, 0.54f, 2, 8.0, false},
    {"mediano_chase", 42.31200, 0.19400, 42.31370, 0.19550, 650.0, 24.0, 1, 38.0f, -10.0f,
     WindRegime::FOEHN_SUR, 0.50f, 2, 10.0, false},
    {"barcelona_beaches_chase", 41.36400, 2.19900, 41.36520, 2.19750, 900.0, 305.0, 1, -22.0f, -8.0f,
     WindRegime::PYRENEAN_THERMAL, 0.48f, 2, 12.0, false},
    {"costa_brava_chase", 41.95450, 3.24200, 41.95580, 3.24360, 560.0, 305.0, 1, -2.0f, -6.0f,
     WindRegime::CIERZO_NW, 0.38f, 2, 10.0, false},
    {"catalan_pyrenees_cockpit", 42.33870, 1.40920, 42.34020, 1.40750, 950.0, 350.0, 0, -18.0f, -9.0f,
     WindRegime::WINTER_ICING, 0.80f, 0, 16.0, false},
    {"storm_cockpit", 42.53131, 0.47676, 42.53230, 0.47540, 140.0, 160.0, 0, 0.0f, -6.0f,
     WindRegime::CONVECTIVE_STORM, 0.94f, 2, 75.0, false}
}};
const auto frames_dir = std::filesystem::path(cfg_.autotest_dir) / "frames";
std::filesystem::create_directories(frames_dir);
reg_atmo_.set_manual_weather_override(true);
std::vector<AudioState> audio_timeline;
audio_timeline.reserve(scenes.size() * kFramesPerScene);
int video_frame = 0;
for (const auto &scene : scenes) {
    profiler_.set_scene(std::string("promo video ") + scene.name);
    cfg_.season_override = scene.season;
    reg_atmo_.set_season(scene.season);
    reg_atmo_.set_regime(scene.regime);
    wx_advance_ = scene.weather;
    const float aircraft_pitch = -2.5f;
    const bool debug_model = scene.model_overlay;
    const std::string preview_name = std::string("video_preview_") + scene.name + ".png";
    autotest_snap(preview_name, scene.lat0, scene.lon0, scene.agl_m, scene.heading_deg,
         aircraft_pitch, scene.view_mode, scene.warm_advance_s,
         scene.look_yaw_deg, scene.look_pitch_deg, 0.0, 0.0, false,
         debug_model, false);
    FlightSimState &state = ac_hud_.state();
    state.paused = true;
    state.speed_mps = 38.0;
    if (scene.view_mode == 1) {
        for (float sweep : {-52.0f, 52.0f}) {
            state.look_yaw_deg = scene.look_yaw_deg + sweep;
            for (int r = 0; r < 6 && !win_.should_close(); ++r) {
                win_.poll_events();
                capture_frame(1.0 / 60.0, false, 128, "", 50.0f, debug_model);
                streamer_.flush_pending_sync(32, 0.12);
            }
        }
    }
    state.look_yaw_deg = scene.look_yaw_deg;
    state.look_pitch_deg = scene.look_pitch_deg;
    for (int f = 0; f < kFramesPerScene && !win_.should_close(); ++f) {
        const double t = static_cast<double>(f) / static_cast<double>(kFramesPerScene - 1);
        const double eased = t * t * (3.0 - 2.0 * t);
        state.lat_deg = std::lerp(scene.lat0, scene.lat1, eased);
        state.lon_deg = std::lerp(scene.lon0, scene.lon1, eased);
        state.ground_m = pack_.sample_elevation(state.lat_deg, state.lon_deg);
        state.alt_msl_m = state.ground_m + scene.agl_m + 12.0 * std::sin(PI_D * t);
        state.heading_deg = scene.heading_deg + 2.2 * std::sin(PI_D * t);
        state.pitch_deg = aircraft_pitch + 0.8 * std::sin(2.0 * PI_D * t);
        state.roll_deg = 5.5 * std::sin(2.0 * PI_D * t);
        const double orbit_ease = t * t * (3.0 - 2.0 * t);
        const float orbit_yaw = scene.view_mode == 1
            ? static_cast<float>(std::lerp(-52.0, 52.0, orbit_ease)) : 0.0f;
        state.look_yaw_deg = scene.look_yaw_deg + orbit_yaw +
            2.0f * static_cast<float>(std::sin(PI_D * t));
        state.look_pitch_deg = scene.look_pitch_deg + 1.0f * static_cast<float>(std::sin(PI_D * t));
        state.aileron = 0.12 * std::sin(2.0 * PI_D * t);
        state.rudder = -state.aileron * 0.45;
        state.vel_east_mps = state.speed_mps * std::sin(state.heading_deg * DEG2RAD_D);
        state.vel_north_mps = state.speed_mps * std::cos(state.heading_deg * DEG2RAD_D);
        step_flight(1.0 / static_cast<double>(kVideoFps));
        char frame_path[512];
        std::snprintf(frame_path, sizeof(frame_path), "%s/frame_%05d.png",
                      frames_dir.string().c_str(), video_frame++);
        capture_frame(1.0 / static_cast<double>(kVideoFps), false, 128,
                      frame_path, 50.0f, debug_model);

        const LocalAirSample &air = ac_hud_.last_air();
        AudioState sound{};
        sound.paused = false;
        sound.engine_running = true;
        sound.in_cockpit = true; // Keep a consistent cockpit perspective under the exterior montage.
        sound.on_ground = false;
        sound.master_volume = 0.78f;
        sound.rpm = 2320.0f + 120.0f * static_cast<float>(std::sin(2.0 * PI_D * t));
        sound.throttle = 0.68f + 0.10f * static_cast<float>(std::sin(2.0 * PI_D * t));
        sound.ias_kt = 76.0f + 4.0f * static_cast<float>(std::sin(PI_D * t));
        sound.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
        sound.turb_rms = air.turb_rms;
        sound.precip_mm_hr = air.precipitation_mm_hr;
        sound.snow_factor = air.snow_factor;
        sound.lightning_flash = air.lightning_flash;
        audio_timeline.push_back(sound);
    }
    std::printf("[PROMO-VIDEO] %s | %d frames | %s view | weather=%s\n",
                scene.name, kFramesPerScene, scene.view_mode == 0 ? "cockpit" : "exterior",
                reg_atmo_.regime_short());
}
const std::string audio_path = (std::filesystem::path(cfg_.autotest_dir) / "cockpit_audio.wav").string();
if (!audio_timeline.empty() && !AudioEngine::write_wav(audio_path, audio_timeline,
                                                       1.0 / static_cast<double>(kVideoFps)))
    std::fprintf(stderr, "[PROMO-VIDEO] Failed to write cockpit audio: %s\n", audio_path.c_str());
profiler_.finish();
std::printf("[PROMO-VIDEO] Captured %d frames at %d FPS -> %s/frames\n",
            video_frame, kVideoFps, cfg_.autotest_dir.c_str());
return win_.should_close() ? 1 : 0;
}

} // namespace nsim
