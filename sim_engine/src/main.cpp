#include "app_cli.hpp"
#include "platform_window.hpp"
#include "sim_app.hpp"

int main(int argc, char **argv) {
    nsim::resolve_windows_working_root();
    nsim::AppConfig cfg;
    int exit_code = 0;
    if (!nsim::parse_app_cli(argc, argv, cfg, exit_code)) return exit_code;
    nsim::SimApp app;
    return app.run(cfg);
}
