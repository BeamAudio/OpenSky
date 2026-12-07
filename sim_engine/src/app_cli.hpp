#pragma once

#include "async_streamer.hpp"
#include "pack_reader.hpp"
#include "regional_atmosphere.hpp"

#include <string>

namespace nsim {

struct AppConfig {
    bool selftest_only = false;
    bool runtime_check = false;
    bool runtime_check_gpu = false;
    bool outlook_check = false;
    bool only_region = false;
    bool bench_only = false;
    bool cloud_qa = false;
    bool cloud_stability_qa = false;
    bool cockpit_qa = false;
    bool promo_only = false;
    bool scenic_stills = false;
    bool promo_video = false;
    std::string promo_clip;
    int promo_seconds = 0;
    bool weather_model_video = false;
    std::string weather_map_timelapse_dir;
    std::string weather_map_export_dir;
    int weather_map_export_duration = 0;
    int weather_map_export_interval = 0;
    bool accelerated_weather_map_export = false;
    bool regional_weather_timelapse = false;
    bool paired_weather_timelapse = false;
    bool portrait_promo = false;
    bool lossless_promo_frames = false;
    int weather_video_seconds = 30;
    std::string weather_video_location = "pyrenees";
    bool season_qa = false;
    std::string req_region;
    std::string req_airport;
    std::string req_aircraft;
    bool list_aircraft = false;
    std::string packs_dir = "packs";
    bool packs_dir_explicit = false;
    std::string autotest_dir;
    std::string topdown_dir;
    std::string airport_qa_dir;
    std::string world_qa_png;
    std::string profile_dir;
    std::string region_test_dir;
    std::string record_crossing_path;
    std::string replay_flight_path;
    bool replay_headless = false;
    std::string season_arg = "auto";
    std::string weather_arg = "auto";
    WeatherInitialCondition weather_ic{};
    int season_override = -1;
    bool quick_profile = false;
    std::string profile_route;
    bool fixed_profile = false;
    bool profile_windowed = false;
    int soak_seconds = 0;
    bool uncapped_profile = false;
    bool vsync_profile = false;
    int graphics_profile_override = -1;
    int windshield_fx_override = -1;
    bool debug_overlays = false;
    bool weather_model_debug = false;
    bool no_audio = false;
    bool offscreen = false;
    OrthoFormat ortho_format = OrthoFormat::BC7Fast;
    OnlineOrthoProvider init_online = OnlineOrthoProvider::PNOA;
    bool ortho_explicit = false;
    bool interactive_run = false;
    bool update_check_enabled = false;
};

bool parse_app_cli(int argc, char **argv, AppConfig &cfg, int &exit_code);

} // namespace nsim
