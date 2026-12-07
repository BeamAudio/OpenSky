#include "regional_atmosphere.hpp"
#include "platform_io.hpp"
#include "simulation_date_time.hpp"
#include "stb_image.h"
#include "weather_dynamics.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <chrono>
#include <cstddef>
#include <numeric>
#include <utility>
#if defined(__AVX2__)
#include <immintrin.h>
#endif
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <xmmintrin.h>
#endif

namespace nsim {

namespace {

struct ScopedFlushDenormals {
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
    unsigned int prev_csr = 0;
    ScopedFlushDenormals() noexcept : prev_csr(_mm_getcsr()) {
        // Set FTZ (bit 15) and DAZ (bit 6) so near-zero cloud/rain/vapor tails do not trap.
        _mm_setcsr(prev_csr | 0x8040u);
    }
    ~ScopedFlushDenormals() noexcept {
        _mm_setcsr(prev_csr);
    }
    ScopedFlushDenormals(const ScopedFlushDenormals &) = delete;
    ScopedFlushDenormals &operator=(const ScopedFlushDenormals &) = delete;
#endif
};

inline constexpr float mixf(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

constexpr int kRainTextureLayers = (kWeatherLevelCount + 3) / 4;
constexpr int kWeatherTextureLayers = kWeatherLevelCount + kRainTextureLayers + 2;
constexpr int kCloudLowerLevel = 5, kCloudMidLevel = 6, kCloudUpperLevel = 7;
// Demo captures publish one field every 900 s, but evolve it in bounded
// increments so a single large step cannot skip transport or saturate the
// cloud/rain adjustments. Gameplay does not use this path.
constexpr float kDemoSolveSubstepSec = 30.0f;
constexpr float layer_wind_scale(float agl) {
    return std::lerp(0.82f, 1.28f, agl / kWeatherLevelAglM.back());
}

constexpr float layer_depth_m(int level) {
    if (level == 0) return 0.5f * (kWeatherLevelAglM[0] + kWeatherLevelAglM[1]);
    if (level == kWeatherLevelCount - 1) return kWeatherLevelAglM[level] - kWeatherLevelAglM[level - 1];
    return 0.5f * (kWeatherLevelAglM[level + 1] - kWeatherLevelAglM[level - 1]);
}
constexpr double kIberiaWest = -11.25, kIberiaEast = 5.25;
constexpr double kIberiaSouth = 34.75, kIberiaNorth = 44.50;

// Seed broad moist and dry air masses. The solver advects the moisture after initialization.
float moisture_noise(double east, double north, double scale, uint32_t seed) {
    const double x = east / scale, y = north / scale;
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
    const auto corner = [seed](int col, int row) {
        uint32_t h = static_cast<uint32_t>(col) * 0x9e3779b9u ^
                     static_cast<uint32_t>(row) * 0x85ebca6bu ^ seed;
        h = (h ^ (h >> 16)) * 0x7feb352du;
        h = (h ^ (h >> 15)) * 0x846ca68bu;
        return static_cast<float>((h ^ (h >> 16)) & 65535u) / 32767.5f - 1.0f;
    };
    const auto blend = [](float a) { return a * a * (3.0f - 2.0f * a); };
    const float tx = blend(static_cast<float>(x - ix)), ty = blend(static_cast<float>(y - iy));
    return std::lerp(std::lerp(corner(ix, iy), corner(ix + 1, iy), tx),
                     std::lerp(corner(ix, iy + 1), corner(ix + 1, iy + 1), tx), ty);
}

float air_mass_moisture(double east, double north, uint32_t seed) {
    // Broad SW–NE moisture bands with smaller embedded patches. Integrated
    // wind displacement carries the bands through the open boundaries.
    const double along_band = 0.60 * east + 0.80 * north;
    const double across_band = 0.80 * east - 0.60 * north;
    return 0.78f * moisture_noise(across_band, along_band * 0.24, 47000.0, seed) +
           0.22f * moisture_noise(east, north, 18000.0, seed ^ 0x9747b28cu);
}

inline float smooth01(float e0, float e1, float x) {
    float d = e1 - e0;
    float t = std::abs(d) > 1e-5f ? std::clamp((x - e0) / d, 0.0f, 1.0f) : (x >= e1 ? 1.0f : 0.0f);
    return t * t * (3.0f - 2.0f * t);
}

float mediterranean_fraction(double lat, double lon) {
    // Broad separation of the Atlantic-connected waters from the western
    // Mediterranean. The Bay of Biscay stays on the Atlantic side.
    return smooth01(-6.0f, -1.0f, static_cast<float>(lon)) *
           (1.0f - smooth01(42.5f, 43.4f, static_cast<float>(lat)));
}

inline float saturation_vapor_pressure_hpa(float temp_c) {
    // 256-entry LUT over [-75, +55] C avoids ~1M std::exp calls/step (<0.002% error).
    static constexpr int kLutN = 256;
    static constexpr float kMinT = -75.0f, kMaxT = 55.0f;
    static constexpr float kScale = (kLutN - 1) / (kMaxT - kMinT);
    static const std::array<float, kLutN> kLut = []() {
        std::array<float, kLutN> lut{};
        for (int i = 0; i < kLutN; ++i) {
            const float t = kMinT + (kMaxT - kMinT) * (static_cast<float>(i) / (kLutN - 1));
            lut[static_cast<size_t>(i)] = 6.112f * std::exp(17.67f * t / (t + 243.5f));
        }
        return lut;
    }();
    const float u = std::clamp((temp_c - kMinT) * kScale, 0.0f, static_cast<float>(kLutN - 1));
    const int idx = std::min(kLutN - 2, static_cast<int>(u));
    return std::lerp(kLut[static_cast<size_t>(idx)], kLut[static_cast<size_t>(idx + 1)], u - idx);
}

inline uint16_t float_to_half(float v) {
#if defined(__F16C__)
    return static_cast<uint16_t>(_cvtss_sh(v, _MM_FROUND_TO_NEAREST_INT));
#else
    const uint32_t bits = std::bit_cast<uint32_t>(v);
    const uint16_t sign = static_cast<uint16_t>((bits >> 16) & 0x8000u);
    const int exp = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    const uint32_t mant = bits & 0x007FFFFFu;
    if (exp > 15) return static_cast<uint16_t>(sign | 0x7BFFu);
    if (exp < -14) return sign;
    return static_cast<uint16_t>(sign | static_cast<uint32_t>(exp + 15) << 10 | (mant >> 13));
#endif
}

inline float saturation_mixing_ratio_gkg(float temp_c, float pressure_hpa) {
    const float e = saturation_vapor_pressure_hpa(temp_c);
    return std::clamp(621.97f * e / std::max(120.0f, pressure_hpa - 0.378f * e), 0.02f, 40.0f);
}

struct WeatherLevels {
    int lower, upper;
    float weight;
};

WeatherLevels weather_levels_at(double agl_m) {
    int l0 = 0;
    while (l0 < kWeatherLevelCount - 2 && agl_m > kWeatherLevelAglM[l0 + 1]) ++l0;
    const int l1 = std::min(kWeatherLevelCount - 1, l0 + 1);
    const float tz = static_cast<float>(std::clamp(
        (agl_m - kWeatherLevelAglM[l0]) /
        std::max(1.0f, kWeatherLevelAglM[l1] - kWeatherLevelAglM[l0]), 0.0, 1.0));
    return {l0, l1, tz};
}

double pressure_factor_at(double agl_m) {
    static const auto factors = [] {
        std::array<double, kWeatherLevelCount> values{};
        for (int i = 0; i < kWeatherLevelCount; ++i)
            values[i] = std::exp(-kWeatherLevelAglM[i] / 8500.0);
        return values;
    }();
    const auto [lower, upper, weight] = weather_levels_at(agl_m);
    return std::lerp(factors[lower], factors[upper], weight);
}

// Compute smoothed macro-terrain slopes with an O(1) separable box filter so
// orographic flow bends cleanly around ridges and valleys without 1-cell cliff jitter.
void build_flow_slopes(const std::vector<float> &height, int w, int h, float dx, float dy, int rad,
                       std::vector<float> &out_ge, std::vector<float> &out_gn) {
    const size_t cells = static_cast<size_t>(w) * h;
    out_ge.assign(cells, 0.0f);
    out_gn.assign(cells, 0.0f);
    if (w < 2 || h < 2 || height.size() != cells) return;
    rad = std::max(1, rad);
    std::vector<float> horiz(cells, 0.0f), smooth(cells, 0.0f);
    std::vector<float> prefix(static_cast<size_t>(std::max(w, h)) + 1, 0.0f);
    for (int y = 0; y < h; ++y) {
        const size_t row = static_cast<size_t>(y) * w;
        prefix[0] = 0.0f;
        for (int x = 0; x < w; ++x) prefix[x + 1] = prefix[x] + height[row + x];
        for (int x = 0; x < w; ++x) {
            const int lo = std::max(0, x - rad), hi = std::min(w - 1, x + rad);
            horiz[row + x] = (prefix[hi + 1] - prefix[lo]) / static_cast<float>(hi - lo + 1);
        }
    }
    for (int x = 0; x < w; ++x) {
        prefix[0] = 0.0f;
        for (int y = 0; y < h; ++y) prefix[y + 1] = prefix[y] + horiz[static_cast<size_t>(y) * w + x];
        for (int y = 0; y < h; ++y) {
            const int lo = std::max(0, y - rad), hi = std::min(h - 1, y + rad);
            smooth[static_cast<size_t>(y) * w + x] = (prefix[hi + 1] - prefix[lo]) / static_cast<float>(hi - lo + 1);
        }
    }
    for (int y = 0; y < h; ++y) {
        const int yd = std::max(0, y - 1), yu = std::min(h - 1, y + 1);
        const float inv_dy = 1.0f / std::max(1.0f, dy * (yu - yd));
        for (int x = 0; x < w; ++x) {
            const int xl = std::max(0, x - 1), xr = std::min(w - 1, x + 1);
            const size_t i = static_cast<size_t>(y) * w + x;
            out_ge[i] = (smooth[static_cast<size_t>(y) * w + xr] - smooth[static_cast<size_t>(y) * w + xl]) /
                        std::max(1.0f, dx * (xr - xl));
            out_gn[i] = (smooth[static_cast<size_t>(yu) * w + x] - smooth[static_cast<size_t>(yd) * w + x]) * inv_dy;
        }
    }
}

struct SynopticCoarseTable {
    static constexpr int kW = 25, kH = 19;
    std::array<IberianSynopticSample, kW * kH> samples{};
    float inv_span_e = 1.0f, inv_span_n = 1.0f;
    double min_e = 0.0, min_n = 0.0;

    void fill(double anchor_lat, double anchor_lon, double m_lat, double m_lon,
              double domain_min_e, double domain_min_n, double span_e, double span_n,
              float agl, double hours, int season, uint32_t seed, double year_frac = -1.0) {
        min_e = domain_min_e;
        min_n = domain_min_n;
        inv_span_e = static_cast<float>((kW - 1) / std::max(1.0, span_e));
        inv_span_n = static_cast<float>((kH - 1) / std::max(1.0, span_n));
        for (int y = 0; y < kH; ++y) {
            const double n = domain_min_n + span_n * y / (kH - 1);
            const double lat = anchor_lat + n / m_lat;
            for (int x = 0; x < kW; ++x) {
                const double e = domain_min_e + span_e * x / (kW - 1);
                const double lon = anchor_lon + e / m_lon;
                samples[static_cast<size_t>(y) * kW + x] =
                    sample_iberian_synoptic(lat, lon, agl, hours, season, seed, year_frac);
            }
        }
    }

    void coord_x(double e, int &x0, float &tx) const noexcept {
        const float gx = std::clamp(static_cast<float>(e - min_e) * inv_span_e, 0.0f, static_cast<float>(kW - 1));
        x0 = std::min(kW - 2, static_cast<int>(gx));
        tx = gx - static_cast<float>(x0);
    }
    void coord_y(double n, int &y0, float &ty) const noexcept {
        const float gy = std::clamp(static_cast<float>(n - min_n) * inv_span_n, 0.0f, static_cast<float>(kH - 1));
        y0 = std::min(kH - 2, static_cast<int>(gy));
        ty = gy - static_cast<float>(y0);
    }
    IberianSynopticSample sample_uv(int x0, int y0, float w00, float w10, float w01, float w11) const noexcept {
        const auto &a = samples[static_cast<size_t>(y0) * kW + x0];
        const auto &b = samples[static_cast<size_t>(y0) * kW + x0 + 1];
        const auto &c = samples[static_cast<size_t>(y0 + 1) * kW + x0];
        const auto &d = samples[static_cast<size_t>(y0 + 1) * kW + x0 + 1];
        return {
            {a.wind_mps.x * w00 + b.wind_mps.x * w10 + c.wind_mps.x * w01 + d.wind_mps.x * w11,
             a.wind_mps.y * w00 + b.wind_mps.y * w10 + c.wind_mps.y * w01 + d.wind_mps.y * w11},
            a.msl_pressure_hpa * w00 + b.msl_pressure_hpa * w10 + c.msl_pressure_hpa * w01 + d.msl_pressure_hpa * w11,
            a.sea_level_temp_c * w00 + b.sea_level_temp_c * w10 + c.sea_level_temp_c * w01 + d.sea_level_temp_c * w11,
            a.dewpoint_depression_c * w00 + b.dewpoint_depression_c * w10 + c.dewpoint_depression_c * w01 + d.dewpoint_depression_c * w11,
            a.synoptic_w_mps * w00 + b.synoptic_w_mps * w10 + c.synoptic_w_mps * w01 + d.synoptic_w_mps * w11
        };
    }
    float sample_temp_uv(int x0, int y0, float w00, float w10, float w01, float w11) const noexcept {
        const auto &a = samples[static_cast<size_t>(y0) * kW + x0];
        const auto &b = samples[static_cast<size_t>(y0) * kW + x0 + 1];
        const auto &c = samples[static_cast<size_t>(y0 + 1) * kW + x0];
        const auto &d = samples[static_cast<size_t>(y0 + 1) * kW + x0 + 1];
        return a.sea_level_temp_c * w00 + b.sea_level_temp_c * w10 + c.sea_level_temp_c * w01 + d.sea_level_temp_c * w11;
    }
    IberianSynopticSample sample(double e, double n) const noexcept {
        int x0 = 0, y0 = 0;
        float tx = 0.0f, ty = 0.0f;
        coord_x(e, x0, tx);
        coord_y(n, y0, ty);
        const float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
        const float w01 = (1.0f - tx) * ty,          w11 = tx * ty;
        return sample_uv(x0, y0, w00, w10, w01, w11);
    }
};

class SolverThreadPool {
public:
    static SolverThreadPool &instance() {
        static SolverThreadPool pool;
        return pool;
    }

    size_t worker_count() const noexcept { return workers_.size(); }

    template <typename Fn>
    void parallel_range(int begin, int end, size_t cells, Fn &&fn) {
        if (end <= begin) return;
        const int count = end - begin;
        if (cells < 16384 || count < 2 || workers_.empty()) {
            fn(begin, end);
            return;
        }
        std::unique_lock<std::mutex> dispatch_lk(dispatch_mtx_, std::try_to_lock);
        if (!dispatch_lk.owns_lock()) {
            fn(begin, end);
            return;
        }
        const int chunks = (count <= kWeatherLevelCount)
            ? count
            : std::min<int>(count, static_cast<int>(workers_.size() + 1) * 4);
        {
            std::lock_guard<std::mutex> lk(work_mtx_);
            begin_ = begin;
            count_ = count;
            chunks_ = chunks;
            next_chunk_.store(0, std::memory_order_relaxed);
            active_workers_ = static_cast<int>(workers_.size());
            task_fn_ = [](void *ctx, int a, int b) { (*static_cast<Fn *>(ctx))(a, b); };
            task_ctx_ = &fn;
            ++epoch_;
        }
        cv_work_.notify_all();
        drain_chunks();
        std::unique_lock<std::mutex> lk(work_mtx_);
        cv_done_.wait(lk, [&] { return active_workers_ == 0; });
        task_fn_ = nullptr;
        task_ctx_ = nullptr;
    }

private:
    SolverThreadPool() {
        const unsigned int hw = std::thread::hardware_concurrency();
        const unsigned int n = (hw > 1) ? std::min(hw, 12u) - 1u : 0u;
        workers_.reserve(n);
        for (unsigned int i = 0; i < n; ++i)
            workers_.emplace_back(&SolverThreadPool::worker_loop, this);
    }
    ~SolverThreadPool() {
        {
            std::lock_guard<std::mutex> lk(work_mtx_);
            stop_ = true;
            ++epoch_;
        }
        cv_work_.notify_all();
        for (auto &w : workers_) {
            if (w.joinable()) w.join();
        }
    }
    void drain_chunks() {
        for (;;) {
            const int c = next_chunk_.fetch_add(1, std::memory_order_relaxed);
            if (c >= chunks_) break;
            const int a = begin_ + static_cast<int>((static_cast<int64_t>(c) * count_) / chunks_);
            const int b = begin_ + static_cast<int>((static_cast<int64_t>(c + 1) * count_) / chunks_);
            task_fn_(task_ctx_, a, b);
        }
    }
    void worker_loop() {
        ScopedFlushDenormals worker_ftz_guard;
        uint64_t seen = 0;
        for (;;) {
            std::unique_lock<std::mutex> lk(work_mtx_);
            cv_work_.wait(lk, [&] { return stop_ || epoch_ != seen; });
            if (stop_) return;
            seen = epoch_;
            lk.unlock();
            drain_chunks();
            std::lock_guard<std::mutex> dlk(work_mtx_);
            if (--active_workers_ == 0) cv_done_.notify_one();
        }
    }
    std::mutex dispatch_mtx_;
    std::mutex work_mtx_;
    std::condition_variable cv_work_, cv_done_;
    std::vector<std::thread> workers_;
    void (*task_fn_)(void *, int, int) = nullptr;
    void *task_ctx_ = nullptr;
    int begin_ = 0, count_ = 0, chunks_ = 0;
    std::atomic<int> next_chunk_{0};
    int active_workers_ = 0;
    uint64_t epoch_ = 0;
    bool stop_ = false;
};

template <typename Fn>
void run_parallel_rows(int y_begin, int y_end, size_t cells, Fn &&fn) {
    SolverThreadPool::instance().parallel_range(y_begin, y_end, cells, std::forward<Fn>(fn));
}

} // namespace

RegionalAtmosphere::~RegionalAtmosphere() {
    shutdown();
}

bool RegionalAtmosphere::init(const PackReader *pack, bool create_gpu_tex) {
    shutdown();
    pack_ = pack;
    gpu_enabled_ = create_gpu_tex;
    if (!pack_) return false;
    // The shipped climate terrain is required even in a one-pack installation.
    constexpr char climate_path[] = "game/assets/weather/iberia_etopo60.png";
    std::unique_ptr<stbi_us, decltype(&stbi_image_free)> relief(
        stbi_load_16(climate_path, &climate_width_, &climate_height_, nullptr, 1), stbi_image_free);
    if (!relief || climate_width_ != 990 || climate_height_ != 585) {
        std::fprintf(stderr, "[WX] Missing or invalid Iberian climate terrain: %s\n", climate_path);
        return false;
    }
    climate_elevation_.assign(relief.get(), relief.get() + climate_width_ * climate_height_);
    // Fixed climate coordinates and terrain are independent of installed scenery.
    auto domain = std::make_shared<PackReader::WorldFrame>();
    domain->anchor_lat = std::midpoint(kIberiaSouth, kIberiaNorth);
    domain->anchor_lon = std::midpoint(kIberiaWest, kIberiaEast);
    nspain::meters_per_degree(domain->anchor_lat, domain->metres_lat, domain->metres_lon);
    weather_world_frame_ = domain;
    min_e_ = (kIberiaWest - domain->anchor_lon) * domain->metres_lon;
    min_n_ = (kIberiaSouth - domain->anchor_lat) * domain->metres_lat;
    span_e_ = (kIberiaEast - kIberiaWest) * domain->metres_lon;
    span_n_ = (kIberiaNorth - kIberiaSouth) * domain->metres_lat;
    domain_id_ = "ALL";
    active_lat_ = pack_->anchor_lat();
    active_lon_ = pack_->anchor_lon();
    const auto *region = pack_->find_region_at(active_lat_, active_lon_);
    active_region_id_ = region ? region->region_id : "";
    active_elevation_m_ = pack_->sample_elevation(active_lat_, active_lon_);
    last_model_history_sec_ = -1.0;
    model_history_.clear();

    choose_adaptive_grid();
    allocate_weather_textures();
    std::printf("[WX] Self-contained dynamic climate + CPU mesoscale solver\n");
    dirty_ = true;
    if (solver_seed_) {
        dryden_filter_ = StochasticDrydenFilter{};
        dryden_filter_.set_seed(*solver_seed_);
    }
    active_weather_init_ = false;
    active_weather_time_ = -1.0;
    update_refinement_center(active_lat_, active_lon_);
    solver_.season_override_ = season_override_;
    local_solver_.season_override_ = season_override_;
    const auto sun = simulation_sun(simulation_date_time(0.0, season_override_), active_lat_, active_lon_);
    update_field(sun.direction, 0.0, true, 0.28f);
    return true;
}

void RegionalAtmosphere::sync_region(double lat_deg, double lon_deg) {
    if (!pack_) return;
    const auto *region = pack_->find_region_at(lat_deg, lon_deg);
    const std::string region_id = region ? region->region_id : "";
    const double elevation = pack_->sample_elevation(lat_deg, lon_deg);
    const bool region_changed = region_id != active_region_id_;
    active_lat_ = lat_deg;
    active_lon_ = lon_deg;
    if (region_changed || std::abs(active_elevation_m_ - elevation) > 1.0) active_elevation_m_ = elevation;
    active_region_id_ = region_id;
    // The flight loop reanchors the local tile. Scenery transitions leave R0 in place.
}

void RegionalAtmosphere::shutdown() {
    if (weather_init_future_.valid()) {
        weather_init_future_.wait();
        try { weather_init_future_.get(); } catch (...) {}
    }
    weather_init_pending_ = false;
    weather_terrain_upload_pending_ = false;
    stop_weather_worker();
    if (field_tex_) { glDeleteTextures(1, &field_tex_); field_tex_ = 0; }
    if (previous_field_tex_) glDeleteTextures(1, &previous_field_tex_);
    if (previous_local_field_tex_) glDeleteTextures(1, &previous_local_field_tex_);
    previous_field_tex_ = previous_local_field_tex_ = 0;
    uploaded_weather_generation_ = uploaded_local_weather_generation_ = uploaded_local_terrain_generation_ = 0;
    field_transition_start_ = -1.0;
    if (terrain_field_tex_) { glDeleteTextures(1, &terrain_field_tex_); terrain_field_tex_ = 0; }
    if (local_field_tex_) { glDeleteTextures(1, &local_field_tex_); local_field_tex_ = 0; }
    if (local_terrain_tex_) { glDeleteTextures(1, &local_terrain_tex_); local_terrain_tex_ = 0; }
    texture_grid_w_ = texture_grid_h_ = 0;
    local_texture_grid_w_ = local_texture_grid_h_ = 0;
    weather_model_ready_ = false;
    weather_textures_ready_ = false;
    weather_model_time_ = -1.0;
    weather_model_accum_ = 0.0;
    solver_ = {};
    local_solver_ = {};
    frame_weather_ = {};
    pending_weather_ = {};
    staging_weather_ = {};
    handoff_weather_ = {};
    handoff_start_time_ = -1.0;
    weather_world_frame_.reset();
    climate_elevation_.clear();
    terrain_upload_.clear();
}

bool RegionalAtmosphere::poll_weather_model_initialization() {
    if (!weather_init_pending_) return true;
    if (!weather_init_future_.valid() ||
        weather_init_future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    weather_init_future_.get();
    weather_init_pending_ = false;
    finish_weather_model_initialization();
    return true;
}

void RegionalAtmosphere::finish_pending_initialization() {
    if (!weather_init_pending_) return;
    if (weather_init_future_.valid()) weather_init_future_.wait();
    poll_weather_model_initialization();
}

bool RegionalAtmosphere::poll_pending_initialization() {
    return poll_weather_model_initialization();
}

void RegionalAtmosphere::finish_weather_model_initialization() {
    weather_model_ready_ = true;
    if (gpu_enabled_ && terrain_field_tex_ && weather_terrain_upload_pending_ &&
        terrain_upload_.size() == static_cast<size_t>(grid_w_) * grid_h_) {
        glTextureSubImage2D(terrain_field_tex_, 0, 0, 0, grid_w_, grid_h_, GL_RED, GL_FLOAT,
                            terrain_upload_.data());
    }
    weather_terrain_upload_pending_ = false;
    latch_weather();
    upload_field(frame_weather_.solved_time, true);
    weather_textures_ready_ = true;
    if (!handoff_weather_.grid.empty() && handoff_start_time_ < 0.0)
        handoff_start_time_ = frame_weather_.solved_time;
}

void RegionalAtmosphere::set_regime(WindRegime r) {
    set_manual_weather_override(true);
    if (r != regime_) { regime_ = r; dirty_ = true; }
}

void RegionalAtmosphere::set_initial_condition(const WeatherInitialCondition &ic) {
    initial_condition_ = ic;
    initial_condition_.active = true;
    set_manual_weather_override(true);
    dirty_ = true;
}

void RegionalAtmosphere::clear_initial_condition() {
    initial_condition_ = {};
    dirty_ = true;
}

void RegionalAtmosphere::cycle_regime() {
    set_regime(static_cast<WindRegime>((static_cast<int>(regime_) + 1) % static_cast<int>(WindRegime::COUNT)));
}

const char *RegionalAtmosphere::regime_name() const {
    if (!manual_weather_override_) return "Terrain-driven circulation";
    if (regime_ == WindRegime::WINTER_ICING) return "Pyrenean Winter Icing & Snow";
    return weather_regime_name(static_cast<int>(regime_));
}
const char *RegionalAtmosphere::regime_short() const {
    if (!manual_weather_override_) return "DYNAMIC";
    switch (regime_) {
        case WindRegime::PYRENEAN_THERMAL: return "THERMAL";
        case WindRegime::CIERZO_NW:        return "CIERZO NW";
        case WindRegime::FOEHN_SUR:        return "FOEHN SUR";
        case WindRegime::KATABATIC_DAWN:   return "DAWN FOG";
        case WindRegime::CONVECTIVE_STORM: return "STORM CELL";
        case WindRegime::WINTER_ICING:     return "WINTER ICE";
        default:                           return "VFR";
    }
}

namespace {

uint32_t hardware_entropy_seed(const void *salt) {
    std::random_device rd;
    uint64_t t = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    uint64_t p = reinterpret_cast<uintptr_t>(salt);
    uint64_t h = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd()) ^ t ^ (p * 0x9e3779b97f4a7c15ULL);
    h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27; h *= 0x94d049bb133111ebULL;
    return static_cast<uint32_t>(h ^ (h >> 31));
}

} // namespace

StochasticDrydenFilter::StochasticDrydenFilter() : rng_(hardware_entropy_seed(this)) {}

DrydenGustSample StochasticDrydenFilter::step(double dt_sec, double tas_mps, double agl_m,
                                              double sigma_u, double sigma_v, double sigma_w,
                                              double wingspan_m) {
    const double dt = std::clamp(dt_sec, 1e-4, 0.05);
    const double va = std::max(10.0, tas_mps);
    const double h = std::max(6.0, agl_m);
    const double b = std::max(4.0, wingspan_m);

    // MIL-F-8785C altitude-dependent integral length scales (boundary layer -> 533 m free atmosphere).
    const double low_blend = std::clamp((h - 305.0) / 305.0, 0.0, 1.0);
    const double lw_low = std::max(8.0, h);
    const double lu_low = h / std::pow(0.177 + 0.0027 * h, 1.2);
    const double lw = std::lerp(lw_low, 533.0, low_blend);
    const double lu = std::lerp(std::clamp(lu_low, 12.0, 533.0), 533.0, low_blend);
    const double lv = lu;

    // 1st-order Dryden longitudinal gust u_g (exact OU transition, preserves variance sigma_u^2).
    const double tau_u = std::max(0.25, lu / va);
    const double a_u = std::exp(-dt / tau_u);
    u_s_ = a_u * u_s_ + std::sqrt(std::max(0.0, 1.0 - a_u * a_u)) * norm_(rng_);

    // Critically-damped 2nd-order Dryden lateral & vertical gusts (cascaded OU -> exact C^1 variance = sigma^2).
    const double om_v = std::sqrt(3.0) * va / std::max(12.0, lv);
    const double a_v = std::exp(-dt * om_v);
    v_s1_ = a_v * v_s1_ + std::sqrt(std::max(0.0, 1.0 - a_v * a_v)) * norm_(rng_);
    v_s2_ = a_v * v_s2_ + (1.0 - a_v) * v_s1_;

    const double om_w = std::sqrt(3.0) * va / std::max(8.0, lw);
    const double a_w = std::exp(-dt * om_w);
    w_s1_ = a_w * w_s1_ + std::sqrt(std::max(0.0, 1.0 - a_w * a_w)) * norm_(rng_);
    w_s2_ = a_w * w_s2_ + (1.0 - a_w) * w_s1_;

    const double ug = std::clamp(sigma_u * u_s_, -18.0, 18.0);
    const double vg = std::clamp(sigma_v * std::sqrt(2.0) * v_s2_, -18.0, 18.0);
    const double wg = std::clamp(sigma_w * std::sqrt(2.0) * w_s2_, -14.0, 14.0);

    // MIL-F-8785C wingspan-filtered rolling gust rate p_g + aerodynamic pitch/yaw eddy rates from C^1 dw/dt, dv/dt.
    const double tau_p = std::max(0.14, (4.0 * b) / (PI_D * va));
    const double a_p = std::exp(-dt / tau_p);
    p_s_ = a_p * p_s_ + std::sqrt(std::max(0.0, 1.0 - a_p * a_p)) * norm_(rng_);
    const double sigma_p = (sigma_w / b) * 0.72 * std::pow(std::max(0.25, (PI_D * lw) / (4.0 * b)), -1.0 / 6.0);
    const double pg = std::clamp(sigma_p * p_s_, -0.55, 0.55);

    const double dw_dt = (wg - prev_wg_) / dt;
    const double dv_dt = (vg - prev_vg_) / dt;
    prev_wg_ = wg;
    prev_vg_ = vg;
    // Low-pass over airframe length (~8 m) into angular gust rates.
    const double a_qr = std::exp(-dt * (va / 9.0));
    const double qg_raw = std::clamp(-dw_dt / va * 0.65, -0.35, 0.35);
    const double rg_raw = std::clamp(dv_dt / va * 0.50, -0.30, 0.30);
    last_.qg_rps = std::lerp(qg_raw, last_.qg_rps, a_qr);
    last_.rg_rps = std::lerp(rg_raw, last_.rg_rps, a_qr);
    last_.ug_mps = ug;
    last_.vg_mps = vg;
    last_.wg_mps = wg;
    last_.pg_rps = pg;
    return last_;
}

void RegionalAtmosphere::WeatherSolver::spawn_dynamic_cell(DynamicCell &c, bool initial_spread) {
    std::uniform_real_distribution<float> u01(0.0f, 1.0f);
    const bool storm = (regime_ == WindRegime::CONVECTIVE_STORM) || (synoptic_weather_.storm_int > 0.48f);
    const bool winter = (regime_ == WindRegime::WINTER_ICING);
    const bool foehn = (regime_ == WindRegime::FOEHN_SUR);
    const size_t cells = static_cast<size_t>(grid_w_ * grid_h_);
    const size_t l2_off = 2 * cells;

    // Stochastically pick the most convectively unstable / moist point among 8 random candidates in the domain.
    float best_score = -1e9f;
    int best_x = grid_w_ / 2, best_y = grid_h_ / 2;
    for (int k = 0; k < 8; ++k) {
        int rx = 12 + static_cast<int>(u01(solver_rng_) * (grid_w_ - 24));
        int ry = 12 + static_cast<int>(u01(solver_rng_) * (grid_h_ - 24));
        size_t idx = static_cast<size_t>(ry) * grid_w_ + rx;
        float score = u01(solver_rng_) * 2.2f;
        if (weather_grid_.size() >= (l2_off + cells)) {
            const auto &mid = weather_grid_[l2_off + idx];
            score += 1.8f * mid.cloud_fraction + 0.5f * mid.liquid_gkg +
                     0.35f * std::clamp(mid.w, 0.0f, 2.0f);
        }
        if (score > best_score) {
            best_score = score;
            best_x = rx;
            best_y = ry;
        }
    }
    c.east_m = static_cast<float>(min_e_ + span_e_ * best_x / (grid_w_ - 1.0));
    c.north_m = static_cast<float>(min_n_ + span_n_ * best_y / (grid_h_ - 1.0));
    if (weather_grid_.size() >= (l2_off + cells)) {
        const auto &sc = weather_grid_[l2_off + static_cast<size_t>(best_y) * grid_w_ + best_x];
        c.vel_e = sc.u;
        c.vel_n = sc.v;
    } else {
        const double dir = synoptic_weather_.wind_dir_from_deg * DEG2RAD_D;
        c.vel_e = static_cast<float>(-std::sin(dir) * std::clamp(synoptic_weather_.wind_speed_10m_mps * 1.35f, 6.0f, 24.0f));
        c.vel_n = static_cast<float>(-std::cos(dir) * std::clamp(synoptic_weather_.wind_speed_10m_mps * 1.35f, 6.0f, 24.0f));
    }
    c.radius_m = (7200.0f + u01(solver_rng_) * 6200.0f) * (winter ? 1.30f : 1.0f);
    c.phase = initial_spread ? (0.14f + u01(solver_rng_) * 0.72f) : 0.02f;
    c.period_s = 540.0f + u01(solver_rng_) * 540.0f;
    const float regime_scale = storm ? 1.15f : (winter ? 0.62f : (foehn ? 0.48f : 0.24f));
    c.peak_rain = (18.0f + u01(solver_rng_) * 16.0f) * regime_scale;
    c.peak_updraft = (3.6f + u01(solver_rng_) * 2.8f) * (storm ? 1.15f : (winter ? 0.55f : 0.72f));
    c.lightning_flash = 0.0f;
    c.lightning_cooldown = 2.0f + u01(solver_rng_) * 8.0f;
}

void RegionalAtmosphere::WeatherSolver::seed_dynamic_cells() {
    if (source == WeatherSource::Dynamic) {
        dyn_cell_count_ = 0;
        return;
    }
    const bool storm = (regime_ == WindRegime::CONVECTIVE_STORM) || (synoptic_weather_.storm_int > 0.48f);
    const bool winter = (regime_ == WindRegime::WINTER_ICING);
    const bool foehn = (regime_ == WindRegime::FOEHN_SUR);
    dyn_cell_count_ = storm ? 6 : (winter ? 5 : (foehn ? 4 : 3));
    for (int i = 0; i < 6; ++i) spawn_dynamic_cell(dyn_cells_[i], true);
}

void RegionalAtmosphere::WeatherSolver::advance_dynamic_cells(float dt, float solar) {
    if (dyn_cell_count_ <= 0 || weather_grid_.empty()) return;
    std::uniform_real_distribution<float> u01(0.0f, 1.0f);
    const size_t cells = static_cast<size_t>(grid_w_ * grid_h_);
    const size_t l1_off = cells, l2_off = 2 * cells;
    const float span_e = static_cast<float>(std::max(10000.0, span_e_));
    const float span_n = static_cast<float>(std::max(10000.0, span_n_));

    for (int i = 0; i < dyn_cell_count_; ++i) {
        auto &c = dyn_cells_[i];
        // Sample real mid-tropospheric steering wind (lev=2, 1800m AGL) directly from the solved PDE grid!
        int gx = std::clamp(static_cast<int>((c.east_m - min_e_) / span_e * (grid_w_ - 1)), 1, grid_w_ - 2);
        int gy = std::clamp(static_cast<int>((c.north_m - min_n_) / span_n * (grid_h_ - 1)), 1, grid_h_ - 2);
        size_t idx = static_cast<size_t>(gy) * grid_w_ + gx;
        const auto &steer = weather_grid_[l2_off + idx];
        const auto &conv = weather_grid_[l1_off + idx];
        c.vel_e = std::lerp(c.vel_e, steer.u, std::clamp(dt * 0.25f, 0.0f, 0.5f));
        c.vel_n = std::lerp(c.vel_n, steer.v, std::clamp(dt * 0.25f, 0.0f, 0.5f));
        c.east_m += c.vel_e * dt;
        c.north_m += c.vel_n * dt;

        // Instability & ridge feedback: moist updrafts sustain cells; dry Foehn descent decays them faster!
        const float qsat = saturation_mixing_ratio_gkg(conv.temp_c, conv.pressure_hpa);
        const float rh = conv.vapor_gkg / std::max(0.1f, qsat);
        const float growth_mod = std::clamp(1.18f - rh * 0.35f - std::max(0.0f, conv.w) * 0.08f - solar * 0.08f, 0.55f, 1.55f);
        if (c.forced) {
            c.phase = 0.45f + 0.10f * std::sin(c.phase * PI_F);
        } else {
            c.phase += (dt / std::max(240.0f, c.period_s)) * growth_mod;
        }

        const bool out_of_domain = (c.east_m < min_e_ - c.radius_m || c.east_m > min_e_ + span_e + c.radius_m ||
                                    c.north_m < min_n_ - c.radius_m || c.north_m > min_n_ + span_n + c.radius_m);
        if (!c.forced && (c.phase >= 1.0f || out_of_domain)) {
            spawn_dynamic_cell(c, false);
            continue;
        }

        // True Poisson stochastic lightning driven by cell maturity & rain/updraft charge separation!
        const float life = std::sin(c.phase * PI_F);
        c.lightning_flash = std::max(0.0f, c.lightning_flash - dt * 3.8f);
        c.lightning_cooldown = std::max(0.0f, c.lightning_cooldown - dt);
        const float eff_rain = c.peak_rain * life;
        if (eff_rain > 11.0f && c.lightning_cooldown <= 0.0f) {
            const float rate_hz = std::clamp((eff_rain - 10.0f) * 0.012f, 0.02f, 0.22f);
            if (u01(solver_rng_) < (1.0f - std::exp(-rate_hz * dt))) {
                c.lightning_flash = 0.72f + u01(solver_rng_) * 0.28f;
                c.lightning_cooldown = 2.5f + u01(solver_rng_) * 9.5f;
            }
        }
    }
}

void RegionalAtmosphere::evaluate_dynamic_cells(
    const WeatherPublication &frame, double east_m, double north_m, double agl_m,
    float &out_cloud_add, float &out_rain_add, float &out_w_add,
    float &out_outflow_e, float &out_outflow_n, float &out_tke_add
) {
    out_cloud_add = out_rain_add = out_w_add = out_outflow_e = out_outflow_n = out_tke_add = 0.0f;
    const auto &snap = frame.cells;
    const int count = frame.cell_count;
    if (count <= 0) return;
    const float base_severity = std::clamp(
        std::max(frame.forcing.storm_int, frame.forcing.precip) * 0.75f +
        ((frame.regime == WindRegime::CONVECTIVE_STORM) ? 0.65f :
         (frame.regime == WindRegime::WINTER_ICING) ? 0.55f :
         (frame.regime == WindRegime::FOEHN_SUR) ? 0.30f : 0.14f), 0.05f, 1.25f);

    for (int i = 0; i < count; ++i) {
        const auto &c = snap[i];
        const float de = static_cast<float>(east_m) - c.east_m;
        const float dn = static_cast<float>(north_m) - c.north_m;
        const float r2 = de * de + dn * dn;
        const float max_r = c.radius_m * 1.45f;
        if (r2 > max_r * max_r) continue;

        const float life = std::sin(std::clamp(c.phase, 0.0f, 1.0f) * PI_F);
        if (life < 0.06f) continue;

        const float dist = std::sqrt(r2);
        const float core = std::exp(-r2 / std::max(1e6f, c.radius_m * c.radius_m * 0.42f));
        const float sev = c.forced ? 1.0f : base_severity;
        const float env = smooth01(max_r, c.radius_m * 0.35f, dist) * life * sev;

        out_cloud_add += env * c.forced_cloud_add;
        const float rain_h = 1.0f - smooth01(2200.0f, 4200.0f, static_cast<float>(agl_m));
        const float rain_here = c.peak_rain * core * life * sev * rain_h;
        out_rain_add += rain_here;

        // Mature cells have strong updraft on leading edge + cold rain-cooled downdraft core!
        const float downdraft = smooth01(0.45f, 0.85f, c.phase) * core * c.peak_updraft * 0.95f * sev;
        const float updraft = (1.0f - smooth01(0.55f, 0.92f, c.phase)) * env * c.peak_updraft * 0.85f;
        out_w_add += (updraft - downdraft) * (1.0f - smooth01(3400.0f, 5200.0f, static_cast<float>(agl_m)));

        // Low-level cold-pool radial outflow gust front beneath rain shaft (< 950m AGL)
        if (agl_m < 950.0 && dist > 120.0f && rain_here > 1.5f) {
            const float ring = smooth01(0.0f, c.radius_m * 0.55f, dist) * (1.0f - smooth01(c.radius_m * 0.65f, max_r, dist));
            const float gust = ring * std::min(11.0f, rain_here * 0.38f) * (1.0f - static_cast<float>(agl_m) / 950.0f);
            out_outflow_e += (de / dist) * gust;
            out_outflow_n += (dn / dist) * gust;
        }
        out_tke_add += env * (0.28f + std::min(0.55f, rain_here * 0.025f));
    }
}

float RegionalAtmosphere::lightning_flash_at(double east_m, double north_m, double /*sim_time_sec*/) const {
    if (frame_regime() != WindRegime::CONVECTIVE_STORM && frame_forcing().storm_int < 0.45f && active_weather_.precip < 0.45f)
        return 0.0f;
    if (!has_model()) return 0.0f;
    const auto &snap = frame_weather_.cells;
    const int count = frame_weather_.cell_count;
    float flash = 0.0f;
    for (int i = 0; i < count; ++i) {
        const auto &c = snap[i];
        if (c.lightning_flash <= 0.01f) continue;
        const float dist = std::hypot(static_cast<float>(east_m) - c.east_m, static_cast<float>(north_m) - c.north_m);
        if (dist > 38000.0f) continue;
        const float prox = 1.0f - smooth01(6000.0f, 38000.0f, dist);
        flash = std::max(flash, c.lightning_flash * prox);
    }
    return std::clamp(flash, 0.0f, 1.0f);
}

float RegionalAtmosphere::field_blend(double sim_time) const {
    if (field_transition_start_ < 0.0 || sim_time < field_transition_start_) return 1.0f;
    return std::clamp(static_cast<float>((sim_time - field_transition_start_) / 0.25), 0.0f, 1.0f);
}

static GLuint allocate_field_texture(int width, int height) {
    GLuint tex = 0;
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &tex);
    glTextureStorage3D(tex, 1, GL_RGBA16F, width, height, kWeatherTextureLayers);
    glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return tex;
}

void RegionalAtmosphere::upload_field(double sim_time, bool reset) {
    if (!gpu_enabled_ || !has_model() || frame_weather_.field.empty()) return;
    const auto &frame = frame_weather_;
    if (uploaded_weather_generation_ == frame.generation) return;
    const bool new_tile = frame.local_terrain_generation != uploaded_local_terrain_generation_;
    // Coalesce early worker results until the current pair finishes. Physics and
    // the World map can already consume the newest publication.
    if (!reset && !new_tile && field_blend(sim_time) < 1.0f) return;
    allocate_local_weather_textures();
    const bool interpolate = !reset && !new_tile && uploaded_weather_generation_ != 0;
    field_transition_start_ = interpolate ? sim_time : -1.0;
    std::swap(field_tex_, previous_field_tex_);
    glTextureSubImage3D(field_tex_, 0, 0, 0, 0, frame.grid_w, frame.grid_h, kWeatherTextureLayers,
                        GL_RGBA, GL_HALF_FLOAT, frame.field.data());
    ++field_uploads_;
    if (local_field_tex_ && !frame.local_field.empty()) {
        std::swap(local_field_tex_, previous_local_field_tex_);
        glTextureSubImage3D(local_field_tex_, 0, 0, 0, 0, frame.local_grid_w, frame.local_grid_h,
                            kWeatherTextureLayers, GL_RGBA, GL_HALF_FLOAT, frame.local_field.data());
        if (new_tile || !uploaded_local_weather_generation_) {
            glTextureSubImage2D(local_terrain_tex_, 0, 0, 0, frame.local_grid_w, frame.local_grid_h,
                                GL_RED, GL_FLOAT, frame.local_terrain.data());
        }
        uploaded_local_weather_generation_ = frame.generation;
        ++field_uploads_;
    }
    uploaded_local_terrain_generation_ = frame.local_terrain_generation;
    uploaded_weather_generation_ = frame.generation;
}

void RegionalAtmosphere::allocate_weather_textures() {
    if (!gpu_enabled_ || (field_tex_ && terrain_field_tex_ &&
                          texture_grid_w_ == grid_w_ && texture_grid_h_ == grid_h_)) return;
    if (field_tex_) glDeleteTextures(1, &field_tex_);
    if (terrain_field_tex_) glDeleteTextures(1, &terrain_field_tex_);
    if (previous_field_tex_) glDeleteTextures(1, &previous_field_tex_);
    field_tex_ = allocate_field_texture(grid_w_, grid_h_);
    previous_field_tex_ = allocate_field_texture(grid_w_, grid_h_);
    glCreateTextures(GL_TEXTURE_2D, 1, &terrain_field_tex_);
    glTextureStorage2D(terrain_field_tex_, 1, GL_R32F, grid_w_, grid_h_);
    glTextureParameteri(terrain_field_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(terrain_field_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(terrain_field_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(terrain_field_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    texture_grid_w_ = grid_w_;
    texture_grid_h_ = grid_h_;
}

void RegionalAtmosphere::allocate_local_weather_textures() {
    const int width = frame_weather_.local_grid_w;
    const int height = frame_weather_.local_grid_h;
    if (!gpu_enabled_ || width <= 0 || height <= 0) {
        if (local_field_tex_) glDeleteTextures(1, &local_field_tex_);
        if (local_terrain_tex_) glDeleteTextures(1, &local_terrain_tex_);
        if (previous_local_field_tex_) glDeleteTextures(1, &previous_local_field_tex_);
        local_field_tex_ = local_terrain_tex_ = previous_local_field_tex_ = 0;
        local_texture_grid_w_ = local_texture_grid_h_ = 0;
        uploaded_local_weather_generation_ = 0;
        uploaded_local_terrain_generation_ = 0;
        return;
    }
    if (local_field_tex_ && local_terrain_tex_ &&
        local_texture_grid_w_ == width && local_texture_grid_h_ == height) return;
    if (local_field_tex_) glDeleteTextures(1, &local_field_tex_);
    if (local_terrain_tex_) glDeleteTextures(1, &local_terrain_tex_);
    if (previous_local_field_tex_) glDeleteTextures(1, &previous_local_field_tex_);
    local_field_tex_ = allocate_field_texture(width, height);
    previous_local_field_tex_ = allocate_field_texture(width, height);
    glCreateTextures(GL_TEXTURE_2D, 1, &local_terrain_tex_);
    glTextureStorage2D(local_terrain_tex_, 1, GL_R32F, width, height);
    glTextureParameteri(local_terrain_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(local_terrain_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(local_terrain_tex_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(local_terrain_tex_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    local_texture_grid_w_ = width;
    local_texture_grid_h_ = height;
    uploaded_local_weather_generation_ = 0;
    uploaded_local_terrain_generation_ = 0;
}

Vec2 RegionalAtmosphere::sample_climate_terrain(double latitude, double longitude) const {
    const double x = std::clamp((longitude - kIberiaWest) / (kIberiaEast - kIberiaWest) *
                                climate_width_ - 0.5, 0.0, climate_width_ - 1.0);
    const double y = std::clamp((kIberiaNorth - latitude) / (kIberiaNorth - kIberiaSouth) *
                                climate_height_ - 0.5, 0.0, climate_height_ - 1.0);
    const int ix = std::min(static_cast<int>(x), climate_width_ - 2);
    const int iy = std::min(static_cast<int>(y), climate_height_ - 2);
    const float tx = static_cast<float>(x - ix), ty = static_cast<float>(y - iy);
    const auto *pixels = climate_elevation_.data() + static_cast<size_t>(iy) * climate_width_ + ix;
    // Sea pixels store zero. Land pixels store rounded elevation plus one.
    const auto decode = [](uint16_t cell) -> Vec2 {
        return cell ? Vec2{static_cast<float>(cell - 1), 0.0f} : Vec2{0.0f, 1.0f};
    };
    const Vec2 nw = decode(pixels[0]), ne = decode(pixels[1]);
    const Vec2 sw = decode(pixels[climate_width_]), se = decode(pixels[climate_width_ + 1]);
    return {std::lerp(std::lerp(nw.x, ne.x, tx), std::lerp(sw.x, se.x, tx), ty),
            std::lerp(std::lerp(nw.y, ne.y, tx), std::lerp(sw.y, se.y, tx), ty)};
}

double RegionalAtmosphere::compute_terrain_complexity() const {
    // Coarse DEM probe. Flat terrain needs fewer points; folded high-relief terrain
    // needs more. Sampling is local/offline and never uses an external weather feed.
    constexpr int sx = 25, sy = 19;
    std::vector<float> height(static_cast<size_t>(sx) * sy);
    for (int y = 0; y < sy; ++y) {
        const double lat = std::lerp(kIberiaSouth, kIberiaNorth, static_cast<double>(y) / (sy - 1));
        for (int x = 0; x < sx; ++x) {
            const double lon = std::lerp(kIberiaWest, kIberiaEast, static_cast<double>(x) / (sx - 1));
            height[static_cast<size_t>(y) * sx + x] = sample_climate_terrain(lat, lon).x;
        }
    }
    const double dx = span_e_ / (sx - 1);
    const double dy = span_n_ / (sy - 1);
    double slope_sum = 0.0;
    double hmin = height.front(), hmax = height.front();
    int samples = 0;
    for (int y = 0; y < sy; ++y) {
        for (int x = 0; x < sx; ++x) {
            const size_t i = static_cast<size_t>(y) * sx + x;
            hmin = std::min(hmin, static_cast<double>(height[i]));
            hmax = std::max(hmax, static_cast<double>(height[i]));
            const int xl = std::max(0, x - 1), xr = std::min(sx - 1, x + 1);
            const int yd = std::max(0, y - 1), yu = std::min(sy - 1, y + 1);
            const double gx = (height[static_cast<size_t>(y) * sx + xr] - height[static_cast<size_t>(y) * sx + xl]) /
                              std::max(1.0, dx * (xr - xl));
            const double gy = (height[static_cast<size_t>(yu) * sx + x] - height[static_cast<size_t>(yd) * sx + x]) /
                              std::max(1.0, dy * (yu - yd));
            slope_sum += std::hypot(gx, gy);
            ++samples;
        }
    }
    const double mean_slope = samples > 0 ? slope_sum / samples : 0.0;
    const double relief = (hmax - hmin) / 1200.0;
    return std::clamp(0.62 * mean_slope / 0.12 + 0.38 * relief, 0.0, 1.0);
}

void RegionalAtmosphere::choose_adaptive_grid() {
    const double complexity = compute_terrain_complexity();

    int gw = GRID_W, gh = GRID_H;
    if (complexity < 0.30) { gw = 256; gh = 192; }
    else if (complexity < 0.72) { gw = 384; gh = 288; }
    else { gw = 512; gh = 384; }
    terrain_complexity_ = complexity;
    adaptive_local_enabled_ = map_export_step_sec_ == 0.0f;
    local_terrain_complexity_ = complexity;
    local_resolution_ = 192;
    local_span_m_ = 8000.0;

    grid_w_ = gw;
    grid_h_ = gh;
    std::printf("[WX] Terrain-adaptive mesh: complexity %.2f -> R0 %dx%d\n",
                complexity, grid_w_, grid_h_);
}

double RegionalAtmosphere::compute_local_terrain_complexity(double center_lat, double center_lon, double span_m) const {
    if (!pack_) return terrain_complexity_;
    constexpr int s = 13;
    std::vector<float> height(static_cast<size_t>(s) * s);
    double m_lat = 111132.0, m_lon = 85000.0;
    nspain::meters_per_degree(center_lat, m_lat, m_lon);
    const double d_lat = span_m / m_lat;
    const double d_lon = span_m / m_lon;
    for (int y = 0; y < s; ++y) {
        const double lat = center_lat + ((static_cast<double>(y) / (s - 1)) - 0.5) * d_lat;
        for (int x = 0; x < s; ++x) {
            const double lon = center_lon + ((static_cast<double>(x) / (s - 1)) - 0.5) * d_lon;
            height[static_cast<size_t>(y) * s + x] = pack_->find_region_at(lat, lon)
                ? static_cast<float>(pack_->sample_elevation(lat, lon))
                : sample_climate_terrain(lat, lon).x;
        }
    }
    const double dx = span_m / (s - 1);
    double slope_sum = 0.0;
    double hmin = height.front(), hmax = height.front();
    for (int y = 0; y < s; ++y) {
        for (int x = 0; x < s; ++x) {
            const size_t i = static_cast<size_t>(y) * s + x;
            hmin = std::min(hmin, static_cast<double>(height[i]));
            hmax = std::max(hmax, static_cast<double>(height[i]));
            const int xl = std::max(0, x - 1), xr = std::min(s - 1, x + 1);
            const int yd = std::max(0, y - 1), yu = std::min(s - 1, y + 1);
            const double gx = (height[static_cast<size_t>(y) * s + xr] - height[static_cast<size_t>(y) * s + xl]) /
                              std::max(1.0, dx * (xr - xl));
            const double gy = (height[static_cast<size_t>(yu) * s + x] - height[static_cast<size_t>(yd) * s + x]) /
                              std::max(1.0, dx * (yu - yd));
            slope_sum += std::hypot(gx, gy);
        }
    }
    const double mean_slope = slope_sum / static_cast<double>(s * s);
    const double relief = (hmax - hmin) / 900.0;
    return std::clamp(0.62 * mean_slope / 0.14 + 0.38 * relief, 0.0, 1.0);
}

void RegionalAtmosphere::update_refinement_center(double aircraft_lat, double aircraft_lon) {
    if (weather_init_pending_ || !adaptive_local_enabled_) return;
    refinement_center_lat_ = aircraft_lat;
    refinement_center_lon_ = aircraft_lon;
    if (!pack_) {
        local_refinement_pending_ = true;
        return;
    }
    const auto &frame = weather_world_frame_;
    if (!frame) return;
    const bool terrain_available = aircraft_lon >= kIberiaWest && aircraft_lon <= kIberiaEast &&
        aircraft_lat >= kIberiaSouth && aircraft_lat <= kIberiaNorth && pack_->find_region_at(aircraft_lat, aircraft_lon);
    if (!terrain_available) {
        if (frame_weather_.local_grid_w > 0) local_refinement_pending_ = true;
        return;
    }
    const double east = (aircraft_lon - frame->anchor_lon) * frame->metres_lon;
    const double north = (aircraft_lat - frame->anchor_lat) * frame->metres_lat;
    // Keep the terrain-adaptive high-resolution tile tightly around the aircraft
    // so its grid resolves valley-scale terrain instead of spending cells broadly.
    const double kLocalSpanM = local_span_m_;
    const bool same_anchor = std::abs(frame_weather_.anchor_lat - frame->anchor_lat) < 1e-7 &&
                             std::abs(frame_weather_.anchor_lon - frame->anchor_lon) < 1e-7;
    const bool inside = frame_weather_.local_grid_w > 0 && same_anchor &&
        std::abs(east - local_center_e_) < kLocalSpanM * 0.45 &&
        std::abs(north - local_center_n_) < kLocalSpanM * 0.45;
    if (inside && !local_refinement_pending_) return;
    if (local_refinement_pending_ && std::abs(east - local_center_e_) < 1.0 &&
        std::abs(north - local_center_n_) < 1.0) return;
    stop_weather_worker();
    local_center_e_ = east;
    local_center_n_ = north;
    local_refinement_pending_ = true;
}

Vec4 RegionalAtmosphere::local_domain_bounds() const {
    if (!weather_textures_ready_ || frame_weather_.local_grid_w <= 0 || frame_weather_.local_span_e <= 0.0 ||
        frame_weather_.local_span_n <= 0.0) return {};
    return render_domain_bounds(frame_weather_.local_min_e, frame_weather_.local_min_n,
                                frame_weather_.local_span_e, frame_weather_.local_span_n);
}

Vec4 RegionalAtmosphere::domain_bounds() const {
    if (!weather_textures_ready_) return {};
    return render_domain_bounds(frame_weather_.min_e, frame_weather_.min_n,
                                frame_weather_.span_e, frame_weather_.span_n);
}

RegionalAtmosphere::RenderTransform RegionalAtmosphere::render_transform() const {
    const auto terrain = pack_->world_frame();
    const auto &f = frame_weather_;
    return {(f.anchor_lon - terrain->anchor_lon) * terrain->metres_lon,
            (f.anchor_lat - terrain->anchor_lat) * terrain->metres_lat,
            terrain->metres_lon / f.metres_lon, terrain->metres_lat / f.metres_lat};
}

Vec4 RegionalAtmosphere::render_domain_bounds(double e, double n, double span_e, double span_n) const {
    const auto t = render_transform();
    return {static_cast<float>(t.e_offset + e * t.e_scale), static_cast<float>(t.n_offset + n * t.n_scale),
            static_cast<float>(1.0 / (span_e * t.e_scale)), static_cast<float>(1.0 / (span_n * t.n_scale))};
}

void RegionalAtmosphere::refresh_climate_field() {
    make_dynamic_climate_field(solver_.flow_slope_e_, solver_.flow_slope_n_, synoptic_weather_, climate_field_);
}

void RegionalAtmosphere::build_thermal_surface(WeatherSolver &solver, double west, double south,
                                               double width, double height) {
    const auto &world = *weather_world_frame_;
    const int w = solver.grid_w_, h = solver.grid_h_;
    // Weather samples the local pack masks once per tile. Interpolate representative
    // patches so the solver never decodes a scenery tile while advancing.
    const bool local = solver.suppress_dynamic_advance_;
    const int cols = local ? std::clamp(static_cast<int>(std::ceil(width / 250.0)) + 1, 2, w) : w;
    const int rows = local ? std::clamp(static_cast<int>(std::ceil(height / 250.0)) + 1, 2, h) : h;
    std::vector<Vec3> mask(static_cast<size_t>(cols) * rows);
    for (int y = 0; y < rows; ++y) {
        const double lat = world.anchor_lat + (south + height * y / (rows - 1)) / world.metres_lat;
        for (int x = 0; x < cols; ++x) {
            const double lon = world.anchor_lon + (west + width * x / (cols - 1)) / world.metres_lon;
            Vec3 &surface = mask[static_cast<size_t>(y) * cols + x];
            if (local && pack_->find_region_at(lat, lon)) {
                surface = pack_->sample_surface(lat, lon);
            } else {
                const float water = sample_climate_terrain(lat, lon).y;
                surface = {0.25f * (1.0f - water), 0.0f, water};
            }
        }
    }
    solver.surface_.resize(static_cast<size_t>(w) * h);
    const double init_yf = simulation_year_fraction(simulation_date_time(std::max(0.0, weather_model_time_), season_override_));
    const double sst_yf = std::fmod(init_yf + 1.0 - 0.11, 1.0);
    const float marine_sst_bias = seasonal_cycle(sst_yf, 1.4f, -0.6f, -0.5f, 1.8f);
    for (int y = 0; y < h; ++y) {
        const float gy = static_cast<float>(y * (rows - 1)) / (h - 1);
        const int iy = std::min(rows - 2, static_cast<int>(gy));
        const float ty = gy - iy;
        for (int x = 0; x < w; ++x) {
            const float gx = static_cast<float>(x * (cols - 1)) / (w - 1);
            const int ix = std::min(cols - 2, static_cast<int>(gx));
            const float tx = gx - ix;
            const auto *corner = mask.data() + static_cast<size_t>(iy) * cols + ix;
            const Vec3 surface = (corner[0] * (1.0f - tx) + corner[1] * tx) * (1.0f - ty) +
                                 (corner[cols] * (1.0f - tx) + corner[cols + 1] * tx) * ty;
            const size_t i = static_cast<size_t>(y) * w + x;
            const float air_c = synoptic_weather_.oat_sl_c - (solver.terrain_height_[i] + 10.0f) * 0.0065f;
            float initial_skin = air_c;
            if (!local && surface.z > 0.0f) {
                const double lat = world.anchor_lat + (south + height * y / (h - 1)) / world.metres_lat;
                const double lon = world.anchor_lon + (west + width * x / (w - 1)) / world.metres_lon;
                const float med_f = mediterranean_fraction(lat, lon);
                const float marine = std::lerp(synoptic_weather_.iberian_air[Atlantic].air.sea_level_temp_c,
                    synoptic_weather_.iberian_air[Mediterranean].air.sea_level_temp_c,
                    med_f);
                initial_skin = std::lerp(air_c, marine + marine_sst_bias * (0.6f + 0.4f * med_f), surface.z);
            }
            solver.surface_[i] = make_weather_surface(surface.x, surface.z, initial_skin);
        }
    }
}

void RegionalAtmosphere::build_weather_texture_field(const WeatherSolver &source, std::vector<uint16_t> *field, WeatherMapGrid &map) const {
    const int width = source.grid_w_, height = source.grid_h_;
    const size_t cells = static_cast<size_t>(width) * height;
    const size_t rain_offset = cells * kWeatherLevelCount * 4;
    const size_t sim_offset  = rain_offset + cells * 4 * kRainTextureLayers;
    const size_t dyn_offset  = sim_offset + cells * 4;
    if (field) field->resize(dyn_offset + cells * 4);
    map.width = width;
    map.height = height;
    map.geo = {static_cast<float>(source.anchor_lon + source.min_e_ / source.metres_lon),
               static_cast<float>(source.weather_anchor_lat_ + source.min_n_ / source.metres_lat),
               static_cast<float>(source.metres_lon / source.span_e_),
               static_cast<float>(source.metres_lat / source.span_n_)};
    map.pixels.resize(cells * 4);
    uint16_t *out = field ? field->data() : nullptr;
    double total_cloud = 0.0, total_rain = 0.0;
    float max_rain = 0.0f;
    double land_cells = 0.0, rainy_land_cells = 0.0;
    const bool have_surface = source.surface_.size() == cells;
    const float de = static_cast<float>(source.span_e_ / (width - 1.0));
    const float dn = static_cast<float>(source.span_n_ / (height - 1.0));
    const bool dawn_fog = source.regime_ == WindRegime::KATABATIC_DAWN;
    const bool have_cloud_sim = (source.cloud_sim_.size() == cells);
    const float base_sev = std::clamp(
        std::max(source.synoptic_weather_.storm_int, source.synoptic_weather_.precip) * 0.75f +
        ((source.regime_ == WindRegime::CONVECTIVE_STORM) ? 0.65f :
         (source.regime_ == WindRegime::WINTER_ICING) ? 0.55f :
         (source.regime_ == WindRegime::FOEHN_SUR) ? 0.30f : 0.14f), 0.05f, 1.25f);
    struct ActiveCell { float e, n, r2_inv, max_r2, rain, cloud, up, down; };
    ActiveCell active[6];
    int active_count = 0;
    for (int ci = 0; ci < source.dyn_cell_count_; ++ci) {
        const auto &c = source.dyn_cells_[ci];
        const float life = std::sin(std::clamp(c.phase, 0.0f, 1.0f) * PI_F);
        if (life < 0.06f) continue;
        const float max_r = c.radius_m * 1.45f;
        const float sev = c.forced ? 1.0f : base_sev;
        active[active_count++] = {c.east_m, c.north_m,
            1.0f / std::max(1e6f, c.radius_m * c.radius_m * 0.42f), max_r * max_r,
            c.peak_rain * life * sev, c.forced_cloud_add * life * sev,
            (1.0f - smooth01(0.55f, 0.92f, c.phase)) * c.peak_updraft * 0.85f * life * sev,
            smooth01(0.45f, 0.85f, c.phase) * c.peak_updraft * 0.95f * sev};
    }
    for (int y = 0; y < height; ++y) {
        const float north = static_cast<float>(source.min_n_) + y * dn;
        for (int x = 0; x < width; ++x) {
            const size_t i = static_cast<size_t>(y) * width + x;
            const float east = static_cast<float>(source.min_e_) + x * de;
            const float basin = source.terrain_valley_basin_[i];
            float cell_cloud = 0.0f, cell_rain = 0.0f, cell_w = 0.0f;
            for (int ci = 0; ci < active_count; ++ci) {
                const float dx_c = east - active[ci].e, dy_c = north - active[ci].n;
                const float r2 = dx_c * dx_c + dy_c * dy_c;
                if (r2 > active[ci].max_r2) continue;
                const float core = std::exp(-r2 * active[ci].r2_inv);
                cell_cloud += active[ci].cloud * core;
                cell_rain += active[ci].rain * core;
                cell_w += (active[ci].up - active[ci].down) * core;
            }
            float sky_trans = 1.0f;
            float low_mist = 0.0f;
            for (int level = 0; level < kWeatherLevelCount; ++level) {
                const size_t k = static_cast<size_t>(level) * cells + i;
                const SimWeatherCell &c = source.weather_grid_[k];
                const float rain_h = level <= kCloudMidLevel ? 1.0f : 0.25f;
                const float fog_add = (level == 0 && dawn_fog) ? (basin * 0.70f) : 0.0f;
                const float c_frac = std::clamp(c.cloud_fraction + cell_cloud + fog_add, 0.0f, 1.0f);
                if (level >= 2) sky_trans *= (1.0f - c_frac);
                else low_mist = std::max(low_mist, c_frac);
                if (out) {
                    out[k * 4 + 0] = float_to_half(c.u);
                    out[k * 4 + 1] = float_to_half(c.v);
                    out[k * 4 + 2] = float_to_half(c.w + cell_w * rain_h);
                    out[k * 4 + 3] = float_to_half(c_frac);
                    const size_t rain_index = rain_offset + (static_cast<size_t>(level / 4) * cells + i) * 4 + level % 4;
                    out[rain_index] = float_to_half(std::clamp(c.rain_mm_hr + cell_rain * rain_h, 0.0f, 48.0f));
                }
            }
            const float col_cloud = std::clamp(1.0f - sky_trans * (1.0f - 0.35f * low_mist), 0.0f, 1.0f);
            const auto cs = have_cloud_sim
                ? source.cloud_sim_[i]
                : CloudSimCell{
                      col_cloud,
                      0.56f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.22f};
            const float cell_storm = std::clamp(cell_rain / 16.0f, 0.0f, 1.0f);
            const float sim_mass = std::clamp(std::max({cs.mass, col_cloud, cell_cloud * 0.90f}), 0.0f, 1.2f);
            const float sim_top = std::clamp(std::max(cs.top_h, cell_cloud * 0.95f), 0.14f, 1.0f);
            const float sim_base = std::clamp(cs.base_off - cell_cloud * 0.08f, -0.20f, 0.25f);
            const float sim_age = std::clamp(std::max(cs.precip_age, cell_storm), 0.0f, 1.0f);
            const float sim_anvil = std::clamp(std::max(cs.anvil, cell_storm * 0.65f), 0.0f, 1.0f);
            const auto &surface = source.weather_grid_[i];
            const float rain = std::clamp(surface.rain_mm_hr + cell_rain, 0.0f, 48.0f);
            const float cover = std::clamp(std::max(sim_mass, smooth01(0.15f, 1.4f, rain) * 0.55f), 0.0f, 1.0f);
            total_cloud += cover;
            total_rain += rain;
            max_rain = std::max(max_rain, rain);
            if (have_surface) {
                const float land = 1.0f - source.surface_[i].water;
                land_cells += land;
                if (rain >= 1.0f) rainy_land_cells += land;
            }
            map.pixels[i * 4] = float_to_half(surface.u);
            map.pixels[i * 4 + 1] = float_to_half(surface.v);
            map.pixels[i * 4 + 2] = float_to_half(cover);
            map.pixels[i * 4 + 3] = float_to_half(rain);
            if (!out) continue;
            out[sim_offset + i * 4 + 0] = map.pixels[i * 4 + 2];
            out[sim_offset + i * 4 + 1] = float_to_half(sim_top);
            out[sim_offset + i * 4 + 2] = float_to_half(sim_base);
            out[sim_offset + i * 4 + 3] = float_to_half(sim_age);
            out[dyn_offset + i * 4 + 0] = float_to_half(sim_anvil);
            out[dyn_offset + i * 4 + 1] = float_to_half(cs.shear_e);
            out[dyn_offset + i * 4 + 2] = float_to_half(cs.shear_n);
            out[dyn_offset + i * 4 + 3] = float_to_half(std::clamp(cs.turb_bub + cell_storm * 0.35f, 0.05f, 1.0f));
        }
    }
    map.mean_cloud = static_cast<float>(total_cloud / cells);
    map.mean_precip_mm_hr = static_cast<float>(total_rain / cells);
    map.max_precip_mm_hr = max_rain;
    map.land_rain_coverage = land_cells > 0.0 ? static_cast<float>(rainy_land_cells / land_cells) : 0.0f;
}

void RegionalAtmosphere::publish_weather_model() {
    if (solver_.weather_grid_.empty()) return;
    staging_weather_.grid_w = solver_.grid_w_;
    staging_weather_.grid_h = solver_.grid_h_;
    staging_weather_.grid = solver_.weather_grid_;
    staging_weather_.terrain = solver_.terrain_height_;
    build_weather_texture_field(solver_, gpu_enabled_ ? &staging_weather_.field : nullptr, staging_weather_.map);
    if (!local_solver_.weather_grid_.empty()) {
        staging_weather_.local_grid_w = local_solver_.grid_w_;
        staging_weather_.local_grid_h = local_solver_.grid_h_;
        staging_weather_.local_grid = local_solver_.weather_grid_;
        staging_weather_.local_terrain = local_solver_.terrain_height_;
        staging_weather_.local_ridge_exposure = local_solver_.terrain_ridge_exposure_;
        staging_weather_.local_valley_basin = local_solver_.terrain_valley_basin_;
        staging_weather_.local_min_e = local_solver_.min_e_;
        staging_weather_.local_min_n = local_solver_.min_n_;
        staging_weather_.local_span_e = local_solver_.span_e_;
        staging_weather_.local_span_n = local_solver_.span_n_;
        staging_weather_.local_terrain_generation = local_terrain_generation_;
        build_weather_texture_field(local_solver_, gpu_enabled_ ? &staging_weather_.local_field : nullptr, staging_weather_.local_map);
    } else {
        staging_weather_.local_grid_w = staging_weather_.local_grid_h = 0;
        staging_weather_.local_grid.clear();
        staging_weather_.local_terrain.clear();
        staging_weather_.local_ridge_exposure.clear();
        staging_weather_.local_valley_basin.clear();
        staging_weather_.local_field.clear();
        staging_weather_.local_map = {};
        staging_weather_.local_min_e = staging_weather_.local_min_n = 0.0;
        staging_weather_.local_span_e = staging_weather_.local_span_n = 0.0;
        staging_weather_.local_terrain_generation = 0;
    }
    staging_weather_.cells = solver_.dyn_cells_;
    staging_weather_.cell_count = solver_.dyn_cell_count_;
    staging_weather_.summary = solver_.weather_worker_active_;
    staging_weather_.forcing = solver_.synoptic_weather_;
    staging_weather_.source = solver_.source;
    staging_weather_.sun = solver_.sun;
    staging_weather_.regime = solver_.regime_;
    staging_weather_.solved_time = solver_.solved_time;
    staging_weather_.region_id = solver_.region_id;
    staging_weather_.anchor_lat = solver_.weather_anchor_lat_;
    staging_weather_.anchor_lon = solver_.anchor_lon;
    staging_weather_.metres_lat = solver_.metres_lat;
    staging_weather_.metres_lon = solver_.metres_lon;
    staging_weather_.min_e = solver_.min_e_;
    staging_weather_.min_n = solver_.min_n_;
    staging_weather_.span_e = solver_.span_e_;
    staging_weather_.span_n = solver_.span_n_;
    std::lock_guard<std::mutex> lk(weather_publish_mtx_);
    staging_weather_.generation = ++weather_generation_;
    std::swap(staging_weather_, pending_weather_);
}

WeatherModelHistoryEntry RegionalAtmosphere::summarize(double time, const WeatherSnapshot &model,
                                                       const std::string &region, const WeatherMapGrid &map,
                                                       WeatherSource source) {
    return {time, model.oat_sl_c, model.wind_dir_from_deg, model.wind_speed_10m_mps,
            map.mean_cloud * 100.0f, map.mean_precip_mm_hr, region, source};
}

void RegionalAtmosphere::latch_weather() {
    {
        std::lock_guard<std::mutex> lk(weather_publish_mtx_);
        if (pending_weather_.generation <= frame_weather_.generation) return;
        std::swap(frame_weather_, pending_weather_);
    }
    active_weather_ = frame_weather_.summary;
    const auto &frame = frame_weather_;
    const auto history_row = [&] { return summarize(frame.solved_time, frame.summary, frame.region_id, frame.map, frame.source); };
    const bool same_region = !model_history_.empty() && frame.region_id == model_history_.back().region_id;
    if (same_region && frame.solved_time == last_model_history_sec_) {
        model_history_.back() = history_row();
    } else if (!same_region || frame.solved_time - last_model_history_sec_ >= 30.0) {
        model_history_.push_back(history_row());
        if (model_history_.size() > 48) model_history_.erase(model_history_.begin());
        last_model_history_sec_ = frame.solved_time;
    }
}

bool RegionalAtmosphere::covers(double lat, double lon) const {
    if (!has_model()) return false;
    const auto &f = frame_weather_;
    const double e = (lon - f.anchor_lon) * f.metres_lon;
    const double n = (lat - f.anchor_lat) * f.metres_lat;
    return distance_inside(f, e, n) >= 0.0;
}

double RegionalAtmosphere::distance_inside(const WeatherPublication &frame, double east_m, double north_m) {
    const double e = east_m - frame.min_e;
    const double n = north_m - frame.min_n;
    return std::min({e, n, frame.span_e - e, frame.span_n - n});
}

void RegionalAtmosphere::request_outlook() {
    if (!has_model() || synchronous_solver_) return;
    start_weather_worker();
    {
        std::lock_guard<std::mutex> lock(weather_job_mtx_);
        ++outlook_request_id_;
        outlook_ = {WeatherOutlook::Status::Running, frame_weather_.solved_time, frame_weather_.region_id, {}};
        outlook_.source = frame_weather_.source;
        outlook_.season = frame_weather_.forcing.season;
        outlook_requested_ = true;
    }
    weather_job_cv_.notify_one();
}

void RegionalAtmosphere::cancel_outlook() {
    {
        std::lock_guard<std::mutex> lock(weather_job_mtx_);
        ++outlook_request_id_;
        outlook_ = {};
        outlook_requested_ = false;
    }
    weather_job_cv_.notify_one();
}

WeatherOutlook RegionalAtmosphere::outlook() const {
    std::lock_guard<std::mutex> lock(weather_job_mtx_);
    return outlook_;
}

void RegionalAtmosphere::weather_worker_loop() {
    using Clock = std::chrono::steady_clock;
    static constexpr float step_sec = 0.25f;
    std::optional<WeatherSolver> projection;
    uint64_t request = 0;
    int projection_steps = 0;
    while (!weather_worker_stop_.load(std::memory_order_acquire)) {
        int queued_steps = 0;
        bool start_projection = false;
        WeatherSnapshot forcing;
        Vec3 sun;
        {
            std::unique_lock<std::mutex> lock(weather_job_mtx_);
            weather_job_cv_.wait(lock, [&] {
                return weather_worker_stop_.load(std::memory_order_acquire) ||
                       weather_pending_steps_ > 0 || outlook_requested_ || projection.has_value();
            });
            if (weather_worker_stop_.load(std::memory_order_acquire)) break;
            if (request != outlook_request_id_) projection.reset();
            queued_steps = std::exchange(weather_pending_steps_, 0);
            if (queued_steps > 0) {
                forcing = weather_worker_forcing_;
                sun = weather_worker_sun_;
                solver_.regime_ = weather_worker_regime_;
                solver_.source = weather_worker_source_;
                if (std::exchange(weather_pending_climate_, false)) {
                    solver_.weather_worker_climate_field_.swap(weather_pending_climate_field_);
                    refresh_local_refinement_climate();
                }
            } else if (outlook_requested_) {
                start_projection = true;
                outlook_requested_ = false;
                request = outlook_request_id_;
            }
        }
        if (queued_steps > 0) {
            const auto start = Clock::now();
            bool completed = true;
            for (int i = 0; i < queued_steps; ++i) {
                if (!advance_weather_with_refinement(step_sec, sun, forcing, &weather_worker_stop_)) {
                    completed = false;
                    break;
                }
            }
            if (!completed || weather_worker_stop_.load(std::memory_order_acquire)) break;
            const auto solved = Clock::now();
            publish_weather_model();
            weather_solve_us_.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(solved - start).count(), std::memory_order_relaxed);
            weather_publish_us_.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - solved).count(), std::memory_order_relaxed);
            weather_steps_.fetch_add(queued_steps, std::memory_order_relaxed);
            continue;
        }
        if (start_projection) {
            projection = solver_;
            projection_steps = 0;
            std::lock_guard<std::mutex> lock(weather_job_mtx_);
            if (request == outlook_request_id_) {
                outlook_.issue_sim_time = projection->solved_time;
                outlook_.source = projection->source;
                outlook_.season = projection->synoptic_weather_.season;
            }
        }
        if (!projection) continue;

        // Run one step before polling live work again. This caps the delay
        // an outlook can introduce into the live worker queue.
        if (!projection->step(step_sec, projection->sun, projection->synoptic_weather_, &weather_worker_stop_)) break;
        ++projection_steps;
        if (projection_steps == 240 || projection_steps == 720 || projection_steps == 1200) {
            auto map = std::make_shared<WeatherMapGrid>();
            build_weather_texture_field(*projection, nullptr, *map);
            WeatherPrediction prediction{summarize(projection->solved_time,
                projection->weather_worker_active_, projection->region_id, *map, projection->source), std::move(map)};
            std::lock_guard<std::mutex> lock(weather_job_mtx_);
            if (request == outlook_request_id_) {
                outlook_.predictions.push_back(std::move(prediction));
                if (projection_steps == 1200) outlook_.status = WeatherOutlook::Status::Complete;
            }
        }
        if (projection_steps == 1200) projection.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void RegionalAtmosphere::start_weather_worker() {
    if (weather_worker_.joinable() || !weather_model_ready_) return;
    weather_worker_stop_.store(false, std::memory_order_release);
    weather_worker_ = std::thread(&RegionalAtmosphere::weather_worker_loop, this);
}

void RegionalAtmosphere::stop_weather_worker() {
    {
        std::lock_guard<std::mutex> lk(weather_job_mtx_);
        weather_worker_stop_.store(true, std::memory_order_release);
    }
    weather_job_cv_.notify_all();
    if (weather_worker_.joinable()) weather_worker_.join();
    std::lock_guard<std::mutex> lk(weather_job_mtx_);
    weather_pending_steps_ = 0;
    weather_pending_climate_ = false;
    outlook_requested_ = false;
    outlook_ = {};
    ++outlook_request_id_;
}

void RegionalAtmosphere::apply_forced_cells_to_solver(WeatherSolver &solver) {
    if (!initial_condition_.active || initial_condition_.cells.empty()) return;
    const size_t cells = static_cast<size_t>(solver.grid_w_ * solver.grid_h_);
    if (cells == 0 || solver.weather_grid_.size() < kWeatherLevelCount * cells) return;

    const double ac_e = (refinement_center_lon_ - solver.anchor_lon) * solver.metres_lon;
    const double ac_n = (refinement_center_lat_ - solver.weather_anchor_lat_) * solver.metres_lat;
    const double de = solver.span_e_ / std::max(1, solver.grid_w_ - 1);
    const double dn = solver.span_n_ / std::max(1, solver.grid_h_ - 1);
    const double dir = solver.synoptic_weather_.wind_dir_from_deg * DEG2RAD_D;
    const float base_spd = std::clamp(solver.synoptic_weather_.wind_speed_10m_mps * 1.15f, 3.0f, 32.0f);
    const float wind_e = static_cast<float>(-std::sin(dir) * base_spd);
    const float wind_n = static_cast<float>(-std::cos(dir) * base_spd);

    const int n_forced = std::min<int>(static_cast<int>(initial_condition_.cells.size()), 6);
    solver.dyn_cell_count_ = std::max(solver.dyn_cell_count_, n_forced);
    for (int ci = 0; ci < n_forced; ++ci) {
        const WeatherCellSeed &seed = initial_condition_.cells[ci];
        DynamicCell &dc = solver.dyn_cells_[ci];
        dc.east_m = static_cast<float>((seed.relative_to_aircraft ? ac_e : 0.0) + seed.offset_east_m);
        dc.north_m = static_cast<float>((seed.relative_to_aircraft ? ac_n : 0.0) + seed.offset_north_m);
        dc.vel_e = wind_e;
        dc.vel_n = wind_n;
        dc.radius_m = std::max(800.0f, seed.radius_m);
        dc.phase = 0.5f;
        dc.period_s = 3600.0f;
        dc.peak_rain = std::max(0.0f, seed.rain_mm_hr);
        dc.peak_updraft = std::max(0.5f, seed.updraft_mps);
        dc.forced = true;
        dc.forced_cloud_add = std::clamp(seed.cloud_frac, 0.1f, 1.0f);
        dc.lightning_flash = 0.0f;
        dc.lightning_cooldown = 4.0f;

        const float max_r = dc.radius_m * 1.55f;
        const int x0 = std::max(0, static_cast<int>(std::floor((dc.east_m - max_r - solver.min_e_) / de)));
        const int x1 = std::min(solver.grid_w_ - 1, static_cast<int>(std::ceil((dc.east_m + max_r - solver.min_e_) / de)));
        const int y0 = std::max(0, static_cast<int>(std::floor((dc.north_m - max_r - solver.min_n_) / dn)));
        const int y1 = std::min(solver.grid_h_ - 1, static_cast<int>(std::ceil((dc.north_m + max_r - solver.min_n_) / dn)));
        const float r2_inv = 1.0f / std::max(1e6f, dc.radius_m * dc.radius_m * 0.42f);

        for (int y = y0; y <= y1; ++y) {
            const float north = static_cast<float>(solver.min_n_ + y * dn);
            for (int x = x0; x <= x1; ++x) {
                const float east = static_cast<float>(solver.min_e_ + x * de);
                const float dx_c = east - dc.east_m;
                const float dy_c = north - dc.north_m;
                const float r2 = dx_c * dx_c + dy_c * dy_c;
                if (r2 > max_r * max_r) continue;
                const float core = std::exp(-r2 * r2_inv);
                const float env = smooth01(max_r, dc.radius_m * 0.30f, std::sqrt(r2));
                const size_t i = static_cast<size_t>(y) * solver.grid_w_ + x;
                for (int lev = 0; lev < kWeatherLevelCount; ++lev) {
                    SimWeatherCell &wc = solver.weather_grid_[static_cast<size_t>(lev) * cells + i];
                    if (lev <= 5) {
                        const float rain_h = (lev <= kCloudMidLevel) ? 1.0f : 0.35f;
                        wc.rain_mm_hr = std::max(wc.rain_mm_hr, dc.peak_rain * core * rain_h);
                        wc.w = std::clamp(wc.w + dc.peak_updraft * (env * 0.6f - core * 0.3f), -10.0f, 10.0f);
                    }
                    if (lev >= 2 && lev <= 6) {
                        const float p_amb = wc.pressure_hpa * solver.terrain_pressure_factor_[i];
                        const float qsat = saturation_mixing_ratio_gkg(wc.temp_c, p_amb);
                        wc.vapor_gkg = std::max(wc.vapor_gkg, qsat * std::clamp(0.86f + 0.14f * core, 0.0f, 1.0f));
                        wc.liquid_gkg = std::max(wc.liquid_gkg, 0.85f * core * dc.forced_cloud_add);
                        wc.cloud_fraction = std::max(wc.cloud_fraction, std::clamp(dc.forced_cloud_add * env, 0.0f, 0.98f));
                    }
                }
                if (solver.cloud_sim_.size() == cells) {
                    CloudSimCell &cs = solver.cloud_sim_[i];
                    cs.mass = std::max(cs.mass, std::clamp(dc.forced_cloud_add * env * 1.15f, 0.0f, 1.35f));
                    cs.top_h = std::max(cs.top_h, std::clamp(0.55f + 0.42f * core, 0.30f, 0.98f));
                    cs.base_off = std::min(cs.base_off, -0.06f * core);
                    cs.precip_age = std::max(cs.precip_age, std::clamp(dc.peak_rain / 16.0f, 0.0f, 1.0f) * core);
                    cs.anvil = std::max(cs.anvil, 0.55f * core);
                }
            }
        }
    }
    solver.weather_next_ = solver.weather_grid_;
    if (solver.cloud_sim_.size() == cells) solver.cloud_sim_next_ = solver.cloud_sim_;
}

void RegionalAtmosphere::initialize_weather_model() {
    const auto &world = *weather_world_frame_;
    solver_.grid_w_ = grid_w_;
    solver_.grid_h_ = grid_h_;
    const size_t cells = static_cast<size_t>(grid_w_ * grid_h_);
    const size_t total = cells * kWeatherLevelCount;
    solver_.weather_grid_.assign(total, {});
    solver_.weather_next_.assign(total, {});
    solver_.cloud_sim_.assign(cells, {});
    solver_.cloud_sim_next_.assign(cells, {});
    solver_.weather_rain_flux_.assign(total, 0.0f);
    solver_.terrain_height_.assign(cells, 0.0f);
    solver_.terrain_slope_e_.assign(cells, 0.0f);
    solver_.terrain_slope_n_.assign(cells, 0.0f);
    solver_.terrain_ridge_exposure_.assign(cells, 0.0f);
    solver_.terrain_valley_basin_.assign(cells, 0.0f);
    if (terrain_upload_.size() != cells) {
        terrain_upload_.resize(cells);
        for (int y = 0; y < grid_h_; ++y) {
            const double lat = world.anchor_lat + (min_n_ + span_n_ * y / (grid_h_ - 1)) / world.metres_lat;
            for (int x = 0; x < grid_w_; ++x) {
                const double lon = world.anchor_lon + (min_e_ + span_e_ * x / (grid_w_ - 1)) / world.metres_lon;
                const size_t i = static_cast<size_t>(y) * grid_w_ + x;
                terrain_upload_[i] = sample_climate_terrain(lat, lon).x;
            }
        }
    }
    solver_.terrain_height_ = terrain_upload_;
    solver_.terrain_pressure_factor_.resize(cells);
    for (size_t i = 0; i < cells; ++i)
        solver_.terrain_pressure_factor_[i] = std::exp(-solver_.terrain_height_[i] / 8500.0f);
    const float dx = static_cast<float>(span_e_ / (grid_w_ - 1));
    const float dy = static_cast<float>(span_n_ / (grid_h_ - 1));
    for (int y = 0; y < grid_h_; ++y) {
        for (int x = 0; x < grid_w_; ++x) {
            const int xl = std::max(0, x - 1), xr = std::min(grid_w_ - 1, x + 1);
            const int yd = std::max(0, y - 1), yu = std::min(grid_h_ - 1, y + 1);
            size_t i = static_cast<size_t>(y) * grid_w_ + x;
            float dzdx = solver_.terrain_height_[static_cast<size_t>(y) * grid_w_ + xr] - solver_.terrain_height_[static_cast<size_t>(y) * grid_w_ + xl];
            float dzdy = solver_.terrain_height_[static_cast<size_t>(yu) * grid_w_ + x] - solver_.terrain_height_[static_cast<size_t>(yd) * grid_w_ + x];
            solver_.terrain_slope_e_[i] = dzdx / std::max(1.0f, dx * (xr - xl));
            solver_.terrain_slope_n_[i] = dzdy / std::max(1.0f, dy * (yu - yd));
        }
    }
    // Separable 9x9 spatial mean separates exposed ridges from sheltered basins cleanly per region bake.
    std::vector<float> horiz_mean(cells, 0.0f);
    for (int y = 0; y < grid_h_; ++y) {
        const size_t row = static_cast<size_t>(y) * grid_w_;
        for (int x = 0; x < grid_w_; ++x) {
            float sum = 0.0f;
            for (int ox = -4; ox <= 4; ++ox) {
                sum += solver_.terrain_height_[row + static_cast<size_t>(std::clamp(x + ox, 0, grid_w_ - 1))];
            }
            horiz_mean[row + x] = sum * (1.0f / 9.0f);
        }
    }
    for (int y = 0; y < grid_h_; ++y) {
        for (int x = 0; x < grid_w_; ++x) {
            const size_t i = static_cast<size_t>(y) * grid_w_ + x;
            float mean_h = 0.0f;
            for (int oy = -4; oy <= 4; ++oy) {
                mean_h += horiz_mean[static_cast<size_t>(std::clamp(y + oy, 0, grid_h_ - 1)) * grid_w_ + x];
            }
            mean_h *= (1.0f / 9.0f);
            const float slope = std::hypot(solver_.terrain_slope_e_[i], solver_.terrain_slope_n_[i]);
            const float relative_h = solver_.terrain_height_[i] - mean_h;
            solver_.terrain_ridge_exposure_[i] = std::clamp(
                std::max(smooth01(0.025f, 0.22f, slope) * 0.72f,
                         smooth01(35.0f, 240.0f, relative_h) * 0.62f), 0.0f, 1.0f);
            solver_.terrain_valley_basin_[i] = std::clamp(
                smooth01(25.0f, 190.0f, -relative_h) * (1.0f - smooth01(0.035f, 0.18f, slope)), 0.0f, 1.0f);
        }
    }
    build_flow_slopes(solver_.terrain_height_, grid_w_, grid_h_, dx, dy, 2,
                      solver_.flow_slope_e_, solver_.flow_slope_n_);
    solver_.surface_.clear();
    const bool emergent = solver_.source == WeatherSource::Dynamic;
    if (emergent) build_thermal_surface(solver_, min_e_, min_n_, span_e_, span_n_);
    refresh_climate_field();
    weather_terrain_upload_pending_ = true;

    const double dir = synoptic_weather_.wind_dir_from_deg * DEG2RAD_D;
    const float global_u = static_cast<float>(-std::sin(dir) * synoptic_weather_.wind_speed_10m_mps);
    const float global_v = static_cast<float>(-std::cos(dir) * synoptic_weather_.wind_speed_10m_mps);
    const float init_solar = std::clamp(solver_.sun.y, 0.0f, 1.0f);
    const auto &previous = handoff_weather_;
    const bool inherit_previous = handoff_start_time_ < 0.0 && !previous.grid.empty();
    std::vector<float> moisture(cells), mediterranean(cells);
    solver_.air_mass_seed_ = solver_seed_.value_or(0x1725u);
    if (weather_model_time_ < 0.0) weather_model_time_ = last_update_t_;
    solver_.solved_time = last_update_t_;
    solver_.season_override_ = season_override_;
    const double init_hours = std::max(0.0, solver_.solved_time) / 3600.0;
    const double init_year_frac = simulation_year_fraction(
        simulation_date_time(std::max(0.0, solver_.solved_time), season_override_));
    for (int y = 0; y < grid_h_; ++y) {
        const double n = min_n_ + dy * y - solver_.air_mass_offset_n_;
        for (int x = 0; x < grid_w_; ++x) {
            const double e = min_e_ + dx * x - solver_.air_mass_offset_e_;
            const size_t i = static_cast<size_t>(y) * grid_w_ + x;
            moisture[i] = emergent
                ? 0.20f * moisture_noise(e, n, 140000.0, solver_.air_mass_seed_)
                : air_mass_moisture(e, n, solver_.air_mass_seed_);
            mediterranean[i] = mediterranean_fraction(world.anchor_lat + (min_n_ + dy * y) / world.metres_lat,
                                                     world.anchor_lon + (min_e_ + dx * x) / world.metres_lon);
        }
    }
    const auto initialize_layer = [&](int lev) {
        const float agl = kWeatherLevelAglM[lev];
        const float h_fac = std::exp(-agl / 1350.0f);
        const auto air = sample_iberian_air(synoptic_weather_, agl);
        SynopticCoarseTable syn_table{};
        if (emergent) {
            syn_table.fill(world.anchor_lat, world.anchor_lon, world.metres_lat, world.metres_lon,
                           min_e_, min_n_, span_e_, span_n_,
                           agl, init_hours, synoptic_weather_.season, solver_.air_mass_seed_, init_year_frac);
        }
        for (size_t i = 0; i < cells; ++i) {
            const int gx = static_cast<int>(i % grid_w_);
            const int gy = static_cast<int>(i / grid_w_);
            const double e_pos = min_e_ + dx * gx;
            const double n_pos = min_n_ + dy * gy;
            const double lon = world.anchor_lon + e_pos / world.metres_lon;
            const double lat = world.anchor_lat + n_pos / world.metres_lat;
            const auto syn = emergent ? syn_table.sample(e_pos, n_pos) : IberianSynopticSample{};
            const float ref_u = climate_field_[i * 4 + 0];
            const float ref_v = climate_field_[i * 4 + 1];
            const float ref_w = emergent ? std::clamp(syn.wind_mps.x * solver_.flow_slope_e_[i] +
                syn.wind_mps.y * solver_.flow_slope_n_[i], -4.0f, 4.0f) : climate_field_[i * 4 + 2];
            const float ref_cloud = climate_field_[i * 4 + 3];
            SimWeatherCell &c = solver_.weather_grid_[static_cast<size_t>(lev) * cells + i];
            const float base_u = emergent ? std::clamp(syn.wind_mps.x, -60.0f, 60.0f)
                : std::clamp(std::lerp(ref_u, global_u, 0.34f) * layer_wind_scale(agl), -60.0f, 60.0f);
            const float base_v = emergent ? std::clamp(syn.wind_mps.y, -60.0f, 60.0f)
                : std::clamp(std::lerp(ref_v, global_v, 0.34f) * layer_wind_scale(agl), -60.0f, 60.0f);
            const float ridge = solver_.terrain_ridge_exposure_[i];
            const float basin = solver_.terrain_valley_basin_[i];
            orographic_deflect_wind(base_u, base_v, solver_.flow_slope_e_[i], solver_.flow_slope_n_[i],
                                    ridge, basin, h_fac, init_solar, c.u, c.v);
            c.w = emergent ? std::clamp(syn.synoptic_w_mps + ref_w * 0.55f, -8.0f, 8.0f)
                           : std::clamp(ref_w * 0.70f, -8.0f, 8.0f);
            float sea_level_temp = emergent ? syn.sea_level_temp_c : air.sea_level_temp_c;
            float dewpoint_depression = emergent ? syn.dewpoint_depression_c : air.dewpoint_depression_c;
            if (emergent) {
                const float marine_weight = solver_.surface_[i].water * h_fac;
                const auto &atlantic = synoptic_weather_.iberian_air[Atlantic].air;
                const auto &med = synoptic_weather_.iberian_air[Mediterranean].air;
                sea_level_temp = std::lerp(sea_level_temp,
                    std::lerp(atlantic.sea_level_temp_c, med.sea_level_temp_c, mediterranean[i]), 0.35f * marine_weight);
                dewpoint_depression = std::lerp(dewpoint_depression,
                    std::lerp(atlantic.dewpoint_depression_c, med.dewpoint_depression_c, mediterranean[i]), 0.35f * marine_weight);
            }
            c.temp_c = sea_level_temp - (solver_.terrain_height_[i] + agl) * 0.0065f;
            const float msl_qnh = emergent ? syn.msl_pressure_hpa : synoptic_weather_.qnh_hpa;
            c.pressure_hpa = msl_qnh * std::exp(-agl / 8500.0f);
            const float p_ambient = c.pressure_hpa * solver_.terrain_pressure_factor_[i];
            const float saturation = saturation_mixing_ratio_gkg(c.temp_c, p_ambient);
            float humidity = 0.5f;
            if (emergent) {
                const float maritime = (1.1f * solver_.surface_[i].water + 0.5f * solver_.surface_[i].canopy) * h_fac;
                // In a mixed atmosphere temperature drops faster than dewpoint toward LCL (~1.5-2.6 km),
                // and synoptic ascent moistens mid-levels (lev 3..6) so existing cloud bands start coherent at T=0.
                const float lcl_dip = 1.9f * std::sin(std::clamp(agl / 2400.0f, 0.0f, 1.0f) * 3.14159265f);
                const float upper_dry = 0.0009f * std::max(0.0f, agl - 2200.0f);
                const float dep_agl = std::max(0.65f, dewpoint_depression - lcl_dip + upper_dry);
                const float ascent_moist = 2.4f * smooth01(0.005f, 0.055f, syn.synoptic_w_mps) *
                                           smooth01(120.0f, 900.0f, agl);
                const float dew = std::min(c.temp_c + 0.12f,
                    c.temp_c - dep_agl + 2.8f * moisture[i] + maritime + ascent_moist +
                    0.45f * std::clamp(ref_w, -1.5f, 1.5f));
                humidity = saturation_mixing_ratio_gkg(dew, p_ambient) / saturation;
            } else {
                const float dew = synoptic_weather_.dewpoint_sl_c - solver_.terrain_height_[i] * 0.0017f -
                    agl * 0.0048f + moisture[i] * (4.0f + 2.0f * synoptic_weather_.storm_int);
                humidity = saturation_mixing_ratio_gkg(dew, p_ambient) / saturation;
            }
            const float rh = std::clamp(humidity, 0.08f, emergent ? 1.03f : 1.12f);
            c.vapor_gkg = std::min(rh, 1.0f) * saturation;
            const float moist_cloud = smooth01(0.78f, 1.04f, rh);
            c.cloud_fraction = std::clamp(ref_cloud * (0.58f + 0.48f * moist_cloud) +
                moisture[i] * (0.22f + 0.20f * synoptic_weather_.storm_int), 0.0f, 1.0f);
            c.liquid_gkg = std::clamp((rh - 0.94f) * 2.0f, 0.0f, 1.2f) * c.cloud_fraction;
            if (emergent) {
                c.liquid_gkg = std::clamp((humidity - 1.0f) * saturation, 0.0f, 1.2f);
                c.cloud_fraction = (lev >= 2)
                    ? std::clamp(0.68f * smooth01(0.02f, 1.10f, c.liquid_gkg) +
                                 0.32f * smooth01(0.70f, 0.98f, rh), 0.0f, 0.94f)
                    : std::clamp(0.55f * smooth01(0.05f, 1.10f, c.liquid_gkg) +
                                 0.24f * smooth01(0.86f, 1.00f, rh), 0.0f, 0.80f);
            }
            const float saturation_fraction = smooth01(0.65f, 0.98f, rh);
            c.rain_mm_hr = emergent ? 0.0f : (synoptic_weather_.precip_mm_hr * c.cloud_fraction * saturation_fraction *
                           (0.09f + 0.18f * smooth01(0.38f, 0.86f, c.cloud_fraction)));
            c.tke = 0.06f + synoptic_weather_.turb_scale * 0.24f;
            if (inherit_previous) {
                const double old_e = (lon - previous.anchor_lon) * previous.metres_lon;
                const double old_n = (lat - previous.anchor_lat) * previous.metres_lat;
                // Preserve overlapping air masses and taper only near the edge
                // of the outgoing grid.
                const float weight = smooth01(0.0f, 5000.0f, static_cast<float>(distance_inside(previous, old_e, old_n)));
                if (weight > 0.0f)
                    c = blend_cells(c, sample_weather_model(previous, old_e, old_n, agl, false), weight);
            }
        }
    };
    // Each layer writes a disjoint weather_grid_ range. Initialize them in
    // parallel so a region switch does not stall the render thread for the
    // full vertical CPU solve.
    const unsigned int worker_count = std::clamp(std::thread::hardware_concurrency(), 1u,
                                                  static_cast<unsigned int>(kWeatherLevelCount));
    std::atomic<int> next_layer{0};
    std::vector<std::thread> workers;
    workers.reserve(worker_count > 0 ? worker_count - 1 : 0);
    for (unsigned int worker = 1; worker < worker_count; ++worker) {
        workers.emplace_back([&] {
            for (;;) {
                const int lev = next_layer.fetch_add(1, std::memory_order_relaxed);
                if (lev >= kWeatherLevelCount) break;
                initialize_layer(lev);
            }
        });
    }
    for (;;) {
        const int lev = next_layer.fetch_add(1, std::memory_order_relaxed);
        if (lev >= kWeatherLevelCount) break;
        initialize_layer(lev);
    }
    for (auto &worker : workers) worker.join();
    solver_.weather_next_ = solver_.weather_grid_; // Keep fixed boundary cells in both advection buffers.
    solver_.weather_worker_active_ = synoptic_weather_;
    solver_.weather_worker_climate_field_ = climate_field_;
    if (weather_model_time_ < 0.0) weather_model_time_ = last_update_t_;
    solver_.min_e_ = min_e_;
    solver_.min_n_ = min_n_;
    solver_.span_e_ = span_e_;
    solver_.span_n_ = span_n_;
    solver_.weather_anchor_lat_ = world.anchor_lat;
    solver_.anchor_lon = world.anchor_lon;
    solver_.metres_lat = world.metres_lat;
    solver_.metres_lon = world.metres_lon;
    solver_.region_id = domain_id_;
    solver_.solved_time = last_update_t_;
    solver_.regime_ = regime_;
    solver_.solver_rng_.seed(solver_seed_ ? *solver_seed_ : hardware_entropy_seed(this));
    solver_.seed_dynamic_cells();
    if (inherit_previous && !emergent) {
        int retained_cells = 0;
        for (int i = 0; i < previous.cell_count; ++i) {
            DynamicCell cell = previous.cells[i];
            const double lat = previous.anchor_lat + cell.north_m / previous.metres_lat;
            const double lon = previous.anchor_lon + cell.east_m / previous.metres_lon;
            cell.east_m = static_cast<float>((lon - world.anchor_lon) * world.metres_lon);
            cell.north_m = static_cast<float>((lat - world.anchor_lat) * world.metres_lat);
            const double edge = std::min({cell.east_m - min_e_, cell.north_m - min_n_,
                                          min_e_ + span_e_ - cell.east_m, min_n_ + span_n_ - cell.north_m});
            if (edge >= -cell.radius_m)
                solver_.dyn_cells_[retained_cells++] = cell;
        }
        solver_.dyn_cell_count_ = std::max(retained_cells, solver_.dyn_cell_count_);
        for (int i = retained_cells; i < solver_.dyn_cell_count_; ++i)
            solver_.dyn_cells_[i].phase = 0.02f;
    }
    solver_.seed_cloud_sim();
    apply_forced_cells_to_solver(solver_);
    if (adaptive_local_enabled_ && map_export_step_sec_ <= 0.35f) initialize_local_weather_model();
    else {
        local_solver_ = {};
        local_refinement_pending_ = false;
    }
    std::printf("[WX-SIM] CPU mesoscale field %dx%dx%d, logarithmic levels from %.0f to %.0f m AGL\n",
                grid_w_, grid_h_, kWeatherLevelCount, kWeatherLevelAglM.front(), kWeatherLevelAglM.back());
}

void RegionalAtmosphere::initialize_local_weather_model() {
    if (!adaptive_local_enabled_ || !pack_ || !pack_->find_region_at(refinement_center_lat_, refinement_center_lon_) ||
        refinement_center_lon_ < kIberiaWest || refinement_center_lon_ > kIberiaEast ||
        refinement_center_lat_ < kIberiaSouth || refinement_center_lat_ > kIberiaNorth) {
        local_solver_ = {};
        local_refinement_pending_ = false;
        return;
    }
    local_terrain_complexity_ = compute_local_terrain_complexity(
        refinement_center_lat_, refinement_center_lon_, 8000.0);
    if (local_terrain_complexity_ < 0.25) {
        local_resolution_ = 128;
        local_span_m_ = 9000.0;
    } else if (local_terrain_complexity_ < 0.55) {
        local_resolution_ = 192;
        local_span_m_ = 8000.0;
    } else {
        local_resolution_ = 256;
        local_span_m_ = 6500.0;
    }
    const double kLocalSpanM = local_span_m_;
    const int resolution = local_resolution_;
    local_solver_ = {};
    local_solver_.grid_w_ = resolution;
    local_solver_.grid_h_ = resolution;
    local_solver_.min_e_ = local_center_e_ - kLocalSpanM * 0.5;
    local_solver_.min_n_ = local_center_n_ - kLocalSpanM * 0.5;
    local_solver_.span_e_ = kLocalSpanM;
    local_solver_.span_n_ = kLocalSpanM;
    local_solver_.weather_anchor_lat_ = solver_.weather_anchor_lat_;
    local_solver_.anchor_lon = solver_.anchor_lon;
    local_solver_.metres_lat = solver_.metres_lat;
    local_solver_.metres_lon = solver_.metres_lon;
    local_solver_.region_id = domain_id_;
    local_solver_.solved_time = solver_.solved_time;
    local_solver_.weather_worker_active_ = solver_.weather_worker_active_;
    local_solver_.synoptic_weather_ = solver_.synoptic_weather_;
    local_solver_.source = solver_.source;
    local_solver_.regime_ = solver_.regime_;
    local_solver_.sun = solver_.sun;
    local_solver_.suppress_dynamic_advance_ = true;
    local_solver_.solver_rng_.seed(solver_seed_ ? (*solver_seed_ ^ 0x4C4F4341u) : hardware_entropy_seed(&local_solver_));

    const size_t local_cells = static_cast<size_t>(resolution) * resolution;
    const size_t local_total = local_cells * kWeatherLevelCount;
    local_solver_.weather_grid_.assign(local_total, {});
    local_solver_.weather_next_.assign(local_total, {});
    local_solver_.cloud_sim_.assign(local_cells, {});
    local_solver_.cloud_sim_next_.assign(local_cells, {});
    local_solver_.weather_rain_flux_.assign(local_total, 0.0f);
    local_solver_.terrain_slope_e_.assign(local_cells, 0.0f);
    local_solver_.terrain_slope_n_.assign(local_cells, 0.0f);
    local_solver_.terrain_ridge_exposure_.assign(local_cells, 0.0f);
    local_solver_.terrain_valley_basin_.assign(local_cells, 0.0f);
    local_solver_.weather_worker_climate_field_.assign(local_cells * 4, 0.0f);

    const auto &world = weather_world_frame_;
    if (!world) {
        local_solver_ = {};
        local_refinement_pending_ = true;
        return;
    }
    local_center_e_ = (refinement_center_lon_ - world->anchor_lon) * world->metres_lon;
    local_center_n_ = (refinement_center_lat_ - world->anchor_lat) * world->metres_lat;
    local_solver_.min_e_ = local_center_e_ - kLocalSpanM * 0.5;
    local_solver_.min_n_ = local_center_n_ - kLocalSpanM * 0.5;
    std::vector<float> elevations;
    pack_->fill_elevation_grid(*world, local_center_e_, local_center_n_, kLocalSpanM * 0.5,
                               resolution, resolution, elevations);
    if (elevations.size() != local_cells) {
        local_solver_ = {};
        local_refinement_pending_ = true;
        return;
    }
    local_solver_.terrain_height_ = std::move(elevations);
    local_solver_.terrain_pressure_factor_.resize(local_cells);
    for (int y = 0; y < resolution; ++y) {
        const double lat = world->anchor_lat + (local_solver_.min_n_ + kLocalSpanM * y / (resolution - 1)) / world->metres_lat;
        for (int x = 0; x < resolution; ++x) {
            const size_t i = static_cast<size_t>(y) * resolution + x;
            const double lon = world->anchor_lon + (local_solver_.min_e_ + kLocalSpanM * x / (resolution - 1)) / world->metres_lon;
            if (!pack_->find_region_at(lat, lon))
                local_solver_.terrain_height_[i] = sample_climate_terrain(lat, lon).x;
            local_solver_.terrain_pressure_factor_[i] = std::exp(-local_solver_.terrain_height_[i] / 8500.0f);
        }
    }
    const float dx = static_cast<float>(kLocalSpanM / (resolution - 1.0));
    const float dy = dx;
    for (int y = 0; y < resolution; ++y) {
        for (int x = 0; x < resolution; ++x) {
            const int xl = std::max(0, x - 1), xr = std::min(resolution - 1, x + 1);
            const int yd = std::max(0, y - 1), yu = std::min(resolution - 1, y + 1);
            const size_t i = static_cast<size_t>(y) * resolution + x;
            local_solver_.terrain_slope_e_[i] =
                (local_solver_.terrain_height_[static_cast<size_t>(y) * resolution + xr] -
                 local_solver_.terrain_height_[static_cast<size_t>(y) * resolution + xl]) /
                std::max(1.0f, dx * (xr - xl));
            local_solver_.terrain_slope_n_[i] =
                (local_solver_.terrain_height_[static_cast<size_t>(yu) * resolution + x] -
                 local_solver_.terrain_height_[static_cast<size_t>(yd) * resolution + x]) /
                std::max(1.0f, dy * (yu - yd));
        }
    }
    // Match the ~1.6 km ridge/basin smoothing scale across both 42 m and 21 m local tiles.
    const int mean_rad = std::clamp(static_cast<int>(std::round(800.0f / dx)), 4, 32);
    std::vector<float> horizontal_mean(local_cells, 0.0f);
    std::vector<float> prefix(static_cast<size_t>(resolution) + 1, 0.0f);
    for (int y = 0; y < resolution; ++y) {
        const size_t row = static_cast<size_t>(y) * resolution;
        prefix[0] = 0.0f;
        for (int x = 0; x < resolution; ++x)
            prefix[x + 1] = prefix[x] + local_solver_.terrain_height_[row + x];
        for (int x = 0; x < resolution; ++x) {
            const int lo = std::max(0, x - mean_rad), hi = std::min(resolution - 1, x + mean_rad);
            horizontal_mean[row + x] = (prefix[hi + 1] - prefix[lo]) / static_cast<float>(hi - lo + 1);
        }
    }
    for (int x = 0; x < resolution; ++x) {
        prefix[0] = 0.0f;
        for (int y = 0; y < resolution; ++y)
            prefix[y + 1] = prefix[y] + horizontal_mean[static_cast<size_t>(y) * resolution + x];
        for (int y = 0; y < resolution; ++y) {
            const size_t i = static_cast<size_t>(y) * resolution + x;
            const int lo = std::max(0, y - mean_rad), hi = std::min(resolution - 1, y + mean_rad);
            const float mean_h = (prefix[hi + 1] - prefix[lo]) / static_cast<float>(hi - lo + 1);
            const float slope = std::hypot(local_solver_.terrain_slope_e_[i], local_solver_.terrain_slope_n_[i]);
            const float relative_h = local_solver_.terrain_height_[i] - mean_h;
            local_solver_.terrain_ridge_exposure_[i] = std::clamp(
                std::max(smooth01(0.025f, 0.22f, slope) * 0.72f,
                         smooth01(35.0f, 240.0f, relative_h) * 0.62f), 0.0f, 1.0f);
            local_solver_.terrain_valley_basin_[i] = std::clamp(
                smooth01(25.0f, 190.0f, -relative_h) * (1.0f - smooth01(0.035f, 0.18f, slope)), 0.0f, 1.0f);
        }
    }

    const int flow_rad = std::clamp(static_cast<int>(std::round(260.0f / dx)), 2, 16);
    build_flow_slopes(local_solver_.terrain_height_, resolution, resolution, dx, dy, flow_rad,
                      local_solver_.flow_slope_e_, local_solver_.flow_slope_n_);
    if (!solver_.surface_.empty())
        build_thermal_surface(local_solver_, local_solver_.min_e_, local_solver_.min_n_, kLocalSpanM, kLocalSpanM);

    const int base_w = solver_.grid_w_, base_h = solver_.grid_h_;
    const size_t base_cells = static_cast<size_t>(base_w) * base_h;
    const float base_de = static_cast<float>(solver_.span_e_ / (base_w - 1.0));
    const float base_dn = static_cast<float>(solver_.span_n_ / (base_h - 1.0));
    auto sample_base = [&](double east, double north, int level) {
        const float gx = std::clamp(static_cast<float>((east - solver_.min_e_) / base_de), 0.0f, static_cast<float>(base_w - 1));
        const float gy = std::clamp(static_cast<float>((north - solver_.min_n_) / base_dn), 0.0f, static_cast<float>(base_h - 1));
        const int x0 = std::min(base_w - 2, static_cast<int>(gx));
        const int y0 = std::min(base_h - 2, static_cast<int>(gy));
        const float tx = gx - x0, ty = gy - y0;
        const size_t off = static_cast<size_t>(level) * base_cells;
        const auto *a = solver_.weather_grid_.data() + off + static_cast<size_t>(y0) * base_w + x0;
        const auto *b = a + 1, *c = a + base_w, *d = c + 1;
        auto field = [&](float SimWeatherCell::*m) {
            return std::lerp(std::lerp(a->*m, b->*m, tx), std::lerp(c->*m, d->*m, tx), ty);
        };
        SimWeatherCell cell{};
        cell.u = field(&SimWeatherCell::u); cell.v = field(&SimWeatherCell::v); cell.w = field(&SimWeatherCell::w);
        cell.vapor_gkg = field(&SimWeatherCell::vapor_gkg); cell.liquid_gkg = field(&SimWeatherCell::liquid_gkg);
        cell.temp_c = field(&SimWeatherCell::temp_c); cell.pressure_hpa = field(&SimWeatherCell::pressure_hpa);
        cell.rain_mm_hr = field(&SimWeatherCell::rain_mm_hr); cell.cloud_fraction = field(&SimWeatherCell::cloud_fraction);
        cell.tke = field(&SimWeatherCell::tke);
        return cell;
    };
    const float local_solar = std::clamp(local_solver_.sun.y, 0.0f, 1.0f);
    float level_h_fac[kWeatherLevelCount];
    for (int level = 0; level < kWeatherLevelCount; ++level)
        level_h_fac[level] = std::exp(-kWeatherLevelAglM[level] / 1350.0f);
    const auto &previous = handoff_weather_;
    for (int y = 0; y < resolution; ++y) {
        const double north = local_solver_.min_n_ + y * dy;
        for (int x = 0; x < resolution; ++x) {
            const size_t i = static_cast<size_t>(y) * resolution + x;
            const double east = local_solver_.min_e_ + x * dx;
            const float ge = local_solver_.flow_slope_e_[i], gn = local_solver_.flow_slope_n_[i];
            const float ridge = local_solver_.terrain_ridge_exposure_[i];
            const float basin = local_solver_.terrain_valley_basin_[i];
            double old_e = 0.0, old_n = 0.0;
            float handoff_weight = 0.0f;
            if (!previous.local_grid.empty()) {
                const double lon = world->anchor_lon + east / world->metres_lon;
                const double lat = world->anchor_lat + north / world->metres_lat;
                old_e = (lon - previous.anchor_lon) * previous.metres_lon;
                old_n = (lat - previous.anchor_lat) * previous.metres_lat;
                const double e = old_e - previous.local_min_e;
                const double n = old_n - previous.local_min_n;
                const double fine_edge = std::min({e, n, previous.local_span_e - e, previous.local_span_n - n});
                handoff_weight = smooth01(0.0f, 600.0f, static_cast<float>(fine_edge)) *
                    smooth01(0.0f, 8000.0f, static_cast<float>(distance_inside(previous, old_e, old_n)));
            }
            for (int level = 0; level < kWeatherLevelCount; ++level) {
                SimWeatherCell cell = sample_base(east, north, level);
                // Blend coarse regional flow into fine valley/spur deflection on initialization.
                float du = cell.u, dv = cell.v;
                orographic_deflect_wind(cell.u, cell.v, ge, gn, ridge, basin,
                                        level_h_fac[level], local_solar, du, dv);
                cell.u = std::lerp(cell.u, du, 0.72f);
                cell.v = std::lerp(cell.v, dv, 0.72f);
                if (handoff_weight > 0.0f)
                    cell = blend_cells(cell, sample_weather_model(previous, old_e, old_n, kWeatherLevelAglM[level]), handoff_weight);
                local_solver_.weather_grid_[static_cast<size_t>(level) * local_cells + i] = cell;
            }
            if (!local_solver_.surface_.empty()) {
                const int bx = std::clamp(static_cast<int>(std::lround((east - solver_.min_e_) / base_de)), 0, base_w - 1);
                const int by = std::clamp(static_cast<int>(std::lround((north - solver_.min_n_) / base_dn)), 0, base_h - 1);
                const size_t coarse = static_cast<size_t>(by) * base_w + bx;
                auto &surface = local_solver_.surface_[i];
                const auto &parent = solver_.surface_[coarse];
                surface.skin_c = local_solver_.weather_grid_[i].temp_c +
                    (parent.skin_c - solver_.weather_grid_[coarse].temp_c) * (1.0f - std::abs(parent.water - surface.water));
                surface.soil_water_mm = parent.soil_water_mm;
            }
            if (!solver_.cloud_sim_.empty()) {
                const float gx = std::clamp(static_cast<float>((east - solver_.min_e_) / base_de), 0.0f, static_cast<float>(base_w - 1));
                const float gy = std::clamp(static_cast<float>((north - solver_.min_n_) / base_dn), 0.0f, static_cast<float>(base_h - 1));
                const int x0 = std::min(base_w - 2, static_cast<int>(gx));
                const int y0 = std::min(base_h - 2, static_cast<int>(gy));
                const float tx = gx - x0, ty = gy - y0;
                const auto *a = solver_.cloud_sim_.data() + static_cast<size_t>(y0) * base_w + x0;
                const auto *b = a + 1, *c = a + base_w, *d = c + 1;
                auto cf = [&](float CloudSimCell::*m) {
                    return std::lerp(std::lerp(a->*m, b->*m, tx), std::lerp(c->*m, d->*m, tx), ty);
                };
                CloudSimCell cs{};
                cs.mass = cf(&CloudSimCell::mass);
                cs.top_h = cf(&CloudSimCell::top_h);
                cs.base_off = cf(&CloudSimCell::base_off);
                cs.anvil = cf(&CloudSimCell::anvil);
                cs.precip_age = cf(&CloudSimCell::precip_age);
                cs.shear_e = cf(&CloudSimCell::shear_e);
                cs.shear_n = cf(&CloudSimCell::shear_n);
                cs.turb_bub = cf(&CloudSimCell::turb_bub);
                local_solver_.cloud_sim_[i] = cs;
            }
        }
    }
    local_solver_.weather_next_ = local_solver_.weather_grid_;
    local_solver_.cloud_sim_next_ = local_solver_.cloud_sim_;
    local_solver_.dyn_cells_ = solver_.dyn_cells_;
    local_solver_.dyn_cell_count_ = solver_.dyn_cell_count_;
    apply_forced_cells_to_solver(local_solver_);
    refresh_local_refinement_climate();
    ++local_terrain_generation_;
    local_refinement_pending_ = false;
    std::printf("[WX-SIM] Local valley refinement %dx%d over %.0f km (%.0f m cells)\n",
                resolution, resolution, kLocalSpanM / 1000.0, dx);
}

void RegionalAtmosphere::refresh_local_refinement_climate() {
    if (local_solver_.weather_grid_.empty()) return;
    const int local_w = local_solver_.grid_w_, local_h = local_solver_.grid_h_;
    const int base_w = solver_.grid_w_, base_h = solver_.grid_h_;
    const auto &src = solver_.weather_worker_climate_field_;
    auto &dst = local_solver_.weather_worker_climate_field_;
    dst.assign(static_cast<size_t>(local_w) * local_h * 4, 0.0f);
    if (src.size() != static_cast<size_t>(base_w) * base_h * 4 || base_w < 2 || base_h < 2) return;
    const float base_de = static_cast<float>(solver_.span_e_ / (base_w - 1.0));
    const float base_dn = static_cast<float>(solver_.span_n_ / (base_h - 1.0));
    for (int y = 0; y < local_h; ++y) {
        const double north = local_solver_.min_n_ + y * (local_solver_.span_n_ / (local_h - 1.0));
        const float gy = std::clamp(static_cast<float>((north - solver_.min_n_) / base_dn), 0.0f, static_cast<float>(base_h - 1));
        const int y0 = std::min(base_h - 2, static_cast<int>(gy));
        const float ty = gy - y0;
        for (int x = 0; x < local_w; ++x) {
            const double east = local_solver_.min_e_ + x * (local_solver_.span_e_ / (local_w - 1.0));
            const float gx = std::clamp(static_cast<float>((east - solver_.min_e_) / base_de), 0.0f, static_cast<float>(base_w - 1));
            const int x0 = std::min(base_w - 2, static_cast<int>(gx));
            const float tx = gx - x0;
            const size_t o = (static_cast<size_t>(y) * local_w + x) * 4;
            const size_t a = (static_cast<size_t>(y0) * base_w + x0) * 4;
            const size_t b = a + 4;
            const size_t c = a + static_cast<size_t>(base_w) * 4;
            const size_t d = c + 4;
            for (int k = 0; k < 4; ++k)
                dst[o + k] = std::lerp(std::lerp(src[a + k], src[b + k], tx), std::lerp(src[c + k], src[d + k], tx), ty);
        }
    }
}

void RegionalAtmosphere::sync_local_refinement_boundary() {
    if (local_solver_.weather_grid_.empty() || solver_.weather_grid_.empty()) return;
    const int local_w = local_solver_.grid_w_, local_h = local_solver_.grid_h_;
    const int base_w = solver_.grid_w_, base_h = solver_.grid_h_;
    const size_t local_cells = static_cast<size_t>(local_w) * local_h;
    const size_t base_cells = static_cast<size_t>(base_w) * base_h;
    const double local_de = local_solver_.span_e_ / (local_w - 1.0);
    const double local_dn = local_solver_.span_n_ / (local_h - 1.0);
    const float base_de = static_cast<float>(solver_.span_e_ / (base_w - 1.0));
    const float base_dn = static_cast<float>(solver_.span_n_ / (base_h - 1.0));
    // Davies nested-grid sponge rim: exact Dirichlet at d=0, smooth relaxation inward for d=1..3.
    static constexpr int kRim = 4;
    static constexpr float kRimWeight[kRim] = {1.0f, 0.35f, 0.16f, 0.06f};
    for (int y = 0; y < local_h; ++y) {
        const int dy_edge = std::min(y, local_h - 1 - y);
        const double north = local_solver_.min_n_ + y * local_dn;
        const float gy = std::clamp(static_cast<float>((north - solver_.min_n_) / base_dn), 0.0f, static_cast<float>(base_h - 1));
        const int y0 = std::min(base_h - 2, static_cast<int>(gy));
        const float ty = gy - y0;
        for (int x = 0; x < local_w; ++x) {
            const int dist = std::min(dy_edge, std::min(x, local_w - 1 - x));
            if (dist >= kRim) {
                x = local_w - 1 - kRim;
                continue;
            }
            const float w = kRimWeight[dist];
            const double east = local_solver_.min_e_ + x * local_de;
            const float gx = std::clamp(static_cast<float>((east - solver_.min_e_) / base_de), 0.0f, static_cast<float>(base_w - 1));
            const int x0 = std::min(base_w - 2, static_cast<int>(gx));
            const float tx = gx - x0;
            const size_t li = static_cast<size_t>(y) * local_w + x;
            const size_t gi = static_cast<size_t>(y0) * base_w + x0;
            for (int level = 0; level < kWeatherLevelCount; ++level) {
                const auto *a = solver_.weather_grid_.data() + static_cast<size_t>(level) * base_cells + gi;
                const auto *b = a + 1, *c = a + base_w, *d = c + 1;
                auto field = [&](float SimWeatherCell::*m) {
                    return std::lerp(std::lerp(a->*m, b->*m, tx), std::lerp(c->*m, d->*m, tx), ty);
                };
                SimWeatherCell &dst = local_solver_.weather_grid_[static_cast<size_t>(level) * local_cells + li];
                dst.u = std::lerp(dst.u, field(&SimWeatherCell::u), w);
                dst.v = std::lerp(dst.v, field(&SimWeatherCell::v), w);
                dst.w = std::lerp(dst.w, field(&SimWeatherCell::w), w);
                dst.vapor_gkg = std::lerp(dst.vapor_gkg, field(&SimWeatherCell::vapor_gkg), w);
                dst.liquid_gkg = std::lerp(dst.liquid_gkg, field(&SimWeatherCell::liquid_gkg), w);
                dst.temp_c = std::lerp(dst.temp_c, field(&SimWeatherCell::temp_c), w);
                dst.pressure_hpa = std::lerp(dst.pressure_hpa, field(&SimWeatherCell::pressure_hpa), w);
                dst.rain_mm_hr = std::lerp(dst.rain_mm_hr, field(&SimWeatherCell::rain_mm_hr), w);
                dst.cloud_fraction = std::lerp(dst.cloud_fraction, field(&SimWeatherCell::cloud_fraction), w);
                dst.tke = std::lerp(dst.tke, field(&SimWeatherCell::tke), w);
                if (dist == 0)
                    local_solver_.weather_next_[static_cast<size_t>(level) * local_cells + li] = dst;
            }
            if (!solver_.cloud_sim_.empty() && !local_solver_.cloud_sim_.empty()) {
                const auto *a = solver_.cloud_sim_.data() + gi;
                const auto *b = a + 1, *c = a + base_w, *d = c + 1;
                auto cf = [&](float CloudSimCell::*m) {
                    return std::lerp(std::lerp(a->*m, b->*m, tx), std::lerp(c->*m, d->*m, tx), ty);
                };
                auto &dst_c = local_solver_.cloud_sim_[li];
                dst_c.mass = std::lerp(dst_c.mass, cf(&CloudSimCell::mass), w);
                dst_c.top_h = std::lerp(dst_c.top_h, cf(&CloudSimCell::top_h), w);
                dst_c.base_off = std::lerp(dst_c.base_off, cf(&CloudSimCell::base_off), w);
                dst_c.anvil = std::lerp(dst_c.anvil, cf(&CloudSimCell::anvil), w);
                dst_c.precip_age = std::lerp(dst_c.precip_age, cf(&CloudSimCell::precip_age), w);
                dst_c.shear_e = std::lerp(dst_c.shear_e, cf(&CloudSimCell::shear_e), w);
                dst_c.shear_n = std::lerp(dst_c.shear_n, cf(&CloudSimCell::shear_n), w);
                dst_c.turb_bub = std::lerp(dst_c.turb_bub, cf(&CloudSimCell::turb_bub), w);
                if (dist == 0 && !local_solver_.cloud_sim_next_.empty())
                    local_solver_.cloud_sim_next_[li] = dst_c;
            }
        }
    }
    local_solver_.weather_worker_active_ = solver_.weather_worker_active_;
    local_solver_.synoptic_weather_ = solver_.synoptic_weather_;
    local_solver_.source = solver_.source;
    local_solver_.regime_ = solver_.regime_;
    local_solver_.dyn_cells_ = solver_.dyn_cells_;
    local_solver_.dyn_cell_count_ = solver_.dyn_cell_count_;
}

bool RegionalAtmosphere::advance_weather_with_refinement(
    float dt, const Vec3 &sun, const WeatherSnapshot &forcing,
    const std::atomic<bool> *stop_requested) {
    const float step_limit = map_export_step_sec_ > 0.0f ? map_export_step_sec_
                           : (timelapse_step_sec_ > 0.0f ? 6.0f : 0.35f);
    if (!solver_.step(dt, sun, forcing, stop_requested, step_limit)) return false;
    if (stop_requested && stop_requested->load(std::memory_order_acquire)) return false;
    if (map_export_step_sec_ > 0.35f || local_solver_.weather_grid_.empty()) return true;
    sync_local_refinement_boundary();
    return local_solver_.step(dt, sun, forcing, stop_requested, step_limit);
}

WeatherWorkStats RegionalAtmosphere::work_stats() const {
    return {weather_steps_.load(std::memory_order_relaxed), field_uploads_,
            weather_solve_us_.load(std::memory_order_relaxed) / 1000.0,
            weather_publish_us_.load(std::memory_order_relaxed) / 1000.0};
}

WeatherDebugSlice RegionalAtmosphere::debug_slice(double east_m, double north_m, int level, int sample_stride) const {
    WeatherDebugSlice slice;
    if (level < 0 || level >= kWeatherLevelCount || !weather_model_ready_) return slice;
    const auto t = render_transform();
    east_m = (east_m - t.e_offset) / t.e_scale;
    north_m = (north_m - t.n_offset) / t.n_scale;
    const int stride = std::clamp(sample_stride, 1, 8);
    const bool local = frame_weather_.local_grid_w > 1 && frame_weather_.local_grid_h > 1 &&
        east_m >= frame_weather_.local_min_e && east_m <= frame_weather_.local_min_e + frame_weather_.local_span_e &&
        north_m >= frame_weather_.local_min_n && north_m <= frame_weather_.local_min_n + frame_weather_.local_span_n;
    const auto &grid = local ? frame_weather_.local_grid : frame_weather_.grid;
    const auto &terrain = local ? frame_weather_.local_terrain : frame_weather_.terrain;
    const auto &ridge = local ? frame_weather_.local_ridge_exposure : solver_.terrain_ridge_exposure_;
    const auto &basin = local ? frame_weather_.local_valley_basin : solver_.terrain_valley_basin_;
    const int width = local ? frame_weather_.local_grid_w : frame_weather_.grid_w;
    const int height = local ? frame_weather_.local_grid_h : frame_weather_.grid_h;
    const double min_e = local ? frame_weather_.local_min_e : frame_weather_.min_e;
    const double min_n = local ? frame_weather_.local_min_n : frame_weather_.min_n;
    const double span_e = local ? frame_weather_.local_span_e : frame_weather_.span_e;
    const double span_n = local ? frame_weather_.local_span_n : frame_weather_.span_n;
    const double de = span_e / (width - 1), dn = span_n / (height - 1);
    const int x_mid = static_cast<int>(std::round((east_m - min_e) / de));
    const int y_mid = static_cast<int>(std::round((north_m - min_n) / dn));
    slice.agl_m = kWeatherLevelAglM[level];
    slice.step_e_m = static_cast<float>(de * stride * t.e_scale);
    slice.step_n_m = static_cast<float>(dn * stride * t.n_scale);
    slice.locally_refined = local;
    if (grid.empty()) return slice;
    slice.generation = frame_weather_.generation;
    const size_t offset = static_cast<size_t>(level) * width * height;
    for (int row = 0; row < slice.width; ++row) {
        const int y = y_mid + (slice.width / 2 - row) * stride;
        for (int col = 0; col < slice.width; ++col) {
            const int x = x_mid + (col - slice.width / 2) * stride;
            if (x < 0 || x >= width || y < 0 || y >= height) continue;
            const size_t i = static_cast<size_t>(y) * width + x;
            if (i >= terrain.size() || i >= ridge.size() || i >= basin.size()) continue;
            const auto &src = grid[offset + i];
            slice.cells[row * slice.width + col] = {
                {static_cast<float>((min_e + x * de) * t.e_scale + t.e_offset),
                 static_cast<float>((min_n + y * dn) * t.n_scale + t.n_offset), terrain[i] + slice.agl_m},
                {src.u, src.v, src.w},
                src.cloud_fraction, src.liquid_gkg, src.rain_mm_hr,
                ridge[i], basin[i], true
            };
        }
    }
    return slice;
}

WeatherDebugCell RegionalAtmosphere::debug_sample(double east_m, double north_m, int level) const {
    WeatherDebugCell cell{};
    if (level < 0 || level >= kWeatherLevelCount || !has_model()) return cell;
    const auto &frame = frame_weather_;
    const auto t = render_transform();
    east_m = (east_m - t.e_offset) / t.e_scale;
    north_m = (north_m - t.n_offset) / t.n_scale;
    if (distance_inside(frame, east_m, north_m) < 0.0) return cell;
    if (frame.grid_w < 2 || frame.grid_h < 2 ||
        frame.terrain.size() < static_cast<size_t>(frame.grid_w) * frame.grid_h) return cell;
    const auto elevation = [&](const std::vector<float> &terrain, int width, int height,
                               double min_e, double min_n, double span_e, double span_n) {
        const double gx = std::clamp((east_m - min_e) / span_e, 0.0, 1.0) * (width - 1);
        const double gy = std::clamp((north_m - min_n) / span_n, 0.0, 1.0) * (height - 1);
        const int x = std::min(width - 2, static_cast<int>(gx));
        const int y = std::min(height - 2, static_cast<int>(gy));
        const float tx = static_cast<float>(gx - x), ty = static_cast<float>(gy - y);
        const size_t i = static_cast<size_t>(y) * width + x;
        return std::lerp(std::lerp(terrain[i], terrain[i + 1], tx),
                         std::lerp(terrain[i + width], terrain[i + width + 1], tx), ty);
    };
    float ground = elevation(frame.terrain, frame.grid_w, frame.grid_h,
                             frame.min_e, frame.min_n, frame.span_e, frame.span_n);
    const float local_weight = local_weather_weight(frame, east_m, north_m);
    if (local_weight > 0.0f && frame.local_grid_w > 1 && frame.local_grid_h > 1 &&
        frame.local_terrain.size() >= static_cast<size_t>(frame.local_grid_w) * frame.local_grid_h)
        ground = std::lerp(ground, elevation(frame.local_terrain, frame.local_grid_w, frame.local_grid_h,
                           frame.local_min_e, frame.local_min_n, frame.local_span_e, frame.local_span_n), local_weight);
    const float agl = kWeatherLevelAglM[level];
    const auto wind = sample_weather_model(frame, east_m, north_m, agl);
    cell.position_enu_m = {static_cast<float>(east_m * t.e_scale + t.e_offset),
                           static_cast<float>(north_m * t.n_scale + t.n_offset), ground + agl};
    cell.wind_enu_mps = {wind.u, wind.v, wind.w};
    cell.cloud_fraction = wind.cloud_fraction;
    cell.liquid_gkg = wind.liquid_gkg;
    cell.rain_mm_hr = wind.rain_mm_hr;
    cell.valid = true;
    return cell;
}

RegionalAtmosphere::SimWeatherCell RegionalAtmosphere::blend_cells(
    const SimWeatherCell &a, const SimWeatherCell &b, float weight
) {
    return {
        std::lerp(a.u, b.u, weight), std::lerp(a.v, b.v, weight), std::lerp(a.w, b.w, weight),
        std::lerp(a.vapor_gkg, b.vapor_gkg, weight), std::lerp(a.liquid_gkg, b.liquid_gkg, weight),
        std::lerp(a.temp_c, b.temp_c, weight), std::lerp(a.pressure_hpa, b.pressure_hpa, weight),
        std::lerp(a.rain_mm_hr, b.rain_mm_hr, weight),
        std::lerp(a.cloud_fraction, b.cloud_fraction, weight), std::lerp(a.tke, b.tke, weight)
    };
}

float RegionalAtmosphere::local_weather_weight(const WeatherPublication &frame, double east_m, double north_m) {
    if (frame.local_grid.empty()) return 0.0f;
    const double e = east_m - frame.local_min_e;
    const double n = north_m - frame.local_min_n;
    const double edge = std::min({e, n, frame.local_span_e - e, frame.local_span_n - n});
    return smooth01(600.0f, 2200.0f, static_cast<float>(edge));
}

RegionalAtmosphere::SimWeatherCell RegionalAtmosphere::sample_weather_model(
    const WeatherPublication &frame, double east_m, double north_m, double agl_m, bool use_local
) {
    const auto [l0, l1, tz] = weather_levels_at(agl_m);
    auto sample_grid = [&](const std::vector<SimWeatherCell> &grid, int width, int height,
                           double min_e, double min_n, double span_e, double span_n) {
        const double gx = std::clamp((east_m - min_e) / std::max(1.0, span_e) * (width - 1), 0.0, static_cast<double>(width - 1));
        const double gy = std::clamp((north_m - min_n) / std::max(1.0, span_n) * (height - 1), 0.0, static_cast<double>(height - 1));
        const int x0 = std::min(width - 2, static_cast<int>(gx)), y0 = std::min(height - 2, static_cast<int>(gy));
        const float tx = static_cast<float>(gx - x0), ty = static_cast<float>(gy - y0);
        const size_t cells = static_cast<size_t>(width) * height;
        auto sample_level = [&](int lev) {
            const auto *a = grid.data() + static_cast<size_t>(lev) * cells + static_cast<size_t>(y0) * width + x0;
            return blend_cells(blend_cells(a[0], a[1], tx), blend_cells(a[width], a[width + 1], tx), ty);
        };
        if (tz <= 0.0f) return sample_level(l0);
        if (tz >= 1.0f) return sample_level(l1);
        return blend_cells(sample_level(l0), sample_level(l1), tz);
    };
    const SimWeatherCell coarse = sample_grid(frame.grid, frame.grid_w,
        frame.grid_h, frame.min_e, frame.min_n, frame.span_e, frame.span_n);
    const float local_weight = use_local ? local_weather_weight(frame, east_m, north_m) : 0.0f;
    if (local_weight <= 0.0f) return coarse;
    const SimWeatherCell fine = sample_grid(frame.local_grid, frame.local_grid_w,
        frame.local_grid_h, frame.local_min_e, frame.local_min_n, frame.local_span_e, frame.local_span_n);
    return blend_cells(coarse, fine, local_weight);
}

void RegionalAtmosphere::WeatherSolver::seed_cloud_sim() {
    const size_t cells = static_cast<size_t>(grid_w_ * grid_h_);
    if (cells == 0 || weather_grid_.size() < kWeatherLevelCount * cells) return;
    cloud_sim_.resize(cells);
    const size_t l1_off = kCloudLowerLevel * cells, l2_off = kCloudMidLevel * cells, l3_off = kCloudUpperLevel * cells;
    for (size_t i = 0; i < cells; ++i) {
        const auto &l1 = weather_grid_[l1_off + i];
        const auto &l2 = weather_grid_[l2_off + i];
        const auto &l3 = weather_grid_[l3_off + i];
        float sky_trans = 1.0f;
        float liq_sum = 0.0f;
        float w_max = l1.w;
        float max_rain = 0.0f;
        for (int lev = 2; lev < kWeatherLevelCount; ++lev) {
            const auto &c = weather_grid_[static_cast<size_t>(lev) * cells + i];
            sky_trans *= (1.0f - std::clamp(c.cloud_fraction, 0.0f, 1.0f));
            liq_sum += c.liquid_gkg;
            if (std::abs(c.w) > std::abs(w_max)) w_max = c.w;
            max_rain = std::max(max_rain, c.rain_mm_hr);
        }
        const float col_cf = 1.0f - sky_trans;
        const float p_ambient1 = l1.pressure_hpa * terrain_pressure_factor_[i];
        const float qsat1 = saturation_mixing_ratio_gkg(l1.temp_c, p_ambient1);
        const float rh1 = std::clamp(l1.vapor_gkg / std::max(0.1f, qsat1), 0.05f, 1.15f);
        const float w_col = 0.52f * l1.w + 0.48f * l2.w;
        CloudSimCell &cs = cloud_sim_[i];
        cs.mass = std::clamp(col_cf + 0.06f * liq_sum, 0.0f, 1.5f);
        cs.top_h = std::clamp(0.32f + cs.mass * 0.44f + std::max(0.0f, w_max) * 0.04f, 0.16f, 0.98f);
        cs.base_off = std::clamp((0.84f - rh1) * 0.38f - std::max(0.0f, w_col) * 0.03f, -0.18f, 0.24f);
        cs.anvil = std::clamp(smooth01(0.68f, 0.96f, cs.top_h) * 0.55f + smooth01(4.0f, 18.0f, max_rain) * 0.35f, 0.0f, 1.0f);
        cs.precip_age = std::clamp(max_rain / 14.0f, 0.0f, 1.0f);
        cs.shear_e = std::clamp(l3.u - l1.u, -36.0f, 36.0f);
        cs.shear_n = std::clamp(l3.v - l1.v, -36.0f, 36.0f);
        cs.turb_bub = std::clamp(0.12f + l1.tke * 0.45f + std::max(0.0f, w_col) * 0.10f, 0.05f, 1.0f);
    }
    cloud_sim_next_ = cloud_sim_;
}

void RegionalAtmosphere::WeatherSolver::step_cloud_sim(float dt, float solar, float dx, float dy) {
    const size_t cells = static_cast<size_t>(grid_w_ * grid_h_);
    if (cells == 0 || grid_w_ < 3 || grid_h_ < 3 || cloud_sim_.size() != cells ||
        weather_grid_.size() < kWeatherLevelCount * cells)
        return;
    if (cloud_sim_next_.size() != cells) cloud_sim_next_ = cloud_sim_;
    const size_t l0_off = 0, l1_off = kCloudLowerLevel * cells;
    const size_t l2_off = kCloudMidLevel * cells, l3_off = kCloudUpperLevel * cells;
    const float back_e = dt / std::max(1.0f, dx);
    const float back_n = dt / std::max(1.0f, dy);
    const float inv_2dx = 1.0f / std::max(2.0f, 2.0f * dx);
    const float inv_2dy = 1.0f / std::max(2.0f, 2.0f * dy);
    const float inv_dz_12 = 1.0f / (kWeatherLevelAglM[kCloudMidLevel] - kWeatherLevelAglM[kCloudLowerLevel]);
    const float inv_dz_23 = 1.0f / (kWeatherLevelAglM[kCloudUpperLevel] - kWeatherLevelAglM[kCloudMidLevel]);
    const float max_gx = static_cast<float>(grid_w_ - 1);
    const float max_gy = static_cast<float>(grid_h_ - 1);
    const bool emergent = source == WeatherSource::Dynamic;
    const float lcl_alpha = exp_alpha(dt, 140.0f);
    const float mass_alpha = exp_alpha(dt, emergent ? 95.0f : 42.0f);
    const float diffusion = emergent ? std::min(0.08f, 48.0f * dt / std::max(100.0f, dx * dy))
                                     : std::min(0.06f, exp_alpha(dt, 6.0f));
    const float age_alpha = exp_alpha(dt, 180.0f);
    const float top_alpha = exp_alpha(dt, 160.0f);
    const float anvil_alpha = exp_alpha(dt, 180.0f);
    const float cf_alpha = exp_alpha(dt, 68.0f);
    const CloudSimCell * __restrict src_cs = cloud_sim_.data();
    CloudSimCell * __restrict dst_cs = cloud_sim_next_.data();

    run_parallel_rows(1, grid_h_ - 1, cells, [&](int y0_row, int y1_row) {
    for (int y = y0_row; y < y1_row; ++y) {
        const size_t row_off = static_cast<size_t>(y) * grid_w_;
        for (int x = 1; x < grid_w_ - 1; ++x) {
            const size_t i = row_off + x;
            SimWeatherCell &l0 = weather_grid_[l0_off + i];
            SimWeatherCell &l1 = weather_grid_[l1_off + i];
            SimWeatherCell &l2 = weather_grid_[l2_off + i];
            const SimWeatherCell &l3 = weather_grid_[l3_off + i];
            const SimWeatherCell &wl = weather_grid_[l1_off + i - 1], &wr = weather_grid_[l1_off + i + 1];
            const SimWeatherCell &ws = weather_grid_[l1_off + i - grid_w_], &wn = weather_grid_[l1_off + i + grid_w_];
            const SimWeatherCell &ul = weather_grid_[l3_off + i - 1], &ur = weather_grid_[l3_off + i + 1];
            const SimWeatherCell &us = weather_grid_[l3_off + i - grid_w_], &un = weather_grid_[l3_off + i + grid_w_];

            // Semi-Lagrangian transport of simulated cloud water & turret state by mid-cloud steering wind.
            const float steer_u = 0.56f * l1.u + 0.44f * l2.u;
            const float steer_v = 0.56f * l1.v + 0.44f * l2.v;
            const float sx = std::clamp(x - steer_u * back_e, 0.0f, max_gx);
            const float sy = std::clamp(y - steer_v * back_n, 0.0f, max_gy);
            const int x0 = std::min(grid_w_ - 2, static_cast<int>(sx));
            const int y0 = std::min(grid_h_ - 2, static_cast<int>(sy));
            const float tx = sx - x0, ty = sy - y0;
            const float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
            const float w01 = (1.0f - tx) * ty,          w11 = tx * ty;
            const CloudSimCell *a = src_cs + static_cast<size_t>(y0) * grid_w_ + x0;
            const CloudSimCell *b = a + 1, *c = a + grid_w_, *d = c + 1;
            CloudSimCell next_c{};
            next_c.mass       = a->mass * w00       + b->mass * w10       + c->mass * w01       + d->mass * w11;
            next_c.top_h      = a->top_h * w00      + b->top_h * w10      + c->top_h * w01      + d->top_h * w11;
            next_c.base_off   = a->base_off * w00   + b->base_off * w10   + c->base_off * w01   + d->base_off * w11;
            next_c.anvil      = a->anvil * w00      + b->anvil * w10      + c->anvil * w01      + d->anvil * w11;
            next_c.precip_age = a->precip_age * w00 + b->precip_age * w10 + c->precip_age * w01 + d->precip_age * w11;

            // Neighbor interaction: eddy cohesion + compensating dry subsidence & cold-pool gust-front wake!
            const CloudSimCell &cl = src_cs[i - 1], &cr = src_cs[i + 1];
            const CloudSimCell &cs_s = src_cs[i - grid_w_], &cn_n = src_cs[i + grid_w_];
            const float nb_mass = 0.25f * (cl.mass + cr.mass + cs_s.mass + cn_n.mass);
            const float nb_top = 0.25f * (cl.top_h + cr.top_h + cs_s.top_h + cn_n.top_h);
            const float max_nb_top = std::max(std::max(cl.top_h, cr.top_h), std::max(cs_s.top_h, cn_n.top_h));
            const float nb_precip = std::max(std::max(cl.precip_age, cr.precip_age), std::max(cs_s.precip_age, cn_n.precip_age));
            next_c.mass = mixf(next_c.mass, nb_mass, diffusion);
            next_c.top_h = mixf(next_c.top_h, nb_top, diffusion * (0.038f / 0.045f));

            // Moisture convergence, CAPE/lapse buoyancy, Espy LCL height, and upper inversion cap stability!
            const float conv = -((wr.u - wl.u) * inv_2dx + (wn.v - ws.v) * inv_2dy);
            const float div_top = (ur.u - ul.u) * inv_2dx + (un.v - us.v) * inv_2dy;
            const float p_ambient1 = l1.pressure_hpa * terrain_pressure_factor_[i];
            const float qsat1 = saturation_mixing_ratio_gkg(l1.temp_c, p_ambient1);
            const float rh1 = std::clamp(l1.vapor_gkg / std::max(0.1f, qsat1), 0.05f, 1.18f);
            const float rh2 = std::clamp(0.55f + l2.cloud_fraction * 0.40f + l2.liquid_gkg * 0.25f, 0.20f, 1.10f);
            const float w_col = 0.52f * l1.w + 0.48f * l2.w;
            const float lapse_c_km = (l1.temp_c - l2.temp_c) * (inv_dz_12 * 1000.0f);
            const float cap_lapse_km = (l2.temp_c - l3.temp_c) * (inv_dz_23 * 1000.0f);
            const float inversion_cap = std::clamp((5.8f - cap_lapse_km) * 0.28f, -0.35f, 0.85f);

            const float subside = std::max(0.0f, max_nb_top - next_c.top_h - 0.14f) * 0.72f;
            const float gust_lift = std::max(0.0f, nb_precip - next_c.precip_age) * 0.28f;
            const float buoy = std::clamp(
                w_col * 0.38f + conv * 820.0f + (lapse_c_km - 7.5f) * 0.15f +
                (rh1 - 0.78f) * 1.48f + solar * 0.08f + gust_lift - subside,
                -1.2f, 1.9f);
            const float target_base = std::clamp((0.86f - rh1) * 0.42f - std::max(0.0f, w_col) * 0.032f + next_c.precip_age * 0.06f, -0.18f, 0.24f);
            next_c.base_off = mixf(next_c.base_off, target_base, lcl_alpha);

            float col_trans = 1.0f;
            float col_liq = 0.0f;
            for (int lev = 2; lev < kWeatherLevelCount; ++lev) {
                const auto &mc = weather_grid_[static_cast<size_t>(lev) * cells + i];
                col_trans *= (1.0f - std::clamp(mc.cloud_fraction, 0.0f, 1.0f));
                col_liq += mc.liquid_gkg;
            }
            const float col_cf = 1.0f - col_trans;
            const float cond_src = emergent ? (col_liq * 0.55f) : (0.48f * l1.liquid_gkg + 0.52f * l2.liquid_gkg);
            const float entrain = std::max(0.0f, 0.86f - 0.5f * (rh1 + rh2)) * (0.28f + l1.tke) +
                                  std::max(0.0f, -w_col) * 0.16f + subside * 0.22f;
            const float base_mass = emergent ? col_cf : (0.48f * (l1.cloud_fraction + l2.cloud_fraction));
            const float target_mass = std::clamp(
                base_mass + cond_src * 0.22f + std::max(0.0f, buoy) * 0.08f - entrain * (emergent ? 0.18f : 0.36f),
                0.0f, 1.05f);
            next_c.mass = mixf(next_c.mass, target_mass, mass_alpha);

            const float precip_target = std::clamp(
                std::max(0.0f, next_c.mass - 0.52f) * 1.15f + std::max(0.0f, l0.rain_mm_hr) * 0.065f, 0.0f, 1.0f);
            next_c.precip_age = mixf(next_c.precip_age, precip_target, age_alpha);
            if (!emergent)
                next_c.mass = std::max(0.0f, next_c.mass - next_c.precip_age * (0.018f * 15.0f) * exp_alpha(dt, 15.0f));

            const float cap_clamp = std::max(0.28f, 0.99f - std::max(0.0f, inversion_cap) * 0.46f);
            const float top_target = (next_c.mass > 0.10f)
                ? std::clamp(0.32f + next_c.mass * 0.48f + std::max(0.0f, buoy) * 0.25f, 0.18f, cap_clamp)
                : 0.16f;
            next_c.top_h = mixf(next_c.top_h, top_target, top_alpha);
            const float anvil_target = std::clamp(
                smooth01(0.66f, 0.96f, next_c.top_h) * (0.44f + std::max(0.0f, div_top * 240.0f)) +
                std::max(0.0f, inversion_cap) * smooth01(0.22f, 0.65f, next_c.mass) * 0.42f +
                next_c.precip_age * 0.46f, 0.0f, 1.0f);
            next_c.anvil = mixf(next_c.anvil, anvil_target, anvil_alpha);

            next_c.shear_e = std::clamp(l3.u - l1.u, -36.0f, 36.0f);
            next_c.shear_n = std::clamp(l3.v - l1.v, -36.0f, 36.0f);
            const float ax = std::abs(next_c.shear_e), ay = std::abs(next_c.shear_n);
            const float shear_mag = std::max(ax, ay) + 0.4142f * std::min(ax, ay);
            next_c.turb_bub = std::clamp(0.14f + l1.tke * 0.46f + std::max(0.0f, buoy) * 0.36f +
                                         shear_mag * 0.014f, 0.05f, 1.0f);
            dst_cs[i] = next_c;

            // Keep the scripted storm feedback in Manual QA. Dynamic clouds
            // visualize the solved column and leave its water and lift budget alone.
            if (emergent) continue;
            const float sim_cf = std::clamp(next_c.mass * 0.86f + next_c.anvil * 0.24f, 0.0f, 1.0f);
            l1.cloud_fraction = std::clamp(mixf(l1.cloud_fraction, sim_cf, cf_alpha), 0.0f, 1.0f);
            l2.cloud_fraction = std::clamp(mixf(l2.cloud_fraction, std::max(sim_cf * 0.90f, next_c.anvil), cf_alpha), 0.0f, 1.0f);
            const float w_fb = (buoy > 0.14f && next_c.precip_age < 0.45f)
                ? (buoy * 0.24f)
                : (-next_c.precip_age * next_c.mass * 0.38f);
            l1.w = std::clamp(l1.w + w_fb * cf_alpha, -10.0f, 10.0f);
            const float rain_fb = next_c.precip_age * std::max(0.0f, next_c.mass - 0.26f) * 9.8f;
            if (rain_fb > 0.05f) {
                l1.rain_mm_hr = std::clamp(l1.rain_mm_hr + rain_fb * cf_alpha, 0.0f, 45.0f);
                l0.rain_mm_hr = std::clamp(l0.rain_mm_hr + rain_fb * 0.85f * cf_alpha, 0.0f, 45.0f);
            }
        }
    }
    });
    cloud_sim_.swap(cloud_sim_next_);
}

void RegionalAtmosphere::WeatherSolver::settle_rain(float dt) {
    const size_t cells = static_cast<size_t>(grid_w_) * grid_h_;
    std::array<RainFallStep, kWeatherLevelCount> fallout{};
    for (int level = 0; level < kWeatherLevelCount; ++level)
        fallout[level] = rain_fall_step(dt, layer_depth_m(level));

    run_parallel_rows(1, grid_h_ - 1, cells, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 1; x < grid_w_ - 1; ++x) {
                const size_t i = static_cast<size_t>(y) * grid_w_ + x;
                const float h_fac_terrain = terrain_pressure_factor_[i];
                float incoming = 0.0f;
                for (int level = kWeatherLevelCount - 1; level >= 0; --level) {
                    auto &cell = weather_grid_[static_cast<size_t>(level) * cells + i];
                    const bool allow_auto = level >= 3;
                    const float liq_eff = allow_auto ? cell.liquid_gkg : std::min(cell.liquid_gkg, kWarmRainCloudThreshold);
                    if (incoming <= 0.0f && cell.rain_mm_hr <= 0.0f &&
                        liq_eff <= kWarmRainCloudThreshold) continue;
                    const float p_ambient = cell.pressure_hpa * h_fac_terrain;
                    const float rho = std::clamp(100.0f * p_ambient /
                        (287.05f * std::max(190.0f, cell.temp_c + 273.15f)), 0.32f, 1.45f);
                    const float qsat = saturation_mixing_ratio_gkg(cell.temp_c, p_ambient);
                    WarmRainLayer water{liq_eff, cell.vapor_gkg, cell.temp_c, cell.rain_mm_hr};
                    incoming = settle_warm_rain(water, fallout[level], rho * layer_depth_m(level), qsat, incoming);
                    if (allow_auto) cell.liquid_gkg = water.liquid_gkg;
                    cell.vapor_gkg = water.vapor_gkg;
                    cell.temp_c = water.temperature_c;
                    cell.rain_mm_hr = water.rain_mm_hr;
                }
                if (incoming > 0.0f) recharge_weather_surface(surface_[i], incoming);
            }
        }
    });
}

void RegionalAtmosphere::WeatherSolver::update_inflow(
    float dt, float dx, float dy, double hours, int season, double year_frac, const void *syn_tables_ptr) {
    const size_t cells = static_cast<size_t>(grid_w_) * grid_h_;
    const auto *syn_tables = static_cast<const SynopticCoarseTable *>(syn_tables_ptr);
    std::array<float, kWeatherLevelCount> pressure_curve{};
    for (int level = 0; level < kWeatherLevelCount; ++level)
        pressure_curve[level] = std::exp(-kWeatherLevelAglM[level] / 8500.0f);
    constexpr int kRim = 6;
    static constexpr float kSponge[kRim] = {1.0f, 0.72f, 0.48f, 0.28f, 0.14f, 0.05f};
    const float sponge_rate = exp_alpha(dt, 120.0f);
    const auto relax_cell = [&](int x, int y, int dist, Vec2 inward) {
        const size_t i = static_cast<size_t>(y) * grid_w_ + x;
        const double e_pos = min_e_ + dx * x;
        const double n_pos = min_n_ + dy * y;
        const double lon = anchor_lon + e_pos / metres_lon;
        const double lat = weather_anchor_lat_ + n_pos / metres_lat;
        const int ix = std::clamp(x, 1, grid_w_ - 2);
        const int iy = std::clamp(y, 1, grid_h_ - 2);
        const float h_fac_terrain = terrain_pressure_factor_[i];
        for (int level = 0; level < kWeatherLevelCount; ++level) {
            const size_t offset = static_cast<size_t>(level) * cells;
            const size_t interior = static_cast<size_t>(iy) * grid_w_ + ix;
            const float agl = kWeatherLevelAglM[level];
            const auto syn = syn_tables
                ? syn_tables[level].sample(e_pos, n_pos)
                : sample_iberian_synoptic(lat, lon, agl, hours, season, air_mass_seed_, year_frac);
            auto &cell = weather_grid_[offset + i];
            const float vn = syn.wind_mps.x * inward.x + syn.wind_mps.y * inward.y;
            const float inflow_w = smooth01(-0.5f, 3.5f, vn);
            if (inflow_w <= 1e-4f) {
                if (dist == 0) {
                    cell = weather_grid_[offset + interior];
                    weather_next_[offset + i] = cell;
                }
                continue;
            }
            const float target_temp = syn.sea_level_temp_c - (terrain_height_[i] + agl) * 0.0065f;
            const float target_p = syn.msl_pressure_hpa * pressure_curve[level];
            const float p_ambient = target_p * h_fac_terrain;
            const float lift = syn.wind_mps.x * flow_slope_e_[i] + syn.wind_mps.y * flow_slope_n_[i];
            const float lcl_dip = 1.9f * std::sin(std::clamp(agl / 2400.0f, 0.0f, 1.0f) * 3.14159265f);
            const float upper_dry = 0.0009f * std::max(0.0f, agl - 2200.0f);
            const float dep_agl = std::max(0.65f, syn.dewpoint_depression_c - lcl_dip + upper_dry);
            const float dew = std::min(target_temp - 0.25f,
                target_temp - dep_agl + 0.35f * std::clamp(lift, -1.5f, 1.5f));
            const float qsat = saturation_mixing_ratio_gkg(target_temp, p_ambient);
            const float target_vapor = std::min(saturation_mixing_ratio_gkg(dew, p_ambient), 0.96f * qsat);
            const float target_cf = 0.32f * smooth01(0.70f, 0.98f, target_vapor / std::max(0.1f, qsat));
            if (dist == 0) cell = weather_grid_[offset + interior];
            const float w_edge = (dist == 0) ? inflow_w : kSponge[dist] * sponge_rate * inflow_w;
            cell.u = mixf(cell.u, syn.wind_mps.x, w_edge);
            cell.v = mixf(cell.v, syn.wind_mps.y, w_edge);
            cell.w = mixf(cell.w, syn.synoptic_w_mps, w_edge);
            cell.temp_c = mixf(cell.temp_c, target_temp, w_edge);
            cell.pressure_hpa = mixf(cell.pressure_hpa, target_p, w_edge);
            cell.vapor_gkg = mixf(cell.vapor_gkg, target_vapor, w_edge);
            cell.liquid_gkg = mixf(cell.liquid_gkg, 0.0f, w_edge);
            cell.cloud_fraction = mixf(cell.cloud_fraction, target_cf, w_edge);
            cell.rain_mm_hr = mixf(cell.rain_mm_hr, 0.0f, w_edge);
            if (dist == 0) weather_next_[offset + i] = cell;
        }
    };
    for (int y = 0; y < grid_h_; ++y) {
        const int dy_edge = std::min(y, grid_h_ - 1 - y);
        for (int x = 0; x < grid_w_; ++x) {
            const int dx_edge = std::min(x, grid_w_ - 1 - x);
            const int dist = std::min(dx_edge, dy_edge);
            if (dist >= kRim) {
                x = grid_w_ - 1 - kRim;
                continue;
            }
            Vec2 inward{};
            if (x < kRim) inward.x += 1.0f;
            if (x >= grid_w_ - kRim) inward.x -= 1.0f;
            if (y < kRim) inward.y += 1.0f;
            if (y >= grid_h_ - kRim) inward.y -= 1.0f;
            relax_cell(x, y, dist, inward);
        }
    }
}

bool RegionalAtmosphere::WeatherSolver::step(
    float dt, const Vec3 &sun_dir, const WeatherSnapshot &forcing,
    const std::atomic<bool> *stop_requested, float step_limit) {
    if (weather_grid_.empty()) return true;
    ScopedFlushDenormals ftz_guard;
    synoptic_weather_ = forcing;
    sun = sun_dir;
    dt = std::clamp(dt, 0.02f, step_limit);
    solved_time += dt;
    const size_t cells = static_cast<size_t>(grid_w_ * grid_h_);
    const float dx = static_cast<float>(span_e_ / (grid_w_ - 1));
    const float dy = static_cast<float>(span_n_ / (grid_h_ - 1));
    const double lat = weather_anchor_lat_ != 0.0 ? weather_anchor_lat_ * DEG2RAD_D : 42.0 * DEG2RAD_D;
    const float coriolis = static_cast<float>(2.0 * 7.2921159e-5 * std::sin(lat));
    const float solar = std::clamp(sun_dir.y, 0.0f, 1.0f);
    const double dir = forcing.wind_dir_from_deg * DEG2RAD_D;
    const float global_u = static_cast<float>(-std::sin(dir) * forcing.wind_speed_10m_mps);
    const float global_v = static_cast<float>(-std::cos(dir) * forcing.wind_speed_10m_mps);
    const double hours = std::max(0.0, solved_time) / 3600.0;
    const double year_frac = simulation_year_fraction(
        simulation_date_time(std::max(0.0, solved_time), season_override_));
    const float season_soil = seasonal_cycle(year_frac, 1.55f, 1.25f, 1.00f, 1.25f);
    const bool emergent = source == WeatherSource::Dynamic && surface_.size() == cells;
    std::array<IberianAir, kWeatherLevelCount> background{};
    std::array<SynopticCoarseTable, kWeatherLevelCount> synoptic_tables{};
    if (emergent) {
        SolverThreadPool::instance().parallel_range(0, kWeatherLevelCount, cells, [&](int l0_i, int l1_i) {
            for (int lev = l0_i; lev < l1_i; ++lev) {
                background[lev] = sample_iberian_air(forcing, kWeatherLevelAglM[lev]);
                synoptic_tables[lev].fill(
                    weather_anchor_lat_, anchor_lon, metres_lat, metres_lon,
                    min_e_, min_n_, span_e_, span_n_,
                    kWeatherLevelAglM[lev], hours, forcing.season, air_mass_seed_, year_frac);
            }
        });
        if (!suppress_dynamic_advance_) {
            air_mass_offset_e_ += global_u * dt;
            air_mass_offset_n_ += global_v * dt;
            update_inflow(dt, dx, dy, hours, forcing.season, year_frac, synoptic_tables.data());
        }
    }
    const SimWeatherCell * __restrict old = weather_grid_.data();
    SimWeatherCell * __restrict next = weather_next_.data();
    if (!emergent) std::fill(weather_rain_flux_.begin(), weather_rain_flux_.end(), 0.0f);
    std::vector<float> thermal_parcel_c;
    std::vector<int> syn_x0;
    std::vector<float> syn_tx;
    if (emergent) {
        thermal_parcel_c.resize(cells);
        for (size_t i = 0; i < cells; ++i) {
            const float skin_excess = std::max(0.0f, surface_[i].skin_c - old[i].temp_c);
            // Mix the heated surface parcel with the surrounding near-surface air.
            thermal_parcel_c[i] = old[i].temp_c + 0.15f * skin_excess;
        }
        syn_x0.resize(static_cast<size_t>(grid_w_));
        syn_tx.resize(static_cast<size_t>(grid_w_));
        for (int x = 0; x < grid_w_; ++x) {
            synoptic_tables[0].coord_x(min_e_ + dx * x, syn_x0[x], syn_tx[x]);
        }
    }
    // A thermal core occupies only part of a regional cell. The fine grid can
    // resolve that core, while R0 uses its contribution to the cell-mean lift.
    constexpr float thermal_core_area_m2 = 600.0f * 600.0f;
    const float thermal_area = emergent ? std::min(1.0f, thermal_core_area_m2 / (dx * dy)) : 1.0f;

    const float back_e = dt / std::max(1.0f, dx), back_n = dt / std::max(1.0f, dy);
    const float inv_2dx = 1.0f / std::max(2.0f, 2.0f * dx);
    const float inv_2dy = 1.0f / std::max(2.0f, 2.0f * dy);
    const float max_gx = static_cast<float>(grid_w_ - 1);
    const float max_gy = static_cast<float>(grid_h_ - 1);
    // All transported quantities share the same four neighboring cells.
    auto advect = [&](size_t offset, float x, float y) {
        x = std::clamp(x, 0.0f, max_gx);
        y = std::clamp(y, 0.0f, max_gy);
        const int x0 = std::min(grid_w_ - 2, static_cast<int>(x));
        const int y0 = std::min(grid_h_ - 2, static_cast<int>(y));
        const float tx = x - x0, ty = y - y0;
        const auto *a = old + offset + static_cast<size_t>(y0) * grid_w_ + x0;
        const auto *b = a + 1, *c = a + grid_w_, *d = c + 1;
        SimWeatherCell out{};
#if defined(__AVX2__) && defined(__FMA__)
        // Eight adjacent quantities within a cell fit one AVX register. Copying
        // their representation avoids treating struct members as a float array.
        static_assert(offsetof(SimWeatherCell, cloud_fraction) == sizeof(__m256));
        auto load = [](const SimWeatherCell *p) {
            __m256 v;
            std::memcpy(&v, p, sizeof(v));
            return v;
        };
        auto lerp_avx = [](__m256 lhs, __m256 rhs, __m256 t) {
            return _mm256_fmadd_ps(_mm256_sub_ps(rhs, lhs), t, lhs);
        };
        const __m256 u = _mm256_set1_ps(tx), v = _mm256_set1_ps(ty);
        const __m256 values = lerp_avx(lerp_avx(load(a), load(b), u), lerp_avx(load(c), load(d), u), v);
        std::memcpy(static_cast<void *>(&out), &values, sizeof(values));
        const float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
        const float w01 = (1.0f - tx) * ty,          w11 = tx * ty;
#else
        const float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
        const float w01 = (1.0f - tx) * ty,          w11 = tx * ty;
        out.u            = a->u * w00            + b->u * w10            + c->u * w01            + d->u * w11;
        out.v            = a->v * w00            + b->v * w10            + c->v * w01            + d->v * w11;
        out.w            = a->w * w00            + b->w * w10            + c->w * w01            + d->w * w11;
        out.vapor_gkg    = a->vapor_gkg * w00    + b->vapor_gkg * w10    + c->vapor_gkg * w01    + d->vapor_gkg * w11;
        out.liquid_gkg   = a->liquid_gkg * w00   + b->liquid_gkg * w10   + c->liquid_gkg * w01   + d->liquid_gkg * w11;
        out.temp_c       = a->temp_c * w00       + b->temp_c * w10       + c->temp_c * w01       + d->temp_c * w11;
        out.pressure_hpa = a->pressure_hpa * w00 + b->pressure_hpa * w10 + c->pressure_hpa * w01 + d->pressure_hpa * w11;
        out.rain_mm_hr   = a->rain_mm_hr * w00   + b->rain_mm_hr * w10   + c->rain_mm_hr * w01   + d->rain_mm_hr * w11;
#endif
        out.cloud_fraction = a->cloud_fraction * w00 + b->cloud_fraction * w10 + c->cloud_fraction * w01 + d->cloud_fraction * w11;
        out.tke            = a->tke * w00            + b->tke * w10            + c->tke * w01            + d->tke * w11;
        return out;
    };

    // Timestep-invariant exponential damping + bounded pseudo-acoustic CFL speed.
    const float eddy_diff = emergent ? std::min(0.16f, exp_alpha(dt, 420.0f))
                                     : (dt <= 0.35f ? 0.05f : 1.0f - std::pow(1.0f - 0.05f, dt / 0.25f));
    const float scalar_diff = emergent ? std::min(0.18f, exp_alpha(dt, 360.0f)) : 0.0f;
    const float soil_floor_alpha = emergent ? exp_alpha(dt, 14400.0f) : 0.0f;
    const float pressure_relax = exp_alpha(dt, 900.0f);
    const float tke_alpha = exp_alpha(dt, 45.0f);
    const float c_max = 0.14f * std::min(dx, dy) / dt;
    const float c_max_sq = c_max * c_max;

    const auto solve_layer_rows = [&](int lev, int y_begin, int y_end) {
        const float agl = kWeatherLevelAglM[lev];
        const float wind_scale = layer_wind_scale(agl);
        const float wind_tau = 26.0f + agl * (0.08f + 0.00001254f * agl);
        const float wind_alpha = exp_alpha(dt, wind_tau);
        const float w_alpha = exp_alpha(dt, 14.0f + agl * 0.003f);
        const float rain_depth = layer_depth_m(lev);
        const float dz_below = lev > 0 ? agl - kWeatherLevelAglM[lev - 1] : rain_depth;
        const float rain_decay = std::exp(-(kWeatherLevelAglM[std::min(lev + 1, kWeatherLevelCount - 1)] - agl) / 3100.0f);
        const auto air = background[lev];
        const auto &syn_table = synoptic_tables[lev];
        const float thermal_relaxation = emergent ? 10800.0f : 1800.0f;
        const float temp_alpha = exp_alpha(dt, thermal_relaxation);
        const size_t layer_off = static_cast<size_t>(lev) * cells;
        const size_t above_off = static_cast<size_t>(std::min(kWeatherLevelCount - 1, lev + 1)) * cells;
        const float pressure_curve = std::exp(-agl / 8500.0f);
        const float density_height = 1.225f * pressure_curve * 288.15f;
        const float ridge_scale = std::exp(-agl / 760.0f);
        const float orog_h_fac = std::exp(-agl / 1350.0f);
        const float thermal_scale = 0.18f * solar * std::exp(-agl / 2100.0f) * thermal_area;
        const float veer = (agl - kWeatherLevelAglM.front()) / kWeatherLevelAglM.back() * 0.0195f;
        for (int y = y_begin; y < y_end; ++y) {
            if ((y & 7) == 0 && stop_requested &&
                stop_requested->load(std::memory_order_acquire)) return false;
            int syn_y0 = 0;
            float syn_ty = 0.0f;
            if (emergent) syn_table.coord_y(min_n_ + dy * y, syn_y0, syn_ty);
            const float one_minus_ty = 1.0f - syn_ty;
            for (int x = 1; x < grid_w_ - 1; ++x) {
                const size_t i = static_cast<size_t>(y) * grid_w_ + x;
                const size_t k = layer_off + i;
                IberianSynopticSample syn{};
                if (emergent) {
                    const float tx = syn_tx[x];
                    const float omx = 1.0f - tx;
                    syn = syn_table.sample_uv(syn_x0[x], syn_y0, omx * one_minus_ty, tx * one_minus_ty,
                                              omx * syn_ty, tx * syn_ty);
                }
                const SimWeatherCell &old_here = old[k];
                SimWeatherCell c = advect(layer_off, x - old_here.u * back_e, y - old_here.v * back_n);

                const SimWeatherCell &wl = old[layer_off + i - 1], &wr = old[layer_off + i + 1];
                const SimWeatherCell &ws = old[layer_off + i - grid_w_], &wn = old[layer_off + i + grid_w_];
                c.u = mixf(c.u, 0.25f * (wl.u + wr.u + ws.u + wn.u), eddy_diff);
                c.v = mixf(c.v, 0.25f * (wl.v + wr.v + ws.v + wn.v), eddy_diff);
                c.pressure_hpa = mixf(c.pressure_hpa,
                    0.25f * (wl.pressure_hpa + wr.pressure_hpa + ws.pressure_hpa + wn.pressure_hpa), eddy_diff);
                if (emergent) {
                    c.temp_c = mixf(c.temp_c, 0.25f * (wl.temp_c + wr.temp_c + ws.temp_c + wn.temp_c), scalar_diff);
                    c.vapor_gkg = mixf(c.vapor_gkg, 0.25f * (wl.vapor_gkg + wr.vapor_gkg + ws.vapor_gkg + wn.vapor_gkg), scalar_diff);
                    c.liquid_gkg = mixf(c.liquid_gkg, 0.25f * (wl.liquid_gkg + wr.liquid_gkg + ws.liquid_gkg + wn.liquid_gkg), scalar_diff);
                    c.cloud_fraction = mixf(c.cloud_fraction, 0.25f * (wl.cloud_fraction + wr.cloud_fraction + ws.cloud_fraction + wn.cloud_fraction), scalar_diff);
                }
                const float dpdx = (wr.pressure_hpa - wl.pressure_hpa) * inv_2dx;
                const float dpdy = (wn.pressure_hpa - ws.pressure_hpa) * inv_2dy;
                const float div = (wr.u - wl.u) * inv_2dx +
                                  (wn.v - ws.v) * inv_2dy;
                const float terrain_h = terrain_height_[i];
                const float h_fac_terrain = terrain_pressure_factor_[i];
                const float rho = emergent
                    ? std::clamp(100.0f * (c.pressure_hpa * h_fac_terrain) /
                                 (287.05f * std::max(190.0f, c.temp_c + 273.15f)), 0.32f, 1.45f)
                    : std::clamp(density_height / std::max(190.0f, c.temp_c + 273.15f), 0.32f, 1.45f);
                const float pressure_accel = 100.0f / rho;
                float du = -pressure_accel * dpdx + coriolis * c.v;
                float dv = -pressure_accel * dpdy - coriolis * c.u;
                const float gamma_eff = std::min(1.38f, (rho * c_max_sq) / std::max(100.0f, 100.0f * c.pressure_hpa));
                const float sea_level_temp = emergent ? syn.sea_level_temp_c : forcing.oat_sl_c;
                const float base_temp = sea_level_temp - (terrain_h + agl) * 0.0065f;
                const float p_target = (emergent ? syn.msl_pressure_hpa : forcing.qnh_hpa) * pressure_curve;
                // Approximate the surface pressure adjustment beneath a warm column.
                const float heat_pressure = emergent ? 0.20f * ridge_scale * (c.temp_c - base_temp) : 0.0f;
                c.pressure_hpa += (-gamma_eff * c.pressure_hpa * div) * dt;
                c.pressure_hpa = std::clamp(mixf(c.pressure_hpa, p_target - heat_pressure, pressure_relax),
                                            p_target - 11.0f, p_target + 11.0f);

                const float slope_e = terrain_slope_e_[i], slope_n = terrain_slope_n_[i];
                // Dissipative low-level slope blocking builds windward pressure and channels flow along valleys.
                const float slope_sq = slope_e * slope_e + slope_n * slope_n;
                if (slope_sq > 1e-4f && ridge_scale > 0.05f) {
                    const float block = (0.18f * ridge_scale) * (c.u * slope_e + c.v * slope_n) / (1.0f + slope_sq);
                    du -= block * slope_e;
                    dv -= block * slope_n;
                }

                const float ref_u = weather_worker_climate_field_[i * 4 + 0];
                const float ref_v = weather_worker_climate_field_[i * 4 + 1];
                const float ref_cloud = weather_worker_climate_field_[i * 4 + 3];
                const float ridge_exposure = terrain_ridge_exposure_[i];
                const float valley_basin = terrain_valley_basin_[i];
                const float raw_u = emergent ? syn.wind_mps.x : (mixf(ref_u, global_u, 0.38f) * wind_scale - global_v * veer);
                const float raw_v = emergent ? syn.wind_mps.y : (mixf(ref_v, global_v, 0.38f) * wind_scale + global_u * veer);
                float target_u = raw_u, target_v = raw_v;
                const float fge = i < flow_slope_e_.size() ? flow_slope_e_[i] : slope_e;
                const float fgn = i < flow_slope_n_.size() ? flow_slope_n_[i] : slope_n;
                const float ref_w = emergent ? std::clamp(raw_u * fge + raw_v * fgn, -4.0f, 4.0f) :
                    weather_worker_climate_field_[i * 4 + 2];
                orographic_deflect_wind(raw_u, raw_v, fge, fgn, ridge_exposure, valley_basin,
                                        orog_h_fac, solar, target_u, target_v);
                c.u = std::clamp(mixf(c.u + du * dt, target_u, wind_alpha), -62.0f, 62.0f);
                c.v = std::clamp(mixf(c.v + dv * dt, target_v, wind_alpha), -62.0f, 62.0f);

                float sensible_heat = lev <= kCloudLowerLevel ?
                    solar * (lev == 0 ? 0.00038f : 0.00016f) : 0.000025f;
                if (emergent) sensible_heat = 0.0f;
                const float lift_e = lev == 0 ? slope_e : fge;
                const float lift_n = lev == 0 ? slope_n : fgn;
                const float ridge_lift = std::clamp((c.u * lift_e + c.v * lift_n) * ridge_scale, -1.8f, 1.8f);
                const float wspd = std::sqrt(c.u * c.u + c.v * c.v);
                const float low_wind = 1.0f - smooth01(2.0f, 10.0f, wspd);
                const float valley_stability = valley_basin * (1.0f - solar) * low_wind;
                // Lift a locally heated parcel through the actual temperature profile.
                const float thermal_excess = emergent
                    ? thermal_parcel_c[i] - (agl - kWeatherLevelAglM.front()) * 0.0098f - c.temp_c
                    : c.temp_c - base_temp;
                const float thermal_lift = std::max(0.0f, thermal_excess) * thermal_scale *
                                           (1.0f - 0.72f * valley_stability);
                const float target_w = (emergent ? syn.synoptic_w_mps : 0.0f) +
                    ref_w * (0.32f * ridge_scale) +
                    ridge_lift * (0.72f + (lev == 0 ? 0.42f * ridge_exposure : 0.0f)) + thermal_lift;
                // Brunt-Vaisala static stability restoring force generates genuine standing lee waves
                // downwind of mountain crests in the elevated cloud layers.
                float bv_restore = 0.0f;
                if (lev == kCloudLowerLevel || lev == kCloudMidLevel) {
                    const SimWeatherCell &below = old[static_cast<size_t>(lev - 1) * cells + i];
                    const float dtheta_dz = (c.temp_c - below.temp_c) / dz_below + 0.0098f;
                    const float n2 = std::clamp(9.81f * std::max(0.0f, dtheta_dz) / std::max(220.0f, c.temp_c + 273.15f), 0.0f, 4.0e-4f);
                    bv_restore = -n2 * 140.0f * (c.temp_c - base_temp);
                }
                c.w = std::clamp(mixf(c.w, target_w, w_alpha) + bv_restore * dt, -10.0f, 10.0f);
                if (emergent && lev == 0) {
                    auto &surface = surface_[i];
                    const float direct = solar > 0.0f ? std::clamp(
                        (solar - slope_e * sun_dir.x + slope_n * sun_dir.z) / std::sqrt(1.0f + slope_sq),
                        0.0f, 1.0f) : 0.0f;
                    const float sunlight = mixf(direct, solar, surface.water);
                    const float p_ambient = c.pressure_hpa * h_fac_terrain;
                    // Cap evaporation demand so superheated dry land never floods lev 0 beyond saturation.
                    const float skin_evap_c = std::min(surface.skin_c, c.temp_c + 5.0f);
                    const float humidity_deficit = std::max(0.0f,
                        saturation_mixing_ratio_gkg(skin_evap_c, p_ambient) - c.vapor_gkg);
                    const auto flux = exchange_surface_weather(surface, dt, sunlight,
                        old[kCloudLowerLevel * cells + i].cloud_fraction,
                        c.temp_c, humidity_deficit, wspd, 0.0f);
                    sensible_heat = flux.sensible_w_m2 / (1005.0f * rho * rain_depth);
                    const float evap_scale = mixf(1.0f, 0.60f, surface.water);
                    c.vapor_gkg = std::clamp(
                        c.vapor_gkg + flux.evaporation_mm_s * evap_scale * 1000.0f * dt / (rho * rain_depth),
                        0.02f, 35.0f);
                    if (surface.water < 0.5f) {
                        const float soil_floor = mixf(2.2f, 6.5f, surface.canopy) * season_soil;
                        if (surface.soil_water_mm < soil_floor)
                            surface.soil_water_mm = mixf(surface.soil_water_mm, soil_floor, soil_floor_alpha);
                    }
                }
                c.temp_c = mixf(c.temp_c, base_temp, temp_alpha) + sensible_heat * dt;

                if (!emergent) {
                    c.temp_c -= c.w * 0.0098f * dt;
                    if (lev > 0) {
                        const float lower_mix = std::clamp(std::max(0.0f, c.w) * dt / dz_below, 0.0f, 0.25f);
                        c.vapor_gkg = mixf(c.vapor_gkg, old[static_cast<size_t>(lev - 1) * cells + i].vapor_gkg, lower_mix);
                    }
                    const float qsat = saturation_mixing_ratio_gkg(c.temp_c, c.pressure_hpa * h_fac_terrain);
                    if (lev == 0)
                        c.vapor_gkg += solar * std::max(0.0f, 1.0f - c.vapor_gkg / std::max(0.1f, qsat)) * 0.00022f * dt;
                    float supersat = c.vapor_gkg - qsat;
                    constexpr float kLatentCPerGkg = 2.49f;
                    if (supersat > 0.0f) {
                        float condense = std::min(supersat, supersat * exp_alpha(dt, 18.0f) * 0.14f / exp_alpha(0.25f, 18.0f));
                        condense = std::min(supersat, condense);
                        c.vapor_gkg -= condense;
                        c.liquid_gkg += condense;
                        c.temp_c += condense * kLatentCPerGkg * 0.55f;
                    } else if (c.liquid_gkg > 0.0f) {
                        float evaporate = std::min(c.liquid_gkg, -supersat * exp_alpha(dt, 45.0f) * 0.06f / exp_alpha(0.25f, 45.0f));
                        c.liquid_gkg -= evaporate;
                        c.vapor_gkg += evaporate;
                        c.temp_c -= evaporate * kLatentCPerGkg * 0.55f;
                    }
                    c.liquid_gkg = std::clamp(c.liquid_gkg, 0.0f, 5.0f);
                    c.vapor_gkg = std::clamp(c.vapor_gkg, 0.02f, 35.0f);
                    const float rh = std::clamp(c.vapor_gkg / std::max(0.1f, qsat) + valley_stability * 0.025f, 0.0f, 1.2f);
                    const float micro_cloud = std::clamp(smooth01(0.10f, 1.10f, c.liquid_gkg) * 0.78f +
                                                          smooth01(0.84f, 1.0f, rh) * 0.22f, 0.0f, 1.0f);
                    const float base_cloud = std::clamp(ref_cloud, 0.0f, 1.0f);
                    const float valley_mist = lev == 0 ? valley_stability * smooth01(0.94f, 1.08f, rh) : 0.0f;
                    const float humid_cover = smooth01(0.56f, 1.0f, rh);
                    const float deck_cloud = base_cloud * mixf(0.36f, 0.94f, humid_cover);
                    const float cloud_target = std::clamp(std::max(deck_cloud, micro_cloud) + valley_mist * 0.24f, 0.0f, 1.0f);
                    c.cloud_fraction = mixf(c.cloud_fraction, cloud_target, std::clamp(dt / 105.0f, 0.0f, 0.12f));

                    float incoming_rain = lev < kWeatherLevelCount - 1 ? rain_decay * weather_rain_flux_[above_off + i] : 0.0f;
                    if (incoming_rain > 0.2f && rh < 0.85f) {
                        const float evaporated = incoming_rain * std::clamp((0.85f - rh) * 0.35f, 0.0f, 0.28f);
                        incoming_rain -= evaporated;
                        c.temp_c -= evaporated * 0.008f * dt;
                        c.vapor_gkg = std::min(35.0f, c.vapor_gkg + evaporated * 0.0025f * dt);
                    }
                    const float rain_efficiency = smooth01(0.72f, 1.06f, rh);
                    const float boundary_rain = forcing.precip_mm_hr * rain_efficiency *
                        (0.16f + 0.38f * smooth01(0.28f, 0.80f, c.cloud_fraction));
                    const float generated = (std::max(0.0f, c.liquid_gkg - 0.95f) * 1.65f + boundary_rain) * c.cloud_fraction;
                    weather_rain_flux_[k] = std::clamp(generated + incoming_rain, 0.0f, 45.0f);
                    c.rain_mm_hr = std::clamp(mixf(c.rain_mm_hr, generated + incoming_rain,
                                                   exp_alpha(dt, 1.6f)), 0.0f, 45.0f);
                } else {
                    (void)air;
                    (void)rain_decay;
                    (void)above_off;
                    (void)ref_cloud;
                }
                c.temp_c = std::clamp(c.temp_c, base_temp - 11.0f, base_temp + 12.0f);
                const float shear = std::abs(wr.u - wl.u) / std::max(1.0f, 2.0f * dx) +
                                    std::abs(wn.v - ws.v) / std::max(1.0f, 2.0f * dy);
                const float turb_base = emergent ? 0.18f : forcing.turb_scale;
                const float tke_target = std::clamp((0.08f + turb_base * 0.30f + shear * 110.0f +
                                                     std::abs(c.w) * 0.018f) * (1.0f - 0.62f * valley_stability), 0.03f, 1.2f);
                c.tke = mixf(c.tke, tke_target, tke_alpha);
                next[k] = c;
            }
        }
        return true;
    };
    if (emergent && (step_limit > 0.35f || cells >= 16384)) {
        // Horizontal layers write disjoint slices of weather_next_; split each level across
        // 4 row bands so layer 0 (surface physics) runs in parallel with the other layers.
        constexpr int kLayerBands = 4;
        std::atomic<bool> ok{true};
        SolverThreadPool::instance().parallel_range(0, kWeatherLevelCount * kLayerBands, cells, [&](int t0, int t1) {
            const int interior_h = std::max(0, grid_h_ - 2);
            for (int t = t0; t < t1; ++t) {
                const int lev = t / kLayerBands;
                const int band = t % kLayerBands;
                const int y0 = 1 + (band * interior_h) / kLayerBands;
                const int y1 = 1 + ((band + 1) * interior_h) / kLayerBands;
                if (y1 > y0 && !solve_layer_rows(lev, y0, y1)) ok.store(false, std::memory_order_release);
            }
        });
        if (!ok.load(std::memory_order_acquire)) return false;
    } else {
        for (int lev = kWeatherLevelCount - 1; lev >= 0; --lev)
            if (!solve_layer_rows(lev, 1, grid_h_ - 1)) return false;
    }
    weather_grid_.swap(weather_next_);

    if (emergent) {
        // Vertical column physics pass (timestep-invariant across dt = 0.25 s and dt = 15 s):
        // 1. Implicit backward-Euler tridiagonal K_z ABL mixing (vents moisture out of lev 0)
        // 2. Unconditionally stable implicit upwind vertical advection by w
        // 3. Clausius-Clapeyron damped condensation / evaporation + microphysics cloud_fraction
        // 4. Fused top-down settle_warm_rain column precipitation + sub-cloud evaporation
        std::array<float, kWeatherLevelCount> dz_mid{};
        std::array<RainFallStep, kWeatherLevelCount> fallout{};
        for (int l = 0; l < kWeatherLevelCount; ++l) {
            dz_mid[l] = layer_depth_m(l);
            fallout[l] = rain_fall_step(dt, dz_mid[l]);
        }
        std::array<float, kWeatherLevelCount - 1> dz_ifc{}, agl_ifc{}, abl_prof_lut{};
        for (int l = 0; l < kWeatherLevelCount - 1; ++l) {
            dz_ifc[l] = kWeatherLevelAglM[l + 1] - kWeatherLevelAglM[l];
            agl_ifc[l] = 0.5f * (kWeatherLevelAglM[l] + kWeatherLevelAglM[l + 1]);
            abl_prof_lut[l] = std::exp(-agl_ifc[l] / 700.0f);
        }
        const float cond_alpha = exp_alpha(dt, 90.0f);
        const float evap_alpha = exp_alpha(dt, 140.0f);
        const float cf_alpha = exp_alpha(dt, 160.0f);
        constexpr float kLatentCPerGkg = 2.49f;

        run_parallel_rows(1, grid_h_ - 1, cells, [&](int y0, int y1) {
            std::array<float, kWeatherLevelCount> t_anom{}, theta{}, q{}, ql{}, a_tri{}, b_tri{}, c_tri{};
            std::array<float, kWeatherLevelCount - 1> c_up{}, c_dn{};
            for (int y = y0; y < y1; ++y) {
                int syn_y0 = 0;
                float syn_ty = 0.0f;
                synoptic_tables[0].coord_y(min_n_ + dy * y, syn_y0, syn_ty);
                const float one_minus_ty = 1.0f - syn_ty;
                for (int x = 1; x < grid_w_ - 1; ++x) {
                    const size_t i = static_cast<size_t>(y) * grid_w_ + x;
                    const float terrain_h = terrain_height_[i];
                    const float h_fac_terrain = terrain_pressure_factor_[i];
                    const auto &l0 = weather_grid_[i];
                    const float skin_heat = std::max(0.0f, surface_[i].skin_c - l0.temp_c);
                    const float low_wind = 1.0f - smooth01(2.0f, 10.0f, std::sqrt(l0.u * l0.u + l0.v * l0.v));
                    const float valley_stability = terrain_valley_basin_[i] * (1.0f - solar) * low_wind;
                    const float buoy_strength = smooth01(0.0f, 8.0f, skin_heat) * (0.25f + 0.75f * solar);

                    const float tx = syn_tx[x];
                    const float omx = 1.0f - tx;
                    const float syn_sl_temp = synoptic_tables[0].sample_temp_uv(
                        syn_x0[x], syn_y0, omx * one_minus_ty, tx * one_minus_ty,
                        omx * syn_ty, tx * syn_ty);

                    for (int l = 0; l < kWeatherLevelCount; ++l) {
                        const auto &cell = weather_grid_[static_cast<size_t>(l) * cells + i];
                        const float base_t = syn_sl_temp - (terrain_h + kWeatherLevelAglM[l]) * 0.0065f;
                        t_anom[l] = cell.temp_c - base_t;
                        q[l] = cell.vapor_gkg;
                        ql[l] = cell.liquid_gkg;
                    }
                    for (int l = 0; l < kWeatherLevelCount - 1; ++l) {
                        const float tke_mid = 0.5f * (weather_grid_[static_cast<size_t>(l) * cells + i].tke +
                                                      weather_grid_[static_cast<size_t>(l + 1) * cells + i].tke);
                        const float abl = abl_prof_lut[l];
                        const float kz = 0.15f + (1.2f + std::clamp(tke_mid, 0.05f, 1.2f) * 4.5f +
                                                  36.0f * buoy_strength) * abl;
                        c_up[l] = (dt * kz) / (dz_mid[l] * dz_ifc[l]);
                        c_dn[l] = (dt * kz) / (dz_mid[l + 1] * dz_ifc[l]);
                    }
                    for (int l = 0; l < kWeatherLevelCount; ++l) {
                        const float sub = (l > 0) ? c_dn[l - 1] : 0.0f;
                        const float sup = (l < kWeatherLevelCount - 1) ? c_up[l] : 0.0f;
                        a_tri[l] = -sub;
                        b_tri[l] = 1.0f + sub + sup;
                        c_tri[l] = -sup;
                    }
                    // Solve backward-Euler tridiagonal system via Thomas algorithm for temperature anomaly, q, ql.
                    for (int l = 1; l < kWeatherLevelCount; ++l) {
                        const float w_f = a_tri[l] / b_tri[l - 1];
                        b_tri[l] -= w_f * c_tri[l - 1];
                        t_anom[l] -= w_f * t_anom[l - 1];
                        q[l]      -= w_f * q[l - 1];
                        ql[l]     -= w_f * ql[l - 1];
                    }
                    t_anom[kWeatherLevelCount - 1] /= b_tri[kWeatherLevelCount - 1];
                    q[kWeatherLevelCount - 1]      /= b_tri[kWeatherLevelCount - 1];
                    ql[kWeatherLevelCount - 1]     /= b_tri[kWeatherLevelCount - 1];
                    for (int l = kWeatherLevelCount - 2; l >= 0; --l) {
                        const float inv_b = 1.0f / b_tri[l];
                        t_anom[l] = (t_anom[l] - c_tri[l] * t_anom[l + 1]) * inv_b;
                        q[l]      = (q[l]      - c_tri[l] * q[l + 1])      * inv_b;
                        ql[l]     = (ql[l]     - c_tri[l] * ql[l + 1])     * inv_b;
                    }
                    for (int l = 0; l < kWeatherLevelCount; ++l) {
                        const float base_t = syn_sl_temp - (terrain_h + kWeatherLevelAglM[l]) * 0.0065f;
                        theta[l] = (base_t + t_anom[l]) + 0.0098f * kWeatherLevelAglM[l];
                    }

                    // Implicit upwind vertical advection by w (upward then downward pass).
                    for (int l = 1; l < kWeatherLevelCount; ++l) {
                        const float w = weather_grid_[static_cast<size_t>(l) * cells + i].w;
                        if (w > 0.005f) {
                            const float cour = w * dt / dz_ifc[l - 1];
                            const float a = cour / (1.0f + cour);
                            theta[l] = mixf(theta[l], theta[l - 1], a);
                            q[l]     = mixf(q[l],     q[l - 1],     a);
                            ql[l]    = mixf(ql[l],    ql[l - 1],    a);
                        }
                    }
                    for (int l = kWeatherLevelCount - 2; l >= 0; --l) {
                        const float w = weather_grid_[static_cast<size_t>(l) * cells + i].w;
                        if (w < -0.005f) {
                            const float cour = (-w) * dt / dz_ifc[l];
                            const float a = cour / (1.0f + cour);
                            theta[l] = mixf(theta[l], theta[l + 1], a);
                            q[l]     = mixf(q[l],     q[l + 1],     a);
                            ql[l]    = mixf(ql[l],    ql[l + 1],    a);
                        }
                    }

                    float incoming_rain = 0.0f;
                    for (int l = kWeatherLevelCount - 1; l >= 0; --l) {
                        auto &cell = weather_grid_[static_cast<size_t>(l) * cells + i];
                        const float agl = kWeatherLevelAglM[l];
                        const float base_temp = syn_sl_temp - (terrain_h + agl) * 0.0065f;
                        cell.temp_c = std::clamp(theta[l] - 0.0098f * agl, base_temp - 11.0f, base_temp + 12.0f);
                        cell.vapor_gkg = std::clamp(q[l], 0.02f, 35.0f);
                        cell.liquid_gkg = std::clamp(ql[l], 0.0f, 5.0f);

                        const float p_ambient = cell.pressure_hpa * h_fac_terrain;
                        const float qsat = saturation_mixing_ratio_gkg(cell.temp_c, p_ambient);
                        const float T_k = std::max(190.0f, cell.temp_c + 273.15f);
                        const float dqsat_dT = qsat * 4280.0f / (T_k * T_k);
                        const float cc_damp = 1.0f / (1.0f + kLatentCPerGkg * dqsat_dT);
                        const float supersat = cell.vapor_gkg - qsat;
                        bool temp_changed = false;
                        if (supersat > 0.0f) {
                            const float condense = std::min(supersat, supersat * cc_damp * cond_alpha);
                            cell.vapor_gkg -= condense;
                            cell.liquid_gkg += condense;
                            cell.temp_c += condense * kLatentCPerGkg;
                            temp_changed = condense > 0.0f;
                        } else if (cell.liquid_gkg > 0.0f) {
                            const float evaporate = std::min(cell.liquid_gkg, (-supersat) * cc_damp * evap_alpha);
                            cell.liquid_gkg -= evaporate;
                            cell.vapor_gkg += evaporate;
                            cell.temp_c -= evaporate * kLatentCPerGkg;
                            temp_changed = evaporate > 0.0f;
                        }
                        cell.liquid_gkg = std::clamp(cell.liquid_gkg, 0.0f, 5.0f);
                        if (cell.liquid_gkg < 1e-6f) cell.liquid_gkg = 0.0f;
                        cell.vapor_gkg = std::clamp(cell.vapor_gkg, 0.02f, 35.0f);
                        cell.temp_c = std::clamp(cell.temp_c, base_temp - 11.0f, base_temp + 12.0f);

                        const bool allow_auto = l >= 3;
                        const float liq_eff = allow_auto ? cell.liquid_gkg : std::min(cell.liquid_gkg, kWarmRainCloudThreshold);
                        float qsat_post = temp_changed ? saturation_mixing_ratio_gkg(cell.temp_c, p_ambient) : qsat;
                        if (incoming_rain > 0.0f || cell.rain_mm_hr > 0.0f || liq_eff > kWarmRainCloudThreshold) {
                            const float rho_l = std::clamp(100.0f * p_ambient /
                                (287.05f * std::max(190.0f, cell.temp_c + 273.15f)), 0.32f, 1.45f);
                            WarmRainLayer water{liq_eff, cell.vapor_gkg, cell.temp_c, cell.rain_mm_hr};
                            incoming_rain = settle_warm_rain(water, fallout[l], rho_l * dz_mid[l], qsat_post, incoming_rain);
                            if (allow_auto) cell.liquid_gkg = water.liquid_gkg < 1e-6f ? 0.0f : water.liquid_gkg;
                            cell.vapor_gkg = water.vapor_gkg;
                            cell.temp_c = water.temperature_c;
                            cell.rain_mm_hr = water.rain_mm_hr < 1e-6f ? 0.0f : water.rain_mm_hr;
                            qsat_post = saturation_mixing_ratio_gkg(cell.temp_c, p_ambient);
                        }

                        const float rh = std::clamp(cell.vapor_gkg / std::max(0.1f, qsat_post) +
                                                    valley_stability * 0.025f, 0.0f, 1.2f);
                        const float micro_cloud = (l >= 2)
                            ? std::clamp(smooth01(0.02f, 1.10f, cell.liquid_gkg) * 0.68f +
                                         smooth01(0.70f, 0.98f, rh) * 0.32f, 0.0f, 0.94f)
                            : std::clamp(smooth01(0.05f, 1.10f, cell.liquid_gkg) * 0.55f +
                                         valley_stability * smooth01(0.92f, 1.04f, rh) * 0.28f, 0.0f, 0.80f);
                        cell.cloud_fraction = std::clamp(mixf(cell.cloud_fraction, micro_cloud, cf_alpha),
                                                         0.0f, 1.0f);
                        if (cell.cloud_fraction < 1e-6f) cell.cloud_fraction = 0.0f;
                    }
                    if (incoming_rain > 0.0f) recharge_weather_surface(surface_[i], incoming_rain);
                }
            }
        });
    }

    // Inject lightweight non-deterministic sub-grid eddy forcing into sparse randomized cells
    // so thermal plumes & wind fluctuations nucleate organically across the domain.
    std::uniform_real_distribution<float> u11(-1.0f, 1.0f);
    std::uniform_int_distribution<int> rx_d(2, grid_w_ - 3);
    std::uniform_int_distribution<int> ry_d(2, grid_h_ - 3);
    const float eddy_scale = std::clamp(std::min(dx, dy) / 250.0f, 0.15f, 1.0f);
    for (int p = 0; p < 48; ++p) {
        const size_t idx = static_cast<size_t>(ry_d(solver_rng_)) * grid_w_ + rx_d(solver_rng_);
        const float amp = (0.35f + solar * 0.65f) * std::sqrt(dt) * eddy_scale;
        for (int lev = 0; lev <= kCloudMidLevel; ++lev) {
            auto &cell = weather_grid_[static_cast<size_t>(lev) * cells + idx];
            const float s = std::clamp(cell.tke, 0.05f, 1.2f) * amp;
            cell.u = std::clamp(cell.u + u11(solver_rng_) * s * 1.4f, -62.0f, 62.0f);
            cell.v = std::clamp(cell.v + u11(solver_rng_) * s * 1.4f, -62.0f, 62.0f);
            cell.w = std::clamp(cell.w + u11(solver_rng_) * s * 0.75f, -10.0f, 10.0f);
        }
    }
    if (!suppress_dynamic_advance_) advance_dynamic_cells(dt, solar);
    step_cloud_sim(dt, solar, dx, dy);

    constexpr int kRedBands = 16;
    struct SummaryAccum {
        double oat = 0.0, cloud = 0.0, rain = 0.0, u = 0.0, v = 0.0, tke = 0.0;
        double cl = 0.0, cm = 0.0, ch = 0.0, ground = 0.0;
        size_t n = 0;
    };
    std::array<SummaryAccum, kRedBands> accs{};
    std::atomic<bool> red_ok{true};
    const int interior_h = std::max(0, grid_h_ - 2);
    SolverThreadPool::instance().parallel_range(0, kRedBands, cells, [&](int b0, int b1) {
        for (int b = b0; b < b1; ++b) {
            const int y0 = 1 + (b * interior_h) / kRedBands;
            const int y1 = 1 + ((b + 1) * interior_h) / kRedBands;
            auto &acc = accs[b];
            for (int y = y0; y < y1; ++y) {
                if ((y & 15) == 0 && stop_requested &&
                    stop_requested->load(std::memory_order_acquire)) {
                    red_ok.store(false, std::memory_order_release);
                    return;
                }
                for (int x = 1; x < grid_w_ - 1; ++x) {
                    size_t i = static_cast<size_t>(y) * grid_w_ + x;
                    const SimWeatherCell &l0 = weather_grid_[i];
                    const SimWeatherCell &l1 = weather_grid_[kCloudLowerLevel * cells + i];
                    const SimWeatherCell &l2 = weather_grid_[kCloudMidLevel * cells + i];
                    const SimWeatherCell &l3 = weather_grid_[kCloudUpperLevel * cells + i];
                    if (emergent) {
                        float trans = 1.0f;
                        for (int lev = 2; lev < kWeatherLevelCount; ++lev)
                            trans *= (1.0f - std::clamp(weather_grid_[static_cast<size_t>(lev) * cells + i].cloud_fraction, 0.0f, 1.0f));
                        acc.cloud += 1.0f - trans;
                    } else {
                        acc.cloud += 0.16 * l0.cloud_fraction + 0.39 * l1.cloud_fraction + 0.34 * l2.cloud_fraction + 0.11 * l3.cloud_fraction;
                    }
                    acc.rain += l0.rain_mm_hr;
                    acc.ground += terrain_height_[i];
                    acc.oat += l0.temp_c + (terrain_height_[i] + kWeatherLevelAglM[0]) * 0.0065f;
                    acc.u += l0.u; acc.v += l0.v;
                    acc.tke += 0.45 * l1.tke + 0.40 * l2.tke + 0.15 * l3.tke;
                    acc.cl += l0.cloud_fraction;
                    acc.cm += l1.cloud_fraction;
                    acc.ch += 0.60 * l2.cloud_fraction + 0.40 * l3.cloud_fraction;
                    ++acc.n;
                }
            }
        }
    });
    if (!red_ok.load(std::memory_order_acquire)) return false;

    double mean_oat = 0.0, mean_cloud = 0.0, mean_rain = 0.0, mean_u = 0.0, mean_v = 0.0, mean_tke = 0.0;
    double cover_low = 0.0, cover_mid = 0.0, cover_high = 0.0, mean_ground = 0.0;
    size_t n = 0;
    for (const auto &acc : accs) {
        mean_oat += acc.oat; mean_cloud += acc.cloud; mean_rain += acc.rain;
        mean_u += acc.u; mean_v += acc.v; mean_tke += acc.tke;
        cover_low += acc.cl; cover_mid += acc.cm; cover_high += acc.ch;
        mean_ground += acc.ground; n += acc.n;
    }
    if (n > 0) {
        const float solved_cloud = static_cast<float>(mean_cloud / n);
        const float cloud_target = emergent
            ? std::clamp(solved_cloud, 0.01f, 0.99f)
            : std::clamp(0.66f * forcing.cloud_cov + 0.34f * solved_cloud, 0.02f, 0.99f);
        const float solved_rain = static_cast<float>(mean_rain / n);
        const float rain_target = emergent
            ? std::clamp(solved_rain / 5.0f, 0.0f, 1.0f)
            : std::clamp(std::max(forcing.precip * 0.58f, solved_rain / 5.0f), 0.0f, 1.0f);
        weather_worker_active_.oat_sl_c = static_cast<float>(mean_oat / n);
        const float summary_alpha = emergent ? exp_alpha(dt, 45.0f) : std::clamp(dt / 42.0f, 0.0f, 0.015f);
        const float precip_alpha  = emergent ? exp_alpha(dt, 30.0f) : std::clamp(dt / 18.0f, 0.0f, 0.04f);
        const float base_alpha    = emergent ? exp_alpha(dt, 90.0f) : std::clamp(dt / 65.0f, 0.0f, 0.01f);
        const float wind_s_alpha  = emergent ? exp_alpha(dt, 30.0f) : std::clamp(dt / 30.0f, 0.0f, 0.02f);
        weather_worker_active_.cloud_cov = mixf(weather_worker_active_.cloud_cov, cloud_target, summary_alpha);
        weather_worker_active_.precip = mixf(weather_worker_active_.precip, rain_target, precip_alpha);
        weather_worker_active_.precip_mm_hr = mixf(weather_worker_active_.precip_mm_hr, solved_rain, precip_alpha);
        weather_worker_active_.storm_int = std::clamp(
            std::max(emergent ? 0.0f : forcing.storm_int * 0.70f, weather_worker_active_.precip), 0.0f, 1.0f);
        // Espy's Lifting Condensation Level (LCL ~= 125 * (T - Td) m AGL) coupled with solver liquid deck
        const float dew_spread = std::max(0.5f, forcing.oat_sl_c - forcing.dewpoint_sl_c);
        const float lcl_agl = std::clamp(125.0f * dew_spread, 180.0f, 2600.0f);
        const float low_cloud = static_cast<float>(cover_low / n), mid_cloud = static_cast<float>(cover_mid / n);
        const float terrain_msl = static_cast<float>(mean_ground / n);
        float base_target = emergent ? (terrain_msl + lcl_agl) : mixf(forcing.cloud_base_m, terrain_msl + lcl_agl, 0.42f);
        if (low_cloud > 0.55f) base_target = std::min(base_target, terrain_msl + 320.0f);
        else if (mid_cloud > 0.60f) base_target = std::min(base_target, terrain_msl + 850.0f);
        weather_worker_active_.cloud_base_m = mixf(weather_worker_active_.cloud_base_m, base_target, base_alpha);
        const float vertical_depth = 800.0f + static_cast<float>(cover_high / n) * 2300.0f + weather_worker_active_.precip * 600.0f;
        weather_worker_active_.cloud_thick_m = mixf(weather_worker_active_.cloud_thick_m,
                                                   std::clamp(emergent ? vertical_depth : std::max(forcing.cloud_thick_m, vertical_depth),
                                                              700.0f, 4200.0f),
                                                   base_alpha);
        mean_u /= n; mean_v /= n;
        weather_worker_active_.wind_speed_10m_mps = mixf(weather_worker_active_.wind_speed_10m_mps,
                                                        static_cast<float>(std::hypot(mean_u, mean_v)), wind_s_alpha);
        if (weather_worker_active_.wind_speed_10m_mps > 0.05f)
            weather_worker_active_.wind_dir_from_deg = static_cast<float>(std::fmod(std::atan2(-mean_u, -mean_v) * RAD2DEG_D + 360.0, 360.0));
        weather_worker_active_.turb_scale = mixf(weather_worker_active_.turb_scale,
                                                std::clamp(static_cast<float>(mean_tke / n), 0.12f, 1.0f), wind_s_alpha);
        weather_worker_active_.haze_mult = std::clamp(1.0f + weather_worker_active_.cloud_cov * 0.30f + weather_worker_active_.precip * 0.55f, 0.8f, 2.0f);
        weather_worker_active_.visibility_m = std::clamp(forcing.visibility_m - weather_worker_active_.precip * 27000.0f, 900.0f, 40000.0f);
        weather_worker_active_.season = forcing.season;
        weather_worker_active_.slot = forcing.slot;
        weather_worker_active_.label = forcing.label + " | CPU 8L MESOSCALE";
        weather_worker_active_.summary = forcing.summary;
    }
    return true;
}

void RegionalAtmosphere::update_field(const Vec3 &observer_sun, double sim_time_sec, bool force,
                                      float wx_advance01, bool paused, bool publish) {
    (void)paused; // Weather is self-contained; the World menu no longer injects external input.
    if (!poll_weather_model_initialization()) return;
    if (weather_model_ready_) latch_weather();
    if (handoff_start_time_ >= 0.0 && sim_time_sec >= handoff_start_time_ + 2.0) {
        handoff_weather_ = {};
        handoff_start_time_ = -1.0;
    }
    if (local_refinement_pending_ && weather_model_ready_ && !force && !dirty_) {
        stop_weather_worker();
        initialize_local_weather_model();
        publish_weather_model();
        latch_weather();
        upload_field(sim_time_sec);
    }
    if (!force && !dirty_ && timelapse_step_sec_ <= 0.0f && (sim_time_sec - last_update_t_) < 0.25 && active_weather_init_) {
        upload_field(sim_time_sec);
        return;
    }
    last_update_t_ = sim_time_sec;
    const bool was_dirty = dirty_;
    dirty_ = false;

    const auto &domain = *weather_world_frame_;
    const auto sim_dt = simulation_date_time(sim_time_sec, season_override_);
    const double year_frac = simulation_year_fraction(sim_dt);
    const Vec3 sun_dir = manual_weather_override_ ? observer_sun :
        simulation_sun(sim_dt, domain.anchor_lat, domain.anchor_lon,
                       slot_override_ >= 0.0f ? static_cast<int>(slot_override_) : -1).direction;
    const int season = season_override_ >= 0 ? season_override_
        : weather_season_from_month(unsigned(sim_dt.date.month()));
    solver_.season_override_ = season_override_;
    local_solver_.season_override_ = season_override_;
    float slot = slot_override_;
    if (slot < 0.0f) {
        slot = (sun_dir.y > 0.015f) ? std::clamp(sun_dir_to_phase10(sun_dir), 0.0f, 9.0f)
                                    : static_cast<float>(kWeatherNightSlot);
    }
    const bool manual = manual_weather_override_;
    const uint32_t seed = solver_seed_.value_or(0x1725u);
    const float air_mass = moisture_noise(-7.0 * sim_time_sec, -2.0 * sim_time_sec, 76000.0, seed ^ 0x8cf19bu);
    constexpr double kTwoPi = 6.2831853071795864769;
    const double hours = std::max(0.0, sim_time_sec) / 3600.0;
    const double seed_phase = kTwoPi * static_cast<double>(seed & 0xFFFFu) / 65535.0 +
                              (weather_world_frame_ ? weather_world_frame_->anchor_lon * 0.014 : 0.0);
    // Slowly evolving, seeded synoptic boundary conditions keep the self-contained
    // air mass from settling into a fixed map while remaining reproducible offline.
    const float wind_wave = static_cast<float>(
        0.68 * std::sin(kTwoPi * hours / 7.5 + seed_phase) +
        0.32 * std::sin(kTwoPi * hours / 12.5 - seed_phase * 0.43));
    const float moisture_wave = static_cast<float>(
        0.70 * std::sin(kTwoPi * hours / 5.5 + seed_phase + 1.1) +
        0.30 * std::sin(kTwoPi * hours / 10.5 - seed_phase * 0.57));
    const float pressure_wave = static_cast<float>(
        0.72 * std::sin(kTwoPi * hours / 8.0 + seed_phase * 0.71) +
        0.28 * std::sin(kTwoPi * hours / 13.0 + seed_phase + 0.8));
    const float severity = manual ? std::clamp(wx_advance01, 0.0f, 1.0f)
                                  : std::clamp(0.44f + 0.25f * air_mass + 0.10f * moisture_wave,
                                               0.08f, 0.92f);
    const bool dynamic_forcing_due = !manual &&
        (last_dynamic_forcing_t_ < 0.0 || sim_time_sec - last_dynamic_forcing_t_ >= 300.0);
    bool selected_field = false;
    const bool need_new_state = force || was_dirty || dynamic_forcing_due || season != last_season_ ||
                                std::abs(slot - last_slot_) > 0.02f ||
                                std::abs(severity - last_severity_) > 0.02f;
    if (need_new_state) {
        const int regime_id = std::min(static_cast<int>(regime_), static_cast<int>(WindRegime::COUNT) - 1);
        const double anchor_lat = weather_world_frame_ ? weather_world_frame_->anchor_lat : 42.5;
        synoptic_weather_ = make_dynamic_synoptic(season, slot, regime_id, severity, anchor_lat, 1000.0);
        if (!manual) {
            // Evolving, internally generated synoptic wind / pressure / moisture
            // forces drive the same regional solve used by the World map and flight.
            // Precipitation remains emergent from transported vapor and condensation.
            apply_iberian_forcing(synoptic_weather_, hours, seed_phase, year_frac);
            synoptic_weather_.qnh_hpa = std::clamp(synoptic_weather_.qnh_hpa + 3.2f * pressure_wave,
                                                    970.0f, 1035.0f);
            synoptic_weather_.cloud_cov = std::clamp(synoptic_weather_.cloud_cov + 0.10f * moisture_wave,
                                                      0.04f, 0.99f);
            synoptic_weather_.turb_scale = std::clamp(synoptic_weather_.turb_scale +
                                                       0.10f * std::abs(wind_wave), 0.05f, 1.0f);
            synoptic_weather_.precip = synoptic_weather_.precip_mm_hr = synoptic_weather_.storm_int = 0.0f;
            synoptic_weather_.label = "DYNAMIC " + std::string(weather_season_name(season));
            synoptic_weather_.summary = "Atlantic, North African and Mediterranean inflow drives the Iberian solver.";
            last_dynamic_forcing_t_ = sim_time_sec;
        }
        last_season_ = season;
        last_slot_ = slot;
        last_severity_ = severity;
        // Shape distinct VFR synoptic regimes so every regime creates genuine pilot decision-making
        if (manual && regime_ == WindRegime::CONVECTIVE_STORM) {
            const float storm_ramp = smooth01(0.15f, 0.72f, severity);
            if (storm_ramp > 0.01f) {
                // Keep broken-to-overcast (0.72..0.82) at storm peak so towering Cb walls sculpt in 3D.
                synoptic_weather_.cloud_cov = std::clamp(
                    std::lerp(synoptic_weather_.cloud_cov,
                              std::clamp(synoptic_weather_.cloud_cov, 0.72f, 0.82f), storm_ramp),
                    0.35f, 0.85f);
                synoptic_weather_.precip = std::max(synoptic_weather_.precip, 0.78f * storm_ramp);
                synoptic_weather_.precip_mm_hr = std::max(synoptic_weather_.precip_mm_hr,
                    16.0f * storm_ramp + 24.0f * smooth01(0.65f, 0.98f, severity));
                synoptic_weather_.storm_int = std::max(synoptic_weather_.storm_int, 0.88f * storm_ramp);
                synoptic_weather_.turb_scale = std::max(synoptic_weather_.turb_scale, 0.80f * storm_ramp);
                synoptic_weather_.cloud_base_m = std::lerp(
                    synoptic_weather_.cloud_base_m, std::min(synoptic_weather_.cloud_base_m, 1020.0f), storm_ramp);
                synoptic_weather_.cloud_thick_m = std::max(
                    synoptic_weather_.cloud_thick_m, std::lerp(1600.0f, 3400.0f, storm_ramp));
                synoptic_weather_.wind_speed_10m_mps = std::max(
                    synoptic_weather_.wind_speed_10m_mps, std::lerp(4.5f, 11.5f, storm_ramp));
            }
            synoptic_weather_.label = "PYRENEAN STORM FRONT";
        } else if (manual && regime_ == WindRegime::WINTER_ICING) {
            synoptic_weather_.oat_sl_c = -0.5f;      // Freezing across both Ebro basin (-3.8C) and Pyrenees (-7..-15C)!
            synoptic_weather_.dewpoint_sl_c = -1.1f; // Saturated freezing snow & active structural icing airmass
            synoptic_weather_.cloud_cov = std::clamp(synoptic_weather_.cloud_cov, 0.76f, 0.85f);
            synoptic_weather_.precip = std::max(synoptic_weather_.precip, 0.68f);
            synoptic_weather_.precip_mm_hr = std::max(synoptic_weather_.precip_mm_hr, 9.5f);
            synoptic_weather_.storm_int = std::max(synoptic_weather_.storm_int, 0.45f);
            synoptic_weather_.turb_scale = std::max(synoptic_weather_.turb_scale, 0.58f);
            synoptic_weather_.cloud_base_m = std::min(synoptic_weather_.cloud_base_m, 880.0f);
            synoptic_weather_.cloud_thick_m = std::max(synoptic_weather_.cloud_thick_m, 2600.0f);
            synoptic_weather_.wind_speed_10m_mps = std::max(synoptic_weather_.wind_speed_10m_mps, 9.5f);
            synoptic_weather_.label = "WINTER ICING & SNOW FRONT";
        } else if (manual && regime_ == WindRegime::KATABATIC_DAWN) {
            synoptic_weather_.dewpoint_sl_c = std::max(synoptic_weather_.dewpoint_sl_c, synoptic_weather_.oat_sl_c - 1.2f);
            synoptic_weather_.cloud_base_m = std::min(synoptic_weather_.cloud_base_m, 750.0f);
            synoptic_weather_.haze_mult = std::max(synoptic_weather_.haze_mult, 1.55f);
            synoptic_weather_.label = "VALLEY RADIATION FOG";
        }
        if (manual && initial_condition_.active) {
            if (initial_condition_.wind_dir_from_deg)
                synoptic_weather_.wind_dir_from_deg = std::fmod(std::fmod(*initial_condition_.wind_dir_from_deg, 360.0f) + 360.0f, 360.0f);
            if (initial_condition_.wind_speed_mps)
                synoptic_weather_.wind_speed_10m_mps = std::clamp(*initial_condition_.wind_speed_mps, 0.0f, 55.0f);
            if (initial_condition_.cloud_cov)
                synoptic_weather_.cloud_cov = std::clamp(*initial_condition_.cloud_cov, 0.02f, 0.99f);
            if (initial_condition_.cloud_base_m)
                synoptic_weather_.cloud_base_m = std::clamp(*initial_condition_.cloud_base_m, 300.0f, 6500.0f);
            if (initial_condition_.cloud_thick_m)
                synoptic_weather_.cloud_thick_m = std::clamp(*initial_condition_.cloud_thick_m, 350.0f, 5500.0f);
            if (initial_condition_.visibility_m)
                synoptic_weather_.visibility_m = std::clamp(*initial_condition_.visibility_m, 400.0f, 60000.0f);
            if (initial_condition_.oat_sl_c)
                synoptic_weather_.oat_sl_c = std::clamp(*initial_condition_.oat_sl_c, -25.0f, 45.0f);
            if (initial_condition_.precip_mm_hr) {
                const float r = std::clamp(*initial_condition_.precip_mm_hr, 0.0f, 60.0f);
                synoptic_weather_.precip_mm_hr = r;
                synoptic_weather_.precip = std::clamp(r / 24.0f, 0.0f, 1.0f);
                synoptic_weather_.storm_int = std::max(synoptic_weather_.storm_int, std::clamp(r / 28.0f, 0.0f, 1.0f));
                if (r > 0.5f) synoptic_weather_.dewpoint_sl_c = std::max(synoptic_weather_.dewpoint_sl_c, synoptic_weather_.oat_sl_c - 1.5f);
            }
            synoptic_weather_.label = "MANUAL IC FORCED";
        }
        selected_field = true;
    }
    if (!active_weather_init_) {
        active_weather_ = synoptic_weather_;
        active_weather_init_ = true;
    }

    if (selected_field && weather_model_ready_) refresh_climate_field();
    active_weather_time_ = sim_time_sec;

    if (!weather_model_ready_ || force || (was_dirty && selected_field)) {
        stop_weather_worker();
        solver_.synoptic_weather_ = synoptic_weather_;
        solver_.sun = sun_dir;
        solver_.source = manual_weather_override_ ? WeatherSource::Manual : WeatherSource::Dynamic;
        weather_model_time_ = sim_time_sec;
        if (!weather_model_ready_ && !force && !synchronous_solver_) {
            weather_init_pending_ = true;
            weather_init_future_ = std::async(std::launch::async, [this] {
                initialize_weather_model();
                publish_weather_model();
            });
            return;
        }
        initialize_weather_model();
        publish_weather_model();
        finish_weather_model_initialization();
    }

    int steps = 0;
    int substeps = 1;
    double solve_step = 0.25;
    if (map_export_step_sec_ > 0.0f) {
        substeps = std::max(1, static_cast<int>(std::lround(map_export_step_sec_ / kDemoSolveSubstepSec)));
        solve_step = kDemoSolveSubstepSec;
        steps = sim_time_sec > weather_model_time_ ? 1 : 0;
        weather_model_time_ = sim_time_sec;
    } else if (timelapse_step_sec_ > 0.0f) {
        substeps = std::max(1, static_cast<int>(std::ceil(timelapse_step_sec_ / 6.0f)));
        solve_step = static_cast<double>(timelapse_step_sec_) / static_cast<double>(substeps);
        steps = sim_time_sec > weather_model_time_ ? 1 : 0;
        weather_model_time_ = sim_time_sec;
    } else if (weather_model_time_ < 0.0) weather_model_time_ = sim_time_sec;
    else {
        double elapsed = std::max(0.0, sim_time_sec - weather_model_time_);
        weather_model_time_ = sim_time_sec;
        weather_model_accum_ += std::min(elapsed, 0.75);
        if (weather_model_accum_ > 1.0) weather_model_accum_ = 1.0;
        steps = std::min(4, static_cast<int>(weather_model_accum_ / 0.25));
        weather_model_accum_ -= steps * 0.25;
    }

    if (!weather_model_ready_) return;
    if (synchronous_solver_) {
        if (steps > 0) {
            solver_.regime_ = regime_;
            solver_.source = manual_weather_override_ ? WeatherSource::Manual : WeatherSource::Dynamic;
            if (selected_field) {
                solver_.weather_worker_climate_field_ = climate_field_;
                refresh_local_refinement_climate();
            }
            for (int i = 0; i < steps; ++i)
                for (int sub = 0; sub < substeps; ++sub)
                    advance_weather_with_refinement(static_cast<float>(solve_step), sun_dir, synoptic_weather_);
            if (publish) {
                publish_weather_model();
                latch_weather();
            }
        }
    } else {
        {
            std::lock_guard<std::mutex> lk(weather_job_mtx_);
            weather_worker_forcing_ = synoptic_weather_;
            weather_worker_regime_ = regime_;
            weather_worker_source_ = manual_weather_override_ ? WeatherSource::Manual : WeatherSource::Dynamic;
            weather_worker_sun_ = sun_dir;
            if (selected_field) {
                weather_pending_climate_field_ = climate_field_;
                weather_pending_climate_ = true;
            }
            weather_pending_steps_ = std::min(4, weather_pending_steps_ + steps);
        }
        start_weather_worker();
        weather_job_cv_.notify_one();
    }
    upload_field(sim_time_sec);
}

std::optional<Vec2> RegionalAtmosphere::map_cloud_rain_at(double lat, double lon) const {
    if (!covers(lat, lon)) return std::nullopt;
    const auto sample = [=](const WeatherMapGrid &grid) {
        const float x = static_cast<float>(std::clamp((lon - grid.geo.x) * grid.geo.z, 0.0, 1.0)) * (grid.width - 1);
        const float y = static_cast<float>(std::clamp((lat - grid.geo.y) * grid.geo.w, 0.0, 1.0)) * (grid.height - 1);
        const int ix = std::min(static_cast<int>(x), grid.width - 2);
        const int iy = std::min(static_cast<int>(y), grid.height - 2);
        const auto value = [&](int col, int row, int channel) {
            // Weather map cloud and precipitation channels are non-negative, finite half floats.
            const uint16_t half = grid.pixels[(static_cast<size_t>(row) * grid.width + col) * 4 + channel];
            const int exponent = (half >> 10) & 31;
            const float mantissa = (half & 1023) / 1024.0f;
            return exponent == 0 ? std::ldexp(mantissa, -14) : std::ldexp(1.0f + mantissa, exponent - 15);
        };
        const auto bilerp = [&](int channel) {
            return std::lerp(std::lerp(value(ix, iy, channel), value(ix + 1, iy, channel), x - ix),
                             std::lerp(value(ix, iy + 1, channel), value(ix + 1, iy + 1, channel), x - ix), y - iy);
        };
        return Vec2{bilerp(2), bilerp(3)};
    };
    const auto &frame = frame_weather_;
    Vec2 weather = sample(frame.map);
    if (!frame.local_map.pixels.empty()) {
        const double e = (lon - frame.anchor_lon) * frame.metres_lon - frame.local_min_e;
        const double n = (lat - frame.anchor_lat) * frame.metres_lat - frame.local_min_n;
        const float edge = static_cast<float>(std::min({e, n, frame.local_span_e - e, frame.local_span_n - n}));
        const float weight = smooth01(600.0f, 2200.0f, edge);
        if (weight > 0.0f) {
            const Vec2 local = sample(frame.local_map);
            weather = {std::lerp(weather.x, local.x, weight), std::lerp(weather.y, local.y, weight)};
        }
    }
    return weather;
}

std::optional<LocalAirSample> RegionalAtmosphere::sample_published_at(double lat, double lon, double alt_msl_m) const {
    if (!covers(lat, lon)) return std::nullopt;
    return sample_at_impl(lat, lon, alt_msl_m, frame_weather_.sun, frame_weather_.solved_time, 0.0, 0.0, 50.0, false);
}

LocalAirSample RegionalAtmosphere::sample_at(
    double lat_deg, double lon_deg, double alt_msl_m,
    const Vec3 &sun_dir, double sim_time_sec, float /*wx_advance01*/,
    double dt_sec, double heading_deg, double tas_mps
) const {
    return sample_at_impl(lat_deg, lon_deg, alt_msl_m, sun_dir, sim_time_sec, dt_sec, heading_deg, tas_mps, true);
}

LocalAirSample RegionalAtmosphere::sample_at_impl(
    double lat_deg, double lon_deg, double alt_msl_m, const Vec3 &sun_dir,
    double sim_time_sec, double dt_sec, double heading_deg, double tas_mps, bool use_handoff
) const {
    LocalAirSample out{};
    const auto &frame = has_model() ? frame_weather_ : handoff_weather_;
    const double east_m = (lon_deg - frame.anchor_lon) * frame.metres_lon;
    const double north_m = (lat_deg - frame.anchor_lat) * frame.metres_lat;
    const bool model_here = !frame.grid.empty() && distance_inside(frame, east_m, north_m) >= 0.0;
    if ((!has_model() && !model_here) || !pack_) {
        const WeatherSnapshot &wx = synoptic_weather_;
        const double dir = wx.wind_dir_from_deg * DEG2RAD_D;
        out.wind_east_mps = -std::sin(dir) * wx.wind_speed_10m_mps;
        out.wind_north_mps = -std::cos(dir) * wx.wind_speed_10m_mps;
        out.qnh_hpa = wx.qnh_hpa;
        out.oat_c = wx.oat_sl_c - alt_msl_m * 0.0065;
        return out;
    }
    const WeatherSnapshot &ws = model_here ? frame.forcing : frame_forcing();
    const double d_lat = 80.0 / frame.metres_lat;
    const double d_lon = 80.0 / frame.metres_lon;
    const double g_here = pack_->sample_elevation(lat_deg, lon_deg);
    const double dz_de = (pack_->sample_elevation(lat_deg, lon_deg + d_lon) -
                          pack_->sample_elevation(lat_deg, lon_deg - d_lon)) / 160.0;
    const double dz_dn = (pack_->sample_elevation(lat_deg + d_lat, lon_deg) -
                          pack_->sample_elevation(lat_deg - d_lat, lon_deg)) / 160.0;
    const double agl = std::max(0.0, alt_msl_m - g_here);
    const Vec3 surf = pack_->sample_surface(lat_deg, lon_deg); // x=forest, z=water

    if (agl < 550.0) out.atmo_layer = 0;
    else if (agl < 1800.0) out.atmo_layer = 1;
    else if (agl < 4500.0) out.atmo_layer = 2;
    else out.atmo_layer = 3;

    const double old_e = (lon_deg - handoff_weather_.anchor_lon) * handoff_weather_.metres_lon;
    const double old_n = (lat_deg - handoff_weather_.anchor_lat) * handoff_weather_.metres_lat;
    const float handoff_weight = use_handoff && has_model() && handoff_start_time_ >= 0.0 &&
        distance_inside(handoff_weather_, old_e, old_n) >= 0.0
        ? 1.0f - smooth01(0.0f, 2.0f, static_cast<float>(sim_time_sec - handoff_start_time_))
        : 0.0f;
    SimWeatherCell sim_cell{};
    if (model_here) {
        sim_cell = sample_weather_model(frame, east_m, north_m, agl);
        if (handoff_weight > 0.0f)
            sim_cell = blend_cells(sim_cell, sample_weather_model(handoff_weather_, old_e, old_n, agl), handoff_weight);
    }
    // Add live grid-steered storm/shower cells (outflow gusts, updraft/downdraft, rain shafts)
    float dyn_cloud = 0.0f, dyn_rain = 0.0f, dyn_w = 0.0f, dyn_oe = 0.0f, dyn_on = 0.0f, dyn_tke = 0.0f;
    if (model_here) evaluate_dynamic_cells(frame, east_m, north_m, agl,
                           dyn_cloud, dyn_rain, dyn_w, dyn_oe, dyn_on, dyn_tke);
    if (model_here && handoff_weight > 0.0f) {
        float cloud, rain, up, east, north, tke;
        evaluate_dynamic_cells(handoff_weather_, old_e, old_n, agl, cloud, rain, up, east, north, tke);
        dyn_cloud = std::lerp(dyn_cloud, cloud, handoff_weight);
        dyn_rain = std::lerp(dyn_rain, rain, handoff_weight);
        dyn_w = std::lerp(dyn_w, up, handoff_weight);
        dyn_oe = std::lerp(dyn_oe, east, handoff_weight);
        dyn_on = std::lerp(dyn_on, north, handoff_weight);
        dyn_tke = std::lerp(dyn_tke, tke, handoff_weight);
    }
    double we = sim_cell.u + dyn_oe, wn = sim_cell.v + dyn_on;
    if (!model_here) {
        const double dir = ws.wind_dir_from_deg * DEG2RAD_D;
        we = -std::sin(dir) * ws.wind_speed_10m_mps;
        wn = -std::cos(dir) * ws.wind_speed_10m_mps;
    }

    // Diagnostic decomposition of the solved + dynamic vertical velocity field.
    const double ridge_decay = std::exp(-agl / 680.0);
    out.ridge_lift_mps = std::clamp((we * dz_de + wn * dz_dn) * ridge_decay * 1.18, -6.5, 6.5);
    const double wave = sim_cell.w * 0.30;
    out.wave_lift_mps = std::clamp(wave * std::exp(-agl / 2600.0), -4.0, 4.0);
    out.thermal_lift_mps = std::clamp(static_cast<double>(sim_cell.w + dyn_w) - out.ridge_lift_mps - out.wave_lift_mps, -7.5, 7.5);
    const float solar = smooth01(0.04f, 0.38f, sun_dir.y);
    if (surf.z > 0.22f && solar > 0.25f) out.thermal_lift_mps = std::min(out.thermal_lift_mps, 0.0);

    out.in_lee_rotor = (out.wave_lift_mps < -1.0 && ws.turb_scale > 0.50 && agl < 950.0);
    out.in_thermal = (out.thermal_lift_mps > 0.75);
    const double local_precip = std::clamp<double>((model_here ? sim_cell.rain_mm_hr : ws.precip_mm_hr) + dyn_rain, 0.0, 48.0);
    out.precipitation_mm_hr = local_precip;
    const double local_cloud = std::clamp<double>((model_here ? sim_cell.cloud_fraction : ws.cloud_cov) + dyn_cloud, 0.0, 1.0);
    out.local_cloud_frac = static_cast<float>(local_cloud);
    const auto &deck = model_here ? frame.summary : ws;
    const double c_base_msl = deck.cloud_base_m;
    const double c_top_msl = c_base_msl + deck.cloud_thick_m;
    out.in_cloud = (alt_msl_m >= c_base_msl && alt_msl_m <= c_top_msl && local_cloud > 0.52) ||
                   ((model_here ? frame.regime : frame_regime()) == WindRegime::KATABATIC_DAWN && agl < 320.0 && local_cloud > 0.62);
    out.in_storm_cell = (std::max(ws.storm_int, frame.summary.storm_int) > 0.42f &&
                         local_precip > 2.5 && local_cloud > 0.35) || (dyn_rain > 6.0f);

    // Vertical and spanwise wind shear from the published grid.
    double grid_roll_shear = 0.0, grid_vert_shear = 0.0;
    if (model_here) {
        const SimWeatherCell upper = sample_weather_model(frame, east_m, north_m, agl + 180.0);
        grid_vert_shear = std::hypot(upper.u - sim_cell.u, upper.v - sim_cell.v) / 180.0;
        const double hdg_r = heading_deg * DEG2RAD_D;
        // Right-wing unit vector in (East, North) is (cos(hdg), -sin(hdg)); probe grid gradient across +-180 m
        const double re = std::cos(hdg_r) * 180.0, rn = -std::sin(hdg_r) * 180.0;
        const SimWeatherCell rw = sample_weather_model(frame, east_m + re, north_m + rn, agl);
        const SimWeatherCell lw = sample_weather_model(frame, east_m - re, north_m - rn, agl);
        // dw/dy across the wing creates an immediate aerodynamic roll torque (left updraft rolls right -> +p)
        grid_roll_shear = std::clamp((lw.w - rw.w) / 360.0 * 4.5, -0.18, 0.18);
    }

    // Physical turbulence intensity derived directly from solved grid TKE, vertical shear, rotor & convective cores!
    const double cell_tke = (model_here ? sim_cell.tke : ws.turb_scale) + dyn_tke;
    out.turb_rms = 0.04 + cell_tke * 0.30 + std::abs(sim_cell.w + dyn_w) * 0.022 +
                   grid_vert_shear * 2.2 + (out.in_lee_rotor ? 0.24 : 0.0) + (out.in_storm_cell ? 0.22 : 0.0);

    // Hardware-seeded MIL-F-8785C 3D Stochastic Dryden Turbulence (ZERO deterministic sine waves!)
    const double sigma_w = std::clamp(std::sqrt(std::max(0.0, cell_tke * 1.45)) * (0.45 + 0.55 * out.turb_rms) +
                                      (out.in_lee_rotor ? 1.45 : 0.0) + (out.in_storm_cell ? 1.85 : 0.0), 0.06, 6.2);
    const double abl_aniso = (agl < 305.0) ? (1.0 / std::pow(0.177 + 0.0027 * std::max(6.0, agl), 0.4)) : 1.0;
    const double sigma_u = std::clamp(sigma_w * std::clamp(abl_aniso, 1.0, 1.85), 0.08, 8.5);
    const double sigma_v = sigma_u;

    DrydenGustSample gust = (dt_sec > 1e-5)
        ? dryden_filter_.step(dt_sec, tas_mps, agl, sigma_u, sigma_v, sigma_w, 11.0)
        : DrydenGustSample{};
    // Project aircraft-aligned (ug, vg) back into ENU wind components + add stochastic vertical gust wg!
    const double hr = heading_deg * DEG2RAD_D;
    const double fwd_e = std::sin(hr), fwd_n = std::cos(hr);
    const double rgt_e = std::cos(hr), rgt_n = -std::sin(hr);
    we += fwd_e * gust.ug_mps + rgt_e * gust.vg_mps;
    wn += fwd_n * gust.ug_mps + rgt_n * gust.vg_mps;
    out.gust_mps = std::hypot(gust.ug_mps, gust.vg_mps) * (gust.ug_mps >= 0.0 ? 1.0 : -1.0);
    out.p_turb_rps = std::clamp(gust.pg_rps + grid_roll_shear, -0.60, 0.60);
    out.q_turb_rps = gust.qg_rps;
    out.r_turb_rps = gust.rg_rps;

    // Solved temperature + nocturnal valley inversion + rain cold pool, plus real local barometric QNH!
    const double night_inv = (1.0 - solar) * 2.1 * smooth01(40.0f, 420.0f, static_cast<float>(agl)) *
                             (1.0 - smooth01(420.0f, 950.0f, static_cast<float>(agl)));
    out.oat_c = (model_here ? sim_cell.temp_c : ws.oat_sl_c - alt_msl_m * 0.0065) +
                night_inv - std::clamp(local_precip / 12.0, 0.0, 1.0) * 1.8 - (1.0 - solar) * 3.2;
    if (model_here) {
        // Reverse the solver's pressure profile using the same interpolated and clamped layer heights.
        out.qnh_hpa = std::clamp(sim_cell.pressure_hpa / pressure_factor_at(agl), 940.0, 1060.0);
    } else {
        out.qnh_hpa = ws.qnh_hpa;
    }
    const float cloud_delta = model_here ? sim_cell.cloud_fraction - ws.cloud_cov : 0.0f;
    out.cloud_delta = std::clamp(cloud_delta + dyn_cloud, -0.5f, 0.65f);
    if (model_here) {
        const float p_ambient = sim_cell.pressure_hpa * std::exp(-static_cast<float>(g_here) / 8500.0f);
        const float qsat = saturation_mixing_ratio_gkg(sim_cell.temp_c, p_ambient);
        out.relative_humidity = std::clamp(sim_cell.vapor_gkg / std::max(0.1f, qsat) + (local_precip > 0.5 ? 0.12 : 0.0), 0.0, 1.0);
    } else {
        const double dew_c = ws.dewpoint_sl_c - alt_msl_m * 0.0017;
        const float vapor = saturation_vapor_pressure_hpa(static_cast<float>(dew_c));
        const float sat = saturation_vapor_pressure_hpa(static_cast<float>(out.oat_c));
        out.relative_humidity = std::clamp(static_cast<double>(vapor / std::max(0.1f, sat)), 0.0, 1.0);
    }
    out.snow_factor = smooth01(1.8f, -1.2f, static_cast<float>(out.oat_c));
    const float freezing = smooth01(0.8f, -3.5f, static_cast<float>(out.oat_c));
    const float vis_moist = std::clamp(static_cast<float>(local_precip / 4.0) + (out.in_cloud ? 0.85f : 0.0f) +
                                       smooth01(0.86f, 0.98f, static_cast<float>(out.relative_humidity)) * 0.45f, 0.0f, 1.0f);
    out.icing_intensity = freezing * vis_moist;
    if (model_here && has_model()) out.lightning_flash = lightning_flash_at(east_m, north_m, sim_time_sec);
    out.wind_east_mps = we;
    out.wind_north_mps = wn;
    out.wind_up_mps = std::clamp(out.ridge_lift_mps + out.wave_lift_mps + out.thermal_lift_mps + gust.wg_mps, -12.0, 12.0);
    return out;
}

} // namespace nsim
