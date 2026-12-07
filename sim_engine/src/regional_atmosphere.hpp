#pragma once

#include "gl_loader.hpp"
#include "math3d.hpp"
#include "pack_reader.hpp"
#include "weather_dynamics.hpp"

#include <optional>
#include <array>
#include <algorithm>
#include <cstdint>
#include <ctime>
#include <future>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace nsim {

// Smooth dividing-streamline terrain deflection shared by the 3D solver and World map previews:
// blocks cross-slope flow, splits around peaks, channels along valleys, and adds lee wake & slope breezes.
// h_fac = exp(-agl_m / 1350.0f) is hoisted per vertical layer to avoid per-cell exp() overhead.
inline void orographic_deflect_wind(float u0, float v0, float ge, float gn,
                                    float ridge, float basin, float h_fac, float solar,
                                    float &out_u, float &out_v) {
    const float s2 = ge * ge + gn * gn;
    float u = u0, v = v0;
    if (s2 > 3.6e-5f && h_fac > 0.04f) {
        const float s = std::sqrt(s2);
        const float inv_s = 1.0f / s;
        const float nx = ge * inv_s, ny = gn * inv_s; // upslope normal
        const float tx = -ny, ty = nx;                // contour tangent
        const float un = u0 * nx + v0 * ny;
        const float ut = u0 * tx + v0 * ty;
        const float spd = std::sqrt(u0 * u0 + v0 * v0);
        const float t_s = std::clamp((s - 0.006f) / 0.085f, 0.0f, 1.0f);
        const float beta = (t_s * t_s * (3.0f - 2.0f * t_s)) * h_fac;
        const float un_blocked = un * (1.0f - 0.90f * beta);
        const float eps = 0.14f * spd + 0.28f;
        const float smooth_sign = ut / std::sqrt(ut * ut + eps * eps);
        const float ut_deflected = ut * (1.0f + 0.42f * beta) + smooth_sign * (0.95f * beta * std::abs(un));
        const float lee = (un < 0.0f) ? (beta * std::clamp(-un / (spd + 1.0f), 0.0f, 1.0f)) : 0.0f;
        u = nx * un_blocked + tx * ut_deflected;
        v = ny * un_blocked + ty * ut_deflected;
        u = u * (1.0f - 0.34f * lee) + tx * (0.46f * lee * spd);
        v = v * (1.0f - 0.34f * lee) + ty * (0.46f * lee * spd);
        const float slope_drv = (solar - 0.22f) * 2.8f * beta;
        u += nx * slope_drv;
        v += ny * slope_drv;
    }
    const float gain = 1.0f + (0.26f * ridge + 0.22f * basin) * h_fac;
    out_u = std::clamp(u * gain, -60.0f, 60.0f);
    out_v = std::clamp(v * gain, -60.0f, 60.0f);
}

enum class WindRegime : int {
    PYRENEAN_THERMAL = 0, // Sunny anabatic up-valley breeze + cliff thermals
    CIERZO_NW        = 1, // Iconic Aragon NW Ebro Valley Venturi jet + Santa Cilia lee waves
    FOEHN_SUR        = 2, // Southerly Pyrenean crest crossing -> orographic clouds + lee Foehn
    KATABATIC_DAWN   = 3, // Cool stable downslope valley drainage currents + basin radiation fog
    CONVECTIVE_STORM = 4, // Active Pyrenean storm cells / heavy rain shafts / lightning / gusts
    WINTER_ICING     = 5, // Freezing Pyrenean winter front: snow, freezing rain & structural rime ice
    COUNT            = 6
};

struct LocalAirSample {
    // Total 3D airmass velocity in local ENU (m/s)
    double wind_east_mps = 0.0;
    double wind_north_mps = 0.0;
    double wind_up_mps = 0.0;

    // Aerodynamic turbulence & asymmetric thermal/rotor wing torque (rad/s)
    double p_turb_rps = 0.0;
    double q_turb_rps = 0.0;
    double r_turb_rps = 0.0;

    // Physics decomposition for cockpit variometer & avionics HUD
    double ridge_lift_mps = 0.0;
    double wave_lift_mps = 0.0;
    double thermal_lift_mps = 0.0;
    double gust_mps = 0.0;
    double precipitation_mm_hr = 0.0;
    double turb_rms = 0.0;
    double oat_c = 14.0;
    double relative_humidity = 0.55;
    double qnh_hpa = 1015.0;
    float cloud_delta = 0.0f; // Baked orographic/thermal condensation modifier
    float local_cloud_frac = 0.0f; // [0..1] local cloud / valley fog density at aircraft
    float icing_intensity = 0.0f;  // [0..1] freezing visible moisture / supercooled rain intensity
    float snow_factor = 0.0f;      // [0..1] 0=liquid rain, 1=snow/sleet
    float lightning_flash = 0.0f;  // [0..1] instantaneous storm sheet-lightning pulse
    int atmo_layer = 0;       // 0=Boundary/Inversion, 1=Convective, 2=Lee-Wave, 3=Upper Jet
    bool in_lee_rotor = false;
    bool in_thermal = false;
    bool in_storm_cell = false;
    bool in_cloud = false;

    const char *layer_name() const {
        switch (atmo_layer) {
            case 0: return "L0-ABL";
            case 1: return "L1-CONV";
            case 2: return "L2-WAVE";
            default: return "L3-JET";
        }
    }

    double speed_kt() const { return std::hypot(wind_east_mps, wind_north_mps) * 1.94384; }
    double from_dir_deg() const {
        double d = std::atan2(-wind_east_mps, -wind_north_mps) * RAD2DEG_D;
        return std::fmod(d + 360.0, 360.0);
    }
};

struct WeatherDebugCell {
    Vec3 position_enu_m;
    Vec3 wind_enu_mps;
    float cloud_fraction = 0.0f;
    float liquid_gkg = 0.0f;
    float rain_mm_hr = 0.0f;
    float ridge_exposure = 0.0f;
    float valley_basin = 0.0f;
    bool valid = false;
};

struct WeatherDebugSlice {
    static constexpr int width = 13;
    std::array<WeatherDebugCell, width * width> cells{};
    uint64_t generation = 0;
    float agl_m = 0.0f, step_e_m = 0.0f, step_n_m = 0.0f;
    bool locally_refined = false;
};

struct WeatherWorkStats {
    uint64_t steps = 0, uploads = 0;
    double solve_ms = 0.0, publish_ms = 0.0;
};

struct DrydenGustSample {
    double ug_mps = 0.0, vg_mps = 0.0, wg_mps = 0.0;
    double pg_rps = 0.0, qg_rps = 0.0, rg_rps = 0.0;
};

// Non-deterministic hardware-seeded MIL-F-8785C 3D continuous-time Dryden turbulence filter.
// Converts solved weather-grid TKE & boundary-layer integral scales into physically correlated
// 3D velocity gusts and wingspan-filtered angular gust rates (zero deterministic sine waves).
class StochasticDrydenFilter {
public:
    StochasticDrydenFilter();
    DrydenGustSample step(double dt_sec, double tas_mps, double agl_m,
                          double sigma_u, double sigma_v, double sigma_w,
                          double wingspan_m = 11.0);
    void set_seed(uint32_t seed) { rng_.seed(seed); norm_.reset(); }

private:
    std::mt19937 rng_;
    std::normal_distribution<double> norm_{0.0, 1.0};
    double u_s_ = 0.0;
    double v_s1_ = 0.0, v_s2_ = 0.0;
    double w_s1_ = 0.0, w_s2_ = 0.0;
    double p_s_ = 0.0, prev_vg_ = 0.0, prev_wg_ = 0.0;
    DrydenGustSample last_{};
};

// Advances a terrain-following regional model on a worker thread using
// synthesized dynamic boundary conditions. The renderer consumes completed
// snapshots from the offline regional weather model.
enum class WeatherSource { Manual, Default, Dynamic };

// One source label shared by World, flight HUD, clouds, diagnostics and outlook.
// Manual weather is explicit QA/replay input; normal play never invents it.
inline const char *weather_source_label(WeatherSource source) {
    switch (source) {
        case WeatherSource::Manual: return "Manual weather";
        case WeatherSource::Default: return "Default weather";
        case WeatherSource::Dynamic: return "Dynamic climate";
    }
    return "Default weather";
}

struct WeatherModelHistoryEntry {
    double sim_time_sec = 0.0;
    float temperature_c = 0.0f;
    float wind_direction_from_deg = 0.0f;
    float wind_speed_10m_mps = 0.0f;
    float cloud_cover_pct = 0.0f;
    float precipitation_mm_hr = 0.0f;
    std::string region_id;
    WeatherSource source = WeatherSource::Default;
};

// Surface wind (ENU m/s), column cloud cover (0..1), surface precipitation (mm/h).
struct WeatherMapGrid {
    int width = 0, height = 0;
    Vec4 geo{}; // west, south, reciprocal spans in degrees
    std::vector<uint16_t> pixels;
    float mean_cloud = 0.0f, mean_precip_mm_hr = 0.0f;
    float max_precip_mm_hr = 0.0f;
    float land_rain_coverage = 0.0f; // Land-cell fraction receiving at least 1 mm/h.
};

struct WeatherCellSeed {
    float offset_east_m = 0.0f;
    float offset_north_m = 0.0f;
    float radius_m = 3200.0f;
    float rain_mm_hr = 24.0f;
    float cloud_frac = 0.88f;
    float updraft_mps = 4.5f;
    bool relative_to_aircraft = true;
};

struct WeatherInitialCondition {
    bool active = false;
    std::optional<float> wind_dir_from_deg;
    std::optional<float> wind_speed_mps;
    std::optional<float> cloud_cov;
    std::optional<float> cloud_base_m;
    std::optional<float> cloud_thick_m;
    std::optional<float> precip_mm_hr;
    std::optional<float> visibility_m;
    std::optional<float> oat_sl_c;
    std::vector<WeatherCellSeed> cells;
};

struct WeatherPrediction : WeatherModelHistoryEntry {
    std::shared_ptr<const WeatherMapGrid> map;
};

struct WeatherOutlook {
    enum class Status { Idle, Running, Complete };
    Status status = Status::Idle;
    double issue_sim_time = 0;
    std::string region_id;
    std::vector<WeatherPrediction> predictions;
    WeatherSource source = WeatherSource::Default;
    int season = 0;
};

class RegionalAtmosphere {
public:
    // Regional weather is a mesoscale field; shader noise supplies finer cloud structure.
    static constexpr int GRID_W = 384;
    static constexpr int GRID_H = 288;

    RegionalAtmosphere() = default;
    ~RegionalAtmosphere();

    bool init(const PackReader *pack, bool create_gpu_tex = true);
    // The regional mesh is chosen from bundled terrain, never by the player.
    void update_refinement_center(double aircraft_lat, double aircraft_lon);
    double terrain_complexity() const { return terrain_complexity_; }
    double local_terrain_complexity() const { return local_terrain_complexity_; }
    double local_span_m() const { return local_span_m_; }
    int grid_width() const { return grid_w_; }
    int grid_height() const { return grid_h_; }
    int local_grid_width() const { return frame_weather_.local_grid_w; }
    int local_grid_height() const { return frame_weather_.local_grid_h; }
    GLuint local_field_tex() const { return local_field_tex_; }
    GLuint local_terrain_tex() const { return local_terrain_tex_; }
    Vec4 local_domain_bounds() const;
    Vec2 local_span_metres() const {
        return {static_cast<float>(frame_weather_.local_span_e), static_cast<float>(frame_weather_.local_span_n)};
    }
    void sync_region(double lat_deg, double lon_deg);
    bool poll_pending_initialization();
    void finish_pending_initialization();
    void shutdown();

    void set_regime(WindRegime r);
    void cycle_regime();
    WindRegime regime() const { return regime_; }
    const char *regime_name() const;
    const char *regime_short() const;

    // Advance the dynamic synoptic model and publish a coherent regional snapshot.
    void update_field(const Vec3 &sun_dir, double sim_time_sec, bool force = false,
                      float wx_advance01 = 0.28f, bool paused = false, bool publish = true);
    bool has_weather() const { return active_weather_init_; }
    void set_solver_seed(uint32_t seed, bool synchronous = false) { solver_seed_ = seed; synchronous_solver_ = synchronous; }
    // Headless QA/demo captures advance the same model in 15-minute steps so a
    // full day fits a short timelapse. Gameplay leaves this at zero and consumes
    // the advancing simulation clock in small 0.25 s steps.
    void configure_map_export(bool accelerated) { map_export_step_sec_ = accelerated ? 900.0f : 0.25f; }
    float map_export_step_sec() const { return map_export_step_sec_; }
    void configure_timelapse(float step_sec) {
        timelapse_step_sec_ = std::max(0.0f, step_sec);
        synchronous_solver_ = timelapse_step_sec_ > 0.0f || solver_seed_.has_value();
    }
    void request_outlook();
    void cancel_outlook();
    WeatherOutlook outlook() const;
    WeatherSource model_source() const { return frame_weather_.source; }
    bool has_model() const { return weather_model_ready_ && !frame_weather_.grid.empty(); }
    bool covers(double lat, double lon) const;
    std::optional<LocalAirSample> sample_published_at(double lat, double lon, double alt_msl_m) const;
    // X is cloud column cover, Y is surface precipitation in mm/h.
    std::optional<Vec2> map_cloud_rain_at(double lat, double lon) const;
    const std::vector<WeatherModelHistoryEntry> &model_history() const { return model_history_; }
    void set_manual_weather_override(bool enabled) {
        if (manual_weather_override_ == enabled) return;
        manual_weather_override_ = enabled;
        if (!enabled) regime_ = WindRegime::PYRENEAN_THERMAL;
        dirty_ = true;
    }
    bool manual_weather_override() const { return manual_weather_override_; }
    void set_initial_condition(const WeatherInitialCondition &ic);
    void clear_initial_condition();
    const WeatherInitialCondition &initial_condition() const { return initial_condition_; }
    float max_domain_precip_mm_hr() const {
        return std::max(frame_weather_.map.max_precip_mm_hr, frame_weather_.local_map.max_precip_mm_hr);
    }

    // Interpolated sample from the logarithmic regional mesoscale weather field.
    // Pass dt_sec > 0 during live flight to step the hardware-seeded Dryden turbulence filter
    // and evaluate spanwise wingtip wind shear along aircraft heading_deg at tas_mps.
    LocalAirSample sample_at(double lat_deg, double lon_deg, double alt_msl_m, const Vec3 &sun_dir,
                             double sim_time_sec, float wx_advance01 = 0.28f,
                             double dt_sec = 0.0, double heading_deg = 0.0, double tas_mps = 50.0) const;
    WeatherDebugSlice debug_slice(double east_m, double north_m, int level, int sample_stride = 3) const;
    WeatherDebugCell debug_sample(double east_m, double north_m, int level) const;
    WeatherWorkStats work_stats() const;

    GLuint field_tex() const { return field_tex_; }
    GLuint terrain_field_tex() const { return terrain_field_tex_; }
    uint64_t model_generation() const { return frame_weather_.generation; }
    double model_solved_time() const { return frame_weather_.solved_time; }
    const WeatherSnapshot &model_forcing() const { return frame_weather_.forcing; }
    const WeatherMapGrid &map_grid() const { return frame_weather_.map; }
    const WeatherMapGrid &local_map_grid() const { return frame_weather_.local_map; }
    GLuint previous_field_tex() const { return previous_field_tex_; }
    GLuint previous_local_field_tex() const { return previous_local_field_tex_; }
    float field_blend(double sim_time) const;
    Vec4 domain_bounds() const;

    const WeatherSnapshot &weather() const { return active_weather_; }
    void set_season(int s) { season_override_ = s; dirty_ = true; }
    void set_slot(float s) { slot_override_ = s; dirty_ = true; }
    float lightning_flash_at(double east_m, double north_m, double sim_time_sec) const;

private:
    friend struct WeatherRuntimeCheck;
    struct DynamicCell {
        float east_m = 0.0f, north_m = 0.0f;
        float vel_e = 14.0f, vel_n = 4.0f;
        float radius_m = 8500.0f;
        float phase = 0.5f;         // 0..1 lifecycle (grow -> mature -> dissipate)
        float period_s = 720.0f;
        float peak_rain = 20.0f;    // mm/hr at cell core
        float peak_updraft = 4.5f;  // m/s convective core
        float lightning_flash = 0.0f; // [0..1] live Poisson stochastic bolt intensity
        float lightning_cooldown = 3.0f;
        bool forced = false;
        float forced_cloud_add = 0.52f;
    };
    struct SimWeatherCell {
        float u = 0.0f, v = 0.0f, w = 0.0f;
        float vapor_gkg = 5.0f, liquid_gkg = 0.0f;
        float temp_c = 10.0f, pressure_hpa = 950.0f;
        float rain_mm_hr = 0.0f, cloud_fraction = 0.0f, tke = 0.1f;
    };
    struct CloudSimCell {
        float mass = 0.0f;       // [0..1.6] vertically integrated simulated cloud liquid/ice path
        float top_h = 0.45f;     // [0.15..1.0] convective turret height fraction
        float base_off = 0.0f;   // [-0.18..+0.25] LCL condensation level offset
        float anvil = 0.0f;      // [0..1.0] upper-level anvil / stratiform detrainment
        float precip_age = 0.0f; // [0..1.0] Kessler glaciation & rain-shaft maturity
        float shear_e = 0.0f;    // vertical wind shear u_top - u_base (m/s)
        float shear_n = 0.0f;    // vertical wind shear v_top - v_base (m/s)
        float turb_bub = 0.12f;  // [0.05..1.0] sub-grid convective boiling & entrainment
    };

    struct WeatherSolver {
        int grid_w_ = GRID_W, grid_h_ = GRID_H;
        bool suppress_dynamic_advance_ = false;
        std::vector<SimWeatherCell> weather_grid_, weather_next_;
        std::vector<CloudSimCell> cloud_sim_, cloud_sim_next_;
        std::vector<float> weather_rain_flux_, terrain_height_, terrain_pressure_factor_, terrain_slope_e_, terrain_slope_n_;
        std::vector<float> flow_slope_e_, flow_slope_n_;
        std::vector<float> terrain_ridge_exposure_, terrain_valley_basin_, weather_worker_climate_field_;
        std::vector<WeatherSurface> surface_;
        uint32_t air_mass_seed_ = 0x1725;
        double air_mass_offset_e_ = 0.0, air_mass_offset_n_ = 0.0;
        WeatherSnapshot weather_worker_active_{}, synoptic_weather_{};
        double min_e_ = 0, min_n_ = 0, span_e_ = 1, span_n_ = 1;
        double weather_anchor_lat_ = 0, anchor_lon = 0, metres_lat = 1, metres_lon = 1;
        double solved_time = 0;
        std::string region_id;
        WeatherSource source = WeatherSource::Default;
        Vec3 sun{0, 1, 0};
        WindRegime regime_ = WindRegime::PYRENEAN_THERMAL;
        int season_override_ = -1;
        std::array<DynamicCell, 6> dyn_cells_{};
        int dyn_cell_count_ = 0;
        std::mt19937 solver_rng_{};
        void spawn_dynamic_cell(DynamicCell &c, bool initial_spread);
        void seed_dynamic_cells();
        void advance_dynamic_cells(float dt, float solar);
        void seed_cloud_sim();
        void step_cloud_sim(float dt, float solar, float dx, float dy);
        void settle_rain(float dt);
        void update_inflow(float dt, float dx, float dy, double hours, int season, double year_frac,
                           const void *syn_tables = nullptr);
        bool step(float dt, const Vec3 &sun_dir, const WeatherSnapshot &forcing,
                  const std::atomic<bool> *stop_requested = nullptr, float step_limit = 0.35f);
    };

    struct WeatherPublication {
        int grid_w = GRID_W, grid_h = GRID_H;
        std::vector<SimWeatherCell> grid;
        std::vector<uint16_t> field;
        std::vector<float> terrain;
        int local_grid_w = 0, local_grid_h = 0;
        std::vector<SimWeatherCell> local_grid;
        std::vector<uint16_t> local_field;
        WeatherMapGrid map, local_map;
        std::vector<float> local_terrain;
        std::vector<float> local_ridge_exposure, local_valley_basin;
        std::array<DynamicCell, 6> cells{};
        int cell_count = 0;
        WeatherSnapshot summary, forcing;
        Vec3 sun{};
        WeatherSource source = WeatherSource::Default;
        WindRegime regime = WindRegime::PYRENEAN_THERMAL;
        uint64_t generation = 0;
        uint64_t local_terrain_generation = 0;
        double solved_time = 0;
        double anchor_lat = 0, anchor_lon = 0, metres_lat = 1, metres_lon = 1;
        double min_e = 0, min_n = 0, span_e = 1, span_n = 1;
        double local_min_e = 0, local_min_n = 0, local_span_e = 0, local_span_n = 0;
        std::string region_id;
    };

    void latch_weather();
    void apply_forced_cells_to_solver(WeatherSolver &solver);
    LocalAirSample sample_at_impl(double lat, double lon, double alt_msl_m, const Vec3 &sun_dir,
                                  double sim_time_sec, double dt_sec, double heading_deg, double tas_mps,
                                  bool use_handoff) const;
    static WeatherModelHistoryEntry summarize(double time, const WeatherSnapshot &weather, const std::string &region,
                                              const WeatherMapGrid &map, WeatherSource source);
    const WeatherSnapshot &frame_forcing() const {
        return has_model() ? frame_weather_.forcing : synoptic_weather_;
    }
    WindRegime frame_regime() const { return has_model() ? frame_weather_.regime : regime_; }
    void upload_field(double sim_time, bool reset = false);
    struct RenderTransform { double e_offset, n_offset, e_scale, n_scale; };
    RenderTransform render_transform() const;
    Vec4 render_domain_bounds(double e, double n, double span_e, double span_n) const;
    void allocate_weather_textures();
    void allocate_local_weather_textures();
    void initialize_local_weather_model();
    void refresh_local_refinement_climate();
    void sync_local_refinement_boundary();
    bool advance_weather_with_refinement(float dt, const Vec3 &sun, const WeatherSnapshot &forcing,
                                         const std::atomic<bool> *stop_requested = nullptr);
    void build_weather_texture_field(const WeatherSolver &solver, std::vector<uint16_t> *field, WeatherMapGrid &map) const;
    void initialize_weather_model();
    bool poll_weather_model_initialization();
    void finish_weather_model_initialization();
    void weather_worker_loop();
    void start_weather_worker();
    void stop_weather_worker();
    void publish_weather_model();
    void refresh_climate_field();
    void build_thermal_surface(WeatherSolver &solver, double west, double south, double width, double height);
    double compute_terrain_complexity() const;
    double compute_local_terrain_complexity(double center_lat, double center_lon, double span_m) const;
    static void evaluate_dynamic_cells(const WeatherPublication &frame, double east_m, double north_m, double agl_m,
                                float &out_cloud_add, float &out_rain_add, float &out_w_add,
                                float &out_outflow_e, float &out_outflow_n, float &out_tke_add);
    static double distance_inside(const WeatherPublication &frame, double east_m, double north_m);
    static float local_weather_weight(const WeatherPublication &frame, double east_m, double north_m);
    static SimWeatherCell blend_cells(const SimWeatherCell &a, const SimWeatherCell &b, float weight);
    static SimWeatherCell sample_weather_model(const WeatherPublication &frame, double east_m, double north_m,
                                               double agl_m, bool use_local = true);

    const PackReader *pack_ = nullptr;
    std::shared_ptr<const PackReader::WorldFrame> weather_world_frame_;
    std::vector<uint16_t> climate_elevation_;
    int climate_width_ = 0, climate_height_ = 0;
    Vec2 sample_climate_terrain(double latitude, double longitude) const; // Elevation and water fraction.
    void choose_adaptive_grid();
    WindRegime regime_ = WindRegime::PYRENEAN_THERMAL;
    bool gpu_enabled_ = false;
    // Terrain-adaptive two-level mesh (R0 regional + R1 aircraft-local). No user setting.
    bool adaptive_local_enabled_ = true;
    double terrain_complexity_ = 0.0;
    double local_terrain_complexity_ = 0.0;
    int local_resolution_ = 192;
    double local_span_m_ = 8000.0;
    int grid_w_ = GRID_W, grid_h_ = GRID_H;
    int texture_grid_w_ = 0, texture_grid_h_ = 0;
    GLuint local_field_tex_ = 0, local_terrain_tex_ = 0;
    int local_texture_grid_w_ = 0, local_texture_grid_h_ = 0;
    GLuint field_tex_ = 0;
    GLuint terrain_field_tex_ = 0;

    GLuint previous_field_tex_ = 0, previous_local_field_tex_ = 0;
    double field_transition_start_ = -1.0;
    double active_lat_ = 42.1, active_lon_ = -0.3, active_elevation_m_ = 0.0;
    double last_model_history_sec_ = -1.0;
    std::vector<WeatherModelHistoryEntry> model_history_;
    WeatherSnapshot synoptic_weather_{}; // Synthesized dynamic boundary conditions fed into the runtime solve
    WeatherSnapshot active_weather_{};
    bool active_weather_init_ = false;
    bool manual_weather_override_ = false;
    WeatherInitialCondition initial_condition_{};
    double active_weather_time_ = -1.0;
    std::vector<float> terrain_upload_;
    std::vector<float> climate_field_;
    WeatherSolver solver_; // Mutated by the weather worker, or with that worker stopped.
    WeatherSolver local_solver_; // Fine tile around the aircraft; advanced with the regional boundary field.
    bool local_refinement_pending_ = false;
    double refinement_center_lat_ = 42.53131, refinement_center_lon_ = 0.47676;
    double local_center_e_ = 0.0, local_center_n_ = 0.0;
    WeatherPublication frame_weather_, pending_weather_, staging_weather_;
    WeatherPublication handoff_weather_;
    double handoff_start_time_ = -1.0;
    mutable std::mutex weather_publish_mtx_;
    uint64_t weather_generation_ = 0;
    uint64_t local_terrain_generation_ = 0;
    uint64_t uploaded_weather_generation_ = 0;
    uint64_t uploaded_local_weather_generation_ = 0;
    uint64_t uploaded_local_terrain_generation_ = 0;
    uint64_t field_uploads_ = 0;
    std::atomic<uint64_t> weather_steps_{0}, weather_solve_us_{0}, weather_publish_us_{0};
    std::optional<uint32_t> solver_seed_;
    bool synchronous_solver_ = false;
    float map_export_step_sec_ = 0.0f;
    float timelapse_step_sec_ = 0.0f;
    std::string domain_id_, active_region_id_;
    WeatherOutlook outlook_; // guarded by weather_job_mtx_
    uint64_t outlook_request_id_ = 0;
    bool outlook_requested_ = false;
    bool weather_model_ready_ = false;
    bool weather_textures_ready_ = false;
    double weather_model_time_ = -1.0;
    double weather_model_accum_ = 0.0;
    std::thread weather_worker_;
    std::future<void> weather_init_future_;
    bool weather_init_pending_ = false;
    bool weather_terrain_upload_pending_ = false;
    mutable std::mutex weather_job_mtx_;
    std::condition_variable weather_job_cv_;
    std::atomic<bool> weather_worker_stop_{false};
    int weather_pending_steps_ = 0;
    bool weather_pending_climate_ = false;
    std::vector<float> weather_pending_climate_field_;
    WeatherSnapshot weather_worker_forcing_{};
    WeatherSource weather_worker_source_ = WeatherSource::Default;
    WindRegime weather_worker_regime_ = WindRegime::PYRENEAN_THERMAL;
    Vec3 weather_worker_sun_{0.0f, 1.0f, 0.0f};
    double min_e_ = 0.0, min_n_ = 0.0, span_e_ = 163840.0, span_n_ = 122880.0;
    int season_override_ = -1;
    int last_season_ = -1;
    float slot_override_ = -1.0f;
    float last_severity_ = -1.0f;
    float last_slot_ = -1.0f;
    double last_update_t_ = -999.0;
    double last_dynamic_forcing_t_ = -1.0;
    bool dirty_ = true;
    mutable StochasticDrydenFilter dryden_filter_{};
};

} // namespace nsim
