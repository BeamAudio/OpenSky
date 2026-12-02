#include "weather_dynamics.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace nsim {
namespace {

constexpr float clampf(float v, float lo, float hi) { return std::clamp(v, lo, hi); }
float smoothf(float lo, float hi, float x) {
    const float u = clampf((x - lo) / (hi - lo), 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

double resolve_year_fraction(int season, double year_fraction) {
    static constexpr double kSeasonAnchor[4] = {0.04, 0.29, 0.54, 0.79};
    if (year_fraction >= 0.0 && std::isfinite(year_fraction)) {
        const double f = std::fmod(year_fraction, 1.0);
        return f < 0.0 ? f + 1.0 : f;
    }
    return kSeasonAnchor[std::clamp(season, 0, 3)];
}

} // namespace

WeatherSurface make_weather_surface(float canopy, float water, float initial_air_c) {
    canopy = std::clamp(canopy, 0.0f, 1.0f);
    water = std::clamp(water, 0.0f, 1.0f);
    return {canopy, water, std::lerp(std::lerp(86000.0f, 170000.0f, canopy), 2100000.0f, water),
            std::lerp(std::lerp(0.23f, 0.15f, canopy), 0.08f, water),
            initial_air_c, std::lerp(3.0f, 10.0f, canopy)};
}

void recharge_weather_surface(WeatherSurface &surface, float rain_mm) {
    const float capacity = std::lerp(12.0f, 26.0f, surface.canopy);
    surface.soil_water_mm = std::min(capacity, surface.soil_water_mm + rain_mm);
}

SurfaceWeatherFlux exchange_surface_weather(WeatherSurface &surface, float dt, float sunlight,
                                           float cloud, float air_c, float humidity_deficit_gkg,
                                           float wind_mps, float rain_mm_hr) {
    constexpr float latent_heat = 2.45e6f; // J/kg
    dt = std::max(dt, 1.0e-4f);
    const float cloud_cover = std::clamp(cloud, 0.0f, 1.0f);
    const float shortwave = 940.0f * sunlight * (1.0f - surface.albedo) * (1.0f - 0.66f * cloud_cover);
    const float longwave_loss = std::lerp(83.0f, 36.0f, cloud_cover);
    const float exchange = 6.0f + 2.8f * std::min(20.0f, wind_mps);
    const float sensible = exchange * (surface.skin_c - air_c);
    const float soil_capacity = std::lerp(12.0f, 26.0f, surface.canopy);
    recharge_weather_surface(surface, rain_mm_hr * dt / 3600.0f);
    const float available = surface.soil_water_mm;
    const float wetness = std::clamp(available / soil_capacity, 0.0f, 1.0f);
    const float potential_evap = 0.001f * exchange / 1005.0f * std::max(0.0f, humidity_deficit_gkg) *
                                 (0.28f + 0.72f * sunlight);
    const float land_evap = std::min(available / dt, potential_evap * wetness);
    const float evaporation = std::lerp(land_evap, potential_evap, surface.water);
    surface.soil_water_mm = std::max(0.0f, available - land_evap * dt);
    const float tau_skin = std::max(dt, surface.heat_capacity / std::max(1.0f, exchange));
    const float skin_eq = air_c + (shortwave - longwave_loss - evaporation * latent_heat) / std::max(1.0f, exchange);
    surface.skin_c = std::clamp(std::lerp(surface.skin_c, skin_eq, exp_alpha(dt, tau_skin)),
                                air_c - 10.0f, air_c + 16.0f);
    return {sensible, evaporation};
}

RainFallStep rain_fall_step(float dt, float layer_depth_m) {
    constexpr float fall_speed_mps = 6.0f;
    constexpr float conversion_seconds = 900.0f;
    const float residence_seconds = layer_depth_m / fall_speed_mps;
    return {dt, residence_seconds / 3600.0f, fall_speed_mps / layer_depth_m,
            -std::expm1(-dt / conversion_seconds)};
}

float settle_warm_rain(WarmRainLayer &layer, const RainFallStep &step, float air_mass_kg_m2,
                      float saturation_gkg, float incoming_kg_m2) {
    const float air_per_gkg = air_mass_kg_m2 * 0.001f;
    const float converted = std::max(0.0f, layer.liquid_gkg - kWarmRainCloudThreshold) * step.convert_cloud;
    layer.liquid_gkg -= converted;
    const float stored = layer.rain_mm_hr * step.storage_per_rate;
    const float input = incoming_kg_m2 + converted * air_per_gkg;
    const float total = stored + input;
    if (total <= 0.0f) return 0.0f;

    // Falling water and evaporation are competing first-order losses. Integrating
    // the combined rate exactly keeps thin layers stable and makes the outcome
    // independent of the step size: gameplay uses 0.25 s steps, demo captures
    // advance the same model by minutes. A linear-in-dt evaporation term would
    // remove more water than the layer holds at long steps, draining the column
    // into vapor and driving the surface rain rate negative.
    const float deficit = std::max(0.0f, saturation_gkg - layer.vapor_gkg);
    const float dryness = std::clamp(deficit / std::max(0.1f, 0.40f * saturation_gkg), 0.0f, 1.0f);
    const float evap_rate = dryness / 180.0f;
    const float loss_rate = step.fall_rate + evap_rate;
    const float loss = -std::expm1(-loss_rate * step.dt);
    // Uniform input during the step: fraction lost is (1 - e^-k dt)/(k dt).
    const float input_retention = loss / std::max(1.0e-6f, loss_rate * step.dt);
    const float retained = stored * (1.0f - loss) + input * input_retention;
    const float departed = std::max(0.0f, total - retained);

    // Evaporation returns water to vapor and cools the air. The air cannot take
    // up more than its saturation deficit, and never more water than departed.
    const float evaporated = std::min(deficit * air_per_gkg, departed * (evap_rate / loss_rate));
    const float vapor_gain = evaporated / air_per_gkg;
    layer.vapor_gkg += vapor_gain;
    layer.temperature_c -= 2.49f * vapor_gain;

    layer.rain_mm_hr = retained / step.storage_per_rate;
    return departed - evaporated;
}

WeatherSnapshot make_dynamic_synoptic(int season, float slot, int regime, float severity,
                                      double lat_deg, double alt_m) {
    const int s = std::clamp(season, 0, 3);
    const int r = std::clamp(regime, 0, 5);
    const float sev = clampf(severity, 0.0f, 1.0f);
    // Day strength from the 10 baked-equivalent solar phases; night uses the extra slot.
    const float phase = (slot >= 0.0f && slot <= 9.0f) ? (slot + 0.5f) / 10.0f : 0.0f;
    const float day = std::sin(phase * 3.14159265f);
    const float lat_factor = static_cast<float>(std::clamp(std::abs(lat_deg) / 60.0, 0.0, 1.2));
    const float alt_km = static_cast<float>(std::max(0.0, alt_m)) / 1000.0f;

    WeatherSnapshot out;
    out.season = s;
    out.slot = static_cast<int>(slot);

    // Seasonal mean temperature with a realistic diurnal swing and altitude lapse.
    static constexpr float kMeanC[4] = {3.0f, 12.0f, 24.0f, 14.0f};
    out.oat_sl_c = kMeanC[s] - 7.0f * lat_factor + 7.5f * day - 6.0f * sev;
    out.dewpoint_sl_c = out.oat_sl_c - (9.0f - 5.0f * sev - 1.5f * day);

    // Convective cloud amount peaks in the afternoon; winter and storm regimes are wetter.
    static constexpr float kBaseCov[4] = {0.62f, 0.48f, 0.40f, 0.52f};
    float cov = kBaseCov[s] + 0.32f * sev + 0.10f * smoothf(0.45f, 0.85f, phase);
    const float storm_ramp = (r == 4) ? smoothf(0.15f, 0.65f, sev) : 0.0f;
    if (r == 0) cov += 0.08f * day;                       // anabatic cumulus
    if (r == 2) cov += 0.18f;                             // crest crossing
    if (r == 3) cov += 0.12f * (1.0f - day);              // valley fog
    if (r == 4) cov = std::max(cov, std::lerp(0.46f, 0.82f, storm_ramp)); // storms
    if (r == 5) cov = std::max(cov, 0.70f);               // icing front
    out.cloud_cov = clampf(cov, 0.04f, 0.99f);

    out.cloud_base_m = clampf(2100.0f + 1400.0f * (1.0f - sev) + 350.0f * s
                              - (r == 3 ? 1400.0f : 0.0f) - (r == 4 ? 700.0f : 0.0f)
                              - (r == 5 ? 900.0f : 0.0f), 420.0f, 5200.0f);
    out.cloud_thick_m = clampf(1300.0f + 1900.0f * sev + (r == 4 ? 1500.0f * storm_ramp : 0.0f), 500.0f, 5200.0f);

    out.precip = clampf((sev - 0.35f) * 1.6f + (r == 4 ? 0.55f * storm_ramp : 0.0f) + (r == 5 ? 0.35f : 0.0f), 0.0f, 1.0f);
    out.precip_mm_hr = out.precip * (r == 4 ? std::lerp(14.0f, 34.0f, storm_ramp) : 14.0f);
    out.storm_int = clampf((r == 4 ? 0.75f * storm_ramp : 0.0f) + 0.5f * sev, 0.0f, 1.0f);
    out.turb_scale = clampf(0.20f + 0.42f * sev + (r == 0 ? 0.22f * day : 0.0f) +
                            (r == 4 ? 0.30f : 0.0f), 0.05f, 1.0f);

    static constexpr float kWindDir[6] = {215.0f, 310.0f, 185.0f, 70.0f, 245.0f, 330.0f};
    out.wind_dir_from_deg = std::fmod(kWindDir[r] + 12.0f * sev + 360.0f, 360.0f);
    out.wind_speed_10m_mps = clampf(3.2f + 7.0f * sev + (r == 1 ? 5.0f : 0.0f) +
                                    (r == 4 ? 4.0f : 0.0f) + 2.0f * day, 0.5f, 26.0f);
    out.qnh_hpa = clampf(1015.0f - 9.0f * sev - alt_km * 1.5f, 970.0f, 1035.0f);
    out.haze_mult = clampf(0.9f + 0.5f * (1.0f - out.cloud_cov) + (r == 3 ? 0.8f : 0.0f), 0.7f, 2.6f);
    out.visibility_m = clampf(42000.0f - 33000.0f * sev - (r == 3 ? 30000.0f : 0.0f), 900.0f, 60000.0f);
    out.wave_amp = clampf(0.10f + 0.45f * sev + (r == 4 ? 0.25f : 0.0f), 0.0f, 1.0f);

    // Seasonal snowline is part of the climate itself, not a rendering-only scalar.
    static constexpr float kSnowline[4] = {2150.0f, 2550.0f, 3250.0f, 2450.0f};
    out.snowline_m = clampf(kSnowline[s] + 95.0f * (out.oat_sl_c - 10.0f), 1200.0f, 4200.0f);

    out.label = "DYNAMIC " + std::string(weather_season_name(s)) + " / " + weather_regime_name(r);
    out.summary = "Analytic climate forced by fixed start date, solar phase and selected regime; evolved by the in-game solver.";
    return out;
}

IberianAir sample_iberian_air(const WeatherSnapshot &snapshot, float agl_m, Vec2 inward) {
    // Maritime easterlies favor the lower levels. The hot continental component
    // can remain significant above a shallower marine layer.
    const float elevated = smoothf(250.0f, 2300.0f, agl_m);
    const std::array<float, IberianAirSourceCount> vertical{
        1.0f, std::lerp(0.76f, 1.24f, elevated), std::lerp(1.0f, 0.30f, elevated)
    };
    const bool boundary = inward.x != 0.0f || inward.y != 0.0f;
    IberianAir result{};
    float total = 0.0f;
    for (size_t i = 0; i < snapshot.iberian_air.size(); ++i) {
        const auto &mass = snapshot.iberian_air[i];
        const auto &air = mass.air;
        const float incoming = boundary ? std::max(0.0f, air.wind_mps.x * inward.x + air.wind_mps.y * inward.y) : 1.0f;
        const float weight = mass.influence * vertical[i] * incoming;
        result.wind_mps.x += weight * air.wind_mps.x;
        result.wind_mps.y += weight * air.wind_mps.y;
        result.sea_level_temp_c += weight * air.sea_level_temp_c;
        result.dewpoint_depression_c += weight * air.dewpoint_depression_c;
        total += weight;
    }
    if (total > 0.0f) {
        result.wind_mps.x /= total;
        result.wind_mps.y /= total;
        result.sea_level_temp_c /= total;
        result.dewpoint_depression_c /= total;
        return result;
    }
    const float direction = snapshot.wind_dir_from_deg * DEG2RAD_F;
    return {{-std::sin(direction) * snapshot.wind_speed_10m_mps,
             -std::cos(direction) * snapshot.wind_speed_10m_mps},
            snapshot.oat_sl_c, snapshot.oat_sl_c - snapshot.dewpoint_sl_c};
}

void apply_iberian_forcing(WeatherSnapshot &snapshot, double hours, double seed_phase, double year_fraction) {
    struct Climate {
        std::array<float, 4> temperature_c, dewpoint_depression_c, speed_mps, seasonal_influence;
        float from_degrees;
        double period_hours;
    };
    // Sea-level reference air properties, ordered winter through autumn.
    // These are playable climate parameters inspired by the documented
    // circulation patterns, with transport and precipitation solved in-game.
    static constexpr std::array<Climate, IberianAirSourceCount> climate{{
        {{10, 14, 19, 16}, {3.8f, 4.0f, 4.5f, 4.0f}, {12, 10, 8, 11}, {0.72f, 0.53f, 0.42f, 0.46f}, 285, 16},
        {{18, 24, 32, 25}, {12, 15, 18, 14}, {8, 9, 10, 9}, {0.10f, 0.22f, 0.37f, 0.16f}, 168, 21},
        {{13, 17, 23, 21}, {4.0f, 3.8f, 4.2f, 2.7f}, {8, 8, 7.5f, 10}, {0.18f, 0.25f, 0.21f, 0.38f}, 105, 18},
    }};
    const int season = std::clamp(snapshot.season, 0, 3);
    const double yf = resolve_year_fraction(season, year_fraction);
    float total = 0.0f;
    for (size_t i = 0; i < climate.size(); ++i) {
        const auto &base = climate[i];
        const double phase = hours * (2.0 * PI_D) / base.period_hours + seed_phase + i * (2.0 * PI_D / 3.0);
        const float wave = static_cast<float>(std::sin(phase));
        const float turn = static_cast<float>(std::cos(phase));
        const float direction = (base.from_degrees + 9.0f * turn) * DEG2RAD_F;
        const float base_speed = seasonal_cycle(yf, base.speed_mps[0], base.speed_mps[1],
                                                base.speed_mps[2], base.speed_mps[3]);
        const float base_temp = seasonal_cycle(yf, base.temperature_c[0], base.temperature_c[1],
                                               base.temperature_c[2], base.temperature_c[3]);
        const float base_dep = seasonal_cycle(yf, base.dewpoint_depression_c[0], base.dewpoint_depression_c[1],
                                              base.dewpoint_depression_c[2], base.dewpoint_depression_c[3]);
        const float base_inf = std::max(0.02f, seasonal_cycle(yf, base.seasonal_influence[0],
                                                              base.seasonal_influence[1],
                                                              base.seasonal_influence[2],
                                                              base.seasonal_influence[3]));
        const float speed = base_speed * (1.0f + 0.24f * wave);
        const float influence = base_inf *
            std::exp(1.65f * wave + 0.35f * static_cast<float>(std::sin(phase * 0.46 + i)));
        snapshot.iberian_air[i] = {
            {{-std::sin(direction) * speed, -std::cos(direction) * speed},
             base_temp + 1.4f * turn,
             base_dep + 0.8f * wave},
            influence
        };
        total += influence;
    }
    for (auto &mass : snapshot.iberian_air) mass.influence /= total;
    const auto background = sample_iberian_air(snapshot, 10.0f);
    snapshot.wind_speed_10m_mps = std::hypot(background.wind_mps.x, background.wind_mps.y);
    snapshot.wind_dir_from_deg = std::fmod(
        std::atan2(-background.wind_mps.x, -background.wind_mps.y) / DEG2RAD_F + 360.0f, 360.0f);
    const float season_snow = seasonal_cycle(yf, 1550.0f, 2350.0f, 3250.0f, 2450.0f);
    const float season_ref_temp = seasonal_cycle(yf, 10.5f, 16.5f, 24.5f, 18.0f);
    snapshot.snowline_m = clampf(season_snow + 95.0f * (background.sea_level_temp_c - season_ref_temp),
                                950.0f, 4200.0f);
    snapshot.oat_sl_c = background.sea_level_temp_c;
    snapshot.dewpoint_sl_c = background.sea_level_temp_c - background.dewpoint_depression_c;
}

void make_dynamic_climate_field(const std::vector<float> &slope_e, const std::vector<float> &slope_n,
                                const WeatherSnapshot &synoptic, std::vector<float> &out) {
    out.resize(slope_e.size() * 4);
    const float dir = synoptic.wind_dir_from_deg * 3.14159265f / 180.0f;
    const float u = -std::sin(dir) * synoptic.wind_speed_10m_mps;
    const float v = -std::cos(dir) * synoptic.wind_speed_10m_mps;
    for (size_t i = 0; i < slope_e.size(); ++i) {
        const float lift = std::clamp(u * slope_e[i] + v * slope_n[i], -4.0f, 4.0f);
        out[i * 4] = u;
        out[i * 4 + 1] = v;
        out[i * 4 + 2] = lift;
        // Topography influences the airflow. Condensation and transport determine the clouds.
        out[i * 4 + 3] = synoptic.cloud_cov;
    }
}

IberianSynopticSample sample_iberian_synoptic(double lat_deg, double lon_deg, float agl_m,
                                             double hours, int season, uint32_t seed,
                                             double year_fraction) {
    const int s = std::clamp(season, 0, 3);
    const double yf = resolve_year_fraction(s, year_fraction);
    const double sst_yf = std::fmod(yf + 1.0 - 0.11, 1.0); // ~5.5-week marine thermal lag
    const double h = std::max(0.0, hours);
    // Reference projection centered on Iberia (-3.0 E, 39.625 N).
    const double x = (lon_deg + 3.0) * 85600.0;
    const double y = (lat_deg - 39.625) * 111200.0;
    const double phase_seed = 6.2831853071795864769 *
        static_cast<double>((seed ^ 0x1725u) & 0xFFFFu) / 65536.0;

    // Continuous seasonal mean temperature, Azores ridge migration/strength, and baroclinic wave amplitude.
    const float base_temp_c = seasonal_cycle(yf, 9.5f, 16.0f, 24.5f, 17.5f);
    const float ridge_strength = seasonal_cycle(yf, 0.52f, 0.85f, 1.10f, 0.82f);
    const float ridge_lat_shift = seasonal_cycle(yf, -240000.0f, -40000.0f, +160000.0f, -20000.0f);
    const float trough_depth = seasonal_cycle(yf, 6.4f, 5.1f, 4.2f, 5.5f);
    const float med_wave_weight = seasonal_cycle(yf, 0.56f, 0.50f, 0.52f, 0.72f);
    const float thermal_low_mult = seasonal_cycle(yf, 0.18f, 0.72f, 1.25f, 0.62f);
    const float merid_grad = seasonal_cycle(yf, -3.1f, -2.5f, -2.2f, -2.6f);
    const float w_season_scale = seasonal_cycle(yf, 1.14f, 1.06f, 0.94f, 1.10f);
    const float med_moist_mult = seasonal_cycle(sst_yf, 0.36f, 0.28f, 0.32f, 0.58f);
    const float atlantic_moist_mult = seasonal_cycle(yf, 0.46f, 0.38f, 0.32f, 0.40f);
    const float dew_season_shift = seasonal_cycle(yf, -0.85f, -0.45f, 0.0f, -0.50f);

    // Smooth analytic MSL pressure field (hPa) driving geostrophic flow and frontal ascent.
    // Three tilted Atlantic baroclinic wave packets translate eastward (~82, ~58, ~44 km/solver-h)
    // across a meridional pressure gradient and the seasonally migrating Azores ridge.
    const auto pressure_and_ascent = [&](double px, double py, double *out_w) -> double {
        const double merid = merid_grad * (py / 550000.0);
        const double rx = (px + 650000.0) / 720000.0;
        const double ry = (py + 300000.0 - ridge_lat_shift) / 520000.0;
        const double azores = 4.2 * ridge_strength * std::exp(-0.5 * (rx * rx + ry * ry));

        const double k1 = 6.2831853071795864769 / 1380000.0;
        const double u1 = k1 * (px - 0.30 * py - 82000.0 * h + 260000.0) + phase_seed;
        const double w1_lat = std::exp(-0.5 * std::pow((py - 220000.0) / 620000.0, 2.0));
        const double wave1 = -trough_depth * w1_lat * std::cos(u1);

        const double k2 = 6.2831853071795864769 / 1080000.0;
        const double u2 = k2 * (px + 0.28 * py - 58000.0 * h - 140000.0) + phase_seed * 0.61 + 1.15;
        const double wave2 = -med_wave_weight * trough_depth * std::cos(u2);

        const double k3 = 6.2831853071795864769 / 640000.0;
        const double u3 = k3 * (px - 0.55 * py - 44000.0 * h + 90000.0) + phase_seed * 1.37 + 2.4;
        const double wave3 = -0.24 * trough_depth * std::cos(u3);

        // Mild inland Iberian afternoon thermal low modulates coastal onshore pressure gradients.
        const double day_cycle = std::max(0.0, std::sin((h / 5.0 + 0.15) * 6.2831853071795864769));
        const double ix = px / 460000.0;
        const double iy = py / 340000.0;
        const double thermal_low = -1.45 * day_cycle * thermal_low_mult *
                                   std::exp(-0.5 * (ix * ix + iy * iy));

        if (out_w) {
            // Quasigeostrophic omega ascent ahead of eastward-propagating troughs (+sin(u)),
            // gentle subsidence behind troughs / ahead of ridges (-sin(u)) + inland convergence.
            const double ascent1 = w1_lat * std::sin(u1);
            const double ascent2 = 0.60 * std::sin(u2);
            const double ascent3 = 0.35 * std::sin(u3);
            const double front_band = std::max(0.0, ascent1) * std::max(0.0, 0.30 + 0.70 * ascent1);
            const double inland_conv = 0.018 * day_cycle * thermal_low_mult * std::exp(-0.5 * (ix * ix + iy * iy));
            const double raw_w = 0.072 * (front_band + 0.45 * ascent2 + 0.30 * ascent3)
                               - 0.028 * std::max(0.0, -ascent1) + inland_conv;
            const double vert = std::sin(3.14159265358979323846 *
                std::clamp(static_cast<double>(agl_m) / 4500.0, 0.0, 1.0));
            *out_w = std::clamp(raw_w * vert * w_season_scale, -0.06, 0.11);
        }
        return 1015.5 + merid + azores + wave1 + wave2 + wave3 + thermal_low;
    };

    double synoptic_w = 0.0;
    const double p_center = pressure_and_ascent(x, y, &synoptic_w);
    constexpr double hd = 20000.0;
    const double dpdx = (pressure_and_ascent(x + hd, y, nullptr) - pressure_and_ascent(x - hd, y, nullptr)) / (2.0 * hd);
    const double dpdy = (pressure_and_ascent(x, y + hd, nullptr) - pressure_and_ascent(x, y - hd, nullptr)) / (2.0 * hd);

    // Geostrophic balance: u_g = -(1/(rho*f)) * dp/dy, v_g = +(1/(rho*f)) * dp/dx (1 hPa = 100 Pa).
    const double coriolis = std::max(7.5e-5, 2.0 * 7.2921159e-5 * std::sin(std::clamp(lat_deg, 32.0, 48.0) * 0.0174532925));
    const double geo_scale = 100.0 / (1.16 * coriolis);
    double ug = -geo_scale * dpdy;
    double vg =  geo_scale * dpdx;
    const double gspd = std::hypot(ug, vg);
    if (gspd > 15.5) {
        const double cap = 15.5 / gspd;
        ug *= cap;
        vg *= cap;
    }
    // Boundary-layer Ekman backing (~22 deg toward low pressure near 10 m) and vertical shear.
    const float h01 = std::clamp(agl_m / 4500.0f, 0.0f, 1.0f);
    const float speed_factor = std::lerp(0.64f, 1.24f, std::pow(h01, 0.35f));
    const float ekman_rad = 0.38f * std::exp(-agl_m / 550.0f);
    const float ce = std::cos(ekman_rad), se = std::sin(ekman_rad);
    const float u_wind = static_cast<float>(ug * ce - vg * se) * speed_factor;
    const float v_wind = static_cast<float>(ug * se + vg * ce) * speed_factor;

    // Air-mass temperature & moisture: warm/moist Atlantic or Mediterranean inflow vs dry Saharan/ridge air.
    const float lat_grad = -0.45f * static_cast<float>(lat_deg - 39.625);
    const float warm_advect = std::clamp(v_wind * 0.14f - static_cast<float>(p_center - 1015.5) * 0.16f, -3.5f, 3.5f);
    const float sea_temp = base_temp_c + lat_grad + warm_advect;

    const float atlantic_w = smoothf(-3.5f, -10.0f, static_cast<float>(lon_deg)) +
                             smoothf(42.0f, 44.5f, static_cast<float>(lat_deg)) * 0.45f;
    const float med_w = smoothf(-0.5f, 4.0f, static_cast<float>(lon_deg)) *
                        (1.0f - smoothf(42.0f, 43.8f, static_cast<float>(lat_deg))) *
                        std::lerp(0.85f, 0.20f, smoothf(250.0f, 2200.0f, agl_m));
    const float moist_onshore = std::clamp(
        atlantic_moist_mult * atlantic_w + med_moist_mult * med_w +
        std::max(0.0f, static_cast<float>(synoptic_w) * 16.0f) +
        smoothf(1015.5f, 1008.5f, static_cast<float>(p_center)) * 0.55f,
        0.0f, 1.0f);
    const float dry_ridge = smoothf(1016.0f, 1022.0f, static_cast<float>(p_center)) * 0.55f +
                            smoothf(37.5f, 34.5f, static_cast<float>(lat_deg)) * 0.35f;
    const float dew_dep = std::clamp(
        std::lerp(7.6f, 3.2f, moist_onshore) + std::clamp(dry_ridge, 0.0f, 1.0f) * 2.4f + dew_season_shift,
        2.7f, 10.5f);

    return {
        {u_wind, v_wind},
        static_cast<float>(p_center),
        sea_temp,
        dew_dep,
        static_cast<float>(synoptic_w)
    };
}

} // namespace nsim
