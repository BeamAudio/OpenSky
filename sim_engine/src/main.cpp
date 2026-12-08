#include "app_cli.hpp"
#include "platform_window.hpp"
#include "sim_app.hpp"

#include <optional>
#include <utility>

int main(int argc, char **argv) {
    nsim::resolve_windows_working_root();
    nsim::AppConfig cfg;
    int exit_code = 0;
    if (!nsim::parse_app_cli(argc, argv, cfg, exit_code)) return exit_code;
    std::optional<std::string> previous_aircraft;
    std::string aircraft_load_error;
    for (;;) {
        std::string next_aircraft;
        {
            nsim::SimApp app;
            exit_code = app.run(cfg, aircraft_load_error);
            next_aircraft = app.next_aircraft();
        }
        if (exit_code != 0 && previous_aircraft) {
            aircraft_load_error = "Could not load " + cfg.req_aircraft + ". Your previous aircraft was restored.";
            cfg.req_aircraft = std::move(*previous_aircraft);
            previous_aircraft.reset();
        } else if (!next_aircraft.empty()) {
            previous_aircraft = std::exchange(cfg.req_aircraft, std::move(next_aircraft));
            aircraft_load_error.clear();
        } else {
            return exit_code;
        }
    }
}
