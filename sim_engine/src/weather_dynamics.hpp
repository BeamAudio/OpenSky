#pragma once

#include "weather_library.hpp"

#include <vector>

namespace nsim {

// Fully analytic synoptic boundary conditions. No pre-baked .nswx state is
// consulted: season, solar phase, latitude, regime and user severity drive a
// deterministic climate estimate that the CPU solver evolves every tick.
WeatherSnapshot make_dynamic_synoptic(int season, float slot, int regime, float severity,
                                      double lat_deg, double alt_m);

// Estimate windward ascent and lee drying from the model's smoothed DEM gradients.
void make_dynamic_climate_field(const std::vector<float> &slope_e, const std::vector<float> &slope_n,
                                const WeatherSnapshot &synoptic, std::vector<float> &out);

} // namespace nsim
