#pragma once

#include "weather_snapshot.hpp"

#include <vector>

namespace nsim {

// Live solver levels.
inline constexpr int kWeatherLevelCount = 8;
// Geometric progression from the standard 10 m surface wind to 4,500 m AGL.
inline constexpr std::array<float, kWeatherLevelCount> kWeatherLevelAglM{
    10.0f, 23.9348f, 57.2876f, 137.1169f, 328.1870f, 785.5101f, 1880.1052f, 4500.0f
};

inline float exp_alpha(float dt, float tau) {
    return -std::expm1(-std::max(0.0f, dt) / std::max(1.0e-4f, tau));
}

inline float seasonal_cycle(double year_frac, float winter, float spring, float summer, float autumn) {
    const double theta = (year_frac - 0.04) * 6.2831853071795864769;
    const double mean  = 0.25 * (winter + spring + summer + autumn);
    const double c1    = 0.50 * (winter - summer);
    const double s1    = 0.50 * (spring - autumn);
    const double c2    = 0.25 * ((winter + summer) - (spring + autumn));
    return static_cast<float>(mean + c1 * std::cos(theta) + s1 * std::sin(theta) + c2 * std::cos(2.0 * theta));
}

// Analytic synoptic boundary conditions from season, solar phase, latitude,
// regime and severity. The CPU solver evolves them each tick.
WeatherSnapshot make_dynamic_synoptic(int season, float slot, int regime, float severity,
                                      double lat_deg, double alt_m);

// Evolving offline circulation built from three seasonal upstream air masses.
void apply_iberian_forcing(WeatherSnapshot &snapshot, double hours, double seed_phase, double year_fraction = -1.0);
// With an inward normal, temperature and dew point are weighted by the
// incoming mass flux from each source. A zero normal samples the background.
IberianAir sample_iberian_air(const WeatherSnapshot &snapshot, float agl_m, Vec2 inward = {});

struct IberianSynopticSample {
    Vec2 wind_mps{};
    float msl_pressure_hpa = 1015.0f;
    float sea_level_temp_c = 20.0f;
    float dewpoint_depression_c = 6.0f;
    float synoptic_w_mps = 0.0f;
};

// Spatially varying, offline baroclinic synoptic state across Iberia (Azores ridge,
// propagating Atlantic troughs/fronts, and Levante/Saharan air-mass contrasts).
IberianSynopticSample sample_iberian_synoptic(double lat_deg, double lon_deg, float agl_m,
                                             double hours, int season, uint32_t seed,
                                             double year_fraction = -1.0);

// Offline surface energy and water budget for one weather column.
struct WeatherSurface {
    float canopy = 0.0f;
    float water = 0.0f;
    float heat_capacity = 86000.0f; // J/(m² K)
    float albedo = 0.23f;
    float skin_c = 0.0f;
    float soil_water_mm = 0.0f;
};

struct SurfaceWeatherFlux {
    float sensible_w_m2;
    float evaporation_mm_s;
};

WeatherSurface make_weather_surface(float canopy, float water, float initial_air_c);
void recharge_weather_surface(WeatherSurface &surface, float rain_mm);
SurfaceWeatherFlux exchange_surface_weather(WeatherSurface &surface, float dt, float sunlight,
                                           float cloud, float air_c, float humidity_deficit_gkg,
                                           float wind_mps, float rain_mm_hr);

// Estimate windward ascent and lee drying from the model's smoothed DEM gradients.
void make_dynamic_climate_field(const std::vector<float> &slope_e, const std::vector<float> &slope_n,
                                const WeatherSnapshot &synoptic, std::vector<float> &out);

inline constexpr float kWarmRainCloudThreshold = 0.65f; // g/kg of cloud liquid

struct WarmRainLayer {
    float liquid_gkg, vapor_gkg, temperature_c, rain_mm_hr;
};

struct RainFallStep {
    float dt, storage_per_rate, fall_rate, convert_cloud;
};

RainFallStep rain_fall_step(float dt, float layer_depth_m);
// The return value is water leaving the bottom of the layer, in kg/m².
float settle_warm_rain(WarmRainLayer &layer, const RainFallStep &step, float air_mass_kg_m2,
                      float saturation_gkg, float incoming_kg_m2);

} // namespace nsim
