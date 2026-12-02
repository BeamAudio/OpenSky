#pragma once

#include "math3d.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>

namespace nsim {

struct SimulationDateTime {
    std::chrono::year_month_day date;
    double utc_hour;

    int utc_minute() const { return std::clamp(static_cast<int>(utc_hour * 60.0 + 1e-8), 0, 1439); }
    void format_utc(char *out, std::size_t size) const {
        const int minute = utc_minute();
        std::snprintf(out, size, "%04d-%02u-%02u %02d:%02d UTC", int(date.year()),
                      unsigned(date.month()), unsigned(date.day()), minute / 60, minute % 60);
    }
};

struct SolarOrbit {
    double equation_of_time_minutes;
    double declination;
};

inline SolarOrbit solar_orbit(const SimulationDateTime &time) {
    using namespace std::chrono;
    const auto year_start = sys_days{time.date.year() / January / 1};
    const auto day_index = (sys_days{time.date} - year_start).count();
    const double gamma = (2.0 * PI_D / (time.date.year().is_leap() ? 366.0 : 365.0)) *
                         (day_index + (time.utc_hour - 12.0) / 24.0);
    const double sin1 = std::sin(gamma), cos1 = std::cos(gamma);
    const double sin2 = std::sin(2.0 * gamma), cos2 = std::cos(2.0 * gamma);
    return {
        229.18 * (0.000075 + 0.001868 * cos1 - 0.032077 * sin1 - 0.014615 * cos2 - 0.040849 * sin2),
        0.006918 - 0.399912 * cos1 + 0.070257 * sin1 - 0.006758 * cos2 + 0.000907 * sin2
    };
}

inline double simulation_year_fraction(const SimulationDateTime &time) {
    using namespace std::chrono;
    const auto year_start = sys_days{time.date.year() / January / 1};
    const double year_days = time.date.year().is_leap() ? 366.0 : 365.0;
    const double doy = static_cast<double>((sys_days{time.date} - year_start).count()) +
                       time.utc_hour / 24.0;
    return std::clamp(doy / year_days, 0.0, 1.0);
}

inline SimulationDateTime simulation_date_time(double sim_seconds, int qa_season = -1) {
    using namespace std::chrono;
    constexpr double seconds_per_day = 5.0 * 60.0 * 60.0;
    constexpr double half_night = 0.07;
    constexpr double start_hour = 9.0;
    constexpr year start_year{2026};
    constexpr month season_months[] = {January, April, July, October};

    // Castejón de Sos defines the compression schedule for the entire world.
    // Sun positions still use the observer's latitude and longitude.
    const auto daylight = [](year_month_day date) {
        constexpr double latitude = 42.53131 * DEG2RAD_D;
        constexpr double longitude = 0.47676;
        const auto orbit = solar_orbit({date, 12.0});
        const double noon = (720.0 - 4.0 * longitude - orbit.equation_of_time_minutes) / 60.0;
        const double half_day = std::acos(-std::tan(latitude) * std::tan(orbit.declination)) * 12.0 / PI_D;
        return std::pair{noon - half_day, noon + half_day};
    };

    const auto start = start_year / (qa_season >= 0 && qa_season < 4 ? season_months[qa_season] : July) / 15;
    if (!std::isfinite(sim_seconds) || sim_seconds <= 0.0) return {start, start_hour};
    const auto [first_rise, first_set] = daylight(start);
    const double start_phase = half_night + (1.0 - 2.0 * half_night) * (start_hour - first_rise) / (first_set - first_rise);
    const double days_since_midnight = start_phase + sim_seconds / seconds_per_day;
    const auto whole_days = days{static_cast<days::rep>(days_since_midnight)};
    const auto date = year_month_day{sys_days{start} + whole_days};
    const double phase = days_since_midnight - whole_days.count();
    const auto [rise, set] = daylight(date);
    const double hour = phase < half_night ? std::lerp(0.0, rise, phase / half_night)
        : phase < 1.0 - half_night ? std::lerp(rise, set, (phase - half_night) / (1.0 - 2.0 * half_night))
        : std::lerp(set, 24.0, (phase - (1.0 - half_night)) / half_night);
    return {date, hour};
}

struct SimulationSun {
    Vec3 direction;
    float elevation_deg;
    bool is_night;
};

inline SimulationSun simulation_sun(const SimulationDateTime &time, double lat, double lon, int qa_slot = -1) {
    if (qa_slot >= 0 && qa_slot <= 9) return {tod_slot_sun_dir(qa_slot), kTodElDeg[qa_slot], false};
    if (qa_slot == 10) {
        constexpr float azimuth = 315.0f * DEG2RAD_F, elevation = -8.5f * DEG2RAD_F;
        return {Vec3(std::sin(azimuth) * std::cos(elevation), std::sin(elevation),
                     -std::cos(azimuth) * std::cos(elevation)), -8.5f, true};
    }

    const auto orbit = solar_orbit(time);
    const double latitude = lat * DEG2RAD_D;
    const double hour_angle = ((time.utc_hour * 60.0 + orbit.equation_of_time_minutes + 4.0 * lon) / 4.0 - 180.0) * DEG2RAD_D;
    const double east = -std::cos(orbit.declination) * std::sin(hour_angle);
    const double north = std::cos(latitude) * std::sin(orbit.declination) -
                         std::sin(latitude) * std::cos(orbit.declination) * std::cos(hour_angle);
    const double up = std::sin(latitude) * std::sin(orbit.declination) +
                      std::cos(latitude) * std::cos(orbit.declination) * std::cos(hour_angle);
    const double raw_elevation = std::asin(std::clamp(up, -1.0, 1.0)) * RAD2DEG_D;
    const float elevation_deg = static_cast<float>(raw_elevation < 0.0 ? -9.5 * (1.0 - std::exp(raw_elevation / 12.0)) : raw_elevation);
    const double azimuth = std::atan2(east, north);
    const float elevation = elevation_deg * DEG2RAD_F;
    const Vec3 direction(static_cast<float>(std::sin(azimuth)) * std::cos(elevation), std::sin(elevation),
                         -static_cast<float>(std::cos(azimuth)) * std::cos(elevation));
    return {direction, elevation_deg, raw_elevation < 0.0};
}

} // namespace nsim
