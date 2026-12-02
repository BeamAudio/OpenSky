#pragma once

#include <algorithm>
#include <cmath>
#include "../../engine/src/flight_model_jsb.hpp"

namespace nsim {

// Controls are sampled once per event poll and held for the resulting JSBSim ticks.
class SimulationClock {
public:
    int consume_ticks(double wall_delta, int scale = 1) {
        if (!std::isfinite(wall_delta)) return 0;
        constexpr double step = nspain::FlightModel::step_sec;
        remainder_ += std::clamp(wall_delta, 0.0, 0.05) * scale;
        const auto ticks = static_cast<int>((remainder_ + 1e-10) / step);
        remainder_ = std::max(0.0, remainder_ - ticks * step);
        return ticks;
    }
    double consume(double wall_delta, int scale = 1) {
        return consume_ticks(wall_delta, scale) * nspain::FlightModel::step_sec;
    }
    void pause() { remainder_ = 0.0; }

private:
    double remainder_ = 0.0;
};

} // namespace nsim
