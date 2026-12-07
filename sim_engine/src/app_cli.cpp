#include "app_cli.hpp"

#include "graphics_settings.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string_view>
#include <vector>

namespace nsim {

namespace {
bool parse_csv_floats(const std::string &s, std::vector<float> &out) {
    out.clear();
    std::stringstream ss(s);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        if (tok.empty()) return false;
        char *end = nullptr;
        float v = std::strtof(tok.c_str(), &end);
        if (end == tok.c_str() || *end != '\0' || !std::isfinite(v)) return false;
        out.push_back(v);
    }
    return !out.empty();
}
} // namespace

bool parse_app_cli(int argc, char **argv, AppConfig &cfg, int &exit_code) {
    exit_code = 0;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--selftest") cfg.selftest_only = true;
        else if (a == "--runtime-check") cfg.runtime_check = true;
        else if (a == "--runtime-check-gpu") cfg.runtime_check = cfg.runtime_check_gpu = true;
        else if (a == "--outlook-check") cfg.runtime_check = cfg.outlook_check = true;
        else if (a == "--bench-only") cfg.bench_only = true;
        else if (a == "--promo-only") cfg.promo_only = true;
        else if (a == "--scenic-stills") cfg.scenic_stills = true;
        else if (a == "--promo-video") cfg.promo_video = true;
        else if (a == "--promo-clip" && i + 1 < argc) cfg.promo_clip = argv[++i];
        else if (a == "--weather-map-timelapse" && i + 1 < argc) cfg.weather_map_timelapse_dir = argv[++i];
        else if (a == "--weather-map-export") {
            const auto positive_int = [](const char *value, int &parsed) {
                const char *end = value + std::strlen(value);
                const auto result = std::from_chars(value, end, parsed);
                return result.ec == std::errc{} && result.ptr == end && parsed > 0;
            };
            if (i + 4 >= argc || !positive_int(argv[i + 2], cfg.weather_map_export_duration) ||
                !positive_int(argv[i + 3], cfg.weather_map_export_interval) ||
                cfg.weather_map_export_duration % cfg.weather_map_export_interval != 0 ||
                cfg.weather_map_export_duration > 252000 ||
                (std::string_view(argv[i + 4]) != "exact" && std::string_view(argv[i + 4]) != "preview")) {
                std::fprintf(stderr, "[WX-EXPORT] Expected directory, duration seconds (up to 14 in-game days / 252000s), sample seconds, exact|preview.\n");
                exit_code = 2;
                return false;
            }
            cfg.weather_map_export_dir = argv[i + 1];
            cfg.accelerated_weather_map_export = std::string_view(argv[i + 4]) == "preview";
            if (cfg.weather_map_export_dir.empty() ||
                (cfg.accelerated_weather_map_export && cfg.weather_map_export_interval % 900 != 0)) {
                std::fprintf(stderr, "[WX-EXPORT] Use a directory and an interval divisible by 900 in preview mode.\n");
                exit_code = 2;
                return false;
            }
            i += 4;
        }
        else if (a == "--weather-map-region-timelapse" && i + 1 < argc) {
            cfg.weather_map_timelapse_dir = argv[++i];
            cfg.regional_weather_timelapse = true;
        }
        else if (a == "--weather-paired-timelapse" && i + 1 < argc) {
            cfg.weather_map_timelapse_dir = argv[++i];
            cfg.paired_weather_timelapse = true;
        }
        else if (a == "--weather-model-video") cfg.weather_model_video = true;
        else if (a == "--weather-video-location" && i + 1 < argc) cfg.weather_video_location = argv[++i];
        else if (a == "--weather-video-seconds" && i + 1 < argc) {
            cfg.weather_video_seconds = std::atoi(argv[++i]);
            if (cfg.weather_video_seconds < 10 || cfg.weather_video_seconds > 120) {
                std::fprintf(stderr, "[WEATHER-VIDEO] --weather-video-seconds expects 10 through 120\n");
                exit_code = 2;
                return false;
            }
        }
        else if (a == "--promo-seconds" && i + 1 < argc) {
            cfg.promo_seconds = std::atoi(argv[++i]);
            if (cfg.promo_seconds < 10 || cfg.promo_seconds > 120) {
                std::fprintf(stderr, "[PROMO] --promo-seconds expects 10 through 120\n");
                exit_code = 2;
                return false;
            }
        }
        else if (a == "--portrait-promo") cfg.portrait_promo = true;
        else if (a == "--lossless-promo-frames") cfg.lossless_promo_frames = true;
        else if (a == "--debug-overlays") cfg.debug_overlays = true;
        else if (a == "--weather-model-debug") cfg.weather_model_debug = true;
        else if (a == "--no-audio") cfg.no_audio = true;
        else if (a == "--uncapped-profile") cfg.uncapped_profile = true;
        else if (a == "--fixed-profile") cfg.fixed_profile = true;
        else if (a == "--profile-windowed") cfg.profile_windowed = true;
        else if (a == "--profile-route" && i + 1 < argc) cfg.profile_route = argv[++i];
        else if (a == "--soak-seconds" && i + 1 < argc) {
            char *end = nullptr;
            const long seconds = std::strtol(argv[++i], &end, 10);
            if (*end != '\0' || seconds < 30 || seconds > 3600) {
                std::fprintf(stderr, "[PROFILE] --soak-seconds expects an integer from 30 to 3600\n");
                exit_code = 2;
                return false;
            }
            cfg.soak_seconds = static_cast<int>(seconds);
        }
        else if (a == "--vsync-profile") cfg.vsync_profile = true;
        else if (a == "--graphics-profile" && i + 1 < argc) {
            const std::string value = argv[++i];
            if (value == "balanced" || value == "igpu" || value == "laptop") cfg.graphics_profile_override = 0;
            else if (value == "high") cfg.graphics_profile_override = 1;
            else if (value == "ultra") cfg.graphics_profile_override = 2;
            else {
                std::fprintf(stderr, "[GRAPHICS] --graphics-profile expects balanced, high, or ultra\n");
                exit_code = 2;
                return false;
            }
        }
        else if (a == "--windshield-fx-quality") {
            const std::string value = i + 1 < argc ? argv[++i] : "";
            if (value == "standard") cfg.windshield_fx_override = 0;
            else if (value == "high") cfg.windshield_fx_override = 1;
            else if (value == "ultra") cfg.windshield_fx_override = kWindshieldFxPresetCount - 1;
            else {
                std::fprintf(stderr, "[GRAPHICS] --windshield-fx-quality expects standard, high, or ultra\n");
                exit_code = 2;
                return false;
            }
        }
        else if ((a == "--profile" || a == "--quick-profile") && i + 1 < argc) {
            cfg.profile_dir = argv[++i];
            cfg.quick_profile = a == "--quick-profile";
        } else if (a == "--ortho-format" && i + 1 < argc) {
            std::string value = argv[++i];
            if (value == "bc7") cfg.ortho_format = OrthoFormat::BC7;
            else if (value == "bc7-fast") cfg.ortho_format = OrthoFormat::BC7Fast;
            else if (value == "rgba8") cfg.ortho_format = OrthoFormat::RGBA8;
            else {
                std::fprintf(stderr, "[PROFILE] --ortho-format expects bc7, bc7-fast, or rgba8\n");
                exit_code = 2;
                return false;
            }
        }
        else if (a == "--cloud-qa") cfg.cloud_qa = true;
        else if (a == "--cloud-stability") { cfg.cloud_qa = true; cfg.cloud_stability_qa = true; }
        else if (a == "--cockpit-qa" && i + 1 < argc) { cfg.cockpit_qa = true; cfg.autotest_dir = argv[++i]; }
        else if (a == "--season-qa" && i + 1 < argc) { cfg.season_qa = true; cfg.autotest_dir = argv[++i]; }
        else if (a == "--only-region") cfg.only_region = true;
        else if (a == "--region" && i + 1 < argc) cfg.req_region = argv[++i];
        else if (a == "--airport" && i + 1 < argc) cfg.req_airport = argv[++i];
        else if (a == "--aircraft" && i + 1 < argc) cfg.req_aircraft = argv[++i];
        else if (a == "--list-aircraft") cfg.list_aircraft = true;
        else if (a == "--season" && i + 1 < argc) cfg.season_arg = argv[++i];
        else if (a == "--weather" && i + 1 < argc) cfg.weather_arg = argv[++i];
        else if (a == "--wx-wind" && i + 1 < argc) {
            std::vector<float> vals;
            if (!parse_csv_floats(argv[++i], vals) || vals.size() != 2) {
                std::fprintf(stderr, "[WEATHER] --wx-wind expects <dir_deg>,<speed_kt>\n");
                exit_code = 2;
                return false;
            }
            cfg.weather_ic.active = true;
            cfg.weather_ic.wind_dir_from_deg = vals[0];
            cfg.weather_ic.wind_speed_mps = vals[1] * 0.514444f;
        } else if (a == "--wx-cloud" && i + 1 < argc) {
            std::vector<float> vals;
            if (!parse_csv_floats(argv[++i], vals) || vals.size() > 3) {
                std::fprintf(stderr, "[WEATHER] --wx-cloud expects <cov01>[,<base_m>[,<thick_m>]]\n");
                exit_code = 2;
                return false;
            }
            cfg.weather_ic.active = true;
            cfg.weather_ic.cloud_cov = vals[0];
            if (vals.size() >= 2) cfg.weather_ic.cloud_base_m = vals[1];
            if (vals.size() >= 3) cfg.weather_ic.cloud_thick_m = vals[2];
        } else if (a == "--wx-rain" && i + 1 < argc) {
            std::vector<float> vals;
            if (!parse_csv_floats(argv[++i], vals) || vals.size() != 1) {
                std::fprintf(stderr, "[WEATHER] --wx-rain expects <mm_hr>\n");
                exit_code = 2;
                return false;
            }
            cfg.weather_ic.active = true;
            cfg.weather_ic.precip_mm_hr = vals[0];
        } else if (a == "--wx-spawn-cell" && i + 1 < argc) {
            std::vector<float> vals;
            if (!parse_csv_floats(argv[++i], vals) || vals.size() < 2 || vals.size() > 4) {
                std::fprintf(stderr, "[WEATHER] --wx-spawn-cell expects <dist_m>,<bearing_deg>[,<radius_m>[,<rain_mm_hr>]]\n");
                exit_code = 2;
                return false;
            }
            const float rad = vals[1] * (3.14159265f / 180.0f);
            WeatherCellSeed cell{};
            cell.offset_east_m = vals[0] * std::sin(rad);
            cell.offset_north_m = vals[0] * std::cos(rad);
            if (vals.size() >= 3) cell.radius_m = vals[2];
            if (vals.size() >= 4) cell.rain_mm_hr = vals[3];
            cfg.weather_ic.active = true;
            cfg.weather_ic.cells.push_back(cell);
        }
        else if (a == "--packs-dir" && i + 1 < argc) { cfg.packs_dir = argv[++i]; cfg.packs_dir_explicit = true; }
        else if (a == "--autotest" && i + 1 < argc) cfg.autotest_dir = argv[++i];
        else if (a == "--topdown"  && i + 1 < argc) cfg.topdown_dir  = argv[++i];
        else if (a == "--world-qa" && i + 1 < argc) cfg.world_qa_png = argv[++i];
        else if (a == "--airport-qa" && i + 1 < argc) cfg.airport_qa_dir = argv[++i];
        else if (a == "--region-flight-test" && i + 1 < argc) cfg.region_test_dir = argv[++i];
        else if (a == "--record-crossing-flight" && i + 1 < argc) cfg.record_crossing_path = argv[++i];
        else if (a == "--replay-flight" && i + 1 < argc) cfg.replay_flight_path = argv[++i];
        else if (a == "--replay-headless") cfg.replay_headless = true;
        else if (a == "--offscreen") cfg.offscreen = true;
        else if (a == "--online-ortho" && i + 1 < argc) {
            cfg.ortho_explicit = true;
            std::string p = argv[++i];
            if (p == "pnoa") cfg.init_online = OnlineOrthoProvider::PNOA;
            else if (p == "off") cfg.init_online = OnlineOrthoProvider::OFF;
            else {
                std::fprintf(stderr, "[OPENSKY] --online-ortho expects pnoa or off\n");
                exit_code = 2;
                return false;
            }
        }
    }

    if (cfg.promo_video || cfg.scenic_stills || !cfg.promo_clip.empty() || cfg.weather_model_video) cfg.promo_only = true;
    if (cfg.promo_only && cfg.autotest_dir.empty()) {
        std::fprintf(stderr, "[PROMO-QA] --promo-only and --promo-video require --autotest <output-directory>\n");
        exit_code = 2;
        return false;
    }
    if (cfg.quick_profile && (!cfg.autotest_dir.empty() || !cfg.topdown_dir.empty() || cfg.selftest_only)) {
        std::fprintf(stderr, "[PROFILE] --quick-profile is a standalone capture mode\n");
        exit_code = 2;
        return false;
    }
    if ((cfg.uncapped_profile && cfg.vsync_profile) || ((cfg.uncapped_profile || cfg.vsync_profile) && !cfg.quick_profile)) {
        std::fprintf(stderr, "[PROFILE] Choose one of --uncapped-profile or --vsync-profile with --quick-profile\n");
        exit_code = 2;
        return false;
    }
    if ((cfg.soak_seconds > 0 || cfg.fixed_profile) && !cfg.quick_profile) {
        std::fprintf(stderr, "[PROFILE] --soak-seconds and --fixed-profile require --quick-profile\n");
        exit_code = 2;
        return false;
    }
    if (!cfg.profile_route.empty() && (!cfg.quick_profile || cfg.soak_seconds > 0)) {
        std::fprintf(stderr, "[PROFILE] --profile-route requires --quick-profile without --soak-seconds\n");
        exit_code = 2;
        return false;
    }
    if (cfg.cloud_stability_qa && (cfg.autotest_dir.empty() || cfg.bench_only || cfg.promo_only || cfg.cockpit_qa)) {
        std::fprintf(stderr, "[CLOUD-QA] --cloud-stability requires --autotest <directory>\n");
        exit_code = 2;
        return false;
    }
    if (cfg.season_arg == "winter") cfg.season_override = 0;
    else if (cfg.season_arg == "spring") cfg.season_override = 1;
    else if (cfg.season_arg == "summer") cfg.season_override = 2;
    else if (cfg.season_arg == "autumn") cfg.season_override = 3;
    else if (cfg.season_arg != "auto") {
        std::fprintf(stderr, "[SEASON] --season expects auto, winter, spring, summer, or autumn\n");
        exit_code = 2;
        return false;
    }

    cfg.interactive_run = cfg.autotest_dir.empty() && cfg.topdown_dir.empty() && !cfg.quick_profile &&
        cfg.airport_qa_dir.empty() && cfg.region_test_dir.empty() && cfg.world_qa_png.empty() && cfg.replay_flight_path.empty() &&
        cfg.record_crossing_path.empty() && cfg.weather_map_timelapse_dir.empty() && cfg.weather_map_export_dir.empty() &&
        !cfg.runtime_check && !cfg.selftest_only;
    if (cfg.interactive_run && (cfg.season_override >= 0 || cfg.weather_arg != "auto" || cfg.weather_ic.active)) {
        std::fprintf(stderr, "[WEATHER] --season, --weather, and --wx-* require a QA capture or replay mode\n");
        exit_code = 2;
        return false;
    }
    cfg.update_check_enabled = cfg.interactive_run && !cfg.promo_only;
    return true;
}

} // namespace nsim
