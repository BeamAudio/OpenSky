#pragma once

#include "math3d.hpp"

#include <algorithm>
#include <array>
#include <string>

namespace nsim {

struct IberianAir {
    Vec2 wind_mps{}; // Components toward east and north
    float sea_level_temp_c = 0.0f;
    float dewpoint_depression_c = 0.0f;
};

struct IberianAirMass {
    IberianAir air;
    float influence = 0.0f;
};

enum IberianAirSource : size_t { Atlantic, NorthAfrican, Mediterranean, IberianAirSourceCount };

struct WeatherSnapshot {
    float cloud_cov = 0.30f;
    float precip = 0.0f;
    float precip_mm_hr = 0.0f;
    float cloud_base_m = 2200.0f; // Published cloud deck altitude MSL
    float cloud_thick_m = 1600.0f;
    float oat_sl_c = 15.0f;
    float dewpoint_sl_c = 8.0f;
    float qnh_hpa = 1016.0f;
    float haze_mult = 1.0f;
    float turb_scale = 0.30f;
    float visibility_m = 30000.0f;
    float wind_dir_from_deg = 270.0f;
    float wind_speed_10m_mps = 5.0f;
    float storm_int = 0.0f;
    float wave_amp = 0.0f;
    float snowline_m = 2600.0f;
    int season = 1;
    int slot = 2;
    std::string label;
    std::string summary;
    std::array<IberianAirMass, IberianAirSourceCount> iberian_air{};
};

inline constexpr int kWeatherNightSlot = 10;

inline const char *weather_season_name(int season) {
    constexpr const char *names[] = {"WINTER", "SPRING", "SUMMER", "AUTUMN"};
    return names[std::clamp(season, 0, 3)];
}

inline int weather_season_from_month(int month) {
    if (month == 12 || month == 1 || month == 2) return 0;
    if (month <= 5) return 1;
    if (month <= 8) return 2;
    return 3;
}

inline const char *weather_regime_name(int regime) {
    constexpr const char *names[] = {"PYRENEAN THERMAL", "EL CIERZO NW", "FOEHN SUR",
                                     "KATABATIC DAWN", "CONVECTIVE STORM", "WINTER ICING"};
    return names[std::clamp(regime, 0, 5)];
}

} // namespace nsim
