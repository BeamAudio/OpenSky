#pragma once

#include "aircraft_hud.hpp"
#include "aircraft_package.hpp"
#include "airfield_vegetation.hpp"
#include "ground_vegetation.hpp"
#include "app_cli.hpp"
#include "async_streamer.hpp"
#include "audio_engine.hpp"
#include "cdlod_terrain.hpp"
#include "flight_frame_budget.hpp"
#include "flight_profiler.hpp"
#include "flight_replay.hpp"
#include "game_frontend.hpp"
#include "living_traffic.hpp"
#include "pack_reader.hpp"
#include "platform_window.hpp"
#include "regional_atmosphere.hpp"
#include "update_checker.hpp"
#include "volumetric_clouds.hpp"
#include "world_objects.hpp"

#include <future>
#include <memory>
#include <string>
#include <vector>

namespace nsim {

struct AsyncPrepareResult {
    std::shared_ptr<const PackReader::WorldFrame> frame;
    WorldObjects::PreparedReanchor world_objs;
};

struct AsyncCrossingJob {
    bool active = false;
    bool stage2_streaming = false;
    double start_wall_t = 0.0;
    std::future<AsyncPrepareResult> cpu_future;
    AsyncPrepareResult prepared;
};

struct RoutePlaybackUiState {
    bool active = false;
    bool playing = true;
    float speed = 1.0f;
    double cur_t = 0.0;
    double first_t = 0.0;
    double dur_t = 0.0;
    double seek_t = -1.0;
    bool saved_walking = false;
    bool saved_menu_open = true;
    double saved_sim_time = 0.0;
    FlightSimState saved_state{};
    RouteVideoRecording active_rec;
    GameFrontend::ReplayAction last_action = GameFrontend::ReplayAction::None;
};

class SimApp {
public:
    int run(const AppConfig &cfg, const std::string &aircraft_load_error = {});
    const std::string &next_aircraft() const { return next_aircraft_; }

private:
    // Lifecycle & core frame helpers (sim_app.cpp)
    void show_loading(const char *title, const char *stage, float progress01);
    void cancel_async_crossing();
    bool transition_world(double lat, double lon, const char *loading_title = nullptr,
                          bool preserve_weather = false);
    bool step_flight_world_transition(double lat, double lon, double vel_e = 0.0, double vel_n = 0.0);
    void set_vsync(bool enabled);
    void pace_present(int limit);
    float regime_fog_mult() const;
    void step_flight(double dt);
    void update_environment(bool step_weather = true);
    void render_one_frame(bool draw_hud, int max_new_tree_cells = 1, const std::string &save_png = "",
                          float fov_deg = 50.0f, bool replay_hud = false, bool weather_model_overlay = false);
    void capture_frame(double elapsed, bool draw_hud, int tree_budget = 1,
                       const std::string &png = "", float fov = 50.0f,
                       bool weather_model_overlay = false);
    void enter_region(const AirportInfo &airport);
    void prepare_airfield(const AirportInfo &ap);
    void cover(double lat, double lon);
    void push_audio_state(double dt_sec, bool menu_or_paused);
    int run_interactive_loop();

    // Automated QA & benchmark modes (qa_modes.cpp)
    int run_weather_map_export();
    int run_iberia_map_capture();
    int run_weather_map_timelapse();
    int run_paired_weather_timelapse();
    int run_world_qa();
    int run_quick_profile();
    int run_region_test();
    int run_gpu_replay();
    int run_topdown_qa();
    int run_airport_qa();
    int run_autotest_suite();
    void autotest_snap(const std::string &fname, double lat, double lon, double agl, double hdg, double pitch, int vmode,
                       double time_advance = 0.0, float look_yaw = 0.0f, float look_pitch = 0.0f,
                       double roll = 0.0, double ail = 0.0, bool draw_hud = true,
                       bool weather_model_overlay = false, bool save_capture = true,
                       double ias_kt = 100.0);

    // Scripted promo video & stills captures (promo_capture.cpp)
    int run_weather_model_video();
    int run_promo_clip();
    int run_promo_video();

    AppConfig cfg_{};
    // The profiler owns GL queries, so it is declared before subsystems and destroyed after win_.
    PlatformWindow win_;
    FlightProfiler profiler_;

    PackReader pack_;
    AsyncTerrainStreamer streamer_;
    CdlodTerrain terrain_;
    SkyAndClouds sky_clouds_;
    RegionalAtmosphere reg_atmo_;
    WorldObjects objects_;
    LivingTraffic living_traffic_;
    AirfieldVegetation vegetation_;
    GroundVegetation ground_veg_;
    AudioEngine audio_;
    AircraftAndHud ac_hud_;
    GameFrontend frontend_;
    UpdateChecker update_checker_;

    const AirportInfo *start_ap_ = nullptr;
    int output_w_ = GAME_OUTPUT_W;
    int output_h_ = GAME_OUTPUT_H;
    bool requested_vsync_ = false;
    bool active_vsync_ = false;
    int quality_ = 1;
    bool iberia_map_capture_ = false;
    bool cloud_structure_capture_ = false;
    bool weather_overhead_capture_ = false;
    bool wind_only_capture_ = false;
    bool weather_release_capture_ = false;
    int tod_slot_ = -1;
    float wx_advance_ = 0.28f;
    bool show_diagnostics_ = false;
    int weather_debug_level_ = -1;
    bool physics_debug_ = false;

    Vec3 last_stream_sun_{};
    double sim_time_ = 0.0;
    double last_scenery_wind_time_ = -1.0;
    Vec2 scenery_wind_en_{};
    float scenery_rain_mm_hr_ = 0.0f;
    uint64_t frame_idx_ = 1;
    AsyncCrossingJob async_cross_{};

    double last_t_ = 0.0;
    double menu_weather_poll_ = -1.0;
    std::vector<double> frame_hist_ = std::vector<double>(60, 16.6);
    int hist_pos_ = 0;
    double cur_fps_ = 60.0;
    double cur_avg_ms_ = 16.6;
    double cur_p95_ms_ = 16.6;
    double present_deadline_ = 0.0;
    double paced_fps_ = 0.0;
    FlightFrameBudget frame_budget_{};
    bool terrain_workers_limited_ = false;
    double last_cpu_work_ms_ = 0.0;
    int last_queued_jobs_ = 0;
    bool first_presented_ = false;
    RoutePlaybackUiState route_play_{};

    PromoInspectMode promo_inspect_mode_ = PromoInspectMode::None;
    const char *promo_inspect_stage_ = nullptr;
    float promo_cdlod_debug_alpha_ = 0.0f;
    std::vector<QuadKey> promo_resident_keys_;
    bool scenic_preparing_ = false;
    float promo_max_advect_dt_ = 2.0f;
    double promo_sway_time_ = -1.0;
    std::vector<uint64_t> airfield_pages_;
    int active_aniso_ = 8;
    std::filesystem::path profile_file_;
    std::string next_aircraft_;
    bool prev_audio_grounded_ = true;
    uint32_t audio_td_seq_ = 0;
    double prev_walk_lat_ = 0.0;
    double prev_walk_lon_ = 0.0;
    bool prev_walk_valid_ = false;
};

int run_selftest(const PackReader &pack);

} // namespace nsim
