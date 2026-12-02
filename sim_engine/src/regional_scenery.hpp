#pragma once

namespace nsim {

// Approximate scenery transition, not an administrative or habitat boundary.
inline constexpr double kBasqueWest = -3.50;
inline constexpr double kBasqueEast = -1.72;
inline constexpr double kBasqueSouth = 42.88;

inline bool in_basque_atlantic_zone(double latitude, double longitude) {
    return latitude >= kBasqueSouth && longitude >= kBasqueWest && longitude <= kBasqueEast;
}

} // namespace nsim
