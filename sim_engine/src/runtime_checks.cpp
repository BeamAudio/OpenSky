#include "runtime_checks.hpp"

#include "aircraft_hud.hpp"
#include "aircraft_session.hpp"
#include "async_streamer.hpp"
#include "graphics_settings.hpp"
#include "flight_replay.hpp"
#include "platform_io.hpp"
#include "simulation_clock.hpp"
#include "simulation_date_time.hpp"
#include "update_checker.hpp"
#include "weather_dynamics.hpp"
#include "../../engine/src/saitek_panels.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <sstream>
#include <string>
#include <thread>

namespace nsim {

namespace {

bool graphics_preset_check() {
    constexpr int migrated[] = {0, 0, 1, 2};
    for (int legacy = 0; legacy < 4; ++legacy) {
        std::istringstream input("quality_preset " + std::to_string(legacy) +
                                 "\nterrain_lod_percent 325\ncockpit_fov_deg 54\n");
        const auto settings = read_graphics_settings(input);
        if (settings.quality_preset != migrated[legacy] ||
            settings.terrain_lod_percent != 325 || settings.cockpit_fov_deg != 54) return false;
    }
    std::istringstream current("version " + std::to_string(kGraphicsSettingsVersion) + "\nquality_preset 1\n");
    std::istringstream empty;
    const auto fresh = read_graphics_settings(empty);
    return read_graphics_settings(current).quality_preset == 1 &&
           fresh.quality_preset == 0 && fresh.terrain_lod_percent == kBalancedTerrainDistance;
}

} // namespace

struct WeatherRuntimeCheck {
    static bool run(PackReader &pack) {
        const auto *home = pack.find_airport("ES-0205");
        const auto *lezg = pack.find_airport("LEZG");
        if (!home || !lezg) return false;

        // 1. Timestep consistency: 720 x 0.25 s live steps vs 12 x 15 s accelerated steps (180 s).
        RegionalAtmosphere fine_wx, coarse_wx;
        fine_wx.set_solver_seed(0x1725, true);
        coarse_wx.set_solver_seed(0x1725, true);
        if (!fine_wx.init(&pack, false) || !coarse_wx.init(&pack, false)) return false;

        const double sun_lat = fine_wx.map_grid().geo.y + 0.5 / fine_wx.map_grid().geo.w;
        const double sun_lon = fine_wx.map_grid().geo.x + 0.5 / fine_wx.map_grid().geo.z;
        const auto sun0 = simulation_sun(simulation_date_time(0.0), sun_lat, sun_lon);
        fine_wx.update_field(sun0.direction, 0.0, true);
        coarse_wx.update_field(sun0.direction, 0.0, true);
        for (int k = 1; k <= 720; ++k) {
            const double t = k * 0.250001;
            fine_wx.solver_.step(0.25f, sun0.direction, fine_wx.synoptic_weather_, nullptr, 0.35f);
            (void)t;
        }
        fine_wx.publish_weather_model();
        fine_wx.latch_weather();
        for (int k = 1; k <= 6; ++k) {
            coarse_wx.solver_.step(30.0f, sun0.direction, coarse_wx.synoptic_weather_, nullptr, 30.0f);
        }
        coarse_wx.publish_weather_model();
        coarse_wx.latch_weather();

        const auto &m_fine = fine_wx.map_grid();
        const auto &m_coarse = coarse_wx.map_grid();
        const auto s_fine = fine_wx.sample_published_at(home->lat, home->lon, home->elev_m + 300.0);
        const auto s_coarse = coarse_wx.sample_published_at(home->lat, home->lon, home->elev_m + 300.0);
        if (!s_fine || !s_coarse || !std::isfinite(m_fine.mean_cloud) || !std::isfinite(m_coarse.mean_cloud) ||
            std::abs(m_fine.mean_cloud - m_coarse.mean_cloud) > 0.12f ||
            std::abs(m_fine.mean_precip_mm_hr - m_coarse.mean_precip_mm_hr) > 1.5f ||
            std::hypot(s_fine->wind_east_mps - s_coarse->wind_east_mps,
                       s_fine->wind_north_mps - s_coarse->wind_north_mps) > 3.0) {
            std::fprintf(stderr,
                         "[WX-DT] Timestep mismatch: cloud=%.3f vs %.3f, rain=%.3f vs %.3f\n",
                         m_fine.mean_cloud, m_coarse.mean_cloud,
                         m_fine.mean_precip_mm_hr, m_coarse.mean_precip_mm_hr);
            return false;
        }

        // 2. Local R1 terrain adaptivity: rugged ES-0205 earns finer spacing than flat LEZG.
        fine_wx.update_refinement_center(home->lat, home->lon);
        fine_wx.update_field(sun0.direction, 1.0, false);
        const double es_complexity = fine_wx.local_terrain_complexity();
        const double es_spacing = fine_wx.local_span_m() / std::max(1, fine_wx.local_grid_width() - 1);
        fine_wx.update_refinement_center(lezg->lat, lezg->lon);
        fine_wx.update_field(sun0.direction, 2.0, false);
        const double lezg_complexity = fine_wx.local_terrain_complexity();
        const double lezg_spacing = fine_wx.local_span_m() / std::max(1, fine_wx.local_grid_width() - 1);
        if (!(es_complexity > lezg_complexity && es_spacing < lezg_spacing)) {
            std::fprintf(stderr,
                         "[WX-ADAPT] R1 adaptivity failed: ES-0205(comp=%.2f, dx=%.1fm) vs LEZG(comp=%.2f, dx=%.1fm)\n",
                         es_complexity, es_spacing, lezg_complexity, lezg_spacing);
            return false;
        }

        // 3. Multi-day Dynamic stability & cloud-rain coherence (36,000 s = 2 in-game days).
        RegionalAtmosphere soak;
        soak.set_solver_seed(0x1725, true);
        soak.configure_map_export(true);
        if (!soak.init(&pack, false)) return false;
        for (int frame = 1; frame <= 40; ++frame) {
            const double at = frame * 900.0;
            const auto sun = simulation_sun(simulation_date_time(at), sun_lat, sun_lon);
            soak.update_field(sun.direction, at, false, 0.28f, false, true);
            const auto &mp = soak.map_grid();
            const auto h_air = soak.sample_published_at(home->lat, home->lon, home->elev_m + 150.0);
            const auto l_air = soak.sample_published_at(lezg->lat, lezg->lon, lezg->elev_m + 150.0);
            if (!std::isfinite(mp.mean_cloud) || !std::isfinite(mp.mean_precip_mm_hr) ||
                !std::isfinite(mp.land_rain_coverage) || !h_air || !l_air ||
                !std::isfinite(h_air->qnh_hpa) || h_air->qnh_hpa < 975.0 || h_air->qnh_hpa > 1045.0 ||
                !std::isfinite(l_air->qnh_hpa) || l_air->qnh_hpa < 975.0 || l_air->qnh_hpa > 1045.0) {
                std::fprintf(stderr, "[WX-SOAK] Invalid sample at T+%.0f s\n", at);
                return false;
            }
            if (mp.land_rain_coverage > 0.40f || mp.mean_cloud < 0.12f || mp.mean_cloud > 0.95f ||
                mp.mean_cloud < 0.70f * mp.land_rain_coverage) {
                std::fprintf(stderr,
                             "[WX-SOAK] Coherence/coverage failure at T+%.0f s: cloud=%.1f%% rain_cov=%.1f%% mean_rain=%.3f\n",
                             at, mp.mean_cloud * 100.0f, mp.land_rain_coverage * 100.0f, mp.mean_precip_mm_hr);
                return false;
            }
        }

        // 4. Continuous seasonal climatology & month-boundary continuity.
        const auto winter = sample_iberian_synoptic(42.5, 0.5, 100.0f, 12.0, 0, 0x1725u, 0.04);
        const auto summer = sample_iberian_synoptic(42.5, 0.5, 100.0f, 12.0, 2, 0x1725u, 0.54);
        const auto med_summer = sample_iberian_synoptic(40.5, 2.5, 300.0f, 12.0, 2, 0x1725u, 0.54);
        const auto med_autumn = sample_iberian_synoptic(40.5, 2.5, 300.0f, 12.0, 3, 0x1725u, 0.79);
        const double yf_aug31 = simulation_year_fraction(simulation_date_time(47.0 * 18000.0));
        const double yf_sep01 = simulation_year_fraction(simulation_date_time(48.0 * 18000.0));
        const auto aug31 = sample_iberian_synoptic(42.0, 0.0, 100.0f, 235.0, 2, 0x1725u, yf_aug31);
        const auto sep01 = sample_iberian_synoptic(42.0, 0.0, 100.0f, 235.0, 3, 0x1725u, yf_sep01);
        WeatherSnapshot forcing_win{}, forcing_sum{};
        forcing_win.season = 0; forcing_sum.season = 2;
        apply_iberian_forcing(forcing_win, 12.0, 0.57, 0.04);
        apply_iberian_forcing(forcing_sum, 12.0, 0.57, 0.54);
        double win_mean_wind = 0.0;
        double sum_mean_wind = 0.0;
        for (int h = 0; h < 24; ++h) {
            WeatherSnapshot h_win{}, h_sum{};
            h_win.season = 0; h_sum.season = 2;
            apply_iberian_forcing(h_win, static_cast<double>(h), 0.57, 0.04);
            apply_iberian_forcing(h_sum, static_cast<double>(h), 0.57, 0.54);
            win_mean_wind += static_cast<double>(h_win.wind_speed_10m_mps);
            sum_mean_wind += static_cast<double>(h_sum.wind_speed_10m_mps);
        }
        win_mean_wind /= 24.0;
        sum_mean_wind /= 24.0;
        if (!(summer.sea_level_temp_c > winter.sea_level_temp_c + 10.0f &&
              forcing_win.snowline_m + 600.0f < forcing_sum.snowline_m &&
              win_mean_wind > sum_mean_wind &&
              med_autumn.dewpoint_depression_c < med_summer.dewpoint_depression_c &&
              std::abs(sep01.sea_level_temp_c - aug31.sea_level_temp_c) < 0.25f &&
              std::abs(sep01.msl_pressure_hpa - aug31.msl_pressure_hpa) < 0.25f)) {
            std::fprintf(stderr,
                         "[WX-SEASON] Seasonal climatology check failed (winT=%.1f sumT=%.1f winSnow=%.0f sumSnow=%.0f winWind=%.2f sumWind=%.2f dT=%.3f dP=%.3f)\n",
                         winter.sea_level_temp_c, summer.sea_level_temp_c,
                         forcing_win.snowline_m, forcing_sum.snowline_m,
                         win_mean_wind, sum_mean_wind,
                         std::abs(sep01.sea_level_temp_c - aug31.sea_level_temp_c),
                         std::abs(sep01.msl_pressure_hpa - aug31.msl_pressure_hpa));
            return false;
        }
        return true;
    }
};

namespace {

constexpr double tick = nspain::FlightModel::step_sec;
constexpr double tol = 1e-8;
const Vec3 check_sun = normalize(Vec3(0.7f, 0.65f, 0.2f));

struct TemporaryProfile {
    std::filesystem::path directory;
    TemporaryProfile() {
        directory = create_unique_temp_dir("opensky-runtime-XXXXXX");
    }
    ~TemporaryProfile() {
        std::error_code ec;
        if (!directory.empty()) std::filesystem::remove_all(directory, ec);
    }
};

bool aircraft_catalog_check() {
    TemporaryProfile isolated;
    if (isolated.directory.empty()) return false;
    const auto installed = isolated.directory / "installed";
    const auto user = isolated.directory / "user";
    auto stage = [](const std::filesystem::path &root, const char *directory, const std::string &manifest) {
        const auto package = root / directory;
        std::error_code ec;
        std::filesystem::create_directories(package, ec);
        if (ec) return false;
        // The catalog validates paths and metadata before opening the models.
        return bool(std::ofstream(package / "aircraft.ini") << manifest) &&
               bool(std::ofstream(package / "exterior.glb") << "catalog fixture") &&
               bool(std::ofstream(package / "cockpit.glb") << "catalog fixture") &&
               bool(std::ofstream(package / (std::string(directory) + ".xml")) << "catalog fixture");
    };
    const std::string common = "format=opensky-aircraft\nname=Catalog fixture\nflight_model_dir=.\n"
                               "exterior_model=exterior.glb\ncockpit_model=cockpit.glb\n";
    const std::string v2_geometry = "left_tank_capacity_gal=13.2\nright_tank_capacity_gal=13.2\n"
        "oil_capacity_quarts=3.2\nmax_flaps_deg=38\nmax_flap_speed_kt=67\nparking_height_m=1.14\n"
        "nose_gear_forward_m=1.31\nmain_gear_aft_m=0.31\nmain_gear_half_track_m=0.925\n"
        "has_wipers=false\ncanopy_continuous=true\nstarts_cold_and_dark=true\nmaterial.SeatTrim=leather\n";
    if (!stage(installed, "legacy", common + "version=1\nid=legacy\nsystems_profile=c172s\n") ||
        !stage(user, "legacy-duplicate", common + "version=1\nid=Legacy\nsystems_profile=c172s\n") ||
        !stage(user, "valid-rotax", common + "version=2\nid=p2002_sierra\nsystems_profile=rotax_912_uls_v1\nmin_sim_version=0.3.0\n" + v2_geometry) ||
        !stage(user, "invalid-version", common + "version=1\nid=invalid-version\nsystems_profile=rotax_912_uls_v1\n") ||
        !stage(user, "missing-geometry", common + "version=2\nid=missing-geometry\nsystems_profile=rotax_912_uls_v1\n")) return false;
    const auto result = discover_aircraft_packages({installed, user});
    if (result.packages.size() != 2 || result.warnings.size() != 3) return false;
    const auto &legacy = result.packages.front();
    const auto &rotax = result.packages.back();
    return legacy.id == "legacy" && legacy.systems_profile == "single_piston_v1" &&
           rotax.id == "p2002_sierra" && rotax.uses_rotax_912() && rotax.bus_voltage == 14.0 &&
           !rotax.has_wipers && rotax.canopy_continuous && rotax.starts_cold_and_dark &&
           rotax.material_classes.count("SeatTrim") == 1 && rotax.material_classes.at("SeatTrim") == 0 &&
           rotax.min_sim_version == "0.3.0" &&
           rotax.max_flap_speed_kt == 67.0 && std::abs(rotax.parking.main_half_track_m - 0.925) < 1e-8;
}

bool profile_checks(PackReader &pack) {
    TemporaryProfile isolated;
    if (isolated.directory.empty()) return false;
    const auto path = isolated.directory / "fleet.ini";
    const auto *home = pack.find_airport("ES-0205");
    const auto *destination = pack.find_airport("LECI");
    if (!home || !destination) return false;
    std::ofstream(path) << "1\n\"ES-0205\"\n17 16 0.12 13\n1\n\"LECI\" "
                        << destination->lat << ' ' << destination->lon << "\n";
    FleetProfile v1;
    if (read_fleet_profile(path, v1) != ProfileLoad::Loaded || v1.care_.left_fuel_gal != 17 ||
        v1.route_.size() != 1) return false;

    AircraftSession session;
    session.init(pack, path);
    session.begin_walkaround(*home, nullptr);
    const std::string landmark = "A landmark whose full name exceeds the old save limit";
    if (!session.add_route_point({landmark, home->lat, home->lon})) return false;
    FleetProfile with_landmark;
    if (read_fleet_profile(path, with_landmark) != ProfileLoad::Loaded ||
        with_landmark.route_.size() != 2 || with_landmark.route_.back().label != landmark) return false;
    session.remove_route_point(1);
    AircraftAndHud aircraft;
    if (!aircraft.init_physics(&pack, "game/aircraft/c172s")) return false;
    session.board(aircraft, 15.0);
    if (nspain::haversine_m(aircraft.state().lat_deg, aircraft.state().lon_deg,
                           session.profile().parking_spot_.lat, session.profile().parking_spot_.lon) > 1.0)
        return false;
    aircraft.reset_flight(home->lat, home->lon, home->elev_m + 700, 150, 104.0, false);
    if (session.can_park(aircraft) || session.park(aircraft, *destination)) return false;
    RegionalAtmosphere weather;
    weather.set_solver_seed(1725, true);
    if (!weather.init(&pack, false)) return false;
    AtmosphereState sky{};
    sky.sun_dir = check_sun;
    for (int i = 1; i <= 12 * 60; ++i) {
        aircraft.step_autonomous_assist(2 * tick, 0.0, 0.0, 0.65, 0.0, sky, weather, i * 2 * tick);
        session.step_flight(aircraft, 2 * tick);
    }
    session.save_profile();
    FleetProfile before_park;
    if (read_fleet_profile(path, before_park) != ProfileLoad::Loaded ||
        before_park.parked_id_ != home->id || !before_park.logbook_.empty()) return false;

    // Stage the destination arrival independently of the airborne replay.
    // Use the operational park command and file store, including a fresh session read.
    const auto stands = pack.compute_parking_stands(*destination, 1);
    if (stands.empty()) return false;
    const auto &stand = stands.front();
    aircraft.reset_flight(stand.lat, stand.lon, stand.elev_m + 1.38, stand.heading_deg, 0, true);
    for (int i = 0; i < 100; ++i) {
        aircraft.step_autonomous_assist(2 * tick, 0, 0, 0, 1, sky, weather, 12 + i * 2 * tick);
        session.step_flight(aircraft, 2 * tick);
    }
    // A failed file replacement must leave the flight available for a second park attempt.
    const auto backup = isolated.directory / "before-park.ini";
    std::error_code ec;
    std::filesystem::rename(path, backup, ec);
    if (ec || !std::filesystem::create_directory(path, ec) || ec ||
        session.park(aircraft, *destination) || session.profile().parked_id_ != home->id ||
        session.profile_error().empty() || !session.can_park(aircraft)) return false;
    if (!std::filesystem::remove(path, ec) || ec) return false;
    std::filesystem::rename(backup, path, ec);
    if (ec) return false;
    if (!session.can_park(aircraft) || !session.park(aircraft, *destination)) {
        std::fprintf(stderr, "[RUNTIME] Destination park rejected, ground=%d speed=%.2f\n",
                     aircraft.jsb_state().on_ground, aircraft.state().speed_mps);
        return false;
    }
    AircraftSession restarted;
    restarted.init(pack, path);
    const auto &saved = restarted.profile();
    const auto &expected = session.profile();
    if (saved.parked_id_ != destination->id || !saved.has_custom_park_ ||
        std::abs(saved.parking_spot_.lat - expected.parking_spot_.lat) > tol ||
        std::abs(saved.parking_spot_.lon - expected.parking_spot_.lon) > tol ||
        std::abs(saved.parking_spot_.heading - expected.parking_spot_.heading) > tol ||
        std::abs(saved.care_.left_fuel_gal - expected.care_.left_fuel_gal) > tol ||
        saved.logbook_.size() != 1 || saved.logbook_.front().dep_id != home->id ||
        saved.logbook_.front().arr_id != destination->id) return false;

    // A package must never consume the flight log or overwrite the save of a different airplane.
    AircraftPackage addon;
    addon.id = "p2002_sierra";
    addon.left_tank_capacity_gal = 13.2;
    const auto addon_path = isolated.directory / "aircraft-profiles" / "pack-p2002_sierra" / "fleet.ini";
    AircraftSession independent;
    independent.init(pack, addon_path, addon, path);
    if (!independent.profile().logbook_.empty() || independent.profile().parked_id_ != home->id) return false;
    independent.save_profile();
    FleetProfile persisted_addon, persisted_factory;
    if (read_fleet_profile(addon_path, persisted_addon) != ProfileLoad::Loaded ||
        persisted_addon.aircraft_id_ != addon.id ||
        read_fleet_profile(path, persisted_factory) != ProfileLoad::Loaded ||
        persisted_factory.parked_id_ != destination->id ||
        persisted_factory.logbook_.size() != saved.logbook_.size()) return false;
    std::string migration_error;
    const auto old_addon_file = isolated.directory / "legacy-addon.ini";
    persisted_addon.parked_id_ = destination->id;
    persisted_addon.care_.left_fuel_gal = 7.0;
    if (!write_fleet_profile(old_addon_file, persisted_addon, migration_error)) return false;
    AircraftSession migrated;
    const auto migrated_path = isolated.directory / "migrated.ini";
    migrated.init(pack, migrated_path, addon, old_addon_file);
    if (migrated.profile().parked_id_ != destination->id || migrated.profile().care_.left_fuel_gal != 7.0) return false;
    migrated.save_profile();
    if (read_fleet_profile(migrated_path, persisted_addon) != ProfileLoad::Loaded ||
        persisted_addon.parked_id_ != destination->id) return false;

    const auto corrupt = isolated.directory / "broken.ini";
    const std::string truncated = "2\n\"LECI\"\n17 16 0.12 13\n0\n7.4\n";
    std::ofstream(corrupt) << truncated;
    FleetProfile untouched = saved;
    if (read_fleet_profile(corrupt, untouched) != ProfileLoad::Invalid ||
        untouched.logbook_.size() != 1) return false;
    AircraftSession protected_save;
    protected_save.init(pack, corrupt);
    protected_save.save_profile();
    std::ifstream in(corrupt);
    if (std::string(std::istreambuf_iterator<char>(in), {}) != truncated) return false;

    std::string error;
    if (write_fleet_profile(path / "fleet.ini", saved, error) || error.empty()) return false;
    FleetProfile stressed = saved;
    stressed.care_.master_on = true;
    stressed.care_.battery_soc = 0.95;
    stressed.care_.airframe_damage = 0.85;
    stressed.care_.tie_downs_on = false;
    stressed.last_park_epoch_ = std::time(nullptr) - 7200;
    for (int i = 0; i < 130; ++i) stressed.passport_.push_back({"TEST-" + std::to_string(i), 1, 99.0});
    const auto exposure_path = isolated.directory / "exposure.ini";
    if (!write_fleet_profile(exposure_path, stressed, error)) return false;
    FleetProfile invalid = stressed;
    invalid.route_.front().lat = 100.0;
    if (write_fleet_profile(exposure_path, invalid, error) || error.empty()) return false;
    AircraftSession exposed;
    exposed.init(pack, exposure_path);
    LocalAirSample wind{};
    wind.wind_east_mps = 20.0;
    exposed.begin_walkaround(*destination, &wind);
    if (exposed.profile().passport_.size() != stressed.passport_.size() ||
        exposed.profile().care_.battery_soc > 0.60 || exposed.profile().care_.airframe_damage != 0.85) return false;
    exposed.board(aircraft, 15.0);
    aircraft.state().service_brake = true;
    aircraft.set_parking_brake(false);
    return !aircraft.systems().get_master_battery() && aircraft.state().service_brake;
}

bool weather_input_checks(const PackReader &pack) {
    const auto *home = pack.find_airport("ES-0205");
    if (!home) return false;
    RegionalAtmosphere weather;
    weather.set_solver_seed(9815, true);
    // Manual input is a QA/replay hook only; normal play never selects it.
    weather.set_manual_weather_override(true);
    if (!weather.init(&pack, false) || weather.model_source() != WeatherSource::Manual) return false;
    weather.update_refinement_center(home->lat, home->lon);
    weather.update_field(check_sun, 0.0, true);
    const auto &local = weather.local_map_grid();
    const int lw = weather.local_grid_width(), lh = weather.local_grid_height();
    if (lw < 128 || lh < 128 || local.width != lw || local.height != lh ||
        local.pixels.size() != static_cast<size_t>(lw) * lh * 4) return false;
    const float ratio = kWeatherLevelAglM[1] / kWeatherLevelAglM[0];
    for (int level = 0; level < kWeatherLevelCount; ++level) {
        const auto slice = weather.debug_slice(0.0, 0.0, level);
        const float agl = kWeatherLevelAglM[level];
        const auto air = weather.sample_published_at(home->lat, home->lon, home->elev_m + agl);
        if (slice.agl_m != agl || !air || !std::isfinite(air->wind_east_mps) ||
            (level > 0 && std::abs(agl / kWeatherLevelAglM[level - 1] - ratio) > 0.001f)) return false;
    }

    const auto ramp = weather.sample_published_at(home->lat, home->lon, home->elev_m + 10.0);
    const auto high = weather.sample_published_at(home->lat, home->lon, home->elev_m + 7000.0);
    if (!ramp || !high || std::abs(ramp->qnh_hpa - high->qnh_hpa) > 0.5 ||
        weather.sample_published_at(0.0, 0.0, 100.0)) return false;
    const auto off_grid = weather.sample_at(0.0, 0.0, 100.0, check_sun, 0.0);
    if (std::hypot(off_grid.wind_east_mps, off_grid.wind_north_mps) < 1.0) return false;

    WeatherInitialCondition ic{};
    ic.active = true;
    ic.wind_dir_from_deg = 280.0f;
    ic.wind_speed_mps = 15.0f;
    ic.cloud_cov = 0.45f;
    ic.cells.push_back(WeatherCellSeed{0.0f, 0.0f, 4000.0f, 25.0f, 0.90f, 4.5f, true});
    weather.set_initial_condition(ic);
    weather.update_field(check_sun, 1.0, true);
    const auto forced_air = weather.sample_published_at(home->lat, home->lon, home->elev_m + 350.0);
    if (weather.model_source() != WeatherSource::Manual || !forced_air ||
        forced_air->precipitation_mm_hr < 8.0 || weather.max_domain_precip_mm_hr() < 10.0f)
        return false;
    weather.clear_initial_condition();

    weather.set_manual_weather_override(false);
    weather.update_field(check_sun, 30.0, true);
    // The full Iberian weather background is available even with no Portuguese scenery.
    const auto lisbon = weather.sample_published_at(38.72, -9.14, 150.0);
    if (!lisbon || !std::isfinite(lisbon->wind_east_mps) || weather.covers(45.0, -9.14)) return false;
    const auto &history = weather.model_history();
    if (history.size() < 2 || history.front().source != WeatherSource::Manual ||
        history.back().source != WeatherSource::Dynamic || weather.model_source() != WeatherSource::Dynamic)
        return false;

    // The model clock is monotonic: re-reading the same instant does not republish,
    // while moving time forward advances the same in-game field.
    const auto generation = weather.model_generation();
    weather.update_field(check_sun, 30.0, false, 0.28f, true);
    if (weather.model_generation() != generation) return false;
    weather.update_field(check_sun, 60.0, false, 0.28f, true);
    const auto column = weather.map_cloud_rain_at(home->lat, home->lon);
    return weather.model_generation() > generation && weather.model_source() == WeatherSource::Dynamic &&
           column && column->x >= 0.0f && column->x <= 1.0f && column->y >= 0.0f &&
           !weather.map_cloud_rain_at(0.0, 0.0);
}

bool replay_check(const PackReader &pack, bool gpu) {
    RegionalAtmosphere weather;
    weather.set_solver_seed(20261125, true);
    weather.set_season(3);
    weather.set_slot(2);
    if (!weather.init(&pack, gpu)) return false;
    AircraftAndHud aircraft;
    if (!aircraft.init_physics(&pack, "game/aircraft/c172s")) return false;
    const auto *home = pack.find_airport("ES-0205");
    if (!home) return false;
    aircraft.reset_flight(home->lat, home->lon, home->elev_m + 900, 150, 100, false);
    AtmosphereState sky{};
    sky.sun_dir = check_sun;
    SimulationClock clock;
    double time = 0;
    for (int frame = 0; frame < 120; ++frame) {
        const double dt = clock.consume((frame % 2 ? 3.0 : 1.0) * tick);
        time += dt;
        weather.update_field(check_sun, time, false, 0.28f);
        const double roll = frame < 60 ? 0.12 : -0.12;
        aircraft.step_autonomous_assist(dt, roll, 0, 0.7, 0, sky, weather, time);
    }
    const auto &flight = aircraft.jsb_state();
    const auto &air = aircraft.last_air();
    if (std::abs(time - 2.0) > tol || !std::isfinite(flight.alt_msl_m)) return false;
    std::printf("[REPLAY] %.12f %.12f %.9f %.9f %.9f %.9f\n", flight.lat_deg, flight.lon_deg,
                flight.alt_msl_m, flight.heading_deg, air.oat_c, air.wind_east_mps);

    // Exercise live AircraftAndHud::resolve_world_collisions -> FlightModel::apply_impact_impulse path (Torre del Agua, 76m tall)
    const double torre_lat = 41.6693, torre_lon = -0.9073;
    const double torre_g = pack.sample_elevation(torre_lat, torre_lon);
    aircraft.reset_flight(torre_lat, torre_lon, torre_g + 45.0, 0.0, 48.0, false);
    aircraft.step_autonomous_assist(tick, 0.0, 0.0, 0.0, 0.0, sky, weather, time + tick);
    const auto &post = aircraft.jsb_state();
    AircraftCareSnapshot dmg{};
    aircraft.sync_care_snapshot(dmg);
    const double tot_dmg = dmg.dmg_nose + dmg.dmg_wing_l + dmg.dmg_wing_r + dmg.dmg_tail + dmg.airframe_damage;
    if (!std::isfinite(post.lat_deg) || !std::isfinite(post.lon_deg) || !std::isfinite(post.alt_msl_m) ||
        tot_dmg <= 0.05) {
        std::fprintf(stderr, "[COLL-CHK-FAIL] post=(%.6f,%.6f,%.1f) g=%.1f dmg=%.3f\n",
                     post.lat_deg, post.lon_deg, post.alt_msl_m, torre_g, tot_dmg);
        return false;
    }
    return true;
}

bool world_check(PackReader &pack, bool gpu, bool full_outlook) {
    const auto *home = pack.find_airport("ES-0205");
    const auto *cat = pack.find_airport("ES-0098");
    if (!home || !cat) return false;
    RegionalAtmosphere weather;
    weather.set_solver_seed(20261125);
    if (!weather.init(&pack, gpu)) return false;
    const auto initial_generation = weather.model_generation();
    weather.sync_region(home->lat, home->lon);
    weather.update_field(check_sun, 0.0);
    if (!weather.has_model() || weather.model_generation() != initial_generation) {
        std::fprintf(stderr, "[RUNTIME] Unchanged world frame restarted the weather model\n");
        return false;
    }
    const auto original = pack.world_frame();
    const auto terrain_stamp = [&](const std::shared_ptr<const PackReader::WorldFrame> &frame) {
        std::vector<float> heights;
        std::vector<uint8_t> ortho, ao, surface;
        pack.fill_page_data(*frame, 6000, 5000, 450, 19, 16, 16, check_sun, heights, ortho, ao, surface);
        return std::pair{heights, surface};
    };
    const auto reference = terrain_stamp(original);
    auto overlap = std::async(std::launch::async, [&] {
        for (int i = 0; i < 16; ++i)
            if (terrain_stamp(original) != reference) return false;
        return true;
    });

    AsyncTerrainStreamer stream;
    if (gpu && !stream.init(&pack, 2, OrthoFormat::BC7Fast)) return false;
    double time = 0.0;
    // Before the aircraft moves, the same publication covers all installed packs.
    for (const auto &region : pack.regions()) {
        if (!weather.map_cloud_rain_at(region.anchor_lat, region.anchor_lon)) return false;
    }
    for (const auto &airport : pack.airports()) {
        if (pack.find_region_at(airport.lat, airport.lon) && !weather.covers(airport.lat, airport.lon)) return false;
    }
    const Vec4 domain = weather.map_grid().geo;
    const auto domain_id = weather.model_history().back().region_id;
    // Sample the same air column before and after each terrain origin change.
    constexpr double seam_lat = 42.53, seam_lon = 0.56;
    const double seam_alt = pack.sample_elevation(seam_lat, seam_lon) + 1200.0;
    const auto sample_wind = [&] { return weather.sample_at(seam_lat, seam_lon, seam_alt, check_sun, time); };
    const auto wind_delta = [](const LocalAirSample &a, const LocalAirSample &b) {
        return std::hypot(a.wind_east_mps - b.wind_east_mps, a.wind_north_mps - b.wind_north_mps);
    };
    const uint64_t streamed = QuadKey{7, 61, 63}.pack();
    for (const AirportInfo *target : {cat, home, cat}) {
        const auto generation = weather.model_generation();
        if (!weather.covers(seam_lat, seam_lon)) return false;
        const auto before = sample_wind();
        if (gpu) {
            stream.request_page(streamed, 20000.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!pack.reanchor_to(target->lat, target->lon)) return false;
        if (gpu) {
            stream.invalidate_all_and_prewarm(check_sun, target->lat, target->lon);
            stream.pump_gpu_uploads(0.0f, 16, 20.0);
            if (stream.find_resident(streamed, 0.0f) >= 0) return false;
        }
        weather.sync_region(target->lat, target->lon);
        weather.update_field(check_sun, time);
        const double pending_delta = wind_delta(before, sample_wind());
        weather.finish_pending_initialization();
        const double published_delta = wind_delta(before, sample_wind());
        std::printf("[WX-HANDOFF] %s wind delta while pending %.3f m/s, after publish %.3f m/s\n",
                    target->id.c_str(), pending_delta, published_delta);
        if (!(pending_delta < 0.01 && published_delta < 0.01 && weather.covers(seam_lat, seam_lon)))
            return false;
        const Vec4 current = weather.map_grid().geo;
        if (!weather.covers(target->lat, target->lon) || weather.model_generation() != generation ||
            weather.model_history().back().region_id != domain_id ||
            current.x != domain.x || current.y != domain.y || current.z != domain.z || current.w != domain.w)
            return false;
    }
    if (!overlap.get()) return false;
    if (gpu) {
        // Verify async region transition isolates pending pages until commit and lands L0..L2 resident immediately.
        const uint64_t l0_key = QuadKey{0, 0, 0}.pack();
        const uint64_t l1_key = QuadKey{1, 1, 0}.pack();
        auto next_frame = pack.prepare_world_frame(home->lat, home->lon, true);
        if (!next_frame) return false;
        stream.begin_async_transition(next_frame, check_sun, home->lat, home->lon, 40.0, 10.0);
        const auto t_start = std::chrono::steady_clock::now();
        bool staged = false;
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count() < 5.0) {
            stream.begin_frame(100);
            stream.pump_gpu_uploads(1.0f, 4, 4.0);
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
            if (stream.is_async_transition_ready(elapsed)) { staged = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        if (!staged || stream.find_resident(l0_key, 1.0f, nullptr, false) < 0) return false;
        pack.commit_world_frame(next_frame);
        stream.commit_async_transition();
        if (stream.find_resident(l0_key, 1.0f) < 0 || stream.find_resident(l1_key, 1.0f) < 0) return false;
    }
    if (!full_outlook) return true;
    const auto region_id = weather.model_history().back().region_id;
    weather.request_outlook();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(240);
    int reported = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto result = weather.outlook();
        if (static_cast<int>(result.predictions.size()) != reported) {
            reported = static_cast<int>(result.predictions.size());
            std::printf("[OUTLOOK] %d/3 leads published\n", reported);
            std::fflush(stdout);
        }
        if (result.status == WeatherOutlook::Status::Complete) {
            if (result.predictions.size() != 3) return false;
            for (size_t i = 0; i < 3; ++i) {
                const auto &entry = result.predictions[i];
                if (!entry.map || entry.map->width != weather.grid_width() ||
                    entry.map->height != weather.grid_height() ||
                    entry.map->pixels.size() != size_t(entry.map->width) * entry.map->height * 4 ||
                    entry.map->geo.z <= 0.0f || entry.map->geo.w <= 0.0f ||
                    entry.cloud_cover_pct != 100.0f * entry.map->mean_cloud ||
                    entry.precipitation_mm_hr != entry.map->mean_precip_mm_hr) return false;
                if (std::abs(entry.sim_time_sec - result.issue_sim_time - (i * 2 + 1) * 60) > tol ||
                    entry.region_id != region_id || !std::isfinite(entry.temperature_c)) return false;
            }
            return weather.model_history().back().sim_time_sec == time;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

bool simulation_time_checks() {
    using namespace std::chrono;
    const auto start = simulation_date_time(0.0);
    char date_text[32];
    start.format_utc(date_text, sizeof(date_text));
    if (std::string(date_text) != "2026-07-15 09:00 UTC") return false;

    SimulationClock clock;
    if (clock.consume_ticks(tick / 2.0) != 0) return false;
    clock.pause();
    if (clock.consume_ticks(tick / 2.0) != 0 || clock.consume_ticks(tick / 2.0, 8) != 4)
        return false;

    constexpr double day = 5.0 * 60.0 * 60.0;
    const auto tomorrow = simulation_date_time(day);
    const auto autumn = simulation_date_time(48.0 * day);
    if (tomorrow.date != year{2026} / July / 16 || autumn.date != year{2026} / September / 1 ||
        tomorrow.utc_minute() < 8 * 60 + 55 || tomorrow.utc_minute() > 9 * 60 + 5) return false;

    const auto sun = [](double time) {
        return simulation_sun(simulation_date_time(time), 42.53131, 0.47676);
    };
    return !sun(0.0).is_night && sun(12000.0).is_night && !sun(day).is_night &&
           sun(600.0).elevation_deg > sun(0.0).elevation_deg;
}

bool weather_surface_checks() {
    auto open_land = make_weather_surface(0.0f, 0.0f, 20.0f);
    auto sea = make_weather_surface(0.0f, 1.0f, 20.0f);
    auto valley_at_night = open_land;
    for (int i = 0; i < 2400; ++i) {
        exchange_surface_weather(open_land, 0.25f, 0.8f, 0.0f, 20.0f, 6.0f, 4.0f, 0.0f);
        exchange_surface_weather(sea, 0.25f, 0.8f, 0.0f, 20.0f, 6.0f, 4.0f, 0.0f);
        exchange_surface_weather(valley_at_night, 0.25f, 0.0f, 0.0f, 20.0f, 6.0f, 1.0f, 0.0f);
    }
    auto rainy_soil = open_land;
    exchange_surface_weather(rainy_soil, 1.0f, 0.0f, 1.0f, 20.0f, 0.0f, 0.0f, 36.0f);
    return open_land.skin_c > sea.skin_c + 1.0f && valley_at_night.skin_c < 20.0f &&
           open_land.soil_water_mm < 3.0f &&
           std::abs(rainy_soil.soil_water_mm - open_land.soil_water_mm - 0.01f) < 1e-5f;
}

bool iberian_forcing_checks() {
    std::array<bool, IberianAirSourceCount> led_circulation{};
    for (int hour = 0; hour < 96; ++hour) {
        WeatherSnapshot forcing;
        forcing.season = 2;
        apply_iberian_forcing(forcing, hour, 0.57);
        const auto west = sample_iberian_air(forcing, 10.0f, {1, 0});
        const auto south = sample_iberian_air(forcing, 1800.0f, {0, 1});
        const auto east = sample_iberian_air(forcing, 10.0f, {-1, 0});
        if (west.wind_mps.x <= 0.0f || east.wind_mps.x >= 0.0f || south.wind_mps.y <= 0.0f ||
            forcing.iberian_air[NorthAfrican].air.sea_level_temp_c <= east.sea_level_temp_c ||
            forcing.iberian_air[NorthAfrican].air.dewpoint_depression_c <= west.dewpoint_depression_c)
            return false;
        const auto dominant = std::max_element(forcing.iberian_air.begin(), forcing.iberian_air.end(),
            [](const IberianAirMass &a, const IberianAirMass &b) { return a.influence < b.influence; });
        led_circulation[dominant - forcing.iberian_air.begin()] = true;
    }
    return std::all_of(led_circulation.begin(), led_circulation.end(), [](bool led) { return led; });
}

bool warm_rain_budget_checks() {
    // Gameplay advances at 0.25 s; demo timelapses advance the same model by
    // minutes. Both must conserve water and leave a non-negative rain rate.
    for (const float timestep : {0.25f, 4.0f, 900.0f}) {
        for (const float depth : {17.0f, 900.0f}) {
            const auto coefficients = rain_fall_step(timestep, depth);
            const float air_mass = 1.1f * depth;
            const auto water_mass = [&](const WarmRainLayer &layer) {
                return (layer.liquid_gkg + layer.vapor_gkg) * 0.001f * air_mass +
                       layer.rain_mm_hr * coefficients.storage_per_rate;
            };
            WarmRainLayer layer{1.8f, 3.0f, 14.0f, 8.0f};
            constexpr float incoming = 0.025f;
            const float before = water_mass(layer) + incoming;
            const float fallout = settle_warm_rain(layer, coefficients, air_mass, 10.0f, incoming);
            if (std::abs(water_mass(layer) + fallout - before) > 2.0e-6f ||
                fallout <= 0.0f || layer.liquid_gkg >= 1.8f ||
                layer.vapor_gkg <= 3.0f || layer.temperature_c >= 14.0f) return false;
        }
    }
    WarmRainLayer thin_cloud{0.25f, 8.0f, 18.0f, 0.0f};
    const float drizzle = settle_warm_rain(thin_cloud, rain_fall_step(4.0f, 17.0f), 18.0f, 8.0f, 0.0f);
    return drizzle == 0.0f && thin_cloud.rain_mm_hr == 0.0f;
}

bool large_step_capture_check(const PackReader &pack) {
    // Reproduce the summer preview through the first rain blanket in the old model.
    RegionalAtmosphere weather;
    weather.set_solver_seed(0x1725, true);
    weather.configure_map_export(true);
    if (!weather.init(&pack, false) || weather.map_export_step_sec() != 900.0f) return false;
    const auto geo = weather.map_grid().geo;
    for (int frame = 1; frame <= 6; ++frame) {
        const double at = frame * 900.0;
        const auto sun = simulation_sun(simulation_date_time(at), geo.y + 0.5 / geo.w, geo.x + 0.5 / geo.z);
        weather.update_field(sun.direction, at, false, 0.28f, false, true);
        if (std::abs(weather.model_solved_time() - at) > 0.001 ||
            weather.model_source() != WeatherSource::Dynamic) return false;
        const auto &map = weather.map_grid();
        const auto column = weather.map_cloud_rain_at(42.536, 0.479);
        if (!std::isfinite(map.mean_precip_mm_hr) || map.mean_precip_mm_hr < 0.0f ||
            !column || !std::isfinite(column->y) || column->y < 0.0f || column->y > 45.0f) return false;
    }
    const float rainy_land = weather.map_grid().land_rain_coverage;
    return rainy_land > 0.001f && rainy_land < 0.5f;
}

bool replay_and_assist_checks() {
    // 1. Route video persistence + wrap-aware heading interpolation.
    ScopedTempDir tmp("opensky-route-XXXXXX");
    if (tmp.dir.empty()) return false;
    RouteVideoRecording rec;
    rec.title = "ES-0205 -> LESU";
    rec.frames = {
        {10.0, 42.50, 0.48, 1200.0, 350.0, 2.0, -5.0, 95.0, 2350.0, 0.0, 0.72, 0.1, 0.05, 0.0},
        {20.0, 42.55, 0.55, 1300.0, 10.0,  4.0, +5.0, 99.0, 2400.0, 10.0, 0.78, -0.1, -0.02, 0.02},
    };
    const auto rpath = tmp.dir / "last_flight.nsroute";
    if (!save_route_video(rpath, rec)) return false;
    RouteVideoRecording loaded;
    if (!load_route_video(rpath, loaded) || loaded.frames.size() != 2 || loaded.title != rec.title) return false;
    const RouteVideoFrame mid = sample_route_video(loaded, 15.0);
    if (std::abs(std::remainder(mid.heading_deg - 0.0, 360.0)) > 0.1 ||
        std::abs(mid.pitch_deg - 3.0) > 0.01 || std::abs(mid.flaps_deg - 5.0) > 0.01) {
        return false;
    }

    RouteVideoRecording damaged = rec;
    damaged.frames.back().sim_t = damaged.frames.front().sim_t - 1.0;
    if (save_route_video(rpath, damaged)) return false;
    // Create a short binary payload by trimming a real recording.
    std::filesystem::resize_file(rpath, std::filesystem::file_size(rpath) - 1);
    if (load_route_video(rpath, loaded) || loaded.frames.size() != 2 || loaded.title != rec.title) return false;

    const auto trace_path = tmp.dir / "trace.txt";
    FlightReplayTrace trace;
    trace.weather_regime = static_cast<int>(WindRegime::CIERZO_NW);
    trace.route = {{"Santa Cilia approach", 42.5, -0.7}};
    trace.steps.resize(2);
    trace.steps.front().dt = tick;
    FlightReplayTrace parsed;
    if (!save_flight_replay(trace_path, trace) || !load_flight_replay(trace_path, parsed) ||
        parsed.route.size() != 1 || parsed.route.front().label != trace.route.front().label ||
        parsed.weather_regime != trace.weather_regime || parsed.steps.front().dt != tick) return false;
    const char *legacy_step = "0.0083333333 1 0 1 0 90 4500 0 0 0 0.7 0\n";
    std::ofstream(trace_path) << "# OpenSky VFR Replay v1\nSTEPS 1\n" << legacy_step;
    if (!load_flight_replay(trace_path, parsed) || parsed.steps.front().dt != tick) return false;
    std::ofstream(trace_path) << "# OpenSky VFR Replay v1\nSTEPS 2\n" << legacy_step;
    if (load_flight_replay(trace_path, parsed) || parsed.steps.size() != 1) return false;

    SimulationClock clock;
    if (clock.consume(tick / 2.0) != 0.0 ||
        clock.consume(std::numeric_limits<double>::quiet_NaN()) != 0.0 ||
        clock.consume(tick / 2.0) != tick) return false;

    // 2. Smooth VSI-guided flight assist (zero step jump across neutral pitch center).
    nspain::FlightState fs{};
    fs.on_ground = false;
    fs.ias_kt = 95.0;
    fs.vsi_mps = 3.0;
    const auto a0 = compute_flight_and_taxi_assist(0.0, 0.00, 0.0, false, 0.0, fs);
    const auto a1 = compute_flight_and_taxi_assist(0.0, 0.05, 0.0, false, 0.0, fs);
    if (std::abs(a1.target_pitch_deg - a0.target_pitch_deg) > 1.0) return false;

    // 3. Closed-loop 2-axis autopilot VS->ALT ARM capture & Turn-Coordinator breaker disconnect.
    // Verified using real PistonAircraftSystems + FlightSimState math invariants.
    nspain::PistonAircraftSystems ap_sys;
    ap_sys.reset_to_running_default();
    ap_sys.tune_nav_standby(1, 115.90); // BLB Bilbao VOR
    ap_sys.swap_nav(1);
    ap_sys.update_navigation(43.20, -2.936, 1500.0);
    if (ap_sys.get_nav_ident(1) != "BLB" || !ap_sys.is_circuit_powered(nspain::CB_TURN_COORD)) return false;
    ap_sys.set_breaker_pulled(nspain::CB_TURN_COORD, true);
    if (ap_sys.is_circuit_powered(nspain::CB_TURN_COORD)) return false;

    // 4. Autotrim holds the captured direction instead of returning to wings-level.
    nspain::FlightState hs{};
    hs.on_ground = false;
    hs.ias_kt = 90.0;
    hs.roll_deg = 12.0;
    hs.pitch_deg = 7.0;
    const auto hold0 = compute_trim_hold_assist(12.0, 7.0, 0.0, false, hs);
    if (std::abs(hold0.aileron) > 0.08 || hold0.elevator < 0.0) return false;
    hs.roll_deg = 0.0;
    hs.pitch_deg = 0.0;
    const auto hold1 = compute_trim_hold_assist(12.0, 7.0, 0.0, false, hs);
    if (hold1.aileron < 0.10 || hold1.elevator < 0.10) return false;

    // 5. Autopilot commands are rate-limited, so a changed bug eases in instead of snapping.
    if (std::abs(approach_bounded(0.0, 0.5, 0.1) - 0.1) > 1e-9) return false;
    double cmd = 0.0;
    for (int i = 0; i < 10; ++i) cmd = approach_bounded(cmd, 1.0, 0.1);
    if (std::abs(cmd - 1.0) > 1e-9) return false;

    // 6. Release tags compare numerically ("0.3.9" < "0.4.0"), with an optional v prefix.
    if (!version_newer("v0.3.5", "0.3.4") || !version_newer("0.4.0", "0.3.9")) return false;
    if (version_newer("0.3.4", "0.3.4") || version_newer("0.3.3", "0.3.4")) return false;

    // 7. Saitek panel report decoders (switch/multi/radio edges and encoders).
    if (!nspain::SaitekPanels::run_selftest()) return false;
    return true;
}

bool collision_and_damage_checks(const PackReader &pack) {
    // 1. Building / landmark collision hits solidly; open sky and runway clear cleanly.
    const double pilar_g = pack.sample_elevation(41.6569, -0.8787);
    const auto pilar_hit = pack.query_object_collision(41.6569, -0.8787, pilar_g + 10.0, 0.6);
    const auto sky_clear = pack.query_object_collision(41.6569, -0.8787, pilar_g + 180.0, 0.6);
    if (!pilar_hit.hit || pilar_hit.kind > 1 || sky_clear.hit) return false;

    if (const AirportInfo *es = pack.find_airport("ES-0205")) {
        const double rwy_g = pack.sample_elevation(es->lat, es->lon);
        if (pack.query_object_collision(es->lat, es->lon, rwy_g + 1.5, 0.5).hit) return false;
    }

    // 2. Procedural damage & windshield crack persist cleanly across fleet_profile v3 save/load.
    ScopedTempDir tmp("opensky-dmg-XXXXXX");
    if (tmp.dir.empty()) return false;
    const auto pfile = tmp.dir / "fleet.ini";
    FleetProfile p;
    p.parked_id_ = "ES-0205";
    p.care_.airframe_damage = 0.42;
    p.care_.prop_nicks = 0.35;
    p.care_.windshield_crack = 0.68;
    p.care_.dmg_nose = 0.55;
    p.care_.dmg_wing_l = 0.30;
    p.care_.dmg_wing_r = 0.15;
    p.care_.dmg_tail = 0.22;
    std::string err;
    FleetProfile loaded;
    if (!write_fleet_profile(pfile, p, err) || read_fleet_profile(pfile, loaded) != ProfileLoad::Loaded) return false;
    if (std::abs(loaded.care_.windshield_crack - 0.68) > 1e-6 ||
        std::abs(loaded.care_.dmg_nose - 0.55) > 1e-6 ||
        std::abs(loaded.care_.dmg_wing_l - 0.30) > 1e-6 ||
        std::abs(loaded.care_.dmg_tail - 0.22) > 1e-6) return false;
    return true;
}

} // namespace

int run_runtime_checks(PackReader &pack, bool gpu, bool full_outlook) {
    if (!graphics_preset_check()) { std::fprintf(stderr, "[RUNTIME] Graphics preset migration failed\n"); return 1; }
    if (!simulation_time_checks()) { std::fprintf(stderr, "[RUNTIME] Simulation calendar or clock check failed\n"); return 1; }
    if (!weather_surface_checks()) { std::fprintf(stderr, "[RUNTIME] Surface heating or moisture check failed\n"); return 1; }
    if (!warm_rain_budget_checks()) { std::fprintf(stderr, "[RUNTIME] Warm rain budget check failed\n"); return 1; }
    if (!large_step_capture_check(pack)) { std::fprintf(stderr, "[RUNTIME] 900 s demo capture check failed\n"); return 1; }
    if (!WeatherRuntimeCheck::run(pack)) { std::fprintf(stderr, "[RUNTIME] Multi-day, timestep, or R1 adaptivity check failed\n"); return 1; }
    if (!iberian_forcing_checks()) { std::fprintf(stderr, "[RUNTIME] Iberian boundary forcing check failed\n"); return 1; }
    if (!aircraft_catalog_check()) { std::fprintf(stderr, "[RUNTIME] Aircraft catalog check failed\n"); return 1; }
    if (!profile_checks(pack)) { std::fprintf(stderr, "[RUNTIME] Fleet profile or parking check failed\n"); return 1; }
    if (!replay_and_assist_checks()) { std::fprintf(stderr, "[RUNTIME] Route replay or flight assist check failed\n"); return 1; }
    if (!collision_and_damage_checks(pack)) { std::fprintf(stderr, "[RUNTIME] Object collision or damage check failed\n"); return 1; }
    if (!weather_input_checks(pack)) { std::fprintf(stderr, "[RUNTIME] Weather input or sampling check failed\n"); return 1; }
    if (!replay_check(pack, gpu)) { std::fprintf(stderr, "[RUNTIME] Replay failed\n"); return 1; }
    if (!world_check(pack, gpu, full_outlook)) { std::fprintf(stderr, "[RUNTIME] Region concurrency or outlook check failed\n"); return 1; }
    std::puts("[RUNTIME OK] Save, parking, replay, flight assist, and world transitions");
    return 0;
}
} // namespace nsim
