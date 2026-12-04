#include "aircraft_hud.hpp"
#include "aircraft_package.hpp"
#include "app_paths.hpp"
#include "airfield_vegetation.hpp"
#include "async_streamer.hpp"
#include "audio_engine.hpp"
#include "cdlod_terrain.hpp"
#include "gl_loader.hpp"
#include "game_frontend.hpp"
#include "flight_frame_budget.hpp"
#include "flight_profiler.hpp"
#include "flight_replay.hpp"
#include "fleet_profile.hpp"
#include "living_traffic.hpp"
#include "pack_reader.hpp"
#include "platform_io.hpp"
#include "platform_window.hpp"
#include "regional_atmosphere.hpp"
#include "regional_scenery.hpp"
#include "runtime_checks.hpp"
#include "simulation_clock.hpp"
#include "simulation_date_time.hpp"
#include "update_checker.hpp"
#include "volumetric_clouds.hpp"
#include "world_objects.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cctype>
#include <chrono>
#include <thread>
#include <unordered_set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

using namespace nsim;

namespace {

template <typename CaptureSample>
int export_weather_map(const PackReader &pack, const AirportInfo &airport, RegionalAtmosphere &weather,
                       const std::filesystem::path &output, int duration, int interval, int season, float intensity,
                       WeatherSource source, CaptureSample capture_sample) {
    std::error_code error;
    std::filesystem::create_directories(output, error);
    if (error || !std::filesystem::is_empty(output, error)) {
        std::fprintf(stderr, "[WX-EXPORT] Use an empty output directory: %s\n", output.string().c_str());
        return 1;
    }
    if (!weather.has_model()) return 1;
    const double step = weather.map_export_step_sec();
    const auto &grid = weather.map_grid();
    const double sun_lat = grid.geo.y + 0.5 / grid.geo.w, sun_lon = grid.geo.x + 0.5 / grid.geo.z;
    std::ofstream metadata(output / "grid.tsv"), regions(output / "regions.tsv"), airports(output / "airports.tsv");
    std::ofstream samples(output / "samples.csv"), pixels(output / "map.f16", std::ios::binary);
    if (!metadata || !regions || !airports || !samples || !pixels) return 1;
    metadata << "width\theight\twest\tsouth\teast\tnorth\tstep\tlatitude\tlongitude\tairport\n" << std::setprecision(12)
             << grid.width << '\t' << grid.height << '\t' << grid.geo.x << '\t' << grid.geo.y << '\t'
             << grid.geo.x + 1.0 / grid.geo.z << '\t' << grid.geo.y + 1.0 / grid.geo.w << '\t'
             << step << '\t' << airport.lat << '\t' << airport.lon << '\t' << airport.id << '\n';
    regions << "id\twest\tsouth\teast\tnorth\trelief\n" << std::setprecision(12);
    for (const auto &region : pack.regions()) {
        auto relief = std::filesystem::absolute(region.pack_path);
        relief.replace_extension(".relief.png");
        regions << region.region_id << '\t' << region.hdr.lon_min << '\t' << region.hdr.lat_min << '\t'
                << region.hdr.lon_max << '\t' << region.hdr.lat_max << '\t' << relief.generic_string() << '\n';
    }
    airports << "id\tlatitude\tlongitude\n" << std::setprecision(12);
    for (const auto &marker : pack.airports())
        airports << marker.id << '\t' << marker.lat << '\t' << marker.lon << '\n';
    metadata.close();
    regions.close();
    airports.close();
    if (!metadata || !regions || !airports) return 1;
    samples << "frame,simulation_seconds,solved_seconds,generation,utc,source,cloud_percent,mean_rain_mm_h,"
               "atlantic_influence,north_african_influence,mediterranean_influence,"
               "background_wind_from_deg,background_wind_mps,background_oat_sl_c,background_dewpoint_sl_c,land_rain_1mmh_percent\n";
    const int count = duration / interval + 1;
    const int sample_steps = static_cast<int>(interval / step);
    for (int frame = 0; frame < count; ++frame) {
        const double time = double(frame) * interval;
        if (frame > 0) {
            for (int tick = 1; tick <= sample_steps; ++tick) {
                const double at = time - interval + tick * step;
                const auto sun = simulation_sun(simulation_date_time(at, season), sun_lat, sun_lon);
                weather.update_field(sun.direction, at, false, intensity, false, tick == sample_steps);
            }
        }
        const auto &map = weather.map_grid();
        if (std::abs(weather.model_solved_time() - time) > 0.001 || weather.model_source() != source ||
            map.pixels.size() != static_cast<size_t>(map.width) * map.height * 4) {
            std::fprintf(stderr, "[WX-EXPORT] Missing %s publication at T+%.0f s\n", weather_source_label(source), time);
            return 1;
        }
        pixels.write(reinterpret_cast<const char *>(map.pixels.data()), map.pixels.size() * sizeof(uint16_t));
        char utc[40];
        simulation_date_time(time, season).format_utc(utc, sizeof(utc));
        const auto &forcing = weather.model_forcing();
        samples << frame << ',' << time << ',' << weather.model_solved_time() << ',' << weather.model_generation() << ','
                << utc << ',' << weather_source_label(weather.model_source()) << ',' << map.mean_cloud * 100.0f << ','
                << map.mean_precip_mm_hr << ',' << forcing.iberian_air[Atlantic].influence << ','
                << forcing.iberian_air[NorthAfrican].influence << ',' << forcing.iberian_air[Mediterranean].influence << ','
                << forcing.wind_dir_from_deg << ',' << forcing.wind_speed_10m_mps << ',' << forcing.oat_sl_c << ','
                << forcing.dewpoint_sl_c << ',' << map.land_rain_coverage * 100.0f << '\n';
        pixels.flush();
        samples.flush();
        if (!pixels || !samples || !capture_sample(frame, time, sun_lat, sun_lon)) return 1;
        if (frame % 25 == 0 || frame == count - 1) {
            std::printf("[WX-EXPORT] %d/%d | T+%.0f s | %.1f%% cloud | %.3f mm/h mean rain\n",
                        frame + 1, count, time, map.mean_cloud * 100.0f, map.mean_precip_mm_hr);
            std::fflush(stdout);
        }
    }
    return 0;
}

// Self-check unit test for our pure-C++ PackReader, PMRF building count & velocity-predictive CDLOD math
int run_selftest(const PackReader &pack) {
    double ez = pack.sample_elevation(41.6662, -1.0416);
    double eh = pack.sample_elevation(42.0810, -0.3234);
    double ec = pack.sample_elevation(42.5210,  0.4830);
    if (!(ez > 220.0 && ez < 300.0)) { std::fprintf(stderr, "[FAIL] LEZG elev=%.1f\n", ez); return 1; }
    if (!(eh > 500.0 && eh < 580.0)) { std::fprintf(stderr, "[FAIL] LEHC elev=%.1f\n", eh); return 1; }
    if (!(ec > 880.0 && ec < 935.0)) { std::fprintf(stderr, "[FAIL] ES-0205 elev=%.1f\n", ec); return 1; }
    const int zoom_checks[][2] = {{100, 20}, {200, 20}, {201, 19}, {500, 19}, {501, 18},
                                  {2000, 18}, {4000, 17}, {8000, 16}, {12000, 15},
                                  {28000, 14}, {28001, 13}, {48000, 13}, {48001, 13}, {90000, 13}, {90001, 0}};
    for (const auto &zc : zoom_checks) {
        if (online_zoom_for_distance_m(static_cast<double>(zc[0])) != zc[1]) {
            std::fprintf(stderr, "[FAIL] online zoom at %dm = %d (expected %d)\n",
                         zc[0], online_zoom_for_distance_m(static_cast<double>(zc[0])), zc[1]);
            return 1;
        }
    }
    if (pack.buildings().size() < 95000) { std::fprintf(stderr, "[FAIL] bldgs=%zu\n", pack.buildings().size()); return 1; }
    if (pack.roads().size() < 40000) { std::fprintf(stderr, "[FAIL] roads=%zu\n", pack.roads().size()); return 1; }
    std::vector<uint32_t> zgz_roads;
    pack.query_roads_in_box(41.64, 41.67, -0.90, -0.86, zgz_roads);
    if (zgz_roads.size() < 400) { std::fprintf(stderr, "[FAIL] zaragoza road query=%zu\n", zgz_roads.size()); return 1; }
    if (pack.is_near_building(42.3175, 0.2037, 4.0) || pack.is_near_road(42.3175, 0.2037, 8.0)) {
        std::fprintf(stderr, "[FAIL] unexpected building/road in Mediano water\n"); return 1;
    }
    // Verify fast O(1) cell occupancy mask catches Zaragoza buildings/roads and leaves Mediano water empty
    uint8_t occ_chk[32 * 32];
    double ze_m = (-0.880 - pack.anchor_lon()) * pack.anchor_m_lon();
    double zn_m = (41.652 - pack.anchor_lat()) * pack.anchor_m_lat();
    pack.fill_cell_occupancy(ze_m - 250.0, zn_m - 250.0, 500.0, 32, occ_chk);
    int z_occ = 0;
    for (uint8_t v : occ_chk) if (v) z_occ++;
    if (z_occ < 200) { std::fprintf(stderr, "[FAIL] Zaragoza cell occupancy too sparse=%d\n", z_occ); return 1; }
    // Verify map-wide pre-baked populated-zone static pack ("NSCT" v3) + sparse shadow pack ("NSSH" v2) + 10-TOD RT Night GI!
    {
        std::ifstream cf("packs/es_aragon_cities.nscity", std::ios::binary);
        char magic[4]{}; uint32_t ver = 0, btot = 0, ch = 0;
        cf.read(magic, 4); cf.read(reinterpret_cast<char *>(&ver), 4);
        cf.read(reinterpret_cast<char *>(&btot), 4); cf.read(reinterpret_cast<char *>(&ch), 4);
        if (!cf || std::memcmp(magic, "NSCT", 4) != 0 || ver != 3 || btot < 80000 || ch < 5000) {
            std::fprintf(stderr, "[FAIL] es_aragon_cities.nscity v3 check failed (ver=%u btot=%u chunks=%u)\n", ver, btot, ch);
            return 1;
        }
        if (pack.city_shadow_tile_count() < 5000) {
            std::fprintf(stderr, "[FAIL] es_aragon_city_sh.nsshd v2 tiles=%d\n", pack.city_shadow_tile_count());
            return 1;
        }
        // Verify 10-TOD + Sky AO + 4-bit RT Night Light bitpack round-trip & phase mapping across ALL 10 slots!
        float tv[10];
        for (int k = 0; k < 10; k++) {
            tv[k] = static_cast<float>(k % 4) / 3.0f;
            float p10 = sun_dir_to_phase10(tod_slot_sun_dir(k));
            if (std::abs(p10 - static_cast<float>(k)) > 0.02f) {
                std::fprintf(stderr, "[FAIL] sun_dir_to_phase10 slot %d -> %.3f\n", k, p10);
                return 1;
            }
        }
        uint32_t pk = pack_tod10_u32(tv, 180.0f / 255.0f, 11.0f / 15.0f);
        for (int k = 0; k < 10; k++) {
            if (std::abs(unpack_tod10_vis(pk, static_cast<float>(k)) - tv[k]) > 0.02f) {
                std::fprintf(stderr, "[FAIL] tod10 unpack slot %d failed\n", k);
                return 1;
            }
        }
        if (std::abs(unpack_tod10_ao(pk) - 180.0f / 255.0f) > 0.01f || std::abs(unpack_tod10_night(pk) - 11.0f / 15.0f) > 0.01f) {
            std::fprintf(stderr, "[FAIL] tod10 ao/night unpack failed\n");
            return 1;
        }
        // Verify Zaragozan street receives nonzero RT night light & Pyrenees corridor has real mountain shadow variance!
        uint32_t z_gi = pack.sample_baked_gi_u32_en(ze_m, zn_m);
        if (unpack_tod10_ao(z_gi) >= 0.99f) {
            std::fprintf(stderr, "[FAIL] Zaragoza baked Sky AO expected canyon occlusion (<0.99), got %.3f\n", unpack_tod10_ao(z_gi));
            return 1;
        }
        int sh_dark = 0;
        for (uint32_t w : pack.corridor_gi_u32()) if (unpack_tod10_vis(w, 0.0f) < 0.7f) sh_dark++;
        if (sh_dark < 5000) {
            std::fprintf(stderr, "[FAIL] Corridor 50km Dawn shadow pixels too low=%d\n", sh_dark);
            return 1;
        }
        if (!std::filesystem::exists("game/assets/pbr/hud_font.png")) {
            std::fprintf(stderr, "[FAIL] Missing HiDPI HUD font atlas game/assets/pbr/hud_font.png\n");
            return 1;
        }
    }
    const AirportInfo *leci = pack.find_airport("LECI");
    if (!leci || std::abs(leci->rwy_lon_b - leci->rwy_lon_a) <= std::abs(leci->rwy_lat_b - leci->rwy_lat_a)) {
        std::fprintf(stderr, "[FAIL] LECI runway orientation parse check failed\n");
        return 1;
    }
    const AirportInfo *es0205 = pack.find_airport("ES-0205");
    if (!es0205 || es0205->surface != "grass") {
        std::fprintf(stderr, "[FAIL] ES-0205 expected grass surface, got %s\n", es0205 ? es0205->surface.c_str() : "missing");
        return 1;
    }
    if (leci->fences.empty() || leci->ground_features.empty()) {
        std::fprintf(stderr, "[FAIL] LECI expected OSM fences and ground_features\n");
        return 1;
    }

    // Verify QuadKey pack/unpack round-trip & parent relationship
    QuadKey k{7, 83, 41};
    QuadKey ku = QuadKey::unpack(k.pack());
    if (ku.lod != 7 || ku.qx != 83 || ku.qy != 41 || ku.parent().lod != 6 || ku.parent().qx != 41 || ku.parent().qy != 20) {
        std::fprintf(stderr, "[FAIL] QuadKey pack/parent check failed\n");
        return 1;
    }
    // Verify unified trackpad+keyboard Flight & Taxi Assist (wings-level, VSI hold, stall guard, taxi heading-hold & diff brake)
    {
        nspain::FlightState air{};
        air.on_ground = false; air.ias_kt = 95.0; air.roll_deg = 18.0; air.pitch_deg = 2.0; air.vsi_mps = 3.0;
        auto lvl = compute_flight_and_taxi_assist(0.0, 0.0, 0.0, false, 160.0, air);
        if (!(lvl.aileron < -0.25 && std::abs(lvl.target_bank_deg) < 0.01 && lvl.target_pitch_deg < 0.0)) {
            std::fprintf(stderr, "[FAIL] flight assist wings/VSI hold failed (ail=%.3f tgt_p=%.1f)\n", lvl.aileron, lvl.target_pitch_deg);
            return 1;
        }
        air.roll_deg = 0.0; air.vsi_mps = 0.0;
        auto turn = compute_flight_and_taxi_assist(0.65, 0.0, 0.0, false, 160.0, air);
        if (!(turn.target_bank_deg > 12.0 && turn.aileron > 0.20 && turn.rudder > 0.05)) {
            std::fprintf(stderr, "[FAIL] flight assist turn/coordination failed (bank=%.1f ail=%.3f rud=%.3f)\n",
                         turn.target_bank_deg, turn.aileron, turn.rudder);
            return 1;
        }
        air.ias_kt = 41.0; air.alpha_deg = 16.0;
        auto stall = compute_flight_and_taxi_assist(0.0, 1.0, 0.0, false, 160.0, air);
        if (!(stall.target_pitch_deg < 4.5)) {
            std::fprintf(stderr, "[FAIL] flight assist stall guard failed (tgt_pitch=%.1f)\n", stall.target_pitch_deg);
            return 1;
        }
        // Verify normal 58 kt rotation/climb is NOT suppressed by stall guard!
        air.ias_kt = 58.0; air.alpha_deg = 9.0; air.cl = 1.0;
        auto climb = compute_flight_and_taxi_assist(0.0, 0.65, 0.0, false, 160.0, air);
        if (!(climb.target_pitch_deg > 7.5)) {
            std::fprintf(stderr, "[FAIL] 58kt rotation climb suppressed (tgt_pitch=%.1f)\n", climb.target_pitch_deg);
            return 1;
        }
        nspain::FlightState gnd{};
        gnd.on_ground = true; gnd.ground_speed_mps = 5.0; gnd.heading_deg = 152.0;
        auto hold = compute_flight_and_taxi_assist(0.0, 0.0, 0.0, false, 160.0, gnd);
        if (!(hold.holding_heading && hold.rudder > 0.20)) {
            std::fprintf(stderr, "[FAIL] taxi heading-hold failed (hold=%d rud=%.3f)\n", hold.holding_heading, hold.rudder);
            return 1;
        }
        auto steer = compute_flight_and_taxi_assist(0.85, 0.5, 0.0, false, 160.0, gnd);
        if (!(steer.rudder > 0.35 && steer.brake_right_add > 0.15 && steer.elevator > 0.15)) {
            std::fprintf(stderr, "[FAIL] taxi steer/diff-brake failed (rud=%.3f brk_r=%.3f elv=%.3f)\n",
                         steer.rudder, steer.brake_right_add, steer.elevator);
            return 1;
        }
    }
    // Verify Reverse-Z infinite perspective maps z=-near -> 1.0 and z=-100km -> ~0.0
    Mat4 proj = Mat4::perspective_reverse_z(50.0f * DEG2RAD_F, 16.0f / 9.0f, 0.18f);
    Vec4 near_p = proj.mul({0.0f, 0.0f, -0.18f, 1.0f});
    Vec4 far_p  = proj.mul({0.0f, 0.0f, -100000.0f, 1.0f});
    float z_near = near_p.z / near_p.w;
    float z_far  = far_p.z / far_p.w;
    if (std::abs(z_near - 1.0f) > 1e-4f || z_far < 0.0f || z_far > 1e-4f) {
        std::fprintf(stderr, "[FAIL] Reverse-Z depth check: near=%f far=%f\n", z_near, z_far);
        return 1;
    }

    // Verify physics-based RegionalAtmosphere mesoscale currents (Cierzo Venturi, Thermals vs Lake Sink, Diurnal Reversal)
    RegionalAtmosphere atmo;
    if (!atmo.init(&pack, false)) {
        std::fprintf(stderr, "[FAIL] RegionalAtmosphere init\n");
        return 1;
    }
    Vec3 sun_day = normalize(Vec3(0.55f, 0.52f, 0.65f));
    Vec3 sun_night = normalize(Vec3(-0.35f, -0.22f, 0.91f));

    // Baked-library smoke: regimes select, layers are stable, storm increases turbulence, and library is active.
    atmo.set_regime(WindRegime::CIERZO_NW);
    atmo.update_field(sun_day, 0.0, true, 0.20f);
    LocalAirSample z_cierzo = atmo.sample_at(41.6662, -1.0416, ez + 250.0, sun_day, 0.0, 0.20f);
    if (std::isnan(z_cierzo.speed_kt()) || z_cierzo.speed_kt() < 0.0) {
        std::fprintf(stderr, "[FAIL] Cierzo sample invalid speed\n");
        return 1;
    }

    atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
    atmo.update_field(sun_day, 0.0, true, 0.10f);
    LocalAirSample med_water = atmo.sample_at(42.3120, 0.1940, pack.sample_elevation(42.3120, 0.1940) + 120.0, sun_day, 0.0, 0.10f);
    if (!(med_water.thermal_lift_mps <= 0.35)) {
        std::fprintf(stderr, "[FAIL] Mediano lake thermal check: thr=%.2f\n", med_water.thermal_lift_mps);
        return 1;
    }

    atmo.update_field(sun_night, 0.0, true, 0.10f);
    LocalAirSample pyr_night = atmo.sample_at(42.5313, 0.4768, ec + 250.0, sun_night, 0.0, 0.10f);

    atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
    atmo.update_field(sun_day, 12.0, true, 0.10f);
    LocalAirSample pyr_day = atmo.sample_at(42.5313, 0.4768, ec + 250.0, sun_day, 12.0, 0.10f);
    LocalAirSample l0_clear = atmo.sample_at(42.5313, 0.4768, ec + 150.0,  sun_day, 12.0, 0.10f);
    LocalAirSample l2_wave  = atmo.sample_at(42.5313, 0.4768, 3600.0,      sun_day, 12.0, 0.45f);
    LocalAirSample l3_jet   = atmo.sample_at(42.5313, 0.4768, 6200.0,      sun_day, 12.0, 0.45f);
    if (l0_clear.atmo_layer != 0 || l2_wave.atmo_layer != 2 || l3_jet.atmo_layer != 3) {
        std::fprintf(stderr, "[FAIL] Baked layer assignment failed\n");
        return 1;
    }
    atmo.update_field(sun_day, 12.0, true, 0.95f);
    LocalAirSample l1_storm = atmo.sample_at(42.5313, 0.4768, ec + 1100.0, sun_day, 12.0, 0.95f);
    if (!(l1_storm.turb_rms >= l0_clear.turb_rms - 0.01)) {
        std::fprintf(stderr, "[FAIL] Storm turb not >= clear turb (%.2f vs %.2f)\n", l1_storm.turb_rms, l0_clear.turb_rms);
        return 1;
    }
    atmo.set_manual_weather_override(true);
    atmo.set_regime(WindRegime::CONVECTIVE_STORM);
    atmo.update_field(sun_day, 25.0, true, 0.90f);
    LocalAirSample storm_s = atmo.sample_at(42.5313, 0.4768, ec + 600.0, sun_day, 25.0, 0.90f);
    if (!(storm_s.precipitation_mm_hr >= 3.0 && storm_s.turb_rms >= 0.32)) {
        std::fprintf(stderr, "[FAIL] CONVECTIVE_STORM sample too weak (rain=%.2f turb=%.2f)\n",
                     storm_s.precipitation_mm_hr, storm_s.turb_rms);
        return 1;
    }
    atmo.set_regime(WindRegime::WINTER_ICING);
    atmo.update_field(sun_day, 25.0, true, 0.78f);
    LocalAirSample ice_s = atmo.sample_at(42.5313, 0.4768, ec + 600.0, sun_day, 25.0, 0.78f);
    if (!(ice_s.oat_c < 0.0 && ice_s.snow_factor > 0.5 && ice_s.icing_intensity > 0.15)) {
        std::fprintf(stderr, "[FAIL] WINTER_ICING sample check failed (oat=%.1f snow=%.2f ice=%.2f)\n",
                     ice_s.oat_c, ice_s.snow_factor, ice_s.icing_intensity);
        return 1;
    }
    // Verify hardware-seeded MIL-F-8785C Dryden turbulence is non-deterministic and scales with weather TKE!
    {
        StochasticDrydenFilter d1, d2, d_calm, d_storm;
        double diff_sum = 0.0, rms_calm = 0.0, rms_storm = 0.0;
        for (int i = 0; i < 2400; ++i) {
            auto g1 = d1.step(0.02, 52.0, 220.0, 2.2, 2.2, 1.6);
            auto g2 = d2.step(0.02, 52.0, 220.0, 2.2, 2.2, 1.6);
            diff_sum += std::abs(g1.ug_mps - g2.ug_mps) + std::abs(g1.wg_mps - g2.wg_mps);
            auto gc = d_calm.step(0.02, 52.0, 220.0, 0.25, 0.25, 0.20);
            auto gs = d_storm.step(0.02, 52.0, 220.0, 3.80, 3.80, 2.80);
            rms_calm += gc.wg_mps * gc.wg_mps;
            rms_storm += gs.wg_mps * gs.wg_mps;
        }
        if (!(diff_sum > 25.0 && rms_storm > rms_calm * 8.0)) {
            std::fprintf(stderr, "[FAIL] Stochastic Dryden check failed (diff=%.1f calm=%.2f storm=%.2f)\n",
                         diff_sum, rms_calm, rms_storm);
            return 1;
        }
    }
    // Verify the terrain-adaptive local refinement stays numerically stable and coherent.
    {
        constexpr int detail = 1;
        std::printf("[SELFTEST] Checking terrain-adaptive local refinement...\n");
        std::fflush(stdout);
        RegionalAtmosphere local_atmo;
        local_atmo.set_solver_seed(0x4F50534Bu, true);
        if (!local_atmo.init(&pack, false)) {
            std::fprintf(stderr, "[FAIL] Local refinement init failed\n");
            return 1;
        }
        local_atmo.set_manual_weather_override(true);
        local_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
        local_atmo.update_field(sun_day, 0.0, true, 0.94f);
        for (int step = 1; step <= 80; ++step)
            local_atmo.update_field(sun_day, step * 0.75, false, 0.94f);
        const double ce = (0.47676 - pack.anchor_lon()) * pack.anchor_m_lon();
        const double cn = (42.53131 - pack.anchor_lat()) * pack.anchor_m_lat();
        for (int lev = 0; lev < 4; ++lev) {
            const auto slice = local_atmo.debug_slice(ce, cn, lev, 4 * detail);
            if (!slice.locally_refined) {
                std::fprintf(stderr, "[FAIL] Local refinement slice inactive (detail=%d lev=%d)\n", detail, lev);
                return 1;
            }
            double dot_sum = 0.0, sum_ux = 0.0, sum_uy = 0.0;
            int pairs = 0, valid_n = 0;
            float max_spd = 0.0f;
            for (int r = 0; r < slice.width; ++r) {
                for (int c = 0; c < slice.width; ++c) {
                    const auto &cell = slice.cells[static_cast<size_t>(r * slice.width + c)];
                    if (!cell.valid) continue;
                    const float spd = std::hypot(cell.wind_enu_mps.x, cell.wind_enu_mps.y);
                    if (!std::isfinite(spd) || spd > 50.0f) {
                        std::fprintf(stderr, "[FAIL] Local refinement unstable wind=%.2f (detail=%d lev=%d)\n", spd, detail, lev);
                        return 1;
                    }
                    max_spd = std::max(max_spd, spd);
                    if (spd > 0.5f) {
                        sum_ux += cell.wind_enu_mps.x / spd;
                        sum_uy += cell.wind_enu_mps.y / spd;
                        ++valid_n;
                    }
                    if (c + 1 < slice.width && spd > 0.5f) {
                        const auto &nb = slice.cells[static_cast<size_t>(r * slice.width + c + 1)];
                        const float nspd = std::hypot(nb.wind_enu_mps.x, nb.wind_enu_mps.y);
                        if (nb.valid && nspd > 0.5f) {
                            dot_sum += (cell.wind_enu_mps.x * nb.wind_enu_mps.x +
                                        cell.wind_enu_mps.y * nb.wind_enu_mps.y) / (spd * nspd);
                            ++pairs;
                        }
                    }
                }
            }
            const double coherence = pairs > 0 ? dot_sum / pairs : 0.0;
            const double min_coh = lev == 0 ? 0.72 : 0.90;
            if (pairs < 40 || coherence < min_coh) {
                std::fprintf(stderr, "[FAIL] Local refinement incoherent (detail=%d lev=%d coh=%.3f max_spd=%.1f)\n",
                             detail, lev, coherence, max_spd);
                return 1;
            }
            // Surface flow in the Pyrenees must visibly deform around valley slopes (not point uniformly).
            if (lev == 0 && valid_n > 10) {
                const double mn_len = std::max(1e-6, std::hypot(sum_ux, sum_uy));
                const double mx = sum_ux / mn_len, my = sum_uy / mn_len;
                double min_align = 1.0;
                for (const auto &cell : slice.cells) {
                    if (!cell.valid) continue;
                    const float spd = std::hypot(cell.wind_enu_mps.x, cell.wind_enu_mps.y);
                    if (spd > 0.5f)
                        min_align = std::min(min_align, (cell.wind_enu_mps.x * mx + cell.wind_enu_mps.y * my) / spd);
                }
                if (min_align > 0.95) { // < 18 deg max deflection from slice mean (~36 deg peak-to-peak)
                    std::fprintf(stderr, "[FAIL] Local refinement shows too little flow deformation (detail=%d min_align=%.3f)\n",
                                 detail, min_align);
                    return 1;
                }
            }
        }
    }
    if (!AudioEngine::run_selftest()) return 1;
    if (!nspain::FlightYokeInput::run_selftest()) return 1;
    if (!LivingTraffic::run_selftest(pack)) return 1;
    const auto &w = atmo.weather();
    std::printf("[SELFTEST OK] LEZG=%.1fm LEHC=%.1fm ES-0205=%.1fm | climate %s | WX %s | Cierzo=%.1fkt pyr_night_n=%.1f dVn(day-night)=%.1f | stormTurb=%.2f clearTurb=%.2f | ice=%.2f snow=%.2f\n",
                ez, eh, ec, weather_source_label(atmo.model_source()), w.summary.c_str(), z_cierzo.speed_kt(),
                pyr_night.wind_north_mps, pyr_day.wind_north_mps - pyr_night.wind_north_mps,
                l1_storm.turb_rms, l0_clear.turb_rms, ice_s.icing_intensity, ice_s.snow_factor);
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    resolve_windows_working_root();
    bool selftest_only = false;
    bool runtime_check = false, runtime_check_gpu = false, outlook_check = false;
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
    int weather_map_export_duration = 0, weather_map_export_interval = 0;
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
    // Mode-6 BC7 keeps the same 16-byte blocks while releasing L7-L9 pages
    // about four times faster than the partition-search encoder on Renoir.
    OrthoFormat ortho_format = OrthoFormat::BC7Fast;
    OnlineOrthoProvider init_online = OnlineOrthoProvider::PNOA;
    bool ortho_explicit = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--selftest") selftest_only = true;
        else if (a == "--runtime-check") runtime_check = true;
        else if (a == "--runtime-check-gpu") runtime_check = runtime_check_gpu = true;
        else if (a == "--outlook-check") runtime_check = outlook_check = true;
        else if (a == "--bench-only") bench_only = true;
        else if (a == "--promo-only") promo_only = true;
        else if (a == "--scenic-stills") scenic_stills = true;
        else if (a == "--promo-video") promo_video = true;
        else if (a == "--promo-clip" && i + 1 < argc) promo_clip = argv[++i];
        else if (a == "--weather-map-timelapse" && i + 1 < argc) weather_map_timelapse_dir = argv[++i];
        else if (a == "--weather-map-export") {
            const auto positive_int = [](const char *value, int &parsed) {
                const char *end = value + std::strlen(value);
                const auto result = std::from_chars(value, end, parsed);
                return result.ec == std::errc{} && result.ptr == end && parsed > 0;
            };
            if (i + 4 >= argc || !positive_int(argv[i + 2], weather_map_export_duration) ||
                !positive_int(argv[i + 3], weather_map_export_interval) ||
                weather_map_export_duration % weather_map_export_interval != 0 ||
                weather_map_export_duration > 252000 ||
                (std::string_view(argv[i + 4]) != "exact" && std::string_view(argv[i + 4]) != "preview")) {
                std::fprintf(stderr, "[WX-EXPORT] Expected directory, duration seconds (up to 14 in-game days / 252000s), sample seconds, exact|preview.\n");
                return 2;
            }
            weather_map_export_dir = argv[i + 1];
            accelerated_weather_map_export = std::string_view(argv[i + 4]) == "preview";
            if (weather_map_export_dir.empty() ||
                (accelerated_weather_map_export && weather_map_export_interval % 900 != 0)) {
                std::fprintf(stderr, "[WX-EXPORT] Use a directory and an interval divisible by 900 in preview mode.\n");
                return 2;
            }
            i += 4;
        }
        else if (a == "--weather-map-region-timelapse" && i + 1 < argc) {
            weather_map_timelapse_dir = argv[++i];
            regional_weather_timelapse = true;
        }
        else if (a == "--weather-paired-timelapse" && i + 1 < argc) {
            weather_map_timelapse_dir = argv[++i];
            paired_weather_timelapse = true;
        }
        else if (a == "--weather-model-video") weather_model_video = true;
        else if (a == "--weather-video-location" && i + 1 < argc) weather_video_location = argv[++i];
        else if (a == "--weather-video-seconds" && i + 1 < argc) {
            weather_video_seconds = std::atoi(argv[++i]);
            if (weather_video_seconds < 10 || weather_video_seconds > 120) {
                std::fprintf(stderr, "[WEATHER-VIDEO] --weather-video-seconds expects 10 through 120\n");
                return 2;
            }
        }
        else if (a == "--promo-seconds" && i + 1 < argc) {
            promo_seconds = std::atoi(argv[++i]);
            if (promo_seconds < 10 || promo_seconds > 120) {
                std::fprintf(stderr, "[PROMO] --promo-seconds expects 10 through 120\n");
                return 2;
            }
        }
        else if (a == "--portrait-promo") portrait_promo = true;
        else if (a == "--lossless-promo-frames") lossless_promo_frames = true;
        else if (a == "--debug-overlays") debug_overlays = true;
        else if (a == "--weather-model-debug") weather_model_debug = true;
        else if (a == "--no-audio") no_audio = true;
        else if (a == "--uncapped-profile") uncapped_profile = true;
        else if (a == "--fixed-profile") fixed_profile = true;
        else if (a == "--profile-windowed") profile_windowed = true;
        else if (a == "--profile-route" && i + 1 < argc) profile_route = argv[++i];
        else if (a == "--soak-seconds" && i + 1 < argc) {
            char *end = nullptr;
            const long seconds = std::strtol(argv[++i], &end, 10);
            if (*end != '\0' || seconds < 30 || seconds > 3600) {
                std::fprintf(stderr, "[PROFILE] --soak-seconds expects an integer from 30 to 3600\n");
                return 2;
            }
            soak_seconds = static_cast<int>(seconds);
        }
        else if (a == "--vsync-profile") vsync_profile = true;
        else if (a == "--graphics-profile" && i + 1 < argc) {
            const std::string value = argv[++i];
            if (value == "balanced" || value == "igpu" || value == "laptop") graphics_profile_override = 0;
            else if (value == "high") graphics_profile_override = 1;
            else if (value == "ultra") graphics_profile_override = 2;
            else {
                std::fprintf(stderr, "[GRAPHICS] --graphics-profile expects balanced, high, or ultra\n");
                return 2;
            }
        }
        else if (a == "--windshield-fx-quality") {
            const std::string value = i + 1 < argc ? argv[++i] : "";
            if (value == "standard") windshield_fx_override = 0;
            else if (value == "high") windshield_fx_override = 1;
            else if (value == "ultra") windshield_fx_override = kWindshieldFxPresetCount - 1;
            else {
                std::fprintf(stderr, "[GRAPHICS] --windshield-fx-quality expects standard, high, or ultra\n");
                return 2;
            }
        }
        else if ((a == "--profile" || a == "--quick-profile") && i + 1 < argc) {
            profile_dir = argv[++i];
            quick_profile = a == "--quick-profile";
        } else if (a == "--ortho-format" && i + 1 < argc) {
            std::string value = argv[++i];
            if (value == "bc7") ortho_format = OrthoFormat::BC7;
            else if (value == "bc7-fast") ortho_format = OrthoFormat::BC7Fast;
            else if (value == "rgba8") ortho_format = OrthoFormat::RGBA8;
            else {
                std::fprintf(stderr, "[PROFILE] --ortho-format expects bc7, bc7-fast, or rgba8\n");
                return 2;
            }
        }
        else if (a == "--cloud-qa") cloud_qa = true;
        else if (a == "--cloud-stability") { cloud_qa = true; cloud_stability_qa = true; }
        else if (a == "--cockpit-qa" && i + 1 < argc) { cockpit_qa = true; autotest_dir = argv[++i]; }
        else if (a == "--season-qa" && i + 1 < argc) { season_qa = true; autotest_dir = argv[++i]; }
        else if (a == "--only-region") only_region = true;
        else if (a == "--region" && i + 1 < argc) req_region = argv[++i];
        else if (a == "--airport" && i + 1 < argc) req_airport = argv[++i];
        else if (a == "--aircraft" && i + 1 < argc) req_aircraft = argv[++i];
        else if (a == "--list-aircraft") list_aircraft = true;
        else if (a == "--season" && i + 1 < argc) season_arg = argv[++i];
        else if (a == "--weather" && i + 1 < argc) weather_arg = argv[++i];
        else if (a == "--packs-dir" && i + 1 < argc) { packs_dir = argv[++i]; packs_dir_explicit = true; }
        else if (a == "--autotest" && i + 1 < argc) autotest_dir = argv[++i];
        else if (a == "--topdown"  && i + 1 < argc) topdown_dir  = argv[++i];
        else if (a == "--world-qa" && i + 1 < argc) world_qa_png = argv[++i];
        else if (a == "--airport-qa" && i + 1 < argc) airport_qa_dir = argv[++i];
        else if (a == "--region-flight-test" && i + 1 < argc) region_test_dir = argv[++i];
        else if (a == "--record-crossing-flight" && i + 1 < argc) record_crossing_path = argv[++i];
        else if (a == "--replay-flight" && i + 1 < argc) replay_flight_path = argv[++i];
        else if (a == "--replay-headless") replay_headless = true;
        else if (a == "--offscreen") offscreen = true;
        else if (a == "--online-ortho" && i + 1 < argc) {
            ortho_explicit = true;
            std::string p = argv[++i];
            if (p == "pnoa") init_online = OnlineOrthoProvider::PNOA;
            else if (p == "off") init_online = OnlineOrthoProvider::OFF;
            else {
                std::fprintf(stderr, "[OPENSKY] --online-ortho expects pnoa or off\n");
                return 2;
            }
        }
    }
    if (promo_video || scenic_stills || !promo_clip.empty() || weather_model_video) promo_only = true;
    if (promo_only && autotest_dir.empty()) {
        std::fprintf(stderr, "[PROMO-QA] --promo-only and --promo-video require --autotest <output-directory>\n");
        return 2;
    }
    if (quick_profile && (!autotest_dir.empty() || !topdown_dir.empty() || selftest_only)) {
        std::fprintf(stderr, "[PROFILE] --quick-profile is a standalone capture mode\n");
        return 2;
    }
    if ((uncapped_profile && vsync_profile) || ((uncapped_profile || vsync_profile) && !quick_profile)) {
        std::fprintf(stderr, "[PROFILE] Choose one of --uncapped-profile or --vsync-profile with --quick-profile\n");
        return 2;
    }
    if ((soak_seconds > 0 || fixed_profile) && !quick_profile) {
        std::fprintf(stderr, "[PROFILE] --soak-seconds and --fixed-profile require --quick-profile\n");
        return 2;
    }
    if (!profile_route.empty() && (!quick_profile || soak_seconds > 0)) {
        std::fprintf(stderr, "[PROFILE] --profile-route requires --quick-profile without --soak-seconds\n");
        return 2;
    }
    if (cloud_stability_qa && (autotest_dir.empty() || bench_only || promo_only || cockpit_qa)) {
        std::fprintf(stderr, "[CLOUD-QA] --cloud-stability requires --autotest <directory>\n");
        return 2;
    }
    int season_override = -1;
    if (season_arg == "winter") season_override = 0;
    else if (season_arg == "spring") season_override = 1;
    else if (season_arg == "summer") season_override = 2;
    else if (season_arg == "autumn") season_override = 3;
    else if (season_arg != "auto") {
        std::fprintf(stderr, "[SEASON] --season expects auto, winter, spring, summer, or autumn\n");
        return 2;
    }
    const std::string root = ".";
    std::vector<std::string> packs_dirs;
    if (packs_dir_explicit) {
        packs_dirs.push_back(packs_dir);
    } else {
        // User-installed regions are loaded first, so they can override a shipped region with the same id.
        packs_dirs.push_back((opensky_data_dir() / "packs").string());
        packs_dirs.push_back(packs_dir);
    }
    const bool interactive_run = autotest_dir.empty() && topdown_dir.empty() && !quick_profile &&
        airport_qa_dir.empty() && region_test_dir.empty() && world_qa_png.empty() && replay_flight_path.empty() &&
        record_crossing_path.empty() && weather_map_timelapse_dir.empty() && weather_map_export_dir.empty() &&
        !runtime_check && !selftest_only;
    if (interactive_run && (season_override >= 0 || weather_arg != "auto")) {
        std::fprintf(stderr, "[WEATHER] --season and --weather require a QA capture or replay mode\n");
        return 2;
    }
    const bool update_check_enabled = interactive_run && !promo_only;
    // The profiler owns GL queries, so it must be destroyed before the window.
    PlatformWindow win;
    FlightProfiler profiler;
    const std::string &trace_dir = profile_dir.empty() && !cockpit_qa ? autotest_dir : profile_dir;
    if (!trace_dir.empty() && !profiler.open(trace_dir)) {
        std::fprintf(stderr, "[PROFILE] Unable to open output directory %s\n", trace_dir.c_str());
        return 1;
    }
    const auto aircraft_roots = std::vector<std::filesystem::path>{
        std::filesystem::path(root) / "game/aircraft",
        graphics_settings_path().parent_path() / "aircraft"
    };
    auto aircraft_catalog = discover_aircraft_packages(aircraft_roots);
    for (const auto &warning : aircraft_catalog.warnings)
        std::fprintf(stderr, "[AIRCRAFT] Skipping package: %s\n", warning.c_str());
    if (list_aircraft) {
        for (const auto &item : aircraft_catalog.packages)
            std::printf("%s\t%s\t%s\n", item.id.c_str(), item.name.c_str(), item.systems_profile.c_str());
        return aircraft_catalog.packages.empty() ? 1 : 0;
    }

    PackReader pack;
    if (!pack.load_packs_dirs(packs_dirs, only_region ? req_region : "", req_region)) {
        if (interactive_run) {
            std::string dirs_s;
            for (size_t i = 0; i < packs_dirs.size(); ++i) {
                if (i) dirs_s += "\n  - ";
                else dirs_s += "  - ";
                dirs_s += packs_dirs[i];
            }
            nsim::show_fatal_error(
                "OpenSky VFR - Scenery Pack Missing",
                "No installed .nspack scenery pack was found in:\n" + dirs_s +
                "\n\nPlace at least one region pack (for example es_aragon_pyrenees.nspack) in the packs folder next to OpenSky and restart.");
        }
        return 1;
    }
    profiler.startup_stage("pack_load_and_corridor_bake");
    if (!req_region.empty() && !pack.find_region_by_id(req_region)) {
        std::fprintf(stderr, "[OPENSKY] Region '%s' is not installed. Open the World Editor to build or install it.\n", req_region.c_str());
        return 1;
    }
    if (!weather_map_export_dir.empty()) {
        pack.set_online_provider(OnlineOrthoProvider::OFF);
        const auto *airport = pack.find_airport(req_airport.empty() ? "ES-0205" : req_airport);
        if (!airport) {
            std::fprintf(stderr, "[WX-EXPORT] Select an installed airfield with --airport.\n");
            return 1;
        }
        pack.reanchor_to(airport->lat, airport->lon);
        RegionalAtmosphere weather;
        weather.configure_map_export(accelerated_weather_map_export);
        weather.set_solver_seed(0x1725, true);
        if (!weather.init(&pack, false)) return 1;
        return export_weather_map(pack, *airport, weather, weather_map_export_dir,
                                  weather_map_export_duration, weather_map_export_interval,
                                  -1, 0.28f, WeatherSource::Dynamic,
                                  [](int, double, double, double) { return true; });
    }
    GraphicsSettings graphics_settings = load_graphics_settings();
    if (graphics_profile_override >= 0) apply_graphics_profile(graphics_settings, graphics_profile_override);
    if (promo_only) {
        if (scenic_stills) {
            apply_graphics_profile(graphics_settings, 2);
            graphics_settings.terrain_lod_percent = 450;
            graphics_profile_override = 2;
        } else if (promo_clip == "engine_load_balancing") {
            // Start in Ultra (F3) to expose heavy urban GPU load before switching live to High (F2) & Balanced (F1)!
            apply_graphics_profile(graphics_settings, 2);
            graphics_settings.fps_limit = 60;
        } else if (graphics_profile_override < 0) {
            // Promotional captures default to Ultra quality and the 450% terrain radius
            // without changing the user's saved settings.
            apply_graphics_profile(graphics_settings, 2);
            graphics_settings.pixel_percent = 100;
            graphics_settings.terrain_lod_percent = 450;
        } else {
            graphics_settings.terrain_lod_percent = 450;
        }
    }
    if (windshield_fx_override >= 0) graphics_settings.windshield_fx_quality = windshield_fx_override;
    const auto legacy_profile_file = interactive_run
        ? graphics_settings_path().parent_path() / "fleet.ini" : std::filesystem::path{};
    FleetProfile legacy_profile;
    const auto legacy_status = read_fleet_profile(legacy_profile_file, legacy_profile);
    const auto find_aircraft = [&](const std::string &id) {
        return std::find_if(aircraft_catalog.packages.begin(), aircraft_catalog.packages.end(),
            [&](const AircraftPackage &item) { return item.id == id; });
    };
    std::string selected_aircraft_id = req_aircraft;
    if (selected_aircraft_id.empty() && legacy_status == ProfileLoad::Loaded &&
        find_aircraft(legacy_profile.aircraft_id_) != aircraft_catalog.packages.end()) {
        selected_aircraft_id = legacy_profile.aircraft_id_;
    }
    if (selected_aircraft_id.empty()) selected_aircraft_id = "c172s";
    const auto selected_aircraft = find_aircraft(selected_aircraft_id);
    if (selected_aircraft == aircraft_catalog.packages.end()) {
        std::string msg = "Aircraft package '" + selected_aircraft_id + "' is not installed. Expected under game/aircraft or " +
                          graphics_settings_path().parent_path().string() + "/aircraft.";
        std::fprintf(stderr, "[AIRCRAFT] %s\n", msg.c_str());
        if (interactive_run) nsim::show_fatal_error("OpenSky VFR - Aircraft Package Missing", msg);
        return 1;
    }
    const AircraftPackage aircraft_package = *selected_aircraft;
    const bool preserve_factory_path = aircraft_package.id == "c172s" &&
        (legacy_status != ProfileLoad::Loaded || legacy_profile.aircraft_id_ == "c172s");
    const auto profile_file = legacy_profile_file.empty() || preserve_factory_path ? legacy_profile_file
        : legacy_profile_file.parent_path() / "aircraft-profiles" / ("pack-" + aircraft_package.id) / "fleet.ini";
    if ((promo_only || !promo_clip.empty()) && !ortho_explicit) {
        init_online = OnlineOrthoProvider::PNOA;
        graphics_settings.terrain_streaming = true;
    }
    if (ortho_explicit) graphics_settings.terrain_streaming = init_online == OnlineOrthoProvider::PNOA;
    else if (!graphics_settings.terrain_streaming) init_online = OnlineOrthoProvider::OFF;
    pack.set_online_provider(init_online);

    const AirportInfo *start_ap = nullptr;
    if (!req_airport.empty()) {
        start_ap = pack.find_airport(req_airport);
        if (!start_ap) {
            std::fprintf(stderr, "[OPENSKY] Airfield '%s' is not present in the selected region.\n", req_airport.c_str());
            return 1;
        }
    } else if (!req_region.empty()) {
        if (req_region == "es_aragon_pyrenees") start_ap = pack.find_airport("ES-0205");
        if (!start_ap) {
            for (const auto &ap : pack.airports()) {
                if (ap.region_id == req_region) { start_ap = &ap; break; }
            }
        }
    } else {
        start_ap = pack.find_airport("ES-0205");
        if (!start_ap && !pack.airports().empty()) start_ap = &pack.airports().front();
    }

    if (start_ap && world_qa_png.empty()) {
        const double distance = nspain::haversine_m(start_ap->lat, start_ap->lon, pack.anchor_lat(), pack.anchor_lon());
        if (!req_airport.empty() || distance > 65000.0) pack.reanchor_to(start_ap->lat, start_ap->lon);
    }
    if (selftest_only) return run_selftest(pack);
    if (runtime_check) {
        if (runtime_check_gpu && !win.create("OpenSky runtime check", 960, 540)) return 1;
        return run_runtime_checks(pack, runtime_check_gpu, outlook_check);
    }
    if (!record_crossing_path.empty()) {
        return record_castejon_catalonia_flight(pack, record_crossing_path) ? 0 : 1;
    }
    if (!replay_flight_path.empty() && replay_headless) {
        return replay_flight_headless(pack, replay_flight_path) ? 0 : 1;
    }
    profiler.startup_stage("spawn_anchor");

    const bool iberia_map_capture = promo_clip == "weather_iberia_map_035";
    const bool landscape_ui_promo = promo_clip == "world_menu_ui" || iberia_map_capture;
    const int output_w = scenic_stills ? 3840 : (!topdown_dir.empty() ? 1024 : (portrait_promo && !landscape_ui_promo ? 1080 : GAME_OUTPUT_W));
    const int output_h = scenic_stills ? 2160 : (!topdown_dir.empty() ? 1024 : (portrait_promo && !landscape_ui_promo ? 1920 : GAME_OUTPUT_H));
    const auto display_mode = profile_windowed ? DisplayMode::Windowed : static_cast<DisplayMode>(graphics_settings.display_mode);
    if (!win.create(profile_windowed ? "OpenSky Performance Preview" : "OpenSky VFR Simulator", output_w, output_h,
                    display_mode, !(promo_only || offscreen), profile_windowed)) {
        if (interactive_run) {
            nsim::show_fatal_error(
                "OpenSky VFR - Graphics Initialization Failed",
                "Could not create an OpenGL 4.5+ graphics context/window.\n"
                "Update your GPU drivers and ensure OpenSky is running on a GPU that supports OpenGL 4.5 or 4.6.");
        }
        return 1;
    }
    bool requested_vsync = (interactive_run && graphics_settings.vsync) || vsync_profile;
    bool active_vsync = requested_vsync && win.set_vsync(true);
    const auto set_vsync = [&](bool enabled) {
        if (enabled == requested_vsync) return;
        requested_vsync = enabled;
        active_vsync = win.set_vsync(enabled) && enabled;
    };
    std::printf("[OPENSKY] OpenGL %s | Renderer: %s | %dx%d output, %dx%d window (%.0f Hz, limit %d FPS, VSync %s) | %zu region(s) | %d tiles | %zu airfields | %zu OSM bldgs | %zu OSM roads\n",
                reinterpret_cast<const char *>(glGetString(GL_VERSION)),
                reinterpret_cast<const char *>(glGetString(GL_RENDERER)),
                output_w, output_h, win.width(), win.height(), win.refresh_hz(),
                graphics_settings.fps_limit, active_vsync ? "on" : "off",
                pack.regions().size(), pack.tile_count(), pack.airports().size(), pack.buildings().size(), pack.roads().size());

    profiler.init_gpu();
    profiler.set_overlay(debug_overlays);
    profiler.startup_stage("window_and_gl");

    int quality = (interactive_run || graphics_profile_override >= 0 || promo_clip == "engine_load_balancing") ? graphics_settings.quality_preset : 1;
    if (promo_only && promo_clip != "engine_load_balancing" && graphics_profile_override < 0) quality = 2;
    const bool cloud_structure_capture = promo_clip == "weather_cloud_structure_035";
    const bool weather_overhead_capture = promo_clip == "weather_overhead_035";
    const bool wind_only_capture = promo_clip == "weather_wind_035";
    const bool weather_release_capture =
        promo_clip == "weather_release_035" || cloud_structure_capture || weather_overhead_capture ||
        wind_only_capture || iberia_map_capture;
    int tod_slot = !weather_release_capture &&
        (quick_profile || !autotest_dir.empty() || !topdown_dir.empty() || !airport_qa_dir.empty()) ? 2 : -1;
    // QA and replay can provide a fixed weather intensity.
    float wx_advance = 0.28f;
    bool show_diagnostics = !autotest_dir.empty();
    int weather_debug_level = debug_overlays ? 1 : -1;
    bool physics_debug = debug_overlays;

    AsyncTerrainStreamer streamer;
    CdlodTerrain terrain;
    SkyAndClouds sky_clouds;
    RegionalAtmosphere reg_atmo;
    WorldObjects objects;
    LivingTraffic living_traffic;
    AirfieldVegetation vegetation;
    AudioEngine audio;
    AircraftAndHud ac_hud;
    GameFrontend frontend;
    UpdateChecker update_checker;
    if (update_check_enabled) update_checker.start();

    const unsigned cpu_threads = std::thread::hardware_concurrency();
    const int terrain_workers = promo_only ? std::clamp(static_cast<int>(cpu_threads / 2), 3, 8)
                                           : ((quality >= 2 && cpu_threads >= 8) ? 4
                                              : ((quality == 1 && cpu_threads >= 8) ? 3 : 2));
    const int page_capacity = promo_only ? 1024 : AsyncTerrainStreamer::MAX_PAGES;
    if (!streamer.init(&pack, terrain_workers, ortho_format, page_capacity)) return 1;
    profiler.startup_stage("terrain_streamer_allocate");
    const char *format_name = ortho_format == OrthoFormat::BC7 ? "bc7"
                           : ortho_format == OrthoFormat::BC7Fast ? "bc7-fast" : "rgba8";
    profiler.metadata(output_w, output_h, format_name,
                      pack.online_provider_name(), streamer.worker_count(), streamer.stats().gpu_page_bytes * page_capacity);
    std::printf("[MULTICORE] AsyncTerrainStreamer: %d parallel workers | PackReader 10-TOD DEM: parallelized\n", streamer.worker_count());
    if (!terrain.init(root + "/game/assets", root + "/sim_engine/shaders")) return 1;
    profiler.startup_stage("terrain_resources");
    if (!sky_clouds.init(root + "/sim_engine/shaders", output_w, output_h, quality,
                         graphics_settings.pixel_percent, graphics_settings.aa_mode,
                         graphics_settings.weather_detail, graphics_settings.cloud_res_percent)) return 1;
    profiler.startup_stage("sky_cloud_resources");
    if (iberia_map_capture) reg_atmo.configure_map_export(true);
    if (!interactive_run) reg_atmo.set_solver_seed(0x1725, !weather_map_timelapse_dir.empty() || iberia_map_capture);
    if (!reg_atmo.init(&pack, true)) return 1;
    if (weather_arg != "auto") {
        reg_atmo.set_manual_weather_override(true);
        if (weather_arg == "thermal" || weather_arg == "clear") {
            reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
            wx_advance = 0.25f;
        } else if (weather_arg == "cierzo") {
            reg_atmo.set_regime(WindRegime::CIERZO_NW);
            wx_advance = 0.28f;
        } else if (weather_arg == "foehn") {
            reg_atmo.set_regime(WindRegime::FOEHN_SUR);
            wx_advance = 0.45f;
        } else if (weather_arg == "fog") {
            reg_atmo.set_regime(WindRegime::KATABATIC_DAWN);
            wx_advance = 0.42f;
        } else if (weather_arg == "storm") {
            reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
            wx_advance = 0.90f;
        } else if (weather_arg == "icing") {
            reg_atmo.set_regime(WindRegime::WINTER_ICING);
            wx_advance = 0.80f;
            if (season_override < 0) season_override = 0;
        } else {
            std::fprintf(stderr, "[WEATHER] --weather expects auto, thermal, cierzo, foehn, fog, storm, or icing\n");
            return 2;
        }
    }
    if (season_override >= 0) reg_atmo.set_season(season_override);
    const double initial_lat = start_ap ? start_ap->lat : pack.anchor_lat();
    const double initial_lon = start_ap ? start_ap->lon : pack.anchor_lon();
    const auto initial_time = simulation_date_time(0.0, season_override);
    const auto initial_sun = simulation_sun(initial_time, initial_lat, initial_lon, tod_slot);
    if (weather_arg != "auto" || season_override >= 0 || tod_slot >= 0)
        reg_atmo.update_field(initial_sun.direction, 0.0, true, wx_advance);
    profiler.startup_stage("weather_init");
    if (!cockpit_qa && !objects.init(&pack, root + "/game/assets", root + "/sim_engine/shaders", packs_dir)) return 1;
    if (!cockpit_qa && !living_traffic.init(&pack, root + "/sim_engine/shaders")) {
        std::fprintf(stderr, "[LIVING-TRAFFIC] Warning: aerial/maritime traffic failed to initialize.\n");
    }
    if (!cockpit_qa && topdown_dir.empty() && !vegetation.init(root + "/game/assets", root + "/sim_engine/shaders")) {
        std::fprintf(stderr, "[VEG] Warning: volumetric airfield vegetation failed to initialize.\n");
    }
    profiler.startup_stage("world_resources");
    ac_hud.set_graphics_settings(graphics_settings);
    if (!ac_hud.init(&pack, root + "/game/assets", aircraft_package, root + "/sim_engine/shaders")) return 1;
    int active_aniso = graphics_settings.anisotropy;
    streamer.set_anisotropy(active_aniso);
    terrain.set_anisotropy(active_aniso);
    objects.set_anisotropy(active_aniso);
    profiler.startup_stage("aircraft_resources");
    const bool interactive = interactive_run;
    audio.init(interactive && !no_audio);
    // An empty path gives scripted runs an in-memory profile with no read/write access.
    if ((interactive || !airport_qa_dir.empty() || !world_qa_png.empty() || !weather_map_timelapse_dir.empty() || !promo_clip.empty()) &&
        !frontend.init(pack, root + "/sim_engine/shaders", root + "/game/assets", profile_file,
                       aircraft_package, legacy_profile_file)) return 1;
    auto show_loading = [&](const char *title, const char *stage, float progress01) {
        if (!interactive) return;
        frontend.draw_loading_screen(ac_hud, win.width(), win.height(), title, stage, progress01);
        win.swap_buffers();
        win.poll_events();
    };
    show_loading("OpenSky VFR - Starting Up", "Initializing flight & atmosphere...", 0.25f);
    if (!autotest_dir.empty() || !topdown_dir.empty() || !airport_qa_dir.empty() || quick_profile || !replay_flight_path.empty()) {
        ac_hud.state().menu_open = false;
        ac_hud.state().paused = false;
    }

    if (iberia_map_capture) {
        if (!start_ap) return 1;
        const std::filesystem::path output(autotest_dir);
        std::filesystem::create_directories(output);
        std::ofstream trace(output / "samples.csv");
        if (!trace) return 1;
        trace << "frame,simulation_seconds,utc_minute,generation,source,utc,sun_elevation_deg,"
                 "cloud_percent,mean_rain_mm_h,land_rain_1mmh_percent\n";
        const auto source = weather_arg == "auto" ? WeatherSource::Dynamic : WeatherSource::Manual;
        if (source == WeatherSource::Manual || season_override >= 0) {
            const auto geo = reg_atmo.map_grid().geo;
            const auto sun = simulation_sun(simulation_date_time(0.0, season_override),
                                            geo.y + 0.5 / geo.w, geo.x + 0.5 / geo.z);
            reg_atmo.update_field(sun.direction, 0.0, true, wx_advance);
        }
        frontend.set_demo_view(0, start_ap->lat, start_ap->lon, 1.0f, start_ap->id, false);
        frontend.focus_weather(reg_atmo.map_grid().geo);
        return export_weather_map(pack, *start_ap, reg_atmo, output / "native", 126000, 900,
                                  season_override, wx_advance, source,
                                  [&](int frame, double at, double sun_lat, double sun_lon) {
            char name[32], utc[40];
            std::snprintf(name, sizeof(name), "weather_%04d.png", frame);
            if (!frontend.capture_world(ac_hud, sky_clouds, win, tod_slot, &reg_atmo, (output / name).string(), at))
                return false;
            const auto date = simulation_date_time(at, season_override);
            date.format_utc(utc, sizeof(utc));
            const auto sun = simulation_sun(date, sun_lat, sun_lon);
            const auto &map = reg_atmo.map_grid();
            trace << frame << ',' << at << ',' << date.utc_minute() << ',' << reg_atmo.model_generation() << ','
                  << weather_source_label(reg_atmo.model_source()) << ',' << utc << ',' << sun.elevation_deg << ','
                  << map.mean_cloud * 100.0f << ',' << map.mean_precip_mm_hr << ',' << map.land_rain_coverage * 100.0f
                  << std::endl;
            return bool(trace);
        });
    }

    if (!weather_map_timelapse_dir.empty() && !paired_weather_timelapse) {
        constexpr int fps = 15;
        constexpr double model_duration = 900.0;
        constexpr int regional_intervals = 270;
        const double seconds_per_frame = regional_weather_timelapse ? model_duration / regional_intervals : 2.0;
        const int steps_per_frame = regional_weather_timelapse ? 5 : 4;
        if (!start_ap) return 1;
        frontend.set_demo_view(0, start_ap->lat, start_ap->lon,
                               regional_weather_timelapse ? 38.0f : 1.0f, start_ap->id, false);
        if (!regional_weather_timelapse) frontend.focus_weather(reg_atmo.map_grid().geo);
        const std::filesystem::path output(weather_map_timelapse_dir);
        std::filesystem::create_directories(output);
        std::ofstream trace;
        const bool trace_enabled = regional_weather_timelapse;
        if (trace_enabled) {
            trace.open(output / "samples.csv");
            if (!trace) return 1;
            trace << "frame,simulation_seconds,utc_minute,generation,source\n";
        }
        const int frames = regional_weather_timelapse ? regional_intervals + 1 : fps * weather_video_seconds;
        double at = 0.0;
        for (int frame = 0; frame < frames; ++frame) {
            if (frame > 0) {
                at = frame * seconds_per_frame;
                for (int step = 1; step <= steps_per_frame; ++step) {
                    const double time = (frame - 1 + double(step) / steps_per_frame) * seconds_per_frame;
                    const auto sun = simulation_sun(simulation_date_time(time, season_override), start_ap->lat, start_ap->lon);
                    reg_atmo.update_field(sun.direction, time, false, wx_advance);
                }
            }
            char name[32];
            std::snprintf(name, sizeof(name), "weather_%04d.png", frame);
            const auto path = output / name;
            if (!frontend.capture_world(ac_hud, sky_clouds, win, tod_slot, &reg_atmo, path.string(), at)) return 1;
            if (trace_enabled) {
                const auto date = simulation_date_time(at, season_override);
                trace << frame << ',' << at << ',' << date.utc_minute() << ','
                      << reg_atmo.model_generation() << ',' << weather_source_label(reg_atmo.model_source());
                trace << '\n';
            }
            if (frame % fps == 0 || frame + 1 == frames) {
                std::printf("[WEATHER-MAP] Frame %d/%d, T+%.0f s, generation %llu\n",
                            frame + 1, frames, at, static_cast<unsigned long long>(reg_atmo.model_generation()));
                std::fflush(stdout);
                if (trace_enabled) trace.flush();
            }
        }
        return 0;
    }

    if (!world_qa_png.empty()) {
        if (!start_ap) return 1;
        const FlightSimState before = ac_hud.state();
        const auto *parked = frontend.parked_airport();
        frontend.focus_map(*start_ap);
        const bool captured = frontend.capture_world(ac_hud, sky_clouds, win, tod_slot, &reg_atmo, world_qa_png);
        const auto &after = ac_hud.state();
        const bool stayed_put = before.lat_deg == after.lat_deg && before.lon_deg == after.lon_deg &&
            before.alt_msl_m == after.alt_msl_m && parked == frontend.parked_airport();
        if (!stayed_put) std::fprintf(stderr, "[WORLD] Map browsing moved the aircraft\n");
        return captured && stayed_put ? 0 : 1;
    }
    if (start_ap) {
        reg_atmo.sync_region(start_ap->lat, start_ap->lon);
        if (!interactive) ac_hud.teleport_to_airport(*start_ap, 1200.0, 145.0);
    } else if (!req_region.empty()) {
        const auto *reg = pack.find_region_by_id(req_region);
        const double lat = 0.5 * (reg->hdr.lat_min + reg->hdr.lat_max);
        const double lon = 0.5 * (reg->hdr.lon_min + reg->hdr.lon_max);
        reg_atmo.sync_region(lat, lon);
        ac_hud.reset_flight(lat, lon, pack.sample_elevation(lat, lon) + 1200.0, 0.0, 80.0, false);
        std::printf("[OPENSKY] Region '%s' has no runway; starting at its center.\n", req_region.c_str());
    }
    reg_atmo.update_refinement_center(ac_hud.state().lat_deg, ac_hud.state().lon_deg);
    profiler.startup_stage("initialize_flight");
    const auto &spawn = ac_hud.state();
    const WeatherSnapshot *baked0 = reg_atmo.has_weather() ? &reg_atmo.weather() : nullptr;
    const auto spawn_sun = simulation_sun(initial_time, spawn.lat_deg, spawn.lon_deg, tod_slot);
    sky_clouds.update_solar_and_weather(spawn.ground_m, tod_slot, 0.0, initial_time, spawn_sun,
                                      1.0f, wx_advance, baked0, nullptr, nullptr, reg_atmo.model_source());
    show_loading("OpenSky VFR - Starting Up", "Streaming coarse terrain horizon...", 0.55f);
    streamer.prewarm_coarse(sky_clouds.atmo().sun_dir);
    show_loading("OpenSky VFR - Starting Up", "Ready for flight.", 1.0f);
    Vec3 last_stream_sun = sky_clouds.atmo().sun_dir;
    profiler.startup_stage("terrain_coarse_prewarm");

    double sim_time = 0.0;
    double last_scenery_wind_time = -1.0;
    Vec2 scenery_wind_en{};
    float scenery_rain_mm_hr = 0.0f;
    uint64_t frame_idx = 1;
    struct AsyncPrepareResult {
        std::shared_ptr<const PackReader::WorldFrame> frame;
        WorldObjects::PreparedReanchor world_objs;
    };
    struct AsyncCrossingJob {
        bool active = false;
        bool stage2_streaming = false;
        double start_wall_t = 0.0;
        std::future<AsyncPrepareResult> cpu_future;
        AsyncPrepareResult prepared;
    } async_cross;
    auto bbox_contains_region = [](const PackReader::LoadedRegion &r, double lat, double lon) {
        return lat >= r.hdr.lat_min && lat <= r.hdr.lat_max &&
               lon >= r.hdr.lon_min && lon <= r.hdr.lon_max;
    };
    auto cancel_async_crossing = [&]() {
        if (async_cross.active) {
            if (async_cross.cpu_future.valid()) async_cross.cpu_future.wait();
            async_cross.cpu_future = {};
            async_cross.prepared = {};
            async_cross.active = false;
            async_cross.stage2_streaming = false;
        }
        objects.cancel_road_stream();
        objects.cancel_staged_reanchor_upload();
        streamer.cancel_async_transition();
    };
    auto transition_world = [&](double lat, double lon, const char *loading_title = nullptr,
                                bool preserve_weather = false) {
        cancel_async_crossing();
        if (loading_title) show_loading(loading_title, "Preparing world coordinates...", 0.20f);
        const auto next_frame = pack.prepare_world_frame(lat, lon, !promo_only);
        if (next_frame) {
            reg_atmo.finish_pending_initialization();
            objects.cancel_road_stream();
            pack.commit_world_frame(next_frame);
            vegetation.invalidate();
            if (loading_title) show_loading(loading_title, "Streaming coarse terrain & IGN PNOA...", 0.50f);
            streamer.invalidate_all_and_prewarm(sky_clouds.atmo().sun_dir);
            if (loading_title) show_loading(loading_title, "Loading local buildings, roads & traffic...", 0.78f);
            objects.on_reanchor();
            living_traffic.on_reanchor();
            sky_clouds.reset_temporal_history();
        }
        reg_atmo.sync_region(lat, lon);
        reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, !interactive_run && !preserve_weather, wx_advance);
        return next_frame != nullptr;
    };

    auto step_flight_world_transition = [&](double lat, double lon, double vel_e = 0.0, double vel_n = 0.0) -> bool {
        if (async_cross.active && async_cross.stage2_streaming) {
            objects.pump_staged_reanchor_upload();
            if (!reg_atmo.poll_pending_initialization()) return false;
            const double elapsed = PlatformWindow::now_sec() - async_cross.start_wall_t;
            if (!streamer.is_async_transition_ready(elapsed) || !objects.staged_reanchor_upload_ready()) return false;
            if (async_cross.prepared.frame) {
                objects.cancel_road_stream();
                pack.commit_world_frame(async_cross.prepared.frame);
                streamer.commit_async_transition();
                vegetation.invalidate();
                objects.commit_staged_reanchor_upload();
                living_traffic.on_reanchor();
                sky_clouds.reset_temporal_history();
                reg_atmo.sync_region(lat, lon);
                reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, false, wx_advance);
            } else {
                streamer.cancel_async_transition();
            }
            async_cross.prepared = {};
            async_cross.stage2_streaming = false;
            async_cross.active = false;
            return true;
        }
        if (async_cross.active && !async_cross.stage2_streaming) {
            if (async_cross.cpu_future.valid() &&
                async_cross.cpu_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
                async_cross.prepared = async_cross.cpu_future.get();
                async_cross.cpu_future = {};
                if (async_cross.prepared.frame) {
                    objects.begin_staged_reanchor_upload(std::move(async_cross.prepared.world_objs));
                    async_cross.stage2_streaming = true;
                    streamer.begin_async_transition(async_cross.prepared.frame, sky_clouds.atmo().sun_dir,
                                                    lat, lon, vel_e, vel_n);
                } else {
                    async_cross.active = false;
                }
            }
            return false;
        }
        const double anchor_drift_m = nspain::haversine_m(lat, lon, pack.anchor_lat(), pack.anchor_lon());
        const auto *flight_region = pack.find_region_at(lat, lon);
        const auto *anchor_region = pack.find_region_at(pack.anchor_lat(), pack.anchor_lon());
        const bool out_of_anchor_box = anchor_region && !bbox_contains_region(*anchor_region, lat, lon);
        const bool region_crossed = flight_region && flight_region != anchor_region && out_of_anchor_box;
        // Recenter before the aircraft approaches the edge of the 164 km
        // terrain square and loses the distant scenery in its forward view.
        const bool recenter = anchor_drift_m > 40000.0;
        if (recenter || region_crossed) {
            async_cross.active = true;
            async_cross.stage2_streaming = false;
            async_cross.start_wall_t = PlatformWindow::now_sec();
            async_cross.cpu_future = std::async(std::launch::async, [&pack, &objects, lat, lon, recenter]() {
                AsyncPrepareResult res;
                res.frame = pack.prepare_world_frame(lat, lon, !recenter);
                if (res.frame) res.world_objs = objects.prepare_reanchor_cpu(*res.frame);
                return res;
            });
        }
        return false;
    };

    double last_t = PlatformWindow::now_sec();
    double menu_weather_poll = -1.0;
    std::vector<double> frame_hist(60, 16.6);
    int hist_pos = 0;
    double cur_fps = 60.0, cur_avg_ms = 16.6, cur_p95_ms = 16.6;
    double present_deadline = 0.0;
    double paced_fps = 0.0;
    FlightFrameBudget frame_budget;
    bool terrain_workers_limited = false;
    double last_cpu_work_ms = 0.0;
    int last_queued_jobs = 0;
    const auto pace_present = [&](int limit) {
        if (limit <= 0 || (active_vsync && limit >= win.refresh_hz() - 1.5)) {
            paced_fps = 0.0;
            return;
        }
        const double period = 1.0 / limit;
        double now = PlatformWindow::now_sec();
        if (paced_fps != limit || present_deadline < now - period * 0.5) present_deadline = now;
        paced_fps = limit;
        if (present_deadline > now) {
            glFlush();
            PlatformWindow::sleep_sec(present_deadline - now);
            now = PlatformWindow::now_sec();
        }
        present_deadline = std::max(present_deadline + period, now + period * 0.45);
    };

    auto regime_fog_mult = [&]() -> float {
        const int clarity = ac_hud.graphics_settings().atmosphere_clarity;
        const float clarity_mult = (clarity == 0) ? 0.85f : (clarity == 1 ? 1.15f : 1.55f);
        switch (reg_atmo.regime()) {
            case WindRegime::CIERZO_NW:        return 0.72f * clarity_mult;
            case WindRegime::PYRENEAN_THERMAL: return 1.00f * clarity_mult;
            case WindRegime::FOEHN_SUR:        return 1.35f * clarity_mult;
            case WindRegime::KATABATIC_DAWN:   return 1.85f * clarity_mult;
            case WindRegime::CONVECTIVE_STORM: return 1.55f * clarity_mult;
            case WindRegime::WINTER_ICING:     return 1.70f * clarity_mult;
            default:                           break;
        }
        return clarity_mult;
    };

    auto step_flight = [&](double dt) {
        const double start = profiler.cpu_start();
        ac_hud.step_inputs_and_physics(win, dt, sky_clouds.atmo(), reg_atmo, sim_time);
        profiler.cpu_end(FlightProfiler::InputPhysics, start);
    };
    bool first_presented = false;
    struct RoutePlaybackUiState {
        bool active = false;
        bool playing = true;
        float speed = 1.0f;
        double cur_t = 0.0;
        double first_t = 0.0;
        double dur_t = 0.0;
        double seek_t = -1.0;
        bool saved_walking = false;
        bool saved_menu_open = true;
        double saved_sim_time = 0.0;
        FlightSimState saved_state{};
        RouteVideoRecording active_rec;
        GameFrontend::ReplayAction last_action = GameFrontend::ReplayAction::None;
    } route_play;
    const auto update_environment = [&](bool step_weather = true) {
        const double weather_start = profiler.cpu_start();
        const bool walking = frontend.walking();
        const auto &walker = frontend.walker();
        const auto &aircraft = ac_hud.state();
        const double lat = walking ? walker.lat : aircraft.lat_deg;
        const double lon = walking ? walker.lon : aircraft.lon_deg;
        const double cam_ground = walking ? walker.alt - 1.68 : aircraft.ground_m;
        const auto date_time = simulation_date_time(sim_time, season_override);
        const auto sun = simulation_sun(date_time, lat, lon, tod_slot);
        if (step_weather) {
            if ((frame_idx % 180) == 0) reg_atmo.sync_region(lat, lon);
            if (!walking) reg_atmo.update_refinement_center(aircraft.lat_deg, aircraft.lon_deg);
            reg_atmo.update_field(sun.direction, sim_time, false, wx_advance);
        }
        const WeatherSnapshot *bakedw = reg_atmo.has_weather() ? &reg_atmo.weather() : nullptr;
        Vec2 steer_wind_en{0.0f, 0.0f};
        bool have_steer_wind = false;
        if (reg_atmo.has_model()) {
            const double ref_e = (lon - pack.anchor_lon()) * pack.anchor_m_lon();
            const double ref_n = (lat - pack.anchor_lat()) * pack.anchor_m_lat();
            const auto l1 = reg_atmo.debug_sample(ref_e, ref_n, 1);
            const auto l2 = reg_atmo.debug_sample(ref_e, ref_n, 2);
            if (l1.valid && l2.valid) {
                steer_wind_en = {
                    0.56f * l1.wind_enu_mps.x + 0.44f * l2.wind_enu_mps.x,
                    0.56f * l1.wind_enu_mps.y + 0.44f * l2.wind_enu_mps.y
                };
                have_steer_wind = true;
            }
        }
        const double env_agl = std::max(0.0, (walking ? walker.alt : aircraft.alt_msl_m) - cam_ground);
        const Vec3 env_gnd_alb = pack.sample_imagery_rgb(lat, lon);
        const float env_water = pack.sample_surface(lat, lon).z;
        sky_clouds.update_solar_and_weather(cam_ground, tod_slot, sim_time, date_time, sun,
                                            regime_fog_mult(), wx_advance, bakedw,
                                            have_steer_wind ? &steer_wind_en : nullptr,
                                            &ac_hud.last_air(), reg_atmo.model_source(),
                                            env_gnd_alb, env_water, static_cast<float>(env_agl));
        streamer.set_sun_direction(sky_clouds.atmo().sun_dir);
        if (dot(sky_clouds.atmo().sun_dir, last_stream_sun) < 0.996f) {
            last_stream_sun = sky_clouds.atmo().sun_dir;
            streamer.invalidate_shadows();
        }
        profiler.cpu_end(FlightProfiler::Weather, weather_start);
    };

    PromoInspectMode promo_inspect_mode = PromoInspectMode::None;
    const char *promo_inspect_stage = nullptr;
    float promo_cdlod_debug_alpha = 0.0f;
    std::vector<QuadKey> promo_resident_keys;

    bool scenic_preparing = false;
    auto render_one_frame = [&](bool draw_hud, int max_new_tree_cells = 1, const std::string &save_png = "", float fov_deg = 50.0f, bool replay_hud = false, bool weather_model_overlay = false) {
        frame_idx++;
        profiler.start_frame(frame_idx, quality);
        double prepare_start = profiler.cpu_start();
        const FlightSimState &st = ac_hud.state();
        const GraphicsSettings &render_settings = ac_hud.graphics_settings();
        const bool adaptive = quality == 0 && (render_settings.fps_limit == 60 || (quick_profile && !fixed_profile)) &&
                              (interactive_run || promo_clip == "engine_load_balancing" || (quick_profile && !fixed_profile));
        const double pkg_temp_c = adaptive ? FlightProfiler::sample_package_temp_c() : -1.0;
        const int eff_pixel_pct = frame_budget.start(adaptive, scenic_preparing ? 45 : render_settings.pixel_percent,
                                                     PlatformWindow::now_sec(), frame_idx,
                                                     last_cpu_work_ms, last_queued_jobs, pkg_temp_c);
        const FlightBudgetDecision &budget_dec = frame_budget.decision();
        const bool worker_limit = budget_dec.limit_terrain_workers;
        if (terrain_workers_limited != worker_limit) {
            terrain_workers_limited = worker_limit;
            streamer.limit_workers(terrain_workers_limited);
        }
        const bool walking = frontend.walking() && !route_play.active;
        const auto &walker = frontend.walker();
        const double lat = walking ? walker.lat : st.lat_deg;
        const double lon = walking ? walker.lon : st.lon_deg;
        const double cam_e = (lon - pack.anchor_lon()) * pack.anchor_m_lon();
        const double cam_n = (lat - pack.anchor_lat()) * pack.anchor_m_lat();
        const double cam_alt = walking ? walker.alt : st.alt_msl_m;
        const double cam_ground = walking ? walker.alt - 1.68 : st.ground_m;
        const double cam_agl = std::max(0.0, cam_alt - cam_ground);
        if (!promo_only) {
            pack.set_online_camera(lat, lon);
            // Rank PNOA downloads by the nearer of the aircraft and a point ~25 s ahead (capped 4 km)
            // so imagery is fetched in front of the nose, not behind the tail.
            const double vel_e = walking ? 0.0 : st.vel_east_mps;
            const double vel_n = walking ? 0.0 : st.vel_north_mps;
            const double v_len = std::hypot(vel_e, vel_n);
            if (v_len > 8.0) {
                const double ahead_m = std::min(4000.0, v_len * 25.0);
                const double ahead_lat = lat + (vel_n / v_len) * ahead_m / pack.anchor_m_lat();
                const double ahead_lon = lon + (vel_e / v_len) * ahead_m / pack.anchor_m_lon();
                pack.set_online_lookahead(ahead_lat, ahead_lon, true);
            } else {
                pack.set_online_lookahead(lat, lon, false);
            }
        }

        sky_clouds.resize_if_needed(output_w, output_h, quality,
                                    eff_pixel_pct, render_settings.aa_mode,
                                    render_settings.weather_detail, render_settings.cloud_res_percent);
        if (render_settings.anisotropy != active_aniso) {
            active_aniso = render_settings.anisotropy;
            streamer.set_anisotropy(active_aniso);
            terrain.set_anisotropy(active_aniso);
            objects.set_anisotropy(active_aniso);
        }
        profiler.cpu_end(FlightProfiler::Prepare, prepare_start);
        const LocalAirSample &air_now = ac_hud.last_air();
        const Vec2 local_wind_en{static_cast<float>(air_now.wind_east_mps), static_cast<float>(air_now.wind_north_mps)};
        const auto surface_air = quality == 2 ? reg_atmo.sample_published_at(lat, lon, cam_ground + 10.0) : std::nullopt;
        const auto &scenery_air = surface_air ? *surface_air : air_now;
        const Vec2 scenery_wind_target{static_cast<float>(scenery_air.wind_east_mps), static_cast<float>(scenery_air.wind_north_mps)};
        const float scenery_rain_target = static_cast<float>(scenery_air.precipitation_mm_hr) * (1.0f - scenery_air.snow_factor);
        const double wind_dt = sim_time - last_scenery_wind_time;
        if (last_scenery_wind_time < 0.0 || wind_dt < 0.0) {
            scenery_wind_en = scenery_wind_target;
            scenery_rain_mm_hr = scenery_rain_target;
        } else {
            const float blend = static_cast<float>(-std::expm1(-wind_dt / 1.2));
            scenery_wind_en = scenery_wind_en + (scenery_wind_target - scenery_wind_en) * blend;
            scenery_rain_mm_hr = std::lerp(scenery_rain_mm_hr, scenery_rain_target, blend);
        }
        last_scenery_wind_time = sim_time;
        streamer.begin_frame(frame_idx, promo_only);
        streamer.refine_online_pages(PlatformWindow::now_sec());
        // Frame-time-budgeted upload cap; drains PBO staging smoothly without frame stalls.
        const int res_n = streamer.resident_pages();
        const int steady_up = (res_n < 96) ? 2 : 1;
        const int max_up = streamer.has_async_transition() ? 2 :
                           (adaptive ? (res_n < 32 ? 2 : budget_dec.max_uploads) : steady_up);
        const double up_budget_ms = adaptive ? (streamer.has_async_transition() ? 0.90 : budget_dec.upload_budget_ms) :
                                    (quality == 0 ? 0.38 :
                                    (streamer.has_async_transition() ? 1.10 : (quality == 1 ? 0.55 : 0.85)));
        profiler.begin(FlightProfiler::Upload);
        streamer.pump_gpu_uploads(static_cast<float>(sim_time), max_up, up_budget_ms);
        profiler.end(FlightProfiler::Upload);
        prepare_start = profiler.cpu_start();

        // Camera basis: Heading 0 = North (-Z), Heading 90 = East (+X)
        Mat4 ac_rot = Mat4::rotate_yxz(
            static_cast<float>(-st.heading_deg * DEG2RAD_D),
            static_cast<float>(st.pitch_deg * DEG2RAD_D),
            static_cast<float>(-st.roll_deg * DEG2RAD_D)
        );
        const Vec2 shake_rot = (!walking && st.view_mode == 0 && !st.paused) ? ac_hud.cockpit_shake_rot() : Vec2{0.0f, 0.0f};
        const Vec3 look_feel = (!walking && st.view_mode == 0 && !st.paused && render_settings.head_motion_mode > 0)
            ? ac_hud.cockpit_look_feel() : Vec3{0.0f, 0.0f, 0.0f};
        Mat4 look_rot = Mat4::rotate_yxz(
            (st.look_yaw_deg + look_feel.x) * DEG2RAD_F,
            (st.look_pitch_deg + shake_rot.x + look_feel.y) * DEG2RAD_F,
            (shake_rot.y + look_feel.z) * DEG2RAD_F
        );
        Mat4 cam_rot = ac_rot * look_rot;
        Vec3 cam_off{0.0f, 0.0f, 0.0f};
        if (walking) {
            cam_rot = Mat4::rotate_yxz(float(-walker.heading * DEG2RAD_D), float(walker.pitch * DEG2RAD_D), 0);
            fov_deg = 46.0f; // Natural human-eye perspective (~74 deg horizontal on 16:9, no wide-angle fisheye!)
        } else if (st.view_mode == 0) {
            if (std::abs(fov_deg - 50.0f) < 0.05f) {
                const float spd_breath = (!st.paused && render_settings.head_motion_mode > 0)
                    ? static_cast<float>(std::clamp((st.speed_mps - 25.0) / 45.0, 0.0, 1.0)) * 1.4f
                    : 0.0f;
                // Mouse wheel can zoom the cockpit view without touching the saved Settings FOV.
                const float base_fov = st.cockpit_fov_zoom_deg >= 0.0f
                    ? st.cockpit_fov_zoom_deg : static_cast<float>(render_settings.cockpit_fov_deg);
                fov_deg = std::clamp(base_fov + spd_breath, 16.0f, 74.0f);
            }
            const Vec3 shk = st.paused ? Vec3{0.0f, 0.0f, 0.0f} : ac_hud.cockpit_shake_pos();
            Vec4 co = ac_rot.mul({st.seat_lat_m + shk.x, COCKPIT_EYE_HEIGHT_M + st.seat_height_m + shk.y, -st.seat_fore_m + shk.z, 0.0f});
            cam_off = {co.x, co.y, co.z};
        } else if (st.view_mode == 1) {
            Vec4 co = cam_rot.mul({0.0f, 1.65f, st.chase_dist_m, 0.0f});
            cam_off = {co.x, co.y, co.z};
        } else if (st.view_mode == 2 && topdown_dir.empty()) {
            Vec4 co = ac_rot.mul({st.free_cam_off_m.x, st.free_cam_off_m.y, st.free_cam_off_m.z, 0.0f});
            cam_off = {co.x, co.y, co.z};
        }
        Mat4 cam_world = Mat4::translate(cam_off) * cam_rot;
        Mat4 view = cam_world.inverse();
        const float aspect = static_cast<float>(output_w) / output_h;
        Mat4 proj = Mat4::perspective_reverse_z(fov_deg * DEG2RAD_F, aspect, walking ? 0.075f : (st.view_mode == 1 ? 0.25f : 0.12f));
        const Mat4 native_cockpit_vp = proj * view;
        // Cover the internal scene pixel footprint over eight frames for TAA modes.
        if (render_settings.aa_mode > 0 && sky_clouds.scene_w() > 0 && sky_clouds.scene_h() > 0) {
            auto halton = [](uint64_t n, uint32_t base) {
                float f = 1.0f, value = 0.0f;
                while (n > 0) {
                    f /= static_cast<float>(base);
                    value += f * static_cast<float>(n % base);
                    n /= base;
                }
                return value;
            };
            uint64_t sample = ((frame_idx - 1) % 8) + 1;
            float jx = (halton(sample, 2) - 0.5f) * 2.0f / static_cast<float>(sky_clouds.scene_w());
            float jy = (halton(sample, 3) - 0.5f) * 2.0f / static_cast<float>(sky_clouds.scene_h());
            proj.m[8] -= jx;
            proj.m[9] -= jy;
        }
        Mat4 vp = proj * view;
        Mat4 inv_vp = vp.inverse();
        Frustum frustum = Frustum::from_vp_reverse_z(vp);

        profiler.cpu_end(FlightProfiler::Prepare, prepare_start);

        // F3-only 2048x2048 real-time sun shadow map before opaque scene pass
        if (!cockpit_qa && quality >= 2) {
            const Vec4 cf_sh = cam_rot.mul({0.0f, 0.0f, -1.0f, 0.0f});
            objects.render_sun_shadow_map(
                cam_e, cam_n, cam_alt, {cf_sh.x, cf_sh.y, cf_sh.z}, sky_clouds.atmo(), quality,
                [&](GLuint prog, GLint u_model, GLint u_use_model) {
                    if (walking) {
                        const auto &p = frontend.parking_spot();
                        const Vec3 off{float((p.lon - lon) * pack.anchor_m_lon()), float(p.alt - cam_alt),
                                       float((lat - p.lat) * pack.anchor_m_lat())};
                        ac_hud.render_aircraft_shadow(prog, u_model, u_use_model, off, float(p.heading), 0.0f, 0.0f);
                    } else if (!weather_model_video && !weather_overhead_capture) {
                        ac_hud.render_aircraft_shadow(prog, u_model, u_use_model, cam_off,
                                                      static_cast<float>(st.heading_deg),
                                                      static_cast<float>(st.pitch_deg),
                                                      static_cast<float>(st.roll_deg));
                    }
                }
            );
        }

        // Initialize reverse-Z depth before submitting opaque geometry.
        const double t_p0 = PlatformWindow::now_sec();
        sky_clouds.begin_scene_pass();
        const double t_p1 = PlatformWindow::now_sec();

        // 2. Smooth Continuous CDLOD Quadtree Terrain + 16-Pattern Array + Cliffs + IBL Reflections + Peak Fog + RT Night!
        profiler.begin(FlightProfiler::Terrain);
        TerrainGrassZone grass_zone{};
        double nearest_runway_m = 1200.0;
        auto consider_grass_runway = [&](const AirportRunway &rw) {
            const double ax = (rw.lon_a - pack.anchor_lon()) * pack.anchor_m_lon();
            const double an = (rw.lat_a - pack.anchor_lat()) * pack.anchor_m_lat();
            const double bx = (rw.lon_b - pack.anchor_lon()) * pack.anchor_m_lon();
            const double bn = (rw.lat_b - pack.anchor_lat()) * pack.anchor_m_lat();
            const double de = bx - ax, dn = bn - an;
            const double len = std::hypot(de, dn);
            if (len < 100.0) return;
            const double axis_e = de / len, axis_n = dn / len;
            const double t = std::clamp(((cam_e - ax) * axis_e + (cam_n - an) * axis_n) / len, 0.0, 1.0);
            const double dist = std::hypot(cam_e - (ax + de * t), cam_n - (an + dn * t));
            if (dist >= nearest_runway_m) return;
            nearest_runway_m = dist;
            grass_zone.center_en = {static_cast<float>((ax + bx) * 0.5), static_cast<float>((an + bn) * 0.5)};
            grass_zone.axis_en = {static_cast<float>(axis_e), static_cast<float>(axis_n)};
            grass_zone.half_length_m = static_cast<float>(len * 0.5 + 70.0);
            grass_zone.runway_half_width_m = static_cast<float>(rw.width_m * 0.5);
            grass_zone.outer_half_width_m = static_cast<float>(std::max(45.0, rw.width_m * 0.5 + 78.0));
            std::string surface = rw.surface;
            for (char &ch : surface) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            grass_zone.grass_runway = surface.find("grass") != std::string::npos || surface.find("turf") != std::string::npos;
        };
        for (const AirportInfo &airport : pack.airports()) {
            if (airport.runways.empty()) {
                consider_grass_runway({airport.rwy_lat_a, airport.rwy_lon_a, airport.rwy_elev_a,
                                       airport.rwy_lat_b, airport.rwy_lon_b, airport.rwy_elev_b,
                                       airport.rwy_width_m, airport.surface});
            } else {
                for (const AirportRunway &rw : airport.runways) consider_grass_runway(rw);
            }
        }
        if (nearest_runway_m >= 1200.0) grass_zone = {};
        const Vec4 terrain_wx_env{
            ac_hud.ground_wetness(),
            ac_hud.last_air().snow_factor,
            ac_hud.last_air().lightning_flash,
            std::max(reg_atmo.weather().storm_int, sky_clouds.atmo().precip)
        };
        const int q_to_detail = (quality == 0) ? 0 : (quality == 1 ? 2 : 3);
        const int q_to_world  = (quality == 0) ? 0 : (quality == 1 ? 2 : 4);
        const int eff_terrain_q = render_settings.terrain_detail == 0
            ? q_to_detail : std::clamp(render_settings.terrain_detail - 1, 0, 3);
        const int eff_veg_q = render_settings.vegetation_detail == 0
            ? q_to_detail : std::clamp(render_settings.vegetation_detail - 1, 0, 3);
        const int base_world_q = render_settings.world_detail == 0 ? q_to_world :
             (render_settings.world_detail == 4 ? 4 : render_settings.world_detail - 1);
        const int eff_world_q = budget_dec.reduce_distant_detail ? 0 : base_world_q;
        terrain.update_and_render(
            streamer, vp, frustum,
            cam_e, cam_n, cam_alt, cam_agl,
            walking ? 0 : st.vel_east_mps, walking ? 0 : st.vel_north_mps,
            sky_clouds.atmo().sun_dir,
            sky_clouds.atmo().haze_cool, sky_clouds.atmo().haze_warm,
            sky_clouds.atmo().haze_density, sky_clouds.atmo().cloud_cov,
            static_cast<float>(sim_time), scenery_wind_en, sky_clouds.refl_env_tex(), quality,
            reg_atmo.weather().season, reg_atmo.weather().snowline_m,
            render_settings.terrain_lod_percent, grass_zone, terrain_wx_env,
            eff_terrain_q, eff_veg_q, budget_dec.terrain_lod_scale, promo_cdlod_debug_alpha,
            objects.sun_shadow_tex(), &objects.sun_shadow_vp(), objects.sun_shadow_bounds(), scenery_rain_mm_hr
        );
        profiler.end(FlightProfiler::Terrain);
        const double t_p2 = PlatformWindow::now_sec();

        profiler.begin(FlightProfiler::Sky);
        sky_clouds.draw_sky_background(inv_vp);
        profiler.end(FlightProfiler::Sky);

        // 3. Static world geometry (settlements, hangars, roads & volumetric airfield trees) BEFORE cloud depth capture
        // so high-altitude airfields & city towers properly occlude clouds behind them, while moving aircraft/ships
        // draw after the copy so moving silhouettes never leave holes in cloud temporal history.
        profiler.begin(FlightProfiler::World);
        if (!cockpit_qa) {
            objects.update_and_render(
                vp, frustum, cam_e, cam_n, cam_alt,
                sky_clouds.atmo(), static_cast<float>(sim_time), local_wind_en, sky_clouds.refl_env_tex(), quality,
                max_new_tree_cells, eff_world_q, budget_dec.city_dist_scale, base_world_q, budget_dec.city_detail_headroom,
                ac_hud.ground_wetness()
            );
            if (topdown_dir.empty()) {
                const Vec4 cam_fwd = cam_rot.mul({0.0f, 0.0f, -1.0f, 0.0f});
                const float veg_fwd_e = walking ? cam_fwd.x : static_cast<float>(std::sin(st.heading_deg * DEG2RAD_D));
                const float veg_fwd_n = walking ? -cam_fwd.z : static_cast<float>(std::cos(st.heading_deg * DEG2RAD_D));
                vegetation.update_around(pack, lat, lon, static_cast<float>(cam_agl), eff_veg_q, veg_fwd_e, veg_fwd_n);
                vegetation.draw(
                    vp, Vec3{static_cast<float>(cam_e), static_cast<float>(cam_alt), static_cast<float>(cam_n)},
                    sky_clouds.atmo(), static_cast<float>(cam_agl),
                    static_cast<float>(std::fmod(sim_time * 1.1, 2.0 * PI_D)),
                    streamer.transition_time(), scenery_wind_en, reg_atmo.weather().season, reg_atmo.weather().snowline_m, eff_veg_q,
                    budget_dec.veg_density_scale, objects.mtn_gi_tex(), objects.mtn_gi_bounds(),
                    quality == 2 ? objects.dem_tex() : 0, objects.dem_bounds(),
                    &frustum
                );
            }
        }
        profiler.end(FlightProfiler::World);
        const double t_p3 = PlatformWindow::now_sec();

        profiler.begin(FlightProfiler::CloudDepth);
        sky_clouds.capture_cloud_occlusion_depth();
        profiler.end(FlightProfiler::CloudDepth);
        const double t_p4 = PlatformWindow::now_sec();

        // 4. Living AI aircraft/maritime traffic + C172S interior/exterior GLBs (after CloudDepth so moving silhouettes never ghost in cloud history).
        profiler.begin(FlightProfiler::Aircraft);
        if (!cockpit_qa) {
            living_traffic.update_and_render(vp, cam_e, cam_n, cam_alt, sky_clouds.atmo(), static_cast<float>(sim_time), eff_world_q);
        }
        const bool native_cockpit = !walking && st.view_mode == 0 && render_settings.cockpit_native;
        const bool use_ext_ssr = (quality == 2 && sky_clouds.post_history_valid());
        const Mat4 ext_refl_vp = use_ext_ssr
            ? (sky_clouds.prev_vp() * Mat4::translate(sky_clouds.prev_cam_delta(cam_e, cam_n, cam_alt)))
            : Mat4{};
        const GLuint ext_hdr_tex = use_ext_ssr ? sky_clouds.world_hdr_tex() : 0;
        const Mat4 *ext_refl_vp_ptr = use_ext_ssr ? &ext_refl_vp : nullptr;
        if (walking) {
            const auto &p = frontend.parking_spot();
            const Vec3 offset{float((p.lon - lon) * pack.anchor_m_lon()), float(p.alt - cam_alt),
                              float((lat - p.lat) * pack.anchor_m_lat())};
            ac_hud.sync_walkaround_damage(frontend.care());
            ac_hud.render_parked_aircraft(vp, offset, float(p.heading), sky_clouds.atmo(), sky_clouds.refl_env_tex(),
                                          0, ext_hdr_tex, ext_refl_vp_ptr);
        } else if (!native_cockpit && !weather_model_video && !weather_overhead_capture)
            ac_hud.render_aircraft_3d(vp, cam_off, sky_clouds.atmo(), sky_clouds.refl_env_tex(), static_cast<float>(sim_time),
                                      false, 0, 0, ext_hdr_tex, ext_refl_vp_ptr);
        // 4b. Lightweight 3D exterior precipitation streaks (rain/snow past cockpit; 0 cost when dry!)
        if (topdown_dir.empty()) {
            ac_hud.render_precip_streaks(
                vp, Vec3{static_cast<float>(cam_e), static_cast<float>(cam_alt), static_cast<float>(-cam_n)},
                Vec3{cam_rot.m[0], cam_rot.m[1], cam_rot.m[2]},
                Vec3{cam_rot.m[4], cam_rot.m[5], cam_rot.m[6]},
                sky_clouds.atmo(), static_cast<float>(sim_time), walking);
        }
        profiler.end(FlightProfiler::Aircraft);
        const double t_p5 = PlatformWindow::now_sec();

        // 5. Quarter-Res Temporally Reprojected Physics-Coupled 3D Volumetric Clouds + Valley Fog + Rain Shafts + AgX/LUT Post
        profiler.begin(FlightProfiler::CloudsPost);
        const float valley_fog = (reg_atmo.regime() == WindRegime::KATABATIC_DAWN) ? 0.92f
            : ((reg_atmo.regime() == WindRegime::WINTER_ICING || reg_atmo.regime() == WindRegime::CONVECTIVE_STORM) ? 0.34f
            : (air_now.relative_humidity > 0.86 ? static_cast<float>((air_now.relative_humidity - 0.86) * 4.0) : 0.0f));
        const Vec4 cloud_wx_fx{valley_fog, air_now.snow_factor, air_now.lightning_flash, reg_atmo.weather().storm_int};
        sky_clouds.render_clouds_and_post(
            vp, inv_vp, native_cockpit_vp, Vec3{cam_rot.m[8], cam_rot.m[9], cam_rot.m[10]}, cam_e, cam_n, cam_alt,
            terrain.cloud_noise_tex(), terrain.cloud_vol_tex(), terrain.cloud_detail_tex(), terrain.lut_tex(),
            reg_atmo.field_tex(), reg_atmo.terrain_field_tex(), reg_atmo.domain_bounds(),
            reg_atmo.local_field_tex(), reg_atmo.local_terrain_tex(), reg_atmo.local_domain_bounds(),
            static_cast<float>(sim_time), cloud_wx_fx, budget_dec.cloud_step_scale,
            reg_atmo.previous_field_tex(), reg_atmo.previous_local_field_tex(), reg_atmo.field_blend(sim_time)
        );
        profiler.end(FlightProfiler::CloudsPost);

        // The cockpit bypasses scene downscaling and TAA jitter. It is rendered
        // at output resolution over the reconstructed terrain/sky, with a small
        // reverse-Z depth attachment and the same AgX/Spain LUT transform.
        if (native_cockpit) {
            profiler.begin(FlightProfiler::NativeCockpit);
            sky_clouds.begin_native_cockpit_pass();
            ac_hud.render_aircraft_3d(native_cockpit_vp, cam_off, sky_clouds.atmo(),
                                      sky_clouds.refl_env_tex(), static_cast<float>(sim_time),
                                      true, terrain.lut_tex(), sky_clouds.world_hdr_tex());
            glDepthMask(GL_TRUE);
            glDisable(GL_DEPTH_TEST);
            profiler.end(FlightProfiler::NativeCockpit);
        }

        // 6. Crisp Aviation HUD & Live Streaming + Mesoscale Wind Profiler
        profiler.begin(FlightProfiler::Hud);
        const StreamStats stream = (draw_hud || profiler.enabled() || adaptive) ? streamer.stats() : StreamStats{};
        last_queued_jobs = stream.queued_jobs;
        if (draw_hud && walking) frontend.draw_walk(ac_hud, win, &reg_atmo);
        else if (draw_hud) {
            const bool debug_active = profiler.overlay() || weather_debug_level >= 0 || physics_debug ||
                                      promo_inspect_mode != PromoInspectMode::None;
            DebugOverlayView debug{};
            debug.profiler = profiler.overlay() ? &profiler : nullptr;
            debug.weather_level = weather_debug_level;
            debug.physics = physics_debug;
            debug.projection_view = vp;
            debug.aircraft_rotation = ac_rot;
            debug.east_m = cam_e;
            debug.north_m = cam_n;
            debug.simulation_time_s = sim_time;
            debug.weather_volume_3d = weather_model_overlay;
            debug.promo_mode = promo_inspect_mode;
            debug.promo_stage = promo_inspect_stage;
            debug.budget = &budget_dec;
            debug.quality = quality;
            debug.scene_w = sky_clouds.scene_w();
            debug.scene_h = sky_clouds.scene_h();
            debug.out_w = output_w;
            debug.out_h = output_h;
            debug.total_bldgs = objects.total_buildings();
            debug.active_cars = objects.active_cars();
            debug.city_regions = objects.active_city_regions();
            debug.city_chunks = objects.streamed_city_chunks();
            debug.pnoa_hits = pack.online_tiles_used();
            debug.pnoa_new = pack.online_tiles_fetched();
            debug.cur_fps = cur_fps;
            debug.cur_avg_ms = cur_avg_ms;
            debug.cur_p95_ms = cur_p95_ms;
            const auto *reg_now = pack.find_region_at(lat, lon);
            debug.region_id = reg_now ? reg_now->region_id.c_str() : "es_aragon_pyrenees";
            debug.stream = stream;
            debug.cdlod = terrain.last_stats();
            debug.cdlod_debug_alpha = promo_cdlod_debug_alpha;
            if (promo_inspect_mode == PromoInspectMode::TileStreaming) {
                promo_resident_keys = streamer.resident_keys_snapshot();
                debug.resident_keys = &promo_resident_keys;
            }
            ac_hud.render_hud(
                output_w, output_h, sky_clouds.atmo(), reg_atmo,
                stream, terrain.last_stats(),
                quality, objects.total_buildings(),
                cur_fps, cur_avg_ms, cur_p95_ms,
                (reg_atmo.has_weather() && !reg_atmo.manual_weather_override()) ? &reg_atmo.weather() : nullptr,
                reg_atmo.regime_name(), weather_source_label(reg_atmo.model_source()),
                show_diagnostics, debug_active ? &debug : nullptr
            );
            if (promo_inspect_mode == PromoInspectMode::None)
                frontend.draw_navigation(ac_hud, win);
        }
        if (!walking && st.view_mode == 0 && !st.menu_open && !route_play.active) {
            const PixelRect pr = win.presentation_rect(GAME_OUTPUT_W, GAME_OUTPUT_H);
            const float ux = (static_cast<float>(win.mouse_x() - pr.x)) * (static_cast<float>(GAME_OUTPUT_W) / std::max(1, pr.w));
            const float uy = (static_cast<float>(win.mouse_y() - pr.y)) * (static_cast<float>(GAME_OUTPUT_H) / std::max(1, pr.h));
            const bool ui_blk = draw_hud && frontend.tutorial_open() &&
                                ux >= 1340 && ux <= 1900 && uy >= 24 && uy <= 400;
            ac_hud.render_cockpit_interaction(output_w, output_h, win, static_cast<float>(sim_time), true, ui_blk);
        } else if (replay_hud && route_play.active) {
            route_play.last_action = frontend.draw_replay_bar(
                ac_hud, win, route_play.active_rec.title,
                route_play.cur_t, route_play.dur_t,
                route_play.playing, route_play.speed, ac_hud.state().view_mode,
                &route_play.seek_t);
        }
        if ((weather_model_overlay || weather_model_debug) && promo_inspect_mode == PromoInspectMode::None)
            ac_hud.render_weather_model_overlay(output_w, output_h, reg_atmo, vp, cam_e, cam_n, sim_time);
        profiler.end(FlightProfiler::Hud);
        const double t_p6 = PlatformWindow::now_sec();
        last_cpu_work_ms = (t_p6 - t_p0) * 1000.0;
        if (last_cpu_work_ms > 45.0) {
            std::printf("[SLOW-FRAME F%llu] total=%.1fms (sky=%.1f terr=%.1f world=%.1f cdepth=%.1f air+tr=%.1f cld+ckpt+hud=%.1f)\n",
                        static_cast<unsigned long long>(frame_idx), (t_p6 - t_p0) * 1000.0,
                        (t_p1 - t_p0) * 1000.0, (t_p2 - t_p1) * 1000.0, (t_p3 - t_p2) * 1000.0,
                        (t_p4 - t_p3) * 1000.0, (t_p5 - t_p4) * 1000.0, (t_p6 - t_p5) * 1000.0);
        }
        if (promo_only) {
            frame_budget.finish();
            if (adaptive) frame_budget.presented(PlatformWindow::now_sec());
            double gpu_sum_ms = 0.0;
            if (profiler.enabled()) {
                const auto &gms = profiler.latest_gpu_ms();
                for (int pi = 0; pi < FlightProfiler::PassCount; ++pi) {
                    if (gms[pi] > 0.0) gpu_sum_ms += gms[pi];
                }
            }
            const double meas_ms = (adaptive && budget_dec.gpu_ema_ms > 0.2) ? budget_dec.gpu_ema_ms : gpu_sum_ms;
            if (meas_ms > 0.2) {
                cur_avg_ms = cur_avg_ms * 0.72 + meas_ms * 0.28;
                cur_fps = std::clamp(1000.0 / cur_avg_ms, 1.0, 60.0);
                cur_p95_ms = std::max(cur_avg_ms * 1.04, meas_ms);
            }
        }
        if (!save_png.empty()) {
            if (!PlatformWindow::save_framebuffer_png(save_png, output_w, output_h))
                std::fprintf(stderr, "[CAPTURE] Could not save %s\n", save_png.c_str());
        }
        if (promo_only) {
            // Keep capture frames on the GPU without presenting a desktop window.
            glFlush();
        } else {
            const PixelRect viewport = win.presentation_rect(output_w, output_h);
            const double blit_start = profiler.cpu_start();
            sky_clouds.present(viewport.x, viewport.y, viewport.w, viewport.h, win.width(), win.height());
            profiler.cpu_end(FlightProfiler::Present, blit_start);
            frame_budget.finish();
            if (interactive_run) pace_present(render_settings.fps_limit);
            if (quick_profile && !uncapped_profile) pace_present(60);
            const double present_start = profiler.cpu_start();
            if (offscreen) glFlush();
            else win.swap_buffers();
            if (adaptive) frame_budget.presented(PlatformWindow::now_sec());
            profiler.cpu_end(FlightProfiler::Present, present_start);
        }
        if (profiler.enabled()) {
            profiler.end_frame(stream, reg_atmo.work_stats(), pack, terrain.last_stats().max_active_lod,
                               sky_clouds.scene_w(), sky_clouds.scene_h(), terrain_workers_limited);
        }
        if (!first_presented) {
            profiler.startup_stage("first_present");
            first_presented = true;
        }
    };

    // Captures can intentionally advance the world clock without accepting player input.
    const auto capture_frame = [&](double elapsed, bool draw_hud, int tree_budget = 1,
                                   const std::string &png = "", float fov = 50.0f,
                                   bool weather_model_overlay = false) {
        sim_time += elapsed;
        update_environment();
        render_one_frame(draw_hud, tree_budget, png, fov, false, weather_model_overlay);
    };

    if (paired_weather_timelapse) {
        if (!start_ap) return 1;
        // Keep the 60 Hz aircraft/weather integration; only the expensive paired
        // UI/cockpit render sampling is reduced for long QA timelapses.
        constexpr int fps = 15;
        constexpr double seconds_per_frame = 60.0;
        constexpr double flight_step = 1.0 / 60.0;
        constexpr int flight_ticks_per_weather_update = 45;
        constexpr int flight_ticks_per_frame = static_cast<int>(seconds_per_frame / flight_step);
        constexpr double heading = 155.0;
        constexpr double airspeed = 100.0;
        const double altitude = std::max(3200.0, start_ap->elev_m + 1200.0);
        const auto output = std::filesystem::path(weather_map_timelapse_dir);
        std::filesystem::create_directories(output / "world");
        std::filesystem::create_directories(output / "flight");
        std::ofstream trace(output / "samples.csv");
        if (!trace) return 1;
        trace << "frame,simulation_seconds,weather_generation,latitude,longitude,altitude_msl_m,regional_cloud_pct,regional_mean_rain_mm_hr,regional_rainy_cells_pct,local_rainy_cells_pct\n";
        frontend.set_demo_view(0, start_ap->lat, start_ap->lon, 1.0f, start_ap->id, false);
        frontend.focus_weather(reg_atmo.map_grid().geo);
        ac_hud.reset_flight(start_ap->lat, start_ap->lon, altitude, heading, airspeed, false);
        ac_hud.state().view_mode = 0;
        ac_hud.state().menu_open = ac_hud.state().paused = false;
        update_environment();
        // Give the ordinary terrain streamer a continuous first view to fill.
        render_one_frame(false, 4);
        streamer.flush_pending_sync(64, 1.0);
        const auto rainy_area = [](const WeatherMapGrid &grid) {
            if (grid.pixels.empty()) return 0.0;
            size_t count = 0;
            for (size_t i = 3; i < grid.pixels.size(); i += 4)
                count += grid.pixels[i] > 0x3266; // RGBA16F rain above 0.2 mm/h
            return 400.0 * count / grid.pixels.size();
        };
        const int frames = fps * weather_video_seconds;
        for (int frame = 0; frame < frames; ++frame) {
            if (frame > 0) {
                for (int tick = 1; tick <= flight_ticks_per_frame; ++tick) {
                    const auto &state = ac_hud.jsb_state();
                    const double roll = std::clamp(std::remainder(heading - state.heading_deg, 360.0) / 28.0, -0.50, 0.50);
                    const double target_vsi = std::clamp((altitude - state.alt_msl_m) * 0.025, -3.0, 3.0);
                    const double pitch = std::clamp((target_vsi - state.vsi_mps) * 0.18, -0.40, 0.40);
                    const double throttle = std::clamp(0.68 + (airspeed - state.ias_kt) * 0.035, 0.28, 1.0);
                    sim_time += flight_step;
                    ac_hud.step_autonomous_assist(flight_step, roll, pitch, throttle, 0.0,
                                                 sky_clouds.atmo(), reg_atmo, sim_time);
                    if (tick % flight_ticks_per_weather_update == 0) {
                        // Snap exact weather cadence boundaries to the QA tick schedule.
                        sim_time = (frame - 1) * seconds_per_frame + tick * flight_step;
                        update_environment();
                    }
                }
            }
            const auto &state = ac_hud.jsb_state();
            if (state.on_ground || ac_hud.state().paused) {
                std::fprintf(stderr, "[WEATHER-PAIR] Scripted flight stopped at T+%.1f s\n", sim_time);
                return 1;
            }
            step_flight_world_transition(state.lat_deg, state.lon_deg, state.vel_east_mps, state.vel_north_mps);
            char name[32];
            std::snprintf(name, sizeof(name), "weather_%04d.png", frame);
            const auto cockpit_path = output / "flight" / name;
            render_one_frame(true, 4, cockpit_path.string());
            if (!std::filesystem::exists(cockpit_path) ||
                !frontend.capture_world(ac_hud, sky_clouds, win, tod_slot, &reg_atmo,
                                        (output / "world" / name).string(), sim_time)) return 1;
            const auto &map = reg_atmo.map_grid();
            trace << frame << ',' << sim_time << ',' << reg_atmo.model_generation() << ',' <<
                state.lat_deg << ',' << state.lon_deg << ',' << state.alt_msl_m << ',' <<
                map.mean_cloud * 100.0f << ',' << map.mean_precip_mm_hr << ',' << rainy_area(map) << ',' <<
                rainy_area(reg_atmo.local_map_grid()) << '\n';
            if (frame % fps == 0 || frame + 1 == frames) {
                std::printf("[WEATHER-PAIR] Frame %d/%d, T+%.0f s, generation %llu\n",
                    frame + 1, frames, sim_time, static_cast<unsigned long long>(reg_atmo.model_generation()));
                trace.flush();
            }
        }
        profiler.finish();
        return 0;
    }

    if (quick_profile) {
        tod_slot = (weather_arg == "fog") ? 0 : 2;
        const int profile_frames = is_catalan_scenery_pack(req_region) ? 600 : 240;
        bool matched_profile_route = profile_route.empty();
        const auto route = [&](const char *name, double lat, double lon, double agl, double heading, bool stress = false) {
            if (!profile_route.empty() && profile_route != name) return;
            matched_profile_route = true;
            profiler.set_scene(std::string(name) + "_warmup");
            transition_world(lat, lon);
            ac_hud.systems().reset_to_running_default();
            ac_hud.reset_flight(lat, lon, pack.sample_elevation(lat, lon) + agl, heading, 100.0, false);
            ac_hud.state().slew_fast = stress;
            sky_clouds.reset_temporal_history();
            for (int i = 0; i < 240 && !win.should_close(); ++i) {
                win.poll_events();
                step_flight(1.0 / 60.0);
                capture_frame(1.0 / 60.0, debug_overlays);
            }
            profiler.set_scene(name);
            const auto &state = ac_hud.state();
            const auto *initial_region = pack.find_region_at(state.lat_deg, state.lon_deg);
            bool crossed_region = false;
            for (int i = 0; i < profile_frames && !win.should_close(); ++i) {
                win.poll_events();
                step_flight(1.0 / 60.0);
                crossed_region |= pack.find_region_at(state.lat_deg, state.lon_deg) != initial_region;
                capture_frame(1.0 / 60.0, debug_overlays);
            }
            std::printf("[PROFILE-ROUTE] %s | region=%s | crossed=%s\n", name,
                        initial_region ? initial_region->region_id.c_str() : "none", crossed_region ? "yes" : "no");
            if (!win.should_close()) {
                profiler.set_scene(std::string(name) + "_capture");
                capture_frame(1.0 / 60.0, debug_overlays, 1, profile_dir + "/" + name + ".png");
            }
        };
        if (soak_seconds > 0) {
            constexpr double step = 1.0 / 60.0;
            constexpr double lat = 42.53, lon = 0.60;
            transition_world(lat, lon);
            ac_hud.reset_flight(lat, lon, 2100.0, 90.0, 100.0, false);
            auto &state = ac_hud.state();
            state.slew_fast = true;
            const auto *previous_region = pack.find_region_at(lat, lon);
            profiler.set_scene("sustained_350kt_warmup");
            for (int frame = 0; frame < (soak_seconds + 4) * 60 && !win.should_close(); ++frame) {
                if (frame == 240) profiler.set_scene("sustained_350kt");
                win.poll_events();
                state.heading_deg = std::fmod(state.heading_deg + 0.20 * step, 360.0);
                step_flight(step);
                const auto *region = pack.find_region_at(state.lat_deg, state.lon_deg);
                if (region && region != previous_region) {
                    std::printf("[SOAK] Pack %s at frame %d\n", region->region_id.c_str(), frame);
                    previous_region = region;
                }
                const bool committed = step_flight_world_transition(
                    state.lat_deg, state.lon_deg, state.vel_east_mps, state.vel_north_mps);
                if (committed)
                    std::printf("[SOAK] Terrain anchor committed at frame %d\n", frame);
                capture_frame(step, debug_overlays);
            }
            if (!win.should_close()) {
                profiler.set_scene("sustained_350kt_capture");
                capture_frame(step, debug_overlays, 1, profile_dir + "/sustained_350kt.png");
            }
            cancel_async_crossing();
        } else if (req_region == "es_catalonia_coast") {
            route("barcelona_downtown", 41.3680, 2.1550, 290.0, 38.0);
            // Also grab an external chase shot over Eixample / Barcelona skyline for visual inspection.
            if (!win.should_close() && (profile_route.empty() || profile_route == "barcelona_downtown")) {
                ac_hud.state().view_mode = 1;
                ac_hud.state().look_yaw_deg = -18.0f;
                ac_hud.state().look_pitch_deg = -14.0f;
                sky_clouds.reset_temporal_history();
                for (int f = 0; f < 4; ++f) {
                    win.poll_events();
                    capture_frame(1.0 / 60.0, false, 1, (f == 3) ? (profile_dir + "/barcelona_chase.png") : "");
                }
                ac_hud.state().view_mode = 0;
                ac_hud.state().look_yaw_deg = 0.0f;
                ac_hud.state().look_pitch_deg = 0.0f;
            }
            route("valles_sabadell", 41.5220, 2.1050, 250.0, 175.0);
            route("girona_city", 41.9680, 2.8120, 240.0, 52.0);
            route("eixample_low", 41.39485, 2.16740, 108.0, 102.0);
            route("calella_low", 41.88805, 3.18722, 102.0, 294.0);
            route("peratallada_low", 41.97620, 3.09180, 94.0, 315.0);
            route("poblenou_low", 40.64360, 0.68550, 96.0, 25.0);
        } else if (req_region == "es_catalonia_pyrenees") {
            route("taull_low", 42.52120, 0.84910, 170.0, 245.0);
            route("la_seu_valley", 42.3411, 1.4301, 290.0, 72.0);
        } else if (req_region == "es_navarra_euskadi") {
            route("bilbao_guggenheim", 43.2687, -2.9340, 220.0, 285.0);
            route("pamplona_core", 42.8197, -1.6413, 200.0, 310.0);
        } else if (req_region == "es_picos_europa") {
            route("santander_bay", 43.4692, -3.7662, 220.0, 245.0);
            route("picos_covadonga", 43.3085, -5.0538, 280.0, 210.0);
        } else if (req_region == "es_galicia") {
            route("vigo_ria", 42.2400, -8.7200, 240.0, 20.0);
            route("santiago_core", 42.8806, -8.5446, 200.0, 340.0);
        } else if (req_region == "es_castilla_y_leon") {
            route("segovia_alcazar", 40.9500, -4.1250, 220.0, 280.0);
            route("burgos_cathedral", 42.3408, -3.7044, 220.0, 260.0);
        } else if (req_region == "es_aragon_south") {
            route("teruel_mudejar", 40.3430, -1.1074, 210.0, 300.0);
            route("albarracin_valley", 40.4068, -1.4427, 220.0, 260.0);
        } else {
            route("pyrenees", 42.53131, 0.47676, 120.0, 160.0);
            route("zaragoza", 41.6420, -0.8920, 260.0, 28.0);
            route("mediano", 42.3120, 0.1940, 185.0, 12.0);
            route("stress_350kt", 42.2000, 0.1000, 420.0, 15.0, true);
        }
        if (!matched_profile_route) {
            std::fprintf(stderr, "[PROFILE] Unknown route '%s' for the selected region\n", profile_route.c_str());
            return 2;
        }
        if (debug_overlays && !win.should_close()) {
            profiler.set_scene("debug_chase");
            ac_hud.state().view_mode = 1;
            ac_hud.state().look_yaw_deg = -32.0f;
            ac_hud.state().look_pitch_deg = -8.0f;
            weather_debug_level = 0;
            sky_clouds.reset_temporal_history();
            capture_frame(1.0 / 60.0, true, 1, profile_dir + "/debug_chase.png");
        }
        profiler.finish();
        std::printf("[PROFILE] Capture %s -> %s\n", win.should_close() ? "stopped early" : "complete", profile_dir.c_str());
        return win.should_close() ? 1 : 0;
    }

    // Autonomous All-Region Visual + Real JSBSim Assisted Takeoff/Departure & Landing Verification
    if (!region_test_dir.empty()) {
        std::filesystem::create_directories(region_test_dir);
        pack.set_online_provider(OnlineOrthoProvider::OFF);
        tod_slot = 2; // Crisp morning/midday VFR light
        wx_advance = 0.28f;
        ac_hud.state().menu_open = false;
        ac_hud.state().paused = false;
        ac_hud.state().parking_brake = false;
        ac_hud.systems().reset_to_running_default();
        ac_hud.systems().set_flaps_target_deg(0.0);

        auto wait_tiles = [&](int frames) {
            sky_clouds.reset_temporal_history();
            for (int f = 0; f < frames && !win.should_close(); ++f) {
                double f0 = PlatformWindow::now_sec();
                win.poll_events();
                capture_frame(1.0 / 60.0, false, 64);
                streamer.flush_pending_sync(16, 0.25);
                double sp = (1.0 / 60.0) - (PlatformWindow::now_sec() - f0);
                if (sp > 0.001) std::this_thread::sleep_for(std::chrono::duration<double>(sp));
            }
        };

        // 1. REAL TAKEOFF & DEPARTURE from Castejon de Sos (ES-0205 RWY 16 Grass Strip, open valley departure)
        if (const AirportInfo *es = pack.find_airport("ES-0205")) {
            const double dn = (es->rwy_lat_a - es->rwy_lat_b) * 111132.0;
            const double de = (es->rwy_lon_a - es->rwy_lon_b) * 111320.0 * std::cos(es->rwy_lat_b * DEG2RAD_D);
            const double rwy_hdg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
            const double start_lat = es->rwy_lat_b + (es->rwy_lat_a - es->rwy_lat_b) * 0.08;
            const double start_lon = es->rwy_lon_b + (es->rwy_lon_a - es->rwy_lon_b) * 0.08;
            ac_hud.state().view_mode = 0;
            ac_hud.state().look_yaw_deg = 0.0f; ac_hud.state().look_pitch_deg = -2.0f;
            ac_hud.reset_flight(start_lat, start_lon, es->rwy_elev_b + 1.0, rwy_hdg, 0.0, true);
            ac_hud.state().paused = false; ac_hud.state().parking_brake = false;
            wait_tiles(16);
            capture_frame(1.0 / 60.0, true, 1, region_test_dir + "/01_castejon_grass_lineup.png");

            double liftoff_ias = 0.0, roll_dist_m = 0.0, max_hdg_dev = 0.0, max_climb_fpm = 0.0;
            bool lifted = false;
            bool captured_climb = false;
            constexpr double dt = 1.0 / 60.0;
            for (int step = 0; step < 34 * 60 && !win.should_close(); ++step) {
                sim_time += dt;
                const auto &fs = ac_hud.jsb_state();
                // Rotate at 53 kt and hold Vy climb attitude (~+7.5 deg) -> steady 650-850 fpm departure!
                double pitch_cmd = (fs.on_ground && fs.ias_kt < 53.0) ? 0.0
                                   : ((fs.ias_kt < 66.0) ? 0.56 : 0.68);
                ac_hud.step_autonomous_assist(dt, 0.0, pitch_cmd, 1.0, 0.0, sky_clouds.atmo(), reg_atmo, sim_time);
                const auto &ns = ac_hud.jsb_state();
                const double dev = std::abs(std::remainder(ns.heading_deg - rwy_hdg, 360.0));
                if (ns.on_ground && dev > max_hdg_dev) max_hdg_dev = dev;
                if (!lifted && !ns.on_ground && ns.agl_m > 1.5) {
                    lifted = true;
                    liftoff_ias = ns.ias_kt;
                    roll_dist_m = nspain::haversine_m(start_lat, start_lon, ns.lat_deg, ns.lon_deg);
                }
                if (lifted) max_climb_fpm = std::max(max_climb_fpm, ns.vsi_mps * 196.85);
                if (step % 2 == 0) {
                    double f0 = PlatformWindow::now_sec();
                    win.poll_events();
                    update_environment();
                    render_one_frame(true, 4);
                    double sp = (1.0 / 60.0) - (PlatformWindow::now_sec() - f0);
                    if (sp > 0.001) std::this_thread::sleep_for(std::chrono::duration<double>(sp));
                }
                if (lifted && !captured_climb && ns.agl_m > 65.0) {
                    captured_climb = true;
                    update_environment();
                    render_one_frame(true, 1, region_test_dir + "/02_castejon_departure_climb.png");
                    break;
                }
            }
            std::printf("[FLIGHT-DEMO TAKEOFF ES-0205] lifted=%d roll=%.0fm liftoff=%.1fkt max_hdg_dev=%.1fdeg max_climb=%.0ffpm final_agl=%.1fm\n",
                        lifted ? 1 : 0, roll_dist_m, liftoff_ias, max_hdg_dev, max_climb_fpm, ac_hud.jsb_state().agl_m);
        }

        // 2. ALL-REGION VISUAL INSPECTION TOUR across Northern Spain (Aragon Pack)
        auto tour_snap = [&](const char *fname, double lat, double lon, double agl, double hdg) {
            const double d = nspain::haversine_m(lat, lon, pack.anchor_lat(), pack.anchor_lon());
            if (d <= 55000.0 || !transition_world(lat, lon)) streamer.clear_pending_requests();
            ac_hud.state().view_mode = 0; ac_hud.state().look_yaw_deg = 0.0f; ac_hud.state().look_pitch_deg = -4.0f;
            ac_hud.reset_flight(lat, lon, pack.sample_elevation(lat, lon) + agl, hdg, 100.0, false);
            ac_hud.state().paused = true;
            wait_tiles(16);
            capture_frame(1.0 / 60.0, true, 1, region_test_dir + "/" + fname);
            std::printf("[FLIGHT-DEMO REGION] Captured %s (%.4f, %.4f @ %.0fm AGL)\n", fname, lat, lon, agl);
        };
        tour_snap("03_mediano_reservoir.png", 42.3120,  0.1940, 180.0, 15.0);
        tour_snap("04_huesca_lehc.png",       42.0810, -0.3234, 155.0, 310.0);
        tour_snap("05_zaragoza_city.png",     41.6420, -0.8920, 240.0, 28.0);

        // 3. REAL APPROACH, FLARE & LANDING onto Santa Cilia (LECI paved runway)
        if (const AirportInfo *leci = pack.find_airport("LECI")) {
            if (nspain::haversine_m(leci->lat, leci->lon, pack.anchor_lat(), pack.anchor_lon()) <= 45000.0 ||
                !transition_world(leci->lat, leci->lon)) streamer.clear_pending_requests();
            const double dn = (leci->rwy_lat_b - leci->rwy_lat_a) * 111132.0;
            const double de = (leci->rwy_lon_b - leci->rwy_lon_a) * 111320.0 * std::cos(leci->rwy_lat_a * DEG2RAD_D);
            const double rwy_hdg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
            const double rwy_rad = rwy_hdg * DEG2RAD_D;
            const double init_dist = 920.0;
            const double init_lat = leci->rwy_lat_a - std::cos(rwy_rad) * init_dist / 111132.0;
            const double init_lon = leci->rwy_lon_a - std::sin(rwy_rad) * init_dist / (111320.0 * std::cos(leci->rwy_lat_a * DEG2RAD_D));
            ac_hud.state().view_mode = 0; ac_hud.state().look_yaw_deg = 0.0f; ac_hud.state().look_pitch_deg = -2.0f;
            ac_hud.systems().set_flaps_immediate_deg(20.0);
            ac_hud.reset_flight(init_lat, init_lon, leci->rwy_elev_a + 64.0, rwy_hdg, 58.0, false);
            ac_hud.state().paused = false; ac_hud.state().parking_brake = false;
            wait_tiles(12);

            bool captured_final = false, touched = false;
            double td_fpm = 0.0, td_ias = 0.0, td_g = 1.0, td_lat = 0.0, td_lon = 0.0, rollout_m = 0.0;
            double prev_vsi = 0.0;
            constexpr double dt = 1.0 / 60.0;
            for (int step = 0; step < 52 * 60 && !win.should_close(); ++step) {
                sim_time += dt;
                const auto &fs = ac_hud.jsb_state();
                const double d_thr = nspain::haversine_m(fs.lat_deg, fs.lon_deg, leci->rwy_lat_a, leci->rwy_lon_a);
                const double rel_n = (fs.lat_deg - leci->rwy_lat_a) * 111132.0;
                const double rel_e = (fs.lon_deg - leci->rwy_lon_a) * 111320.0 * std::cos(leci->rwy_lat_a * DEG2RAD_D);
                const double along = rel_e * std::sin(rwy_rad) + rel_n * std::cos(rwy_rad);
                const double xtrack = rel_e * std::cos(rwy_rad) - rel_n * std::sin(rwy_rad);
                double roll_cmd = 0.0, pitch_cmd = 0.0, thr_cmd = 0.10, brk_cmd = 0.0;
                if (!touched) {
                    const double aim_hdg = rwy_hdg - std::atan2(xtrack, 240.0) * RAD2DEG_D;
                    const double h_err = std::remainder(aim_hdg - fs.heading_deg, 360.0);
                    roll_cmd = std::clamp(h_err / 24.0, -0.55, 0.55);
                    const double rwy_frac = std::clamp(along / 846.0, 0.0, 1.0);
                    const double rwy_msl_here = leci->rwy_elev_a * (1.0 - rwy_frac) + leci->rwy_elev_b * rwy_frac + 0.35;
                    const double h_rwy = fs.alt_msl_m - rwy_msl_here;
                    if (along < 40.0 || h_rwy > 5.5) {
                        // Reference glideslope to runway MSL (not pre-threshold valley DEM!), aiming 220 m past threshold!
                        const double target_h = std::max(1.5, (220.0 - along) * 0.058);
                        const double h_err_m = target_h - h_rwy;
                        const double tgt_vsi = std::clamp(-2.1 + h_err_m * 0.16, -3.8, -0.3);
                        pitch_cmd = std::clamp((tgt_vsi - fs.vsi_mps) * 0.24 - 0.12, -0.50, 0.28);
                        thr_cmd = (along > 30.0 && h_rwy < 10.0) ? 0.0 : std::clamp(0.18 + (56.0 - fs.ias_kt) * 0.032, 0.0, 0.52);
                    } else {
                        // Over asphalt: idle round-out & gentle flare (~120 fpm) right onto the runway surface!
                        thr_cmd = 0.0;
                        const double tgt_vsi = (h_rwy > 2.4) ? -1.0 : -0.45;
                        pitch_cmd = std::clamp((tgt_vsi - fs.vsi_mps) * 0.28 + 0.06, -0.30, 0.42);
                    }
                    prev_vsi = fs.vsi_mps;
                } else {
                    thr_cmd = 0.0;
                    pitch_cmd = 0.0;
                    brk_cmd = 0.72;
                    roll_cmd = 0.0;
                }
                ac_hud.step_autonomous_assist(dt, roll_cmd, pitch_cmd, thr_cmd, brk_cmd, sky_clouds.atmo(), reg_atmo, sim_time);
                const auto &ns = ac_hud.jsb_state();
                if (!captured_final && !touched && d_thr < 380.0) {
                    captured_final = true;
                    update_environment();
                    render_one_frame(true, 1, region_test_dir + "/06_leci_short_final.png");
                }
                if (!touched && ns.on_ground) {
                    touched = true;
                    td_fpm = std::abs(std::min(0.0, prev_vsi)) * 196.85;
                    td_ias = ns.ias_kt;
                    td_g = ns.g_load;
                    td_lat = ns.lat_deg; td_lon = ns.lon_deg;
                    update_environment();
                    render_one_frame(true, 1, region_test_dir + "/07_leci_touchdown.png");
                }
                if (step % 2 == 0) {
                    double f0 = PlatformWindow::now_sec();
                    win.poll_events();
                    update_environment();
                    render_one_frame(true, 4);
                    double sp = (1.0 / 60.0) - (PlatformWindow::now_sec() - f0);
                    if (sp > 0.001) std::this_thread::sleep_for(std::chrono::duration<double>(sp));
                }
                if (touched && ns.ground_speed_mps < 2.5) {
                    rollout_m = nspain::haversine_m(td_lat, td_lon, ns.lat_deg, ns.lon_deg);
                    break;
                }
            }
            std::printf("[FLIGHT-DEMO LANDING LECI] touched=%d td_fpm=%.0ffpm td_ias=%.1fkt td_g=%.2fG rollout=%.0fm final_spd=%.1fkt\n",
                        touched ? 1 : 0, td_fpm, td_ias, td_g, rollout_m, ac_hud.jsb_state().ground_speed_mps * 1.94384);
        }
        std::printf("[FLIGHT-DEMO] COMPLETE -> %s\n", region_test_dir.c_str());
        return 0;
    }

    // Continuous Recorded Crossing Flight Replay (--replay-flight <trace>) with Boundary Profiling & Persistence Check
    if (!replay_flight_path.empty()) {
        FlightReplayTrace trace;
        if (!load_flight_replay(replay_flight_path, trace)) {
            std::fprintf(stderr, "[REPLAY] Failed to load trace: %s\n", replay_flight_path.c_str());
            return 1;
        }
        const AirportInfo *dep = pack.find_airport(trace.start_airport);
        if (!dep) {
            std::fprintf(stderr, "[REPLAY] Missing departure airport %s\n", trace.start_airport.c_str());
            return 1;
        }
        tod_slot = 2;
        wx_advance = trace.wx_advance;
        reg_atmo.set_solver_seed(20261125, false);
        reg_atmo.set_manual_weather_override(true);
        reg_atmo.set_regime(static_cast<WindRegime>(trace.weather_regime));
        reg_atmo.set_season(trace.season);
        transition_world(dep->lat, dep->lon);
        reg_atmo.update_field(sky_clouds.atmo().sun_dir, 0.0, true, wx_advance);

        ScopedTempDir replay_tmp("opensky-gpu-replay-XXXXXX");
        if (replay_tmp.dir.empty()) return 1;
        const auto profile_path = replay_tmp.dir / "fleet.ini";
        AircraftSession replay_session;
        if (!prepare_replay_session(pack, trace, profile_path, replay_session, ac_hud, 15.0)) {
            std::fprintf(stderr, "[REPLAY] Failed to prepare replay session at %s\n", trace.start_airport.c_str());
            return 1;
        }
        const double start_fuel =
            replay_session.profile().care_.left_fuel_gal + replay_session.profile().care_.right_fuel_gal;
        sim_time = 0.0;

        std::ofstream cross_csv;
        if (!trace_dir.empty()) {
            cross_csv.open(std::filesystem::path(trace_dir) / "crossing_frames.csv");
            cross_csv << "frame,sim_t,wall_ms,transition_ms,render_ms,lat_deg,lon_deg,agl_m,region_id,"
                         "anchor_drift_m,resident,pending,max_active_lod,res_l7,res_l8,res_l9,gpu_storage_mb\n";
        }

        BoundaryMetrics boundary{};
        if (const auto *r0 = pack.find_region_at(dep->lat, dep->lon)) boundary.start_region = r0->region_id;
        else boundary.start_region = "es_aragon_pyrenees";

        const double run_t0 = PlatformWindow::now_sec();
        std::vector<double> all_wall_ms, win_wall_ms;
        all_wall_ms.reserve(trace.steps.size());
        double max_all_trans_ms = 0.0, max_win_trans_ms = 0.0;
        int gt33_all = 0, gt33_win = 0;
        bool settled_sharp = false;

        profiler.set_scene("crossing_replay");
        const double target_frame_s = 1.0 / std::clamp(win.refresh_hz(), 30.0, 60.0);
        double next_wx_t = 45.0;

        for (size_t i = 0; i < trace.steps.size() && !win.should_close(); ++i) {
            const ReplayStep &rs = trace.steps[i];
            const double loop_t0 = PlatformWindow::now_sec();
            win.poll_events();

            sim_time += rs.dt;
            const bool due_wx = sim_time >= next_wx_t;
            if (due_wx) next_wx_t = sim_time + 45.0;
            if (due_wx || (i & 15ULL) == 0) update_environment(due_wx);
            const double phys_t0 = profiler.cpu_start();
            apply_replay_step(ac_hud, replay_session, rs, sky_clouds.atmo(), reg_atmo, sim_time);
            profiler.cpu_end(FlightProfiler::InputPhysics, phys_t0);

            const auto &flight = ac_hud.jsb_state();
            const auto *cur_reg = pack.find_region_at(flight.lat_deg, flight.lon_deg);
            const std::string reg_name = cur_reg ? cur_reg->region_id : "outside";
            const int cur_lod_before = terrain.last_stats().max_active_lod;
            if (!boundary.crossed_region && cur_reg && cur_reg->region_id != boundary.start_region) {
                boundary.crossed_region = true;
                boundary.crossed_to_region = cur_reg->region_id;
                boundary.cross_sim_time_s = sim_time;
                boundary.cross_wall_ms = (PlatformWindow::now_sec() - run_t0) * 1000.0;
                boundary.pre_cross_max_lod = std::max(7, cur_lod_before);
                std::printf("[BOUNDARY-CROSS] step=%zu sim_t=%.2fs -> %s at (%.4f, %.4f) pre_lod=%d\n",
                            i, sim_time, boundary.crossed_to_region.c_str(),
                            flight.lat_deg, flight.lon_deg, boundary.pre_cross_max_lod);
            }

            const double tr_t0 = PlatformWindow::now_sec();
            const bool did_commit = step_flight_world_transition(
                flight.lat_deg, flight.lon_deg, flight.vel_east_mps, flight.vel_north_mps);
            if (did_commit) next_wx_t = sim_time + 45.0;
            const double tr_ms = (PlatformWindow::now_sec() - tr_t0) * 1000.0;
            if (did_commit && boundary.crossed_region && boundary.commit_wall_ms < 0.0 &&
                pack.find_region_at(pack.anchor_lat(), pack.anchor_lon()) == cur_reg) {
                boundary.commit_wall_ms = (PlatformWindow::now_sec() - run_t0) * 1000.0;
            }

            const bool pace_realtime =
                (sim_time < 20.0) || (flight.lon_deg >= 0.610 && flight.lon_deg <= 0.720) ||
                (trace.route.empty() ? false
                    : nspain::haversine_m(flight.lat_deg, flight.lon_deg, trace.route.back().lat, trace.route.back().lon) < 3500.0);
            const bool render_step = pace_realtime || (i & 1ULL) == 0 || did_commit || async_cross.active;

            double rend_ms = 0.0;
            double wall_ms = 0.0;
            if (render_step) {
                const double r_t0 = PlatformWindow::now_sec();
                render_one_frame(true, 1);
                rend_ms = (PlatformWindow::now_sec() - r_t0) * 1000.0;
                wall_ms = (PlatformWindow::now_sec() - loop_t0) * 1000.0;
            } else {
                wall_ms = (PlatformWindow::now_sec() - loop_t0) * 1000.0;
            }

            const StreamStats ss = streamer.stats();
            const CdlodDrawStats ts = terrain.last_stats();
            const double drift_m = nspain::haversine_m(flight.lat_deg, flight.lon_deg, pack.anchor_lat(), pack.anchor_lon());

            if (boundary.crossed_region && !settled_sharp && boundary.commit_wall_ms >= 0.0 &&
                ts.max_active_lod >= std::min(7, boundary.pre_cross_max_lod) && ss.queued_jobs <= 4) {
                settled_sharp = true;
                boundary.sharp_terrain_wall_ms = (PlatformWindow::now_sec() - run_t0) * 1000.0;
                boundary.time_to_sharp_since_cross_ms = boundary.sharp_terrain_wall_ms - boundary.cross_wall_ms;
                boundary.time_to_sharp_since_commit_ms = boundary.sharp_terrain_wall_ms - boundary.commit_wall_ms;
                std::printf("[BOUNDARY-SHARP] since_cross=%.1fms since_commit=%.1fms max_lod=%d res_L7/8/9=%d/%d/%d\n",
                            boundary.time_to_sharp_since_cross_ms, boundary.time_to_sharp_since_commit_ms,
                            ts.max_active_lod, ss.resident_by_lod[7], ss.resident_by_lod[8], ss.resident_by_lod[9]);
            }

            if (render_step) {
                all_wall_ms.push_back(wall_ms);
                max_all_trans_ms = std::max(max_all_trans_ms, tr_ms);
                if (wall_ms > 33.333) ++gt33_all;
            }
            const bool in_boundary_win =
                boundary.crossed_region ? (sim_time >= boundary.cross_sim_time_s - 30.0 && sim_time <= boundary.cross_sim_time_s + 60.0)
                                        : (flight.lon_deg >= 0.56);
            if (in_boundary_win && render_step) {
                win_wall_ms.push_back(wall_ms);
                max_win_trans_ms = std::max(max_win_trans_ms, tr_ms);
                if (wall_ms > 33.333) ++gt33_win;
            }

            if (render_step && cross_csv.is_open()) {
                cross_csv << frame_idx << ',' << sim_time << ',' << wall_ms << ',' << tr_ms << ',' << rend_ms << ','
                          << flight.lat_deg << ',' << flight.lon_deg << ',' << flight.agl_m << ',' << reg_name << ','
                          << drift_m << ',' << ss.resident_pages << ',' << ss.queued_jobs << ','
                          << ts.max_active_lod << ',' << ss.resident_by_lod[7] << ','
                          << ss.resident_by_lod[8] << ',' << ss.resident_by_lod[9] << ','
                          << (static_cast<double>(ss.gpu_page_bytes) / (1024.0 * 1024.0)) << '\n';
            }

            const double pace_budget = pace_realtime ? target_frame_s : 0.0;
            const double spare = pace_budget - (PlatformWindow::now_sec() - loop_t0);
            if (spare > 0.0005) std::this_thread::sleep_for(std::chrono::duration<double>(spare));
        }

        auto print_pct = [&](const char *label, std::vector<double> vals, double max_tr, int gt33) {
            if (vals.empty()) return;
            std::sort(vals.begin(), vals.end());
            const auto pct = [&](double p) {
                size_t idx = static_cast<size_t>(std::ceil(p * vals.size())) - 1;
                return vals[std::min(idx, vals.size() - 1)];
            };
            const double sum = std::accumulate(vals.begin(), vals.end(), 0.0);
            const double mean = sum / vals.size();
            std::printf("[BOUNDARY-SUMMARY %s] frames=%zu mean=%.2fms (%.1f FPS) p50=%.2f p95=%.2f p99=%.2f max=%.2f max_trans=%.2f >33ms=%d\n",
                        label, vals.size(), mean, 1000.0 / std::max(0.1, mean),
                        pct(0.50), pct(0.95), pct(0.99), vals.back(), max_tr, gt33);
        };
        print_pct("FULL", all_wall_ms, max_all_trans_ms, gt33_all);
        print_pct("WINDOW", win_wall_ms, max_win_trans_ms, gt33_win);
        std::printf("[BOUNDARY-METRICS] crossed=%d sharp_cross_ms=%.1f sharp_commit_ms=%.1f\n",
                    boundary.crossed_region ? 1 : 0, boundary.time_to_sharp_since_cross_ms,
                    boundary.time_to_sharp_since_commit_ms);

        cancel_async_crossing();
        const bool persist_ok = verify_replay_persistence(
            pack, replay_session, ac_hud, profile_path, trace, start_fuel, boundary.crossed_region);
        audio.shutdown();
        profiler.finish();
        return persist_ok ? 0 : 1;
    }

    // Calibrated North-Up Nadir Top-Down Satellite Comparison Mode (--topdown <dir>)
    if (!topdown_dir.empty()) {
        std::filesystem::create_directories(topdown_dir);
        quality = 1; // HIGH detail for satellite QA comparison
        tod_slot = 2;
        wx_advance = 0.22f;
        reg_atmo.set_regime(WindRegime::CIERZO_NW); // Crisp clear air for clean top-down fidelity measurement!

        struct TopDownSite { const char *name; const char *label; double lat, lon, agl_m; };
        static const TopDownSite kSites[] = {
            {"zaragoza_pilar",   "Zaragoza Basilica del Pilar & Ebro", 41.6566, -0.8785,  680.0},
            {"zaragoza_center",  "Zaragoza Urban Grid & Avenues",      41.6490, -0.8860,  720.0},
            {"huesca_catedral",  "Huesca Old Town & Catedral",         42.1404, -0.4086,  660.0},
            {"castejon_es0205",  "Castejon de Sos (ES-0205) Valley",   42.5210,  0.4830,  900.0},
            {"embalse_mediano",  "Embalse de Mediano & Torre",         42.3175,  0.2037, 1100.0},
            {"santa_cilia_leci", "Santa Cilia Aerodrome (LECI)",       42.5692, -0.7280,  950.0},
        };

        const float td_fov = 40.0f;
        const float aspect = static_cast<float>(output_w) / output_h;
        std::FILE *mf = std::fopen((topdown_dir + "/meta.json").c_str(), "wb");
        if (mf) std::fprintf(mf, "{\n  \"sites\": [\n");

        const int nsites = static_cast<int>(sizeof(kSites) / sizeof(kSites[0]));
        for (int i = 0; i < nsites; i++) {
            const auto &site = kSites[i];
            FlightSimState &s = ac_hud.state();
            s.paused = true;
            s.slew_fast = false;
            s.view_mode = 2; // Free external camera (no cockpit/aircraft blocking nadir!)
            double gnd = pack.sample_elevation(site.lat, site.lon);
            ac_hud.reset_flight(site.lat, site.lon, gnd + site.agl_m, 0.0, 0.0, false);
            s.pitch_deg = -89.95; // Exact North-Up straight down nadir!
            s.roll_deg = 0.0;
            s.look_yaw_deg = 0.0f;
            s.look_pitch_deg = 0.0f;
            reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true);
            step_flight(1.0 / 60.0);
            sky_clouds.reset_temporal_history();
            for (int w = 0; w < 12; w++) {
                win.poll_events();
                capture_frame(1.0 / 60.0, false, 64, "", td_fov);
                streamer.flush_pending_sync(16, 0.25);
            }
            std::string png_name = std::string(site.name) + ".png";
            std::string png_path = topdown_dir + "/" + png_name;
            for (int f = 0; f < 4; f++) {
                win.poll_events();
                capture_frame(1.0 / 60.0, false, 64, (f == 3) ? png_path : "", td_fov);
            }
            double half_n_m = site.agl_m * std::tan(0.5 * td_fov * DEG2RAD_D);
            double half_e_m = half_n_m * aspect;
            double dlat = half_n_m / pack.anchor_m_lat();
            double dlon = half_e_m / pack.anchor_m_lon();
            if (mf) {
                std::fprintf(mf,
                    "    {\"name\":\"%s\",\"label\":\"%s\",\"image\":\"%s\",\"lat\":%.6f,\"lon\":%.6f,"
                    "\"ground_m\":%.2f,\"agl_m\":%.2f,\"fov_deg\":%.2f,\"width\":%d,\"height\":%d,"
                    "\"min_lat\":%.7f,\"max_lat\":%.7f,\"min_lon\":%.7f,\"max_lon\":%.7f,"
                    "\"span_e_m\":%.2f,\"span_n_m\":%.2f}%s\n",
                    site.name, site.label, png_name.c_str(), site.lat, site.lon,
                    gnd, site.agl_m, td_fov, output_w, output_h,
                    site.lat - dlat, site.lat + dlat, site.lon - dlon, site.lon + dlon,
                    half_e_m * 2.0, half_n_m * 2.0, (i + 1 < nsites) ? "," : "");
            }
            std::printf("[TOPDOWN] %-18s | gnd=%6.1fm agl=%6.1fm | span=%.0fx%.0fm | cars=%d | canopy=material-pass\n",
                        site.name, gnd, site.agl_m, half_e_m * 2.0, half_n_m * 2.0, objects.active_cars());
        }
        if (mf) {
            std::fprintf(mf, "  ]\n}\n");
            std::fclose(mf);
        }
        profiler.finish();
        std::printf("[TOPDOWN] COMPLETE -> %s/meta.json\n", topdown_dir.c_str());
        return 0;
    }

    // Ground-Level Airport Scenery & Cockpit Inspection Mode (--airport-qa <dir>, separate from --autotest)
    if (!airport_qa_dir.empty()) {
        std::filesystem::create_directories(airport_qa_dir);
        quality = 1;
        tod_slot = 2;
        wx_advance = 0.22f;
        reg_atmo.set_regime(WindRegime::CIERZO_NW);

        auto capture_airport_ground = [&](const char *ap_id, const char *tag) {
            const AirportInfo *ap = pack.find_airport(ap_id);
            if (!ap) return;
            transition_world(ap->lat, ap->lon);
            frontend.open_airport(*ap);
            const int vg_q = ac_hud.graphics_settings().vegetation_detail == 0
                ? ((quality == 0) ? 0 : (quality == 1 ? 2 : 3))
                : std::clamp(ac_hud.graphics_settings().vegetation_detail - 1, 0, 3);
            vegetation.prepare(pack, *ap, vg_q);
            sky_clouds.reset_temporal_history();
            for (int w = 0; w < 14; ++w) {
                win.poll_events();
                capture_frame(1.0 / 60.0, false, 64, "", 58.0f);
                streamer.flush_pending_sync(16, 0.25);
            }
            for (int f = 0; f < 4; ++f) {
                win.poll_events();
                capture_frame(1.0 / 60.0, false, 64, (f == 3) ? (airport_qa_dir + "/" + tag + "_walk.png") : "", 58.0f);
            }
            // Also capture cockpit view from the aircraft parked beside the terrain-clear runway!
            frontend.board(ac_hud);
            ac_hud.state().mouse_yoke_enabled = true;
            sky_clouds.reset_temporal_history();
            for (int w = 0; w < 10; ++w) {
                win.poll_events();
                capture_frame(1.0 / 60.0, true, 64, "", 50.0f);
                streamer.flush_pending_sync(16, 0.25);
            }
            for (int f = 0; f < 4; ++f) {
                win.poll_events();
                capture_frame(1.0 / 60.0, true, 64, (f == 3) ? (airport_qa_dir + "/" + tag + "_cockpit.png") : "", 50.0f);
            }
            // Low chase view down the departure runway to inspect surface, markers, fences, buildings, and trees!
            ac_hud.state().view_mode = 1;
            ac_hud.state().look_yaw_deg = 22.0f;
            ac_hud.state().look_pitch_deg = -10.0f;
            sky_clouds.reset_temporal_history();
            for (int f = 0; f < 4; ++f) {
                win.poll_events();
                capture_frame(1.0 / 60.0, false, 64, (f == 3) ? (airport_qa_dir + "/" + tag + "_runway.png") : "", 52.0f);
            }
            const auto ts = terrain.last_stats();
            const auto ss = streamer.stats();
            std::printf("[AIRPORT-QA] Captured %s (%s, srf=%s, hdg=%.0f) | terrain nodes=%d maxL=%d resident=%d gnd=%.1fm\n",
                        ap->id.c_str(), ap->name.c_str(), ap->surface.c_str(), ac_hud.state().heading_deg,
                        ts.visible_nodes, ts.max_active_lod, ss.resident_pages, pack.sample_elevation(ap->lat, ap->lon));
        };
        if (!req_airport.empty()) {
            capture_airport_ground(req_airport.c_str(), req_airport.c_str());
        } else {
            capture_airport_ground("ES-0205", "castejon_es0205");
            capture_airport_ground("LECI", "santa_cilia_leci");
            capture_airport_ground("LEHC", "huesca_lehc");
        }
        std::printf("[AIRPORT-QA] COMPLETE -> %s\n", airport_qa_dir.c_str());
        return 0;
    }

    // Automated Visual + Speed-Aware Async Streaming p95 Benchmark Suite (--autotest <dir>)
    if (!autotest_dir.empty()) {
        std::filesystem::create_directories(autotest_dir);
        tod_slot = 2;
        wx_advance = 0.28f;

        if (!bench_only && !cloud_qa && !cockpit_qa && !promo_only) {
        // Export whole-corridor 50km Pyrenees 10-TOD Shadow & Valley Sky-AO Map for direct visual inspection!
        {
            int sw = pack.corridor_dem_w(), sh = pack.corridor_dem_h();
            const auto &gi = pack.corridor_gi_u32();
            if (static_cast<int>(gi.size()) == sw * sh) {
                std::ofstream pf(autotest_dir + "/corridor_shadows_10tod.ppm", std::ios::binary);
                pf << "P6\n" << (sw * 5) << " " << sh << "\n255\n";
                std::vector<uint8_t> row(static_cast<size_t>(sw) * 5 * 3);
                static constexpr float kShow[4] = {0.0f, 2.0f, 5.0f, 9.0f};
                for (int y = sh - 1; y >= 0; y--) { // North-up!
                    for (int x = 0; x < sw; x++) {
                        uint32_t b = gi[static_cast<size_t>(y) * sw + x];
                        for (int c = 0; c < 4; c++) {
                            uint8_t v = static_cast<uint8_t>(std::clamp(unpack_tod10_vis(b, kShow[c]) * 255.0f + 0.5f, 0.0f, 255.0f));
                            size_t o = (static_cast<size_t>(c) * sw + x) * 3;
                            row[o] = row[o + 1] = row[o + 2] = v;
                        }
                        uint8_t ao = static_cast<uint8_t>((b >> 20u) & 0xFFu);
                        size_t o = (static_cast<size_t>(4) * sw + x) * 3;
                        row[o] = row[o + 1] = row[o + 2] = ao;
                    }
                    pf.write(reinterpret_cast<const char *>(row.data()), static_cast<std::streamsize>(row.size()));
                }
            }
        }

        }

        if (!bench_only) {
        auto snap = [&](const std::string &fname, double lat, double lon, double agl, double hdg, double pitch, int vmode,
                        double time_advance = 0.0, float look_yaw = 0.0f, float look_pitch = 0.0f,
                        double roll = 0.0, double ail = 0.0, bool draw_hud = true,
                        bool weather_model_overlay = false, bool save_capture = true,
                        double ias_kt = 100.0) {
            FlightSimState &s = ac_hud.state();
            profiler.set_scene(promo_only ? fname + " warmup" : fname);
            s.paused = true;
            s.slew_fast = false;
            s.view_mode = vmode;
            if (promo_only && vmode == 1) s.chase_dist_m = 24.0f;
            double gnd = pack.sample_elevation(lat, lon);
            const bool reanchored = promo_only || nspain::haversine_m(lat, lon, pack.anchor_lat(), pack.anchor_lon()) > 40000.0;
            if (reanchored) transition_world(lat, lon);
            if (promo_only) {
                // At photo altitude, prioritize the foreground visible below
                // the nose rather than the ground directly below the aircraft.
                double metres_lat, metres_lon;
                nspain::meters_per_degree(lat, metres_lat, metres_lon);
                const double azimuth = (hdg - look_yaw) * DEG2RAD_D;
                const double forward_m = std::max(220.0, agl * 2.0);
                const double focus_lat = lat + std::cos(azimuth) * forward_m / metres_lat;
                const double focus_lon = lon + std::sin(azimuth) * forward_m / metres_lon;
                pack.set_online_camera(focus_lat, focus_lon);
                if (scenic_stills) {
                    pack.prefetch_online_box(focus_lat, focus_lon, 4200.0, 14);
                    pack.prefetch_online_box(focus_lat, focus_lon, 2300.0, 16);
                    pack.prefetch_online_box(focus_lat, focus_lon, 1100.0, 18);
                }
            }
            ac_hud.reset_flight(lat, lon, gnd + agl, hdg, ias_kt, false);
            // Ordinary QA shots share one region anchor. Promo shots move
            // across large areas, so transition_world reanchors and cancels
            // stale work while preserving the target site's prewarm requests.
            if (!reanchored) streamer.clear_pending_requests();
            s.pitch_deg = pitch;
            s.roll_deg = roll;
            s.aileron = ail;
            s.rudder = -ail * 0.45;
            s.look_yaw_deg = look_yaw;
            s.look_pitch_deg = look_pitch;
            sim_time += time_advance;
            reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true);
            step_flight(1.0 / 60.0);
            s.roll_deg = roll;
            s.aileron = ail;
            s.rudder = -ail * 0.45;
            s.look_yaw_deg = look_yaw;
            s.look_pitch_deg = look_pitch;
            sky_clouds.reset_temporal_history();
            // Drain all 9 CDLOD split passes (L2 -> L9), TOD shadow refreshes & local tree cells cleanly for steady-state visual inspection!
            const int warm_frames = cockpit_qa ? 5 : (promo_only ? 20 : 14);
            const double warm_started = PlatformWindow::now_sec();
            const bool wants_z20 = pack.online_provider() == OnlineOrthoProvider::PNOA && agl <= 1150.0;
            const double promo_wait_sec = scenic_stills ? 115.0 : (wants_z20 ? 35.0 : 7.0);
            bool imagery_ready = false;
            scenic_preparing = scenic_stills;
            for (int w = 0; !win.should_close() && (promo_only || w < warm_frames); w++) {
                win.poll_events();
                step_flight(1.0 / 60.0);
                capture_frame(1.0 / 60.0, draw_hud, 128, "", 50.0f, weather_model_overlay);
                if (cockpit_qa) streamer.flush_pending_sync(4, 0.12);
                else if (scenic_stills) streamer.flush_pending_sync(48, 0.12);
                else if (promo_only) streamer.flush_pending_sync(16, 0.035);
                else streamer.flush_pending_sync(24, 0.25);
                if (promo_only) {
                    const StreamStats ready = streamer.stats();
                    const int target_tiles = ready.z20_tiles_ready + ready.z20_tiles_missing;
                    imagery_ready = !wants_z20 ||
                        (target_tiles > 0 && ready.z20_tiles_ready * 100 >= target_tiles * 98);
                    const double elapsed = PlatformWindow::now_sec() - warm_started;
                    if (scenic_stills) {
                        const auto detail = terrain.last_stats();
                        const int fine_nodes = detail.visible_by_lod[7] + detail.visible_by_lod[8] +
                                               detail.visible_by_lod[9];
                        imagery_ready = fine_nodes >= 14 && detail.max_active_lod >= 8;
                    }
                    if (elapsed >= promo_wait_sec ||
                        (w + 1 >= warm_frames && elapsed >= 5.0 && imagery_ready &&
                         (scenic_stills || terrain.last_stats().max_active_lod >= (wants_z20 ? 9 : 7)))) break;
                }
            }
            scenic_preparing = false;
            if (win.should_close()) return;
            if (promo_only) profiler.set_scene(fname);
            const std::string p = save_capture ? autotest_dir + "/" + fname : std::string{};
            const int settle_frames = promo_only ? 30 : 10;
            for (int f = 0; f < settle_frames; f++) {
                win.poll_events();
                step_flight(1.0 / 60.0);
                capture_frame(1.0 / 60.0, draw_hud, 128, (save_capture && f == settle_frames - 1) ? p : "",
                              50.0f, weather_model_overlay);
            }
            StreamStats ss = streamer.stats();
            CdlodDrawStats cd = terrain.last_stats();
            if (promo_only) {
                std::printf("[PROMO-QA] %s | PNOA Z20: %d complete pages, %d/%d source tiles ready | %s\n",
                            fname.c_str(), ss.z20_pages, ss.z20_tiles_ready,
                            ss.z20_tiles_ready + ss.z20_tiles_missing,
                            imagery_ready ? "warm-up ready" : "warm-up reached time limit");
            }
            std::printf("[AUTOTEST] %s | gnd=%.1fm | CDLOD=%d(L%d) nodes7-9=%d/%d/%d | cache=%d/%d pages7-9=%d/%d/%d jobs=%d worker=%.0fms | canopy=material-pass | cars=%d\n",
                        fname.c_str(), gnd, cd.visible_nodes, cd.max_active_lod,
                        cd.visible_by_lod[7], cd.visible_by_lod[8], cd.visible_by_lod[9], ss.resident_pages, ss.max_pages,
                        ss.resident_by_lod[7], ss.resident_by_lod[8], ss.resident_by_lod[9], ss.queued_jobs, ss.avg_worker_ms,
                        objects.active_cars());
        };

        if (cloud_stability_qa) {
            reg_atmo.set_manual_weather_override(true);
            reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
            wx_advance = 0.94f;
            snap("storm_view.png", 42.53131, 0.47676, 135.0, 118.0, 22.0, 2,
                 0.0, 0.0f, 0.0f, 0.0, 0.0, false);
            constexpr double inside_lat = 42.34800, inside_lon = 0.22600;
            snap("storm_inside_probe.png", inside_lat, inside_lon, 1000.0, 32.0, 2.0, 2,
                 25.0, 0.0f, 0.0f, 0.0, 0.0, false, false, false);
            const double inside_ground = pack.sample_elevation(inside_lat, inside_lon);
            const float layer_bottom_msl = sky_clouds.atmo().cloud_base_m;
            const float layer_top_msl = layer_bottom_msl + sky_clouds.atmo().cloud_thick_m;
            const double inside_agl = std::clamp(
                0.5 * (static_cast<double>(layer_bottom_msl) + layer_top_msl) - inside_ground,
                100.0, 5000.0);
            std::printf("[CLOUD-QA] Interior camera %.0fm AGL within %.0f–%.0fm MSL\n",
                        inside_agl, layer_bottom_msl, layer_top_msl);
            snap("storm_inside_view.png", inside_lat, inside_lon, inside_agl, 32.0, 2.0, 2,
                 0.0, 0.0f, 0.0f, 0.0, 0.0, false);
            // Hold the last weather upload, simulation time and camera. The
            // geometry projection still cycles through all eight TAA phases.
            for (int frame = 0; frame < 72 && !win.should_close(); ++frame) {
                const bool moving_weather = frame >= 24;
                const bool moving_camera = frame >= 48;
                char filename[32];
                const char *phase = moving_camera ? "moving" : moving_weather ? "evolving" : "fixed";
                std::snprintf(filename, sizeof(filename), "/storm_%s_%02d.png", phase, frame % 24);
                win.poll_events();
                if (moving_weather) {
                    if (moving_camera) {
                        ac_hud.state().look_yaw_deg = static_cast<float>((frame - 48) * 0.5 - 6.0);
                    }
                    step_flight(1.0 / 60.0);
                    capture_frame(1.0 / 60.0, false, 1, autotest_dir + filename);
                } else {
                    render_one_frame(false, 1, autotest_dir + filename);
                }
            }
            profiler.finish();
            return win.should_close() ? 1 : 0;
        }

        if (scenic_stills) {
            season_override = 2;
            reg_atmo.set_season(2);
            reg_atmo.set_manual_weather_override(true);
            reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
            tod_slot = 7;
            wx_advance = 0.22f;
            snap("ultra-benasque.png", 42.5892, 0.5193, 560.0, 20.0, -2.0, 1,
                 0.0, -6.0f, -8.0f, 7.0, 0.0, false);
            tod_slot = 5;
            wx_advance = 0.20f;
            snap("ultra-la-seu-durgell.png", 42.3370, 1.4240, 520.0, 76.0, -2.0, 1,
                 0.0, 6.0f, -11.0f, -6.0, 0.0, false);
            tod_slot = 6;
            wx_advance = 0.25f;
            snap("ultra-picos-de-europa.png", 43.2260, -4.8420, 650.0, 142.0, -2.0, 1,
                 0.0, 8.0f, -7.0f, -10.0, 0.0, false);
            tod_slot = 8;
            wx_advance = 0.24f;
            snap("ultra-ria-de-vigo.png", 42.2202, -8.7840, 570.0, 323.0, -2.0, 1,
                 0.0, 12.0f, -9.0f, 6.0, 0.0, false);
            profiler.finish();
            return win.should_close() ? 1 : 0;
        }

        if (season_qa) {
            static constexpr const char *kSeasonNames[4] = {"winter", "spring", "summer", "autumn"};
            for (int s = 0; s < 4 && !win.should_close(); ++s) {
                season_override = s;
                reg_atmo.set_season(s);
                wx_advance = 0.28f;
                tod_slot = 2;
                sky_clouds.reset_temporal_history();
                // Same Pyrenean forest approach and alpine horizon in each
                // season; only the baked regional season and terrain response change.
                snap(std::string("season_") + kSeasonNames[s] + "_canopy.png",
                     42.54388, 0.45465, 30.0, 315.0, -6.0, 2, 0.0, 0.0f, 0.0f, 0.0, 0.0, false);
                snap(std::string("season_") + kSeasonNames[s] + "_alpine.png",
                     42.53131, 0.47676, 1850.0, 8.0, -5.0, 2, 0.0, 0.0f, 0.0f, 0.0, 0.0, false);
            }
            profiler.finish();
            std::printf("[SEASON-QA] Four-season canopy and alpine captures complete -> %s\n", autotest_dir.c_str());
            return 0;
        }

        if (cockpit_qa) {
            ac_hud.systems().reset_to_running_default();
            snap("cockpit_forward.png", 42.53131, 0.47676, 110.0, 160.0, -3.0, 0, 0.0, 0.0f, -7.0f, 0.0, -0.25, false);
            snap("cockpit_panel.png", 42.53131, 0.47676, 110.0, 160.0, -3.0, 0, 0.0, -13.0f, -27.0f, 0.0, -0.25, false);
            snap("cockpit_side.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0, 82.0f, -16.0f, 0.0, 0.0, false);
            snap("cockpit_aft_left.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0, 155.0f, -12.0f, 0.0, 0.0, false);
            snap("cockpit_aft_right.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0, -155.0f, -12.0f, 0.0, 0.0, false);
            // Compare the same forward pane in a local convective shower. Rain
            // coverage is driven from the regional sample, not a shader-only toggle.
            reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
            wx_advance = 0.94f;
            sim_time += 45.0;
            reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true, wx_advance);
            snap("cockpit_rain.png", 42.53131, 0.47676, 110.0, 160.0, -3.0, 0, 45.0,
                 0.0f, -7.0f, 0.0, -0.25, false);
            snap("cockpit_side_rain.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0,
                 82.0f, -16.0f, 0.0, 0.0, false);
            snap("cockpit_other_side_rain.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0,
                 -82.0f, -16.0f, 0.0, 0.0, false);
            snap("cockpit_side_rain_parked.png", 42.53131, 0.47676, 2.0, 160.0, 0.0, 0, 0.0,
                 82.0f, -16.0f, 0.0, 0.0, false, false, true, 0.0);
            snap("cockpit_rain_parked.png", 42.53131, 0.47676, 2.0, 160.0, 2.0, 0, 0.0,
                 0.0f, -7.0f, 0.0, 0.0, false, false, true, 0.0);
            snap("cockpit_rain_banked.png", 42.53131, 0.47676, 150.0, 160.0, 10.0, 0, 0.0,
                 0.0f, -7.0f, 38.0, 0.0, false, false, true, 110.0);
            std::printf("[COCKPIT-QA] Local forward-pane rain sample: %.2f mm/h\n",
                        ac_hud.last_air().precipitation_mm_hr);
            reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
            wx_advance = 0.28f;
            profiler.finish();
            std::printf("[COCKPIT-QA] Cockpit view captures complete -> %s\n", autotest_dir.c_str());
            return 0;
        }

        if (promo_only) {
            if (weather_model_video) {
                struct WeatherVideoLocation {
                    const char *id;
                    double lat, lon;
                    WindRegime regime;
                    float weather;
                    int season;
                };
                static constexpr int kVideoFps = 24;
                static constexpr WeatherVideoLocation kLocations[] = {
                    {"pyrenees", 42.53131, 0.47676, WindRegime::CONVECTIVE_STORM, 0.94f, 2},
                    {"mediano", 42.31200, 0.19400, WindRegime::FOEHN_SUR, 0.62f, 2},
                    {"barcelona", 41.36400, 2.19900, WindRegime::CIERZO_NW, 0.48f, 2},
                    {"costa-brava", 41.95450, 3.24200, WindRegime::PYRENEAN_THERMAL, 0.48f, 2},
                    {"catalan-pyrenees", 42.33870, 1.40920, WindRegime::WINTER_ICING, 0.80f, 0},
                    {"zaragoza", 41.65000, -0.88000, WindRegime::CIERZO_NW, 0.52f, 2}
                };
                const auto location = std::find_if(std::begin(kLocations), std::end(kLocations),
                    [&](const WeatherVideoLocation &candidate) { return weather_video_location == candidate.id; });
                if (location == std::end(kLocations)) {
                    std::fprintf(stderr, "[WEATHER-VIDEO] Unknown location '%s'; choose pyrenees, mediano, barcelona, costa-brava, catalan-pyrenees, or zaragoza\n",
                                 weather_video_location.c_str());
                    return 2;
                }
                const int kWeatherFrames = weather_video_seconds * kVideoFps;
                const double lat = location->lat, lon = location->lon;
                const double ground = pack.sample_elevation(lat, lon);
                transition_world(lat, lon);
                pack.set_online_camera(lat, lon);
                season_override = location->season;
                reg_atmo.set_season(season_override);
                reg_atmo.set_manual_weather_override(true);
                reg_atmo.set_regime(location->regime);
                reg_atmo.set_solver_seed(0x4F50534Bu, true);
                wx_advance = location->weather;
                reg_atmo.update_refinement_center(lat, lon);

                FlightSimState &state = ac_hud.state();
                const double cam_agl_m = 6500.0;
                ac_hud.reset_flight(lat, lon, ground + cam_agl_m, 0.0, 0.0, false);
                state.paused = true;
                state.slew_fast = false;
                state.view_mode = 2;
                state.ground_m = ground;
                state.pitch_deg = -89.95;
                state.roll_deg = 0.0;
                state.heading_deg = 0.0;
                state.look_yaw_deg = 0.0f;
                state.look_pitch_deg = 0.0f;
                state.free_cam_off_m = {0.0f, 0.0f, 0.0f};
                state.speed_mps = 0.0;
                state.vel_east_mps = state.vel_north_mps = 0.0;
                sim_time = 0.0;
                sim_time += 1.0;
                reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true, wx_advance);
                sky_clouds.reset_temporal_history();

                const auto frames_dir = std::filesystem::path(autotest_dir) / "frames";
                std::filesystem::create_directories(frames_dir);
                profiler.set_scene(std::string("top-down weather-model time-lapse ") + location->id);
                for (int i = 0; i < 120 && !win.should_close(); ++i) {
                    win.poll_events();
                    step_flight(1.0 / 60.0);
                    capture_frame(1.0 / 60.0, false, 128, "", 50.0f, true);
                    streamer.flush_pending_sync(16, 0.035);
                }

                std::vector<AudioState> audio_timeline;
                audio_timeline.reserve(kWeatherFrames);
                for (int f = 0; f < kWeatherFrames && !win.should_close(); ++f) {
                    win.poll_events();
                    const double t = static_cast<double>(f) / static_cast<double>(kWeatherFrames - 1);
                    state.heading_deg = 7.0 * std::sin(2.0 * PI_D * t);
                    // The weather solver advances 0.75 simulation seconds per output frame.
                    sim_time += 0.75 - (1.0 / static_cast<double>(kVideoFps));
                    step_flight(1.0 / static_cast<double>(kVideoFps));
                    char frame_path[512];
                    std::snprintf(frame_path, sizeof(frame_path), "%s/frame_%05d.png",
                                  frames_dir.string().c_str(), f);
                    capture_frame(1.0 / static_cast<double>(kVideoFps), false, 128,
                                  frame_path, 50.0f, true);

                    const LocalAirSample &air = ac_hud.last_air();
                    AudioState sound{};
                    sound.paused = false;
                    sound.engine_running = true;
                    sound.in_cockpit = true;
                    sound.on_ground = false;
                    sound.master_volume = 0.78f;
                    sound.rpm = 2380.0f + 90.0f * static_cast<float>(std::sin(2.0 * PI_D * t));
                    sound.throttle = 0.70f + 0.08f * static_cast<float>(std::sin(2.0 * PI_D * t));
                    sound.ias_kt = 78.0f;
                    sound.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
                    sound.turb_rms = air.turb_rms;
                    sound.precip_mm_hr = air.precipitation_mm_hr;
                    sound.snow_factor = air.snow_factor;
                    sound.lightning_flash = air.lightning_flash;
                    audio_timeline.push_back(sound);
                }
                const std::string audio_path = (std::filesystem::path(autotest_dir) / "cockpit_audio.wav").string();
                if (!audio_timeline.empty() && !AudioEngine::write_wav(audio_path, audio_timeline,
                                                                       1.0 / static_cast<double>(kVideoFps)))
                    std::fprintf(stderr, "[WEATHER-VIDEO] Failed to write cockpit audio: %s\n", audio_path.c_str());
                const auto center_slice = reg_atmo.debug_slice(
                    (lon - pack.anchor_lon()) * pack.anchor_m_lon(),
                    (lat - pack.anchor_lat()) * pack.anchor_m_lat(), 1, 2);
                profiler.finish();
                std::printf("[WEATHER-VIDEO] %s | %zu frames at %d FPS (%d s); model time advanced %.0f s, snapshot %llu -> %s/frames\n",
                            location->id,
                            audio_timeline.size(), kVideoFps,
                            weather_video_seconds,
                            audio_timeline.size() * 0.75,
                            static_cast<unsigned long long>(center_slice.generation), autotest_dir.c_str());
                return win.should_close() ? 1 : 0;
            }
            if (!promo_clip.empty()) {
                static constexpr int kVideoFps = 60;
                static constexpr double kFrameDt = 1.0 / static_cast<double>(kVideoFps);
                static constexpr int kSubsteps = 2; // Exact 120 Hz JSBSim physics at silky-smooth 60 FPS!
                const auto frames_dir = std::filesystem::path(autotest_dir) / "frames";
                std::filesystem::create_directories(frames_dir);
                std::vector<AudioState> audio_timeline;
                int video_frame = 0;

                auto push_audio = [&](bool in_ckpt) {
                    const auto &fs = ac_hud.jsb_state();
                    const auto &sys = ac_hud.systems();
                    const LocalAirSample &air = ac_hud.last_air();
                    AudioState sound{};
                    sound.paused = false;
                    sound.engine_running = sys.is_engine_running();
                    sound.starter_cranking = sys.is_starter_cranking();
                    sound.sputtering = sys.is_sputtering();
                    sound.in_cockpit = in_ckpt;
                    sound.on_ground = fs.on_ground;
                    sound.master_volume = 0.80f;
                    sound.rpm = static_cast<float>(fs.rpm);
                    sound.throttle = static_cast<float>(ac_hud.state().throttle);
                    sound.ias_kt = static_cast<float>(fs.ias_kt);
                    sound.ground_speed_mps = static_cast<float>(fs.ground_speed_mps);
                    sound.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
                    sound.turb_rms = air.turb_rms;
                    sound.precip_mm_hr = air.precipitation_mm_hr;
                    sound.snow_factor = air.snow_factor;
                    sound.lightning_flash = air.lightning_flash;
                    audio_timeline.push_back(sound);
                };

                auto warm_scene = [&](double lat, double lon, double alt_agl = 400.0,
                                      double hdg_deg = 0.0, double leg_dist_m = 1800.0,
                                      bool preserve_weather = false) {
                    const bool wants_online = (pack.online_provider() == OnlineOrthoProvider::PNOA);
                    double mlat = 111132.0, mlon = 82000.0;
                    nspain::meters_per_degree(lat, mlat, mlon);
                    const double hr = hdg_deg * DEG2RAD_D;
                    const double mid_lat = lat + std::cos(hr) * (leg_dist_m * 0.45) / mlat;
                    const double mid_lon = lon + std::sin(hr) * (leg_dist_m * 0.45) / mlon;
                    const double end_lat = lat + std::cos(hr) * (leg_dist_m * 0.85) / mlat;
                    const double end_lon = lon + std::sin(hr) * (leg_dist_m * 0.85) / mlon;

                    // Pre-fetch multi-tier IGN PNOA corridor tiles BEFORE building terrain pages so 100% of frames render sharp PNOA ortho with zero pop-in.
                    if (wants_online) {
                        pack.prefetch_online_box(mid_lat, mid_lon, 11000.0, 14);
                        pack.prefetch_online_box(mid_lat, mid_lon,  3600.0, 16);
                        pack.prefetch_online_box(lat, lon,          1300.0, 18);
                        pack.prefetch_online_box(mid_lat, mid_lon,  1300.0, 18);
                        pack.prefetch_online_box(end_lat, end_lon,  1100.0, 18);
                        if (alt_agl < 420.0) {
                            pack.prefetch_online_box(lat, lon, 450.0, 19);
                            pack.prefetch_online_box(lat, lon, 240.0, 20);
                        }
                    }

                    transition_world(lat, lon, nullptr, preserve_weather);
                    pack.set_online_camera(lat, lon);
                    ac_hud.reset_flight(lat, lon, pack.sample_elevation(lat, lon) + alt_agl, hdg_deg, 95.0, false);
                    ac_hud.state().paused = true;
                    sky_clouds.reset_temporal_history();
                    if (wants_online) streamer.invalidate_close_pages();

                    const double t0 = PlatformWindow::now_sec();
                    for (int w = 0; !win.should_close(); ++w) {
                        win.poll_events();
                        if (wants_online) {
                            const double u_fwd = (w & 1) ? 0.45 : 0.0;
                            pack.set_online_camera(lat + std::cos(hr) * (leg_dist_m * u_fwd) / mlat,
                                                   lon + std::sin(hr) * (leg_dist_m * u_fwd) / mlon);
                        }
                        capture_frame(1.0 / 60.0, false, 128, "", 56.0f, false);
                        streamer.flush_pending_sync(24, 0.08);
                        const StreamStats st_s = streamer.stats();
                        const int ztot = st_s.z20_tiles_ready + st_s.z20_tiles_missing;
                        const bool z_ok = !wants_online || (alt_agl > 420.0 && st_s.queued_jobs == 0) ||
                                          (ztot > 0 && st_s.z20_tiles_ready * 100 >= ztot * 95);
                        const double elapsed = PlatformWindow::now_sec() - t0;
                        if (elapsed >= 22.0 || (w >= 26 && z_ok && st_s.queued_jobs == 0 && terrain.last_stats().max_active_lod >= 8)) break;
                    }
                    std::printf("[PROMO-WARM] pnoa=%s used=%d fetched=%d max_lod=%d\n",
                                pack.online_provider_name(), pack.online_tiles_used(),
                                pack.online_tiles_fetched(), terrain.last_stats().max_active_lod);
                };

                auto next_frame_path = [&] {
                    char fp[512];
                    std::snprintf(fp, sizeof(fp), "%s/frame_%05d.%s", frames_dir.string().c_str(), video_frame++,
                                  lossless_promo_frames ? "png" : "ppm");
                    return std::string(fp);
                };
                auto save_sim_frame = [&](bool draw_hud_flag = false, bool wx_overlay = false) {
                    const float fov = (ac_hud.state().view_mode == 0 && portrait_promo) ? 62.0f
                                    : (ac_hud.state().view_mode == 0 ? 54.0f : 50.0f);
                    capture_frame(kFrameDt, draw_hud_flag, 96, next_frame_path(), fov, wx_overlay);
                };

                auto step_physics_frame = [&](double roll_c, double pitch_c, double thr_t, double brk_c) {
                    const double sdt = kFrameDt / static_cast<double>(kSubsteps);
                    for (int k = 0; k < kSubsteps; ++k) {
                        ac_hud.step_autonomous_assist(sdt, roll_c, pitch_c, thr_t, brk_c,
                                                      sky_clouds.atmo(), reg_atmo, sim_time + k * sdt);
                    }
                    double mlat, mlon;
                    nspain::meters_per_degree(ac_hud.state().lat_deg, mlat, mlon);
                    const double hr = ac_hud.state().heading_deg * DEG2RAD_D;
                    const double ahead = std::max(150.0, ac_hud.state().alt_msl_m - ac_hud.state().ground_m);
                    pack.set_online_camera(ac_hud.state().lat_deg + std::cos(hr) * ahead / mlat,
                                           ac_hud.state().lon_deg + std::sin(hr) * ahead / mlon);
                    streamer.flush_pending_sync(8, 0.015);
                };

                // The weather showcase exercises the same Dynamic model as gameplay;
                // other scripted promos may use Manual input for deterministic QA scenes.
                const bool cloud_manual_capture = cloud_structure_capture && weather_arg != "auto";
                const bool catalan_delta_capture = promo_clip == "catalan_delta";
                const bool catalan_scenery_capture = catalan_delta_capture || promo_clip == "catalan_scenery" ||
                                                     promo_clip == "catalan_scenery_qa";
                reg_atmo.set_manual_weather_override(cloud_manual_capture ||
                    (promo_clip != "engine_weather_cloud_terrain" &&
                     promo_clip != "regional_scenery_035" && promo_clip != "release_036" &&
                     promo_clip != "release_037" && promo_clip != "northern_spain_10" &&
                     !catalan_scenery_capture && !weather_release_capture));

                if (weather_overhead_capture) {
                    struct Site {
                        const char *name;
                        double latitude, longitude, height_agl;
                    };
                    constexpr Site sites[] = {
                        {"Castejon de Sos", 42.53131, 0.47676, 3850.0},
                        {"Embalse de Mediano", 42.31200, 0.19400, 4200.0},
                        {"Costa Brava", 41.95450, 3.24200, 4200.0},
                        {"Hondarribia", 43.3690, -1.7920, 1200.0},
                        {"Taull", 42.5209, 0.8464, 1050.0},
                    };
                    constexpr int shot_frames = 150;
                    constexpr int solve_batches_per_frame = 2;
                    constexpr double model_duration = 900.0;
                    constexpr double batch_dt = model_duration /
                        (std::size(sites) * shot_frames * solve_batches_per_frame);
                    std::ofstream trace(std::filesystem::path(autotest_dir) / "overhead.csv");
                    if (!trace) return 1;
                    trace << "site,frame,simulation_seconds,utc_minute,generation\n";
                    reg_atmo.set_solver_seed(0x1725, true);
                    show_diagnostics = false;
                    auto &state = ac_hud.state();
                    for (const auto &site : sites) {
                        const double lat = site.latitude, lon = site.longitude;
                        if (!pack.find_region_at(lat, lon)) {
                            std::fprintf(stderr, "[WX-OVERHEAD] No scenery for %s\n", site.name);
                            return 1;
                        }
                        pack.prefetch_online_box(lat, lon, 6100.0, 14);
                        pack.prefetch_online_box(lat, lon, 1700.0, 16);
                        transition_world(lat, lon, nullptr, true);
                        pack.set_online_camera(lat, lon);
                        const double ground = pack.sample_elevation(lat, lon);
                        ac_hud.reset_flight(lat, lon, ground + site.height_agl, 0.0, 0.0, false);
                        state.paused = true;
                        state.view_mode = 2;
                        state.pitch_deg = -88.0;
                        state.roll_deg = 0.0;
                        state.heading_deg = -11.0;
                        state.look_yaw_deg = state.look_pitch_deg = 0.0f;
                        state.free_cam_off_m = {};
                        sky_clouds.reset_temporal_history();
                        update_environment();
                        for (int warm = 0; warm < 48 && !win.should_close(); ++warm) {
                            win.poll_events();
                            render_one_frame(false, 32, "", 50.0f);
                            streamer.flush_pending_sync(16, 0.04);
                            if (warm > 24 && streamer.stats().queued_jobs == 0) break;
                        }
                        std::printf("[WX-OVERHEAD] %s | %s used=%d | gen=%llu\n", site.name,
                                    pack.online_provider_name(), pack.online_tiles_used(),
                                    static_cast<unsigned long long>(reg_atmo.model_generation()));
                        std::fflush(stdout);
                        for (int f = 0; f < shot_frames && !win.should_close(); ++f) {
                            win.poll_events();
                            state.heading_deg = std::lerp(-11.0, 11.0, f / double(shot_frames - 1));
                            // Keep each update within the solver's normal catch-up window.
                            for (int batch = 1; batch <= solve_batches_per_frame; ++batch) {
                                sim_time = (video_frame * solve_batches_per_frame + batch) * batch_dt;
                                update_environment();
                            }
                            render_one_frame(false, 32, next_frame_path(), 50.0f, false, true);
                            const auto date_time = simulation_date_time(sim_time);
                            trace << site.name << ',' << video_frame - 1 << ',' << sim_time << ','
                                  << date_time.utc_minute() << ',' << reg_atmo.model_generation() << '\n';
                        }
                        trace.flush();
                    }
                } else if (weather_release_capture) {
                    if (!start_ap) return 1;
                    constexpr double lat = 42.536, lon = 0.479, heading = 340.0;
                    constexpr double altitude = 2800.0;
                    auto &st = ac_hud.state();
                    show_diagnostics = false;
                    if (!cloud_structure_capture) {
                        const auto output = std::filesystem::path(autotest_dir);
                        const auto map_dir = output / "world";
                        std::filesystem::create_directories(map_dir);
                        std::ofstream trace(output / "weather.csv");
                        if (!trace) return 1;
                        trace << "sample,sim_s,generation,cloud_percent,mean_rain_mm_h,wet_cells_percent,"
                                 "wind_e_m_s,wind_n_m_s\n";
                        warm_scene(lat, lon, altitude - pack.sample_elevation(lat, lon), heading, 1000.0);
                        ac_hud.systems().reset_to_running_default();
                        ac_hud.reset_flight(lat, lon, altitude, heading, 90.0, false);
                        st.menu_open = st.paused = false;
                        st.view_mode = 1;
                        st.chase_dist_m = 14.0f;
                        constexpr int wind_frames = 300;
                        for (int f = 0; f < wind_frames && !win.should_close(); ++f) {
                            win.poll_events();
                            constexpr int overhead_start = 120;
                            if (wind_only_capture && f >= overhead_start) {
                                if (f == overhead_start) {
                                    ac_hud.reset_flight(lat, lon, pack.sample_elevation(lat, lon) + 3600.0,
                                                        0.0, 95.0, false);
                                    st.paused = true;
                                    st.view_mode = 2;
                                    st.pitch_deg = -88.0;
                                    st.roll_deg = 0.0;
                                    st.look_yaw_deg = st.look_pitch_deg = 0.0f;
                                    st.free_cam_off_m = {};
                                    sky_clouds.reset_temporal_history();
                                }
                                st.heading_deg = std::lerp(-8.0, 12.0, (f - overhead_start) / double(wind_frames - overhead_start - 1));
                                sim_time += kFrameDt;
                                update_environment();
                                render_one_frame(false, 32, next_frame_path(), 50.0f, false, true);
                            } else {
                                st.look_yaw_deg = std::lerp(22.0f, -23.0f, f / float(wind_frames - 1));
                                st.look_pitch_deg = -11.0f;
                                step_physics_frame(0.0, 0.03, 0.70, 0.0);
                                save_sim_frame(false, true);
                            }
                            push_audio(false);
                        }
                        if (wind_only_capture) {
                            if (!AudioEngine::write_wav((output / "cockpit_audio.wav").string(), audio_timeline, kFrameDt))
                                return 1;
                            std::printf("[WX-WIND] Captured %d frames at %d FPS\n", video_frame, kVideoFps);
                            return win.should_close() ? 1 : 0;
                        }

                        // Integrate the full adaptive grids between map samples.
                        // Hold the aircraft while recording map views from the publication.
                        st.menu_open = st.paused = true;
                        reg_atmo.set_solver_seed(0x1725, true);
                        sky_clouds.resize_if_needed(GAME_OUTPUT_W, GAME_OUTPUT_H, quality, 100,
                                                    graphics_settings.aa_mode, graphics_settings.weather_detail);
                        frontend.set_demo_view(0, lat, lon, 32.0f, start_ap->id, true);
                        frontend.focus_weather(reg_atmo.map_grid().geo);
                        constexpr int samples = 9;
                        constexpr int updates_per_sample = 8;
                        const double map_start = sim_time;
                        for (int frame = 0; frame < samples && !win.should_close(); ++frame) {
                            for (int tick = 1; frame > 0 && tick <= updates_per_sample; ++tick) {
                                sim_time = map_start + ((frame - 1) * updates_per_sample + tick) * 0.75;
                                update_environment();
                            }
                            char filename[32];
                            std::snprintf(filename, sizeof(filename), "map_%03d.png", frame);
                            if (!frontend.capture_world(ac_hud, sky_clouds, win, tod_slot, &reg_atmo,
                                                        (map_dir / filename).string(), sim_time)) return 1;
                            const auto &map = reg_atmo.map_grid();
                            size_t wet = 0;
                            for (size_t i = 3; i < map.pixels.size(); i += 4)
                                wet += map.pixels[i] > 0x3266; // rain above 0.2 mm/h
                            const double wet_pct = map.pixels.empty() ? 0.0 : 400.0 * wet / map.pixels.size();
                            const auto air = reg_atmo.sample_published_at(lat, lon, altitude);
                            trace << frame << ',' << sim_time << ',' << reg_atmo.model_generation() << ','
                                  << 100.0f * map.mean_cloud << ',' << map.mean_precip_mm_hr << ',' << wet_pct << ','
                                  << (air ? air->wind_east_mps : 0.0) << ','
                                  << (air ? air->wind_north_mps : 0.0) << std::endl;
                            std::printf("[WX-PROMO] Map %d/%d T+%.1fs, %.3f mm/h mean rain\n",
                                        frame + 1, samples, sim_time - map_start, map.mean_precip_mm_hr);
                            std::fflush(stdout);
                        }
                        reg_atmo.set_solver_seed(0x1725, false);
                    }
                    // Scout the published cloud field for a dense column over scenery.
                    // Moving the QA aircraft here keeps the weather solve intact.
                    const auto &map = reg_atmo.map_grid();
                    double cloud_lat = cloud_manual_capture ? 42.34 : lat;
                    double cloud_lon = cloud_manual_capture ? 0.22 : lon;
                    float best_cloud = -1.0f;
                    for (int row = 2; !cloud_manual_capture && row < map.height - 2; row += 3) {
                        const double y = map.geo.y + double(row) / ((map.height - 1) * map.geo.w);
                        for (int col = 2; col < map.width - 2; col += 3) {
                            const double x = map.geo.x + double(col) / ((map.width - 1) * map.geo.z);
                            if (!pack.find_region_at(y, x)) continue;
                            const auto column = reg_atmo.map_cloud_rain_at(y, x);
                            if (column && column->x > best_cloud) {
                                best_cloud = column->x;
                                cloud_lat = y;
                                cloud_lon = x;
                            }
                        }
                    }
                    if (cloud_manual_capture) {
                        const auto column = reg_atmo.map_cloud_rain_at(cloud_lat, cloud_lon);
                        if (column) best_cloud = column->x;
                    }
                    const double ground = pack.sample_elevation(cloud_lat, cloud_lon);
                    const auto &deck = reg_atmo.weather();
                    const double deck_offset = cloud_manual_capture ? deck.cloud_thick_m + 500.0 :
                        cloud_structure_capture ? deck.cloud_thick_m + 230.0 : 180.0;
                    const double cloud_alt = std::max(ground + 750.0, deck.cloud_base_m + deck_offset);
                    std::printf("[WX-PROMO] Cloud column at %.4f, %.4f, %.0f%% cloud; flight altitude %.0f m\n",
                                cloud_lat, cloud_lon, 100.0f * best_cloud, cloud_alt);
                    std::fflush(stdout);
                    warm_scene(cloud_lat, cloud_lon, cloud_alt - ground, 270.0, 1000.0, true);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.reset_flight(cloud_lat, cloud_lon, cloud_alt, 270.0, 90.0, false);
                    st.menu_open = st.paused = false;
                    sky_clouds.reset_temporal_history();
                    const int cloud_frames = cloud_structure_capture ? 300 : 420;
                    for (int f = 0; f < cloud_frames && !win.should_close(); ++f) {
                        win.poll_events();
                        st.view_mode = cloud_structure_capture || f < 210 ? 1 : 0;
                        st.look_yaw_deg = st.view_mode == 1
                            ? std::lerp(-38.0f, 18.0f, f / float(cloud_structure_capture ? cloud_frames - 1 : 209)) : 0.0f;
                        st.look_pitch_deg = cloud_manual_capture ? -31.0f :
                            cloud_structure_capture ? -22.0f : f < 210 ? -8.0f : -4.0f;
                        step_physics_frame(0.0, 0.08, 0.72, 0.0);
                        save_sim_frame();
                        push_audio(st.view_mode == 0);
                    }
                } else if (promo_clip == "regional_scenery_035" || catalan_scenery_capture) {
                    struct Flyby {
                        const char *name;
                        double lat, lon, heading, agl;
                        int frames;
                    };
                    constexpr Flyby flybys[] = {
                        {"Hondarribia", 43.36920, -1.78980, 259.0, 130.0, 156},
                        {"Taull", 42.52065, 0.84453, 78.0, 150.0, 150},
                    };
                    constexpr Flyby catalan_flybys[] = {
                        {"Calella de Palafrugell", 41.88805, 3.18722, 294.0, 102.0, 240},
                        {"Peratallada", 41.97620, 3.09180, 315.0, 94.0, 240},
                        {"Barcelona Eixample", 41.39910, 2.16950, 43.0, 132.0, 216},
                        {"Poblenou del Delta", 40.64360, 0.68550, 25.0, 96.0, 216},
                        {"Taull", 42.51795, 0.84420, 72.0, 112.0, 240},
                    };
                    show_diagnostics = false;
                    auto &st = ac_hud.state();
                    const auto *shots = catalan_scenery_capture ? catalan_flybys : flybys;
                    const size_t first_shot = catalan_delta_capture ? 3 : 0;
                    const size_t end_shot = catalan_delta_capture ? first_shot + 1 :
                        (catalan_scenery_capture ? std::size(catalan_flybys) : std::size(flybys));
                    for (size_t shot_index = first_shot; shot_index < end_shot; ++shot_index) {
                        const Flyby &shot = shots[shot_index];
                        if (!pack.find_region_at(shot.lat, shot.lon)) {
                            std::fprintf(stderr, "[SCENERY-PROMO] No installed pack for %s\n", shot.name);
                            return 1;
                        }
                        profiler.set_scene(std::string(shot.name) + " warmup");
                        warm_scene(shot.lat, shot.lon, shot.agl, shot.heading, 450.0, true);
                        const double altitude = pack.sample_elevation(shot.lat, shot.lon) + shot.agl;
                        auto stage_flyby = [&] {
                            ac_hud.systems().reset_to_running_default();
                            ac_hud.reset_flight(shot.lat, shot.lon, altitude, shot.heading, 76.0, false);
                            st.paused = false;
                            st.view_mode = 1;
                            st.chase_dist_m = 11.0f;
                            st.look_pitch_deg = -25.0f;
                            st.look_yaw_deg = 11.0f;
                            sky_clouds.reset_temporal_history();
                        };
                        auto advance_flyby = [&](int f) {
                            if (catalan_scenery_capture && f == shot.frames / 2) {
                                // Move ahead of the aircraft for a clean, closer look at the scenery.
                                st.view_mode = 2;
                                st.free_cam_off_m = {0.0f, 4.0f, -12.0f};
                                st.look_pitch_deg = -38.0f;
                                sky_clouds.reset_temporal_history();
                            }
                            st.look_yaw_deg = std::lerp(11.0f, -12.0f, f / float(shot.frames - 1));
                            step_physics_frame(0.0, 0.03, 0.50, 0.0);
                        };

                        // The generic warm-up uses the cockpit. Rehearse the actual chase
                        // camera so its terrain and imagery are resident before frame zero.
                        stage_flyby();
                        for (int f = 0; f < shot.frames && !win.should_close(); ++f) {
                            win.poll_events();
                            advance_flyby(f);
                            if (f % 3 == 0 || f == shot.frames - 1)
                                capture_frame(3.0 * kFrameDt, false, 96);
                        }
                        stage_flyby();
                        streamer.flush_pending_sync(96, 0.25);
                        int quiet_frames = 0;
                        StreamStats stream = streamer.stats();
                        // Give the opening camera one full texture fade after the last upload.
                        constexpr int fade_frames = 48;
                        constexpr int max_settle_frames = 240;
                        for (int f = 0; f < max_settle_frames && quiet_frames < fade_frames && !win.should_close(); ++f) {
                            win.poll_events();
                            capture_frame(kFrameDt, false, 96);
                            streamer.flush_pending_sync(24, 0.04);
                            const StreamStats current = streamer.stats();
                            if (current.queued_jobs == 0 && current.total_uploads == stream.total_uploads)
                                ++quiet_frames;
                            else
                                quiet_frames = 0;
                            stream = current;
                        }
                        std::printf("[SCENERY-PRELOAD] %s | resident=%d queued=%d quiet=%d/%d lod=%d\n",
                                    shot.name, stream.resident_pages, stream.queued_jobs, quiet_frames,
                                    fade_frames, terrain.last_stats().max_active_lod);
                        std::fflush(stdout);
                        profiler.set_scene(shot.name);
                        const int recorded_frames = promo_clip == "catalan_scenery_qa" ? 60 : shot.frames;
                        for (int f = 0; f < recorded_frames && !win.should_close(); ++f) {
                            win.poll_events();
                            advance_flyby(f);
                            save_sim_frame();
                            push_audio(false);
                        }
                        std::printf("[SCENERY-PROMO] %s | %s used=%d | total=%d frames\n",
                                    shot.name, pack.online_provider_name(), pack.online_tiles_used(), video_frame);
                    }
                } else if (promo_clip == "release_036") {
                    struct Shot036 {
                        const char *name;
                        double lat, lon, heading, agl;
                        float chase_dist, yaw0, yaw1, pitch0, pitch1;
                        int frames;
                    };
                    const bool has_costa = (pack.find_region_at(41.8872, 3.1878) != nullptr);
                    const Shot036 shots[] = {
                        {"Zaragoza", 41.6540, -0.8810, 65.0, 105.0, 10.5f, -28.0f, 34.0f, -16.0f, -24.0f, 300},
                        {"Pyrenees", 42.5125, 0.4890, 24.0, 90.0, 11.5f, 20.0f, -18.0f, -18.0f, -18.0f, 300},
                        {"Mediano", 42.3130, 0.2015, 18.0, 95.0, 10.0f, -35.0f, 25.0f, -14.0f, -16.0f, 300},
                        {has_costa ? "Costa Brava" : "Huesca",
                         has_costa ? 41.8872 : 42.1404, has_costa ? 3.1878 : -0.4086,
                         has_costa ? 294.0 : -12.0, 100.0, 11.5f, 14.0f, -18.0f, -24.0f, -22.0f, 300},
                    };
                    season_override = 2; tod_slot = 2; wx_advance = 0.22f;
                    reg_atmo.set_season(2);
                    reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    show_diagnostics = false;
                    auto &st = ac_hud.state();
                    for (const Shot036 &shot : shots) {
                        profiler.set_scene(std::string(shot.name) + " warmup");
                        warm_scene(shot.lat, shot.lon, shot.agl, shot.heading, 450.0, true);
                        const double altitude = pack.sample_elevation(shot.lat, shot.lon) + shot.agl;
                        auto stage_shot = [&] {
                            ac_hud.systems().reset_to_running_default();
                            ac_hud.reset_flight(shot.lat, shot.lon, altitude, shot.heading, 78.0, false);
                            st.paused = false;
                            st.view_mode = 1;
                            st.chase_dist_m = shot.chase_dist;
                            st.look_pitch_deg = shot.pitch0;
                            st.look_yaw_deg = shot.yaw0;
                            sky_clouds.reset_temporal_history();
                        };
                        auto advance_shot = [&](int f) {
                            const float u = f / float(shot.frames - 1);
                            const float sm = u * u * (3.0f - 2.0f * u);
                            st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
                            st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
                            step_physics_frame(0.0, 0.02, 0.56, 0.0);
                        };
                        stage_shot();
                        for (int f = 0; f < shot.frames && !win.should_close(); ++f) {
                            win.poll_events();
                            advance_shot(f);
                            if (f % 3 == 0 || f == shot.frames - 1)
                                capture_frame(3.0 * kFrameDt, false, 96);
                        }
                        stage_shot();
                        streamer.flush_pending_sync(96, 0.25);
                        int quiet_frames = 0;
                        StreamStats stream = streamer.stats();
                        constexpr int fade_frames = 48;
                        constexpr int max_settle_frames = 240;
                        for (int f = 0; f < max_settle_frames && quiet_frames < fade_frames && !win.should_close(); ++f) {
                            win.poll_events();
                            capture_frame(kFrameDt, false, 96);
                            streamer.flush_pending_sync(24, 0.04);
                            const StreamStats current = streamer.stats();
                            if (current.queued_jobs == 0 && current.total_uploads == stream.total_uploads)
                                ++quiet_frames;
                            else
                                quiet_frames = 0;
                            stream = current;
                        }
                        std::printf("[PROMO-036] %s | resident=%d queued=%d quiet=%d/%d lod=%d\n",
                                    shot.name, stream.resident_pages, stream.queued_jobs, quiet_frames,
                                    fade_frames, terrain.last_stats().max_active_lod);
                        std::fflush(stdout);
                        profiler.set_scene(shot.name);
                        for (int f = 0; f < shot.frames && !win.should_close(); ++f) {
                            win.poll_events();
                            advance_shot(f);
                            save_sim_frame();
                            push_audio(false);
                        }
                        std::printf("[PROMO-036] %s | %s used=%d | total=%d frames\n",
                                    shot.name, pack.online_provider_name(), pack.online_tiles_used(), video_frame);
                    }
                } else if (promo_clip == "release_037" || promo_clip == "northern_spain_10") {
                    struct Shot037 {
                        const char *name;
                        double lat, lon, heading, agl;
                        float chase_dist, yaw0, yaw1, pitch0, pitch1;
                        bool cockpit;
                        int frames;
                    };
                    static constexpr Shot037 kShots037[] = {
                        {"Zaragoza — Historic Center",   41.64850, -0.88800,  15.0, 480.0, 11.0f,  22.0f, -18.0f, -18.0f, -18.0f, false, 600},
                        {"Huesca — Cathedral & City",    42.13100, -0.41500,  35.0, 480.0, 11.0f, -22.0f,  18.0f, -16.0f, -20.0f, false, 600},
                        {"Jaca — Pyrenees Citadel",      42.56400, -0.55600,  50.0, 500.0, 11.5f,  20.0f, -20.0f, -16.0f, -18.0f, false, 600},
                        {"Embalse de Mediano — Cockpit", 42.31800,  0.19700,  15.0, 480.0, 11.0f, -10.0f,  12.0f,  -6.0f,  -8.0f, true,  600},
                        {"Castejon de Sos — Pyrenees",   42.51100,  0.49100, 315.0, 520.0, 11.5f,  24.0f, -16.0f, -14.0f, -18.0f, false, 600},
                    };
                    static constexpr Shot037 kShotsNSpain[] = {
                        {"Santander — Cantabria",         43.46917, -3.76621, 245.0, 500.0, 11.0f,  24.0f, -20.0f, -16.0f, -22.0f, false, 600},
                        {"San Sebastian — Basque Coast",  43.32100, -1.98500, 260.0, 500.0, 11.5f, -22.0f,  18.0f, -16.0f, -20.0f, false, 600},
                        {"Picos de Europa — Covadonga",   43.26500, -4.96000, 140.0, 540.0, 12.0f,  20.0f, -22.0f, -14.0f, -18.0f, false, 600},
                        {"Rias Baixas — Galicia",         42.24000, -8.72000, 310.0, 480.0, 11.0f, -12.0f,  12.0f,  -6.0f,  -8.0f, true,  600},
                        {"Segovia — Castilla y Leon",     40.94800, -4.11800,  45.0, 500.0, 12.0f,  22.0f, -18.0f, -16.0f, -20.0f, false, 600},
                    };
                    const bool is_nspain = (promo_clip == "northern_spain_10");
                    const Shot037 *shots = is_nspain ? kShotsNSpain : kShots037;
                    const size_t n_shots = is_nspain ? std::size(kShotsNSpain) : std::size(kShots037);
                    // This promo showcases live regional weather. Remove the
                    // autotest time-of-day defaults and keep the July 2026
                    // simulation clock and dynamic atmosphere in control.
                    season_override = -1; tod_slot = -1; wx_advance = 0.28f;
                    reg_atmo.set_manual_weather_override(false);
                    reg_atmo.set_season(-1);
                    reg_atmo.set_slot(-1.0f);
                    show_diagnostics = false;
                    auto &st = ac_hud.state();
                    for (size_t si = 0; si < n_shots; ++si) {
                        Shot037 timed_shot = shots[si];
                        if (promo_seconds > 0) {
                            const int start = (si * promo_seconds * kVideoFps) / n_shots;
                            const int end = ((si + 1) * promo_seconds * kVideoFps) / n_shots;
                            timed_shot.frames = end - start;
                        }
                        const Shot037 &shot = timed_shot;
                        if (!pack.find_region_at(shot.lat, shot.lon)) {
                            std::fprintf(stderr, "[PROMO-037] No installed pack for %s (%.4f, %.4f)\n",
                                         shot.name, shot.lat, shot.lon);
                            return 1;
                        }
                        profiler.set_scene(std::string(shot.name) + " warmup");
                        warm_scene(shot.lat, shot.lon, shot.agl, shot.heading, 450.0, true);
                        const double altitude = pack.sample_elevation(shot.lat, shot.lon) + shot.agl;
                        auto stage_shot = [&] {
                            ac_hud.systems().reset_to_running_default();
                            ac_hud.reset_flight(shot.lat, shot.lon, altitude, shot.heading, 78.0, false);
                            st.paused = false;
                            st.view_mode = shot.cockpit ? 0 : 1;
                            st.chase_dist_m = shot.chase_dist;
                            st.look_pitch_deg = shot.pitch0;
                            st.look_yaw_deg = shot.yaw0;
                            sky_clouds.reset_temporal_history();
                        };
                        auto advance_shot = [&](int f) {
                            const float u = f / float(shot.frames - 1);
                            const float sm = u * u * (3.0f - 2.0f * u);
                            st.look_yaw_deg = std::lerp(shot.yaw0, shot.yaw1, sm);
                            st.look_pitch_deg = std::lerp(shot.pitch0, shot.pitch1, sm);
                            step_physics_frame(0.0, 0.02, 0.56, 0.0);
                        };
                        stage_shot();
                        for (int f = 0; f < shot.frames && !win.should_close(); ++f) {
                            win.poll_events();
                            advance_shot(f);
                            if (f % 3 == 0 || f == shot.frames - 1)
                                capture_frame(3.0 * kFrameDt, false, 96);
                        }
                        stage_shot();
                        streamer.flush_pending_sync(96, 0.25);
                        int quiet_frames = 0;
                        StreamStats stream = streamer.stats();
                        constexpr int fade_frames = 48;
                        constexpr int max_settle_frames = 240;
                        for (int f = 0; f < max_settle_frames && quiet_frames < fade_frames && !win.should_close(); ++f) {
                            win.poll_events();
                            capture_frame(kFrameDt, false, 96);
                            streamer.flush_pending_sync(24, 0.04);
                            const StreamStats current = streamer.stats();
                            if (current.queued_jobs == 0 && current.total_uploads == stream.total_uploads)
                                ++quiet_frames;
                            else
                                quiet_frames = 0;
                            stream = current;
                        }
                        std::printf("[PROMO-037] %s | resident=%d queued=%d quiet=%d/%d lod=%d\n",
                                    shot.name, stream.resident_pages, stream.queued_jobs, quiet_frames,
                                    fade_frames, terrain.last_stats().max_active_lod);
                        std::fflush(stdout);
                        profiler.set_scene(shot.name);
                        const double capture_start_sim_s = sim_time;
                        for (int f = 0; f < shot.frames && !win.should_close(); ++f) {
                            win.poll_events();
                            advance_shot(f);
                            const bool inside = shot.cockpit;
                            const int shot_view = inside ? 0 : 1;
                            if (st.view_mode != shot_view) {
                                st.view_mode = shot_view;
                                sky_clouds.reset_temporal_history();
                            }
                            save_sim_frame();
                            push_audio(inside);
                        }
                        std::printf("[PROMO-WX-WINDOW] location=%s source=%s start_sim_s=%.3f end_sim_s=%.3f frames=%d\n",
                                    shot.name, weather_source_label(reg_atmo.model_source()),
                                    capture_start_sim_s, sim_time, shot.frames);
                        std::printf("[PROMO-037] %s | %s used=%d | total=%d frames\n",
                                    shot.name, pack.online_provider_name(), pack.online_tiles_used(), video_frame);
                    }
                } else if (promo_clip == "galicia_coast") {
                    season_override = 2; tod_slot = 2; wx_advance = 0.04f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    const double lat0 = 43.3860, lon0 = -8.4060; // A Coruna Peninsula, Tower of Hercules & Coast
                    warm_scene(lat0, lon0, 260.0, 158.0, 900.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().tune_nav_standby(1, 116.40); ac_hud.systems().swap_nav(1); // STG Santiago VOR
                    ac_hud.systems().set_nav_obs_deg(1, 158);
                    ac_hud.reset_flight(lat0, lon0, pack.sample_elevation(lat0, lon0) + 260.0, 158.0, 98.0, false);
                    auto &st = ac_hud.state();
                    st.paused = false; st.view_mode = 0; st.throttle = 0.78; st.mixture = 0.90;
                    st.ap_master = true; st.ap_hdg_hold = true; st.ap_alt_hold = true;
                    st.ap_hdg_deg = 158.0; st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084) / 100.0) * 100.0;
                    for (int f = 0; f < 600 && !win.should_close(); ++f) {
                        win.poll_events();
                        if (f >= 60 && f <= 210) {
                            const double t = (f - 60) / 150.0;
                            st.ap_hdg_deg = std::lerp(158.0, 134.0, t * t * (3.0 - 2.0 * t));
                        }
                        if (f == 240) { st.view_mode = 1; st.chase_dist_m = 12.5f; sky_clouds.reset_temporal_history(); }
                        if (st.view_mode == 0) {
                            const double t = f / 239.0;
                            st.look_yaw_deg = static_cast<float>(9.0 * std::sin(PI_D * t));
                            st.look_pitch_deg = static_cast<float>(std::lerp(-11.5, -7.5, t * t * (3.0 - 2.0 * t)));
                        } else {
                            const double u = (f - 240) / 359.0;
                            const double sm = u * u * (3.0 - 2.0 * u);
                            st.look_yaw_deg = static_cast<float>(std::lerp(-42.0, 50.0, sm));
                            st.look_pitch_deg = static_cast<float>(std::lerp(-11.0, -5.0, sm));
                        }
                        step_physics_frame(0.0, 0.0, 0.78, 0.0);
                        save_sim_frame(false);
                        push_audio(st.view_mode == 0);
                    }
                } else if (promo_clip == "picos_weather") {
                    season_override = 2; tod_slot = 2; wx_advance = 0.78f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
                    const double lat0 = 43.2260, lon0 = -4.8420; // Picos de Europa Limestone Crags & Valley
                    sim_time += 45.0;
                    warm_scene(lat0, lon0, 420.0, 28.0, 900.0);
                    reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true, wx_advance);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().set_pitot_heat_switch(true);
                    ac_hud.systems().set_light_switch(1, true);
                    ac_hud.systems().tune_nav_standby(1, 112.50); ac_hud.systems().swap_nav(1); // ASN Asturias VOR
                    ac_hud.reset_flight(lat0, lon0, pack.sample_elevation(lat0, lon0) + 420.0, 28.0, 96.0, false);
                    auto &st = ac_hud.state();
                    st.paused = false; st.view_mode = 0; st.throttle = 0.82; st.mixture = 0.85;
                    st.ap_master = true; st.ap_hdg_hold = true; st.ap_alt_hold = true;
                    st.ap_hdg_deg = 28.0; st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084) / 100.0) * 100.0;
                    for (int f = 0; f < 600 && !win.should_close(); ++f) {
                        win.poll_events();
                        if (f >= 120 && f <= 260) {
                            const double t = (f - 120) / 140.0;
                            st.ap_hdg_deg = std::lerp(28.0, 8.0, t * t * (3.0 - 2.0 * t));
                        }
                        if (f == 420) { st.view_mode = 1; st.chase_dist_m = 13.5f; sky_clouds.reset_temporal_history(); }
                        if (st.view_mode == 0) {
                            st.look_yaw_deg = static_cast<float>(7.5 * std::sin(2.0 * PI_D * f / 420.0));
                            st.look_pitch_deg = -6.0f;
                        } else {
                            const double u = (f - 420) / 179.0;
                            const double sm = u * u * (3.0 - 2.0 * u);
                            st.look_yaw_deg = static_cast<float>(std::lerp(-30.0, 44.0, sm));
                            st.look_pitch_deg = static_cast<float>(std::lerp(-11.0, -5.5, sm));
                        }
                        step_physics_frame(0.0, 0.0, 0.82, 0.0);
                        save_sim_frame(false);
                        push_audio(st.view_mode == 0);
                    }
                } else if (promo_clip == "basque_takeoff") {
                    const AirportInfo *lebb = pack.find_airport("LEBB");
                    if (!lebb) { std::fprintf(stderr, "[PROMO-CLIP] LEBB not found\n"); return 1; }
                    season_override = 2; tod_slot = 2; wx_advance = 0.22f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    const double dn = (lebb->rwy_lat_b - lebb->rwy_lat_a) * 111132.0;
                    const double de = (lebb->rwy_lon_b - lebb->rwy_lon_a) * 111320.0 * std::cos(lebb->lat * DEG2RAD_D);
                    const double rwy_hdg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
                    warm_scene(lebb->rwy_lat_a, lebb->rwy_lon_a, 80.0, rwy_hdg, 1600.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().set_light_switch(1, true);
                    ac_hud.systems().set_flaps_immediate_deg(10.0);
                    ac_hud.systems().tune_nav_standby(1, 115.90); ac_hud.systems().swap_nav(1); // BLB Bilbao VOR
                    auto &st = ac_hud.state();
                    st.parking_brake = false;
                    ac_hud.reset_flight(lebb->rwy_lat_a, lebb->rwy_lon_a, pack.sample_elevation(lebb->rwy_lat_a, lebb->rwy_lon_a) + 1.5, rwy_hdg, 46.0, true);
                    st.paused = false; st.parking_brake = false; st.view_mode = 0; st.throttle = 1.0; st.mixture = 1.0;
                    for (int f = 0; f < 720 && !win.should_close(); ++f) {
                        win.poll_events();
                        const auto &fs = ac_hud.jsb_state();
                        double pitch_c = 0.0, roll_c = 0.0, thr = 1.0;
                        if (fs.on_ground) {
                            thr = 1.0;
                            if (fs.ias_kt >= 55.0) pitch_c = 0.46;
                        } else {
                            if (fs.agl_m > 90.0) ac_hud.systems().set_flaps_target_deg(0.0);
                            if (f < 500) {
                                pitch_c = (fs.ias_kt < 74.0) ? 0.36 : 0.46;
                                thr = 0.96;
                            } else {
                                if (!st.ap_master) {
                                    st.ap_master = true; st.ap_hdg_hold = true; st.ap_nav_hold = false;
                                    st.ap_hdg_deg = std::fmod(rwy_hdg + 26.0, 360.0);
                                    st.ap_vs_hold = true; st.ap_alt_hold = false; st.ap_vs_fpm = 500.0;
                                    st.ap_alt_arm = true; st.ap_alt_ft = std::round((st.ind_alt_ft + 400.0) / 100.0) * 100.0;
                                }
                                thr = 0.90;
                            }
                        }
                        if (f == 280) { st.view_mode = 1; st.chase_dist_m = 13.0f; sky_clouds.reset_temporal_history(); }
                        if (f == 500) { st.view_mode = 0; sky_clouds.reset_temporal_history(); }
                        if (st.view_mode == 0) {
                            if (f >= 500) {
                                const double u = (f - 500) / 219.0;
                                const double sm = u * u * (3.0 - 2.0 * u);
                                st.look_yaw_deg = static_cast<float>(std::lerp(-2.0, -11.0, sm));
                                st.look_pitch_deg = static_cast<float>(std::lerp(-8.0, -14.0, sm));
                            } else {
                                st.look_yaw_deg = 0.0f;
                                st.look_pitch_deg = -7.0f;
                            }
                        } else {
                            const double u = (f - 280) / 219.0;
                            const double sm = u * u * (3.0 - 2.0 * u);
                            st.look_yaw_deg = static_cast<float>(std::lerp(-36.0, 44.0, sm));
                            st.look_pitch_deg = static_cast<float>(std::lerp(-11.0, -7.0, sm));
                        }
                        step_physics_frame(roll_c, pitch_c, thr, 0.0);
                        save_sim_frame(false);
                        push_audio(st.view_mode == 0);
                    }
                } else if (promo_clip == "castilla_autopilot") {
                    season_override = 3; tod_slot = 6; wx_advance = 0.05f;
                    reg_atmo.set_season(3); reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    // Part A: Castilla y Leon (Valladolid VOR 117.20 + real VS->ALT ARM capture live on 3D OLED!)
                    const double lat_a = 41.6100, lon_a = -4.8700;
                    warm_scene(lat_a, lon_a, 460.0, 345.0, 900.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().tune_nav_standby(1, 117.20); ac_hud.systems().swap_nav(1); // VLL VOR
                    ac_hud.systems().set_nav_obs_deg(1, 10);
                    ac_hud.reset_flight(lat_a, lon_a, pack.sample_elevation(lat_a, lon_a) + 460.0, 345.0, 98.0, false);
                    auto &st = ac_hud.state();
                    st.paused = false; st.view_mode = 0; st.throttle = 0.88; st.mixture = 0.85;
                    st.ap_master = true; st.ap_nav_hold = true; st.ap_hdg_hold = false; st.ap_nav_source = 1; // VOR1!
                    st.ap_vs_hold = true; st.ap_alt_hold = false; st.ap_vs_fpm = 600.0;
                    st.ap_alt_arm = true;
                    st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084 + 210.0) / 100.0) * 100.0;
                    for (int f = 0; f < 420 && !win.should_close(); ++f) {
                        win.poll_events();
                        const double u = f / 419.0;
                        const double sm = u * u * (3.0 - 2.0 * u);
                        st.look_yaw_deg = static_cast<float>(std::lerp(-14.0, -4.0, sm));
                        st.look_pitch_deg = static_cast<float>(std::lerp(-14.0, -7.0, sm));
                        step_physics_frame(0.0, 0.0, st.ap_alt_hold ? 0.74 : 0.90, 0.0);
                        save_sim_frame(false);
                        push_audio(true);
                    }
                    // Part B: Southern Aragon / Teruel golden-hour chase flight (TER 112.70)
                    const double lat_b = 40.4250, lon_b = -1.2100;
                    warm_scene(lat_b, lon_b, 430.0, 255.0, 800.0);
                    ac_hud.systems().tune_nav_standby(1, 112.70); ac_hud.systems().swap_nav(1);
                    ac_hud.reset_flight(lat_b, lon_b, pack.sample_elevation(lat_b, lon_b) + 430.0, 255.0, 102.0, false);
                    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.ap_master = false;
                    for (int f = 0; f < 300 && !win.should_close(); ++f) {
                        win.poll_events();
                        const double u = f / 299.0;
                        const double sm = u * u * (3.0 - 2.0 * u);
                        const double rcmd = -0.35 * std::cos(PI_D * u);
                        st.look_yaw_deg = static_cast<float>(std::lerp(-44.0, 52.0, sm));
                        st.look_pitch_deg = static_cast<float>(std::lerp(-10.0, -4.0, sm));
                        step_physics_frame(rcmd, 0.02, 0.80, 0.0);
                        save_sim_frame(false);
                        push_audio(false);
                    }
                } else if (promo_clip == "ownership_loop") {
                    const AirportInfo *es = pack.find_airport("ES-0205");
                    const AirportInfo *leci = pack.find_airport("LECI");
                    if (!es || !leci) { std::fprintf(stderr, "[PROMO-CLIP] ES-0205/LECI missing\n"); return 1; }
                    season_override = 2; tod_slot = 2; wx_advance = 0.16f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);

                    // Beat 1 (0..180, 3.0s): Live 3D Walkaround around parked EC-VFR at Castejon de Sos
                    transition_world(es->lat, es->lon);
                    frontend.open_airport(*es);
                    const int vg_q = ac_hud.graphics_settings().vegetation_detail == 0
                        ? ((quality == 0) ? 0 : (quality == 1 ? 2 : 3))
                        : std::clamp(ac_hud.graphics_settings().vegetation_detail - 1, 0, 3);
                    vegetation.prepare(pack, *es, vg_q);
                    const auto spot = frontend.parking_spot();
                    double mlat = 111132.0, mlon = 82000.0;
                    nspain::meters_per_degree(spot.lat, mlat, mlon);
                    warm_scene(spot.lat, spot.lon, 25.0, spot.heading, 600.0);
                    frontend.open_airport(*es);
                    vegetation.prepare(pack, *es, vg_q);
                    for (int f = 0; f < 180 && !win.should_close(); ++f) {
                        win.poll_events();
                        const double u = f / 179.0;
                        const double sm = u * u * (3.0 - 2.0 * u);
                        const double ang = std::lerp(-1.35, 1.05, sm);
                        const double rad = std::lerp(7.2, 4.8, sm);
                        const double wl = spot.lat + std::cos(ang) * rad / mlat;
                        const double wn = spot.lon + std::sin(ang) * rad / mlon;
                        const double wa = pack.sample_elevation(wl, wn) + 1.68;
                        const float yaw = static_cast<float>(std::fmod(std::atan2((spot.lon - wn) * mlon, (spot.lat - wl) * mlat) * RAD2DEG_D + 360.0, 360.0));
                        frontend.set_demo_walk(wl, wn, wa, yaw, -8.0f, false);
                        save_sim_frame(false);
                        AudioState silent{}; silent.paused = false; silent.in_cockpit = false; silent.master_volume = 0.35f;
                        silent.wind_speed_mps = 3.5f;
                        audio_timeline.push_back(silent);
                    }

                    // Beat 2 (180..450, 4.5s): Cold-and-Dark Cockpit with Highlighted 3D Startup Sequence Buttons + Real Engine Catch!
                    frontend.board(ac_hud, 14.0);
                    ac_hud.systems().reset_cold_and_dark();
                    ac_hud.systems().set_fuel_selector(nspain::FUEL_SEL_OFF);
                    auto &st = ac_hud.state();
                    st.paused = false; st.view_mode = 0; st.throttle = 0.0; st.mixture = 0.0; st.parking_brake = true;
                    sky_clouds.reset_temporal_history();
                    for (int f = 0; f < 270 && !win.should_close(); ++f) {
                        win.poll_events();
                        if (f == 20) ac_hud.systems().set_fuel_selector(nspain::FUEL_SEL_BOTH);
                        if (f == 40) ac_hud.systems().set_master_battery(true);
                        if (f == 60) ac_hud.systems().set_master_alternator(true);
                        if (f == 80) ac_hud.systems().set_light_switch(0, true);
                        if (f == 100) st.mixture = 1.0;
                        if (f == 120) { ac_hud.systems().actuate_primer(); ac_hud.systems().actuate_primer(); }
                        if (f == 136) st.throttle = 0.14;
                        if (f >= 150 && f < 225) ac_hud.systems().set_magnetos(4); // Crank starter for 1.25s (>0.85s req!)
                        if (f == 225) {
                            ac_hud.systems().set_magnetos(3);
                            ac_hud.systems().set_avionics_master(true);
                        }
                        const double u = f / 269.0;
                        const double sm = u * u * (3.0 - 2.0 * u);
                        st.look_yaw_deg = static_cast<float>(std::lerp(14.0, -10.0, sm));
                        st.look_pitch_deg = static_cast<float>(std::lerp(-20.0, -13.0, sm));
                        step_physics_frame(0.0, 0.0, st.throttle, 1.0);
                        save_sim_frame(false);
                        push_audio(true);
                    }

                    // Beat 3 (450..690, 4.0s): Real JSBSim Takeoff & Climbout over Castejon de Sos
                    const double dn1 = (es->rwy_lat_b - es->rwy_lat_a) * 111132.0;
                    const double de1 = (es->rwy_lon_b - es->rwy_lon_a) * 111320.0 * std::cos(es->lat * DEG2RAD_D);
                    const double es_hdg = std::fmod(std::atan2(de1, dn1) * RAD2DEG_D + 360.0, 360.0);
                    warm_scene(es->rwy_lat_a, es->rwy_lon_a, 60.0, es_hdg, 900.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().set_flaps_immediate_deg(10.0);
                    st.parking_brake = false;
                    ac_hud.reset_flight(es->rwy_lat_a, es->rwy_lon_a, pack.sample_elevation(es->rwy_lat_a, es->rwy_lon_a) + 1.5, es_hdg, 55.0, true);
                    st.paused = false; st.parking_brake = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.throttle = 1.0;
                    sky_clouds.reset_temporal_history();
                    for (int f = 0; f < 240 && !win.should_close(); ++f) {
                        win.poll_events();
                        const auto &fs = ac_hud.jsb_state();
                        const double pcmd = (fs.ias_kt >= 55.0) ? 0.50 : 0.0;
                        const double u = f / 239.0;
                        st.look_yaw_deg = static_cast<float>(std::lerp(-28.0, 36.0, u * u * (3.0 - 2.0 * u)));
                        st.look_pitch_deg = -9.0f;
                        step_physics_frame(0.0, pcmd, 1.0, 0.0);
                        save_sim_frame(false);
                        push_audio(false);
                    }

                    // Beat 4 (690..1170, 8.0s): Real JSBSim Trimmed Approach, Closed-Loop VSI Flare, Rollout & Park at LECI
                    const double dn2 = (leci->rwy_lat_b - leci->rwy_lat_a) * 111132.0;
                    const double de2 = (leci->rwy_lon_b - leci->rwy_lon_a) * 111320.0 * std::cos(leci->lat * DEG2RAD_D);
                    const double leci_hdg = std::fmod(std::atan2(de2, dn2) * RAD2DEG_D + 360.0, 360.0);
                    nspain::meters_per_degree(leci->rwy_lat_a, mlat, mlon);
                    const double app_lat = leci->rwy_lat_a - std::cos(leci_hdg * DEG2RAD_D) * 90.0 / mlat;
                    const double app_lon = leci->rwy_lon_a - std::sin(leci_hdg * DEG2RAD_D) * 90.0 / mlon;
                    warm_scene(app_lat, app_lon, 38.0, leci_hdg, 900.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().set_flaps_immediate_deg(0.0);
                    st.parking_brake = false;
                    ac_hud.reset_flight(app_lat, app_lon, pack.sample_elevation(app_lat, app_lon) + 38.0, leci_hdg, 80.0, false);
                    ac_hud.systems().set_flaps_target_deg(20.0);
                    st.paused = false; st.view_mode = 1; st.chase_dist_m = 12.0f; st.throttle = 0.14;
                    bool touched_down = false;
                    bool did_shutdown = false;
                    for (int f = 0; f < 480 && !win.should_close(); ++f) {
                        win.poll_events();
                        const auto &fs = ac_hud.jsb_state();
                        double thr = 0.08, brk = 0.0, pcmd = 0.0, rcmd = 0.0;
                        if (fs.on_ground) touched_down = true;
                        if (!touched_down) {
                            thr = (fs.agl_m < 9.0) ? 0.02 : 0.12;
                            const double tgt_vsi = (fs.agl_m < 7.0) ? -0.8 : -2.6;
                            pcmd = std::clamp((tgt_vsi - fs.vsi_mps) * 0.14, -0.35, 0.45);
                            const double hdg_err = std::remainder(leci_hdg - fs.heading_deg, 360.0);
                            rcmd = std::clamp(hdg_err * 0.03, -0.25, 0.25);
                        } else {
                            thr = 0.0;
                            brk = (fs.ground_speed_mps > 2.5) ? 0.72 : 1.0;
                            const double hdg_err = std::remainder(leci_hdg - fs.heading_deg, 360.0);
                            rcmd = std::clamp(hdg_err * 0.06, -0.35, 0.35);
                            if (fs.ground_speed_mps <= 1.5 && !did_shutdown && f > 240) {
                                ac_hud.quick_start_or_shutdown();
                                did_shutdown = true;
                            }
                        }
                        const double u = f / 479.0;
                        st.look_yaw_deg = static_cast<float>(std::lerp(24.0, -34.0, u * u * (3.0 - 2.0 * u)));
                        st.look_pitch_deg = -10.0f;
                        step_physics_frame(rcmd, pcmd, thr, brk);
                        save_sim_frame(false);
                        push_audio(false);
                    }
                    frontend.park(ac_hud, *leci);
                } else if (promo_clip == "world_menu_ui") {
                    // Live interactive 1920x1080 Main Menu & World Map UI with animated GPU streamlines across all 8 packs!
                    season_override = 2; tod_slot = 2; wx_advance = 0.46f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true, wx_advance);
                    struct KeyView { double lat, lon; float zoom; int page; const char *ap; };
                    const KeyView keys[] = {
                        {42.85, -8.35, 11.0f, 0, "LEST"}, // Galicia
                        {43.30, -4.85, 15.0f, 0, "LEXJ"}, // Picos de Europa / Asturias
                        {43.25, -2.55, 16.0f, 0, "LEBB"}, // Basque Country
                        {41.90, -4.40, 12.0f, 0, "LEVD"}, // Castilla y Leon
                        {42.52,  0.48, 22.0f, 0, "ES-0205"}, // Aragon Pyrenees home base
                        {41.80,  2.15, 14.0f, 0, "LEBL"}, // Catalunya Coast
                    };
                    bool added_r1 = false, added_r2 = false, added_r3 = false;
                    for (int f = 0; f < 720 && !win.should_close(); ++f) {
                        win.poll_events();
                        sim_time += kFrameDt;
                        if (f < 420) {
                            const double s = (f / 419.0) * 5.0;
                            const int idx = std::min(4, static_cast<int>(s));
                            const double u = s - idx;
                            const double sm = u * u * (3.0 - 2.0 * u);
                            const double lat = std::lerp(keys[idx].lat, keys[idx + 1].lat, sm);
                            const double lon = std::lerp(keys[idx].lon, keys[idx + 1].lon, sm);
                            const float zm = std::lerp(keys[idx].zoom, keys[idx + 1].zoom, static_cast<float>(sm));
                            frontend.set_demo_view(0, lat, lon, zm, keys[idx + (sm > 0.5 ? 1 : 0)].ap, true);
                            if (f == 270 && !added_r1) { if (auto *a = pack.find_airport("ES-0205")) frontend.add_demo_route_airport(*a); added_r1 = true; }
                            if (f == 325 && !added_r2) { if (auto *a = pack.find_airport("LECI")) frontend.add_demo_route_airport(*a); added_r2 = true; }
                            if (f == 380 && !added_r3) { if (auto *a = pack.find_airport("LEBL")) frontend.add_demo_route_airport(*a); added_r3 = true; }
                        } else if (f < 560) {
                            frontend.set_demo_view(1, 42.52, 0.48, 22.0f, "ES-0205", true); // Logbook & Maintenance
                        } else if (f < 640) {
                            frontend.set_demo_view(2, 42.52, 0.48, 22.0f, "ES-0205", true); // Settings
                        } else {
                            frontend.set_demo_view(4, 42.52, 0.48, 22.0f, "ES-0205", true); // Credits & Licenses
                        }
                        frontend.draw_menu(ac_hud, sky_clouds, win, false, tod_slot, &reg_atmo, sim_time);
                        char fp[512];
                        std::snprintf(fp, sizeof(fp), "%s/frame_%05d.ppm", frames_dir.string().c_str(), video_frame++);
                        PlatformWindow::save_framebuffer_png(fp, output_w, output_h);
                        glFlush();
                    }
                } else if (promo_clip == "engine_load_balancing") {
                    season_override = 2; tod_slot = 2; wx_advance = 0.62f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    profiler.set_overlay(true);
                    show_diagnostics = true;
                    promo_inspect_mode = PromoInspectMode::LoadBalancing;
                    // Fly over dense Zaragoza urban core + Ebro bridges + clouds under F4 Ultra -> F2 Balanced -> F1 Low
                    const double lat0 = 41.6380, lon0 = -0.9020;
                    warm_scene(lat0, lon0, 260.0, 28.0, 1400.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.reset_flight(lat0, lon0, pack.sample_elevation(lat0, lon0) + 260.0, 28.0, 108.0, false);
                    auto &st = ac_hud.state();
                    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.5f; st.throttle = 0.86; st.mixture = 0.88;
                    st.ap_master = true; st.ap_hdg_hold = true; st.ap_alt_hold = true;
                    st.ap_hdg_deg = 28.0; st.ap_alt_ft = std::round((st.alt_msl_m * 3.28084) / 100.0) * 100.0;
                    auto set_tier = [&](int tier) {
                        GraphicsSettings gs = ac_hud.graphics_settings();
                        apply_graphics_profile(gs, tier);
                        gs.fps_limit = 60;
                        ac_hud.set_graphics_settings(gs);
                        quality = gs.quality_preset;
                        sky_clouds.reset_temporal_history();
                    };
                    set_tier(2); // F3 Ultra (Heavy 100% Native Zaragoza towers + clouds)
                    for (int f = 0; f < 600 && !win.should_close(); ++f) {
                        win.poll_events();
                        if (f < 140) {
                            promo_inspect_stage = "ULTRA F3 (100% NATIVE STRESS)";
                        } else if (f == 140) {
                            set_tier(1); // Switch to F2 High
                            promo_inspect_stage = "HIGH F2 (DEDICATED GPU)";
                        } else if (f < 360) {
                            promo_inspect_stage = "HIGH F2 (DEDICATED GPU)";
                        } else if (f == 360) {
                            st.view_mode = 0;
                            sky_clouds.reset_temporal_history();
                            promo_inspect_stage = "SCALED SCENE + 100% COCKPIT";
                        } else if (f < 480) {
                            promo_inspect_stage = "SCALED SCENE + 100% COCKPIT";
                        } else if (f == 480) {
                            set_tier(0); // Switch to F1 Balanced (FlightFrameBudget engages live!)
                            promo_inspect_stage = "BALANCED F1 (ADAPTIVE 60 FPS)";
                        } else {
                            promo_inspect_stage = "BALANCED F1 (ADAPTIVE 60 FPS)";
                        }
                        if (f < 360) {
                            const double u = f / 359.0;
                            const double sm = u * u * (3.0 - 2.0 * u);
                            st.look_yaw_deg = static_cast<float>(std::lerp(-36.0, 44.0, sm));
                            st.look_pitch_deg = static_cast<float>(std::lerp(-15.0, -7.0, sm));
                        } else {
                            const double u = (f - 360) / 239.0;
                            const double sm = u * u * (3.0 - 2.0 * u);
                            st.look_yaw_deg = static_cast<float>(std::lerp(-10.0, 10.0, sm));
                            st.look_pitch_deg = -10.5f;
                        }
                        step_physics_frame(0.0, 0.0, 0.86, 0.0);
                        save_sim_frame(true);
                        push_audio(st.view_mode == 0);
                    }
                    promo_inspect_mode = PromoInspectMode::None;
                    promo_inspect_stage = nullptr;
                    profiler.set_overlay(false);
                } else if (promo_clip == "engine_tile_loading") {
                    season_override = 2; tod_slot = 2; wx_advance = 0.24f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::CIERZO_NW);
                    profiler.set_overlay(true);
                    show_diagnostics = true;
                    promo_inspect_mode = PromoInspectMode::TileStreaming;
                    // Part A (0..260): Castejon Pyrenees PNOA -> Full CDLOD Quadtree LOD & Morph Wireframe inspection
                    const double lat_a = 42.5313, lon_a = 0.4768;
                    warm_scene(lat_a, lon_a, 340.0, 198.0, 1200.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.reset_flight(lat_a, lon_a, pack.sample_elevation(lat_a, lon_a) + 340.0, 198.0, 115.0, false);
                    auto &st = ac_hud.state();
                    st.paused = false; st.view_mode = 1; st.chase_dist_m = 14.0f;
                    for (int f = 0; f < 260 && !win.should_close(); ++f) {
                        win.poll_events();
                        if (f < 55) {
                            promo_cdlod_debug_alpha = 0.0f;
                            promo_inspect_stage = "PNOA ORTHO + BC7 STREAMING";
                        } else if (f < 90) {
                            promo_cdlod_debug_alpha = static_cast<float>(f - 55) / 35.0f * 0.90f;
                            promo_inspect_stage = "CDLOD QUADTREE + GEOMORPH";
                        } else {
                            promo_cdlod_debug_alpha = 0.90f;
                            promo_inspect_stage = "CDLOD QUADTREE + GEOMORPH";
                        }
                        const double u = f / 259.0;
                        st.look_yaw_deg = static_cast<float>(std::lerp(-24.0, 28.0, u * u * (3.0 - 2.0 * u)));
                        st.look_pitch_deg = -15.5f;
                        step_physics_frame(0.0, 0.04, 0.90, 0.0);
                        save_sim_frame(true);
                        push_audio(false);
                    }
                    // Part B (260..600): 350-knot rapid terrain/city/traffic streaming into Zaragoza with quadtree radar & split overlay
                    const double lat_b = 41.6120, lon_b = -0.9280;
                    warm_scene(lat_b, lon_b, 380.0, 32.0, 2400.0);
                    ac_hud.reset_flight(lat_b, lon_b, pack.sample_elevation(lat_b, lon_b) + 380.0, 32.0, 350.0, false);
                    st.slew_fast = true; st.speed_mps = 180.0; st.view_mode = 1; st.chase_dist_m = 14.0f;
                    sky_clouds.reset_temporal_history();
                    for (int f = 0; f < 340 && !win.should_close(); ++f) {
                        win.poll_events();
                        if (f < 150) {
                            promo_cdlod_debug_alpha = 0.82f;
                            promo_inspect_stage = "350KT QUADTREE + CITY STREAM";
                        } else if (f < 210) {
                            promo_cdlod_debug_alpha = std::lerp(0.82f, 0.0f, static_cast<float>(f - 150) / 60.0f);
                            promo_inspect_stage = "350KT LIVE PNOA + BUILDINGS";
                        } else {
                            promo_cdlod_debug_alpha = 0.45f * (0.5f + 0.5f * std::sin(static_cast<float>(f - 210) * 0.06f));
                            promo_inspect_stage = "CITY CHUNKS + PBO RING";
                        }
                        const double u = f / 339.0;
                        st.look_yaw_deg = static_cast<float>(std::lerp(-28.0, 38.0, u * u * (3.0 - 2.0 * u)));
                        st.look_pitch_deg = -16.0f;
                        step_physics_frame(0.0, 0.0, 0.85, 0.0);
                        save_sim_frame(true);
                        push_audio(false);
                    }
                    promo_cdlod_debug_alpha = 0.0f;
                    promo_inspect_mode = PromoInspectMode::None;
                    promo_inspect_stage = nullptr;
                    profiler.set_overlay(false);
                    st.slew_fast = false;
                } else if (promo_clip == "engine_weather_cloud_terrain" || promo_clip == "weather_windshield_035") {
                    season_override = 2; tod_slot = 2; wx_advance = 0.50f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
                    reg_atmo.update_refinement_center(42.3400, 0.2200);
                    show_diagnostics = true;
                    promo_inspect_mode = PromoInspectMode::WeatherCloudsWindshield;
                    auto &st = ac_hud.state();
                    if (promo_clip == "engine_weather_cloud_terrain") {
                        // Act 1 (0..220): Panoramic 3D weather solver + RK2 streamlines condensing across Pyrenean ridges
                        const double lat0 = 42.5150, lon0 = 0.4810;
                        warm_scene(lat0, lon0, 320.0, 0.0, 1200.0);
                        ac_hud.systems().reset_to_running_default();
                        ac_hud.reset_flight(lat0, lon0, pack.sample_elevation(lat0, lon0) + 320.0, 0.0, 95.0, false);
                        st.paused = false; st.view_mode = 2; st.free_cam_off_m = {0.0f, 50.0f, 0.0f};
                        char solver_stage[96]{};
                        for (int f = 0; f < 220 && !win.should_close(); ++f) {
                            win.poll_events();
                            const double u = f / 219.0;
                            std::snprintf(solver_stage, sizeof(solver_stage), "R0 %dx%dx%d | R1 %dx%d LOCAL",
                                          reg_atmo.grid_width(), reg_atmo.grid_height(), kWeatherLevelCount,
                                          reg_atmo.local_grid_width(), reg_atmo.local_grid_height());
                            promo_inspect_stage = solver_stage;
                            st.look_yaw_deg = static_cast<float>(std::lerp(-18.0, 18.0, u * u * (3.0 - 2.0 * u)));
                            st.look_pitch_deg = -5.0f;
                            step_physics_frame(0.0, 0.0, 0.78, 0.0);
                            save_sim_frame(true, true);
                            push_audio(false);
                        }
                        // Act 2 (220..390): Chase pass entering dense opaque storm cumulus bank (true zero-vis IMC!)
                        wx_advance = 0.96f;
                        warm_scene(42.5360, 0.4790, 1180.0, 340.0, 900.0);
                        ac_hud.reset_flight(42.5360, 0.4790, pack.sample_elevation(42.5360, 0.4790) + 1180.0, 340.0, 102.0, false);
                        st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f;
                        sky_clouds.reset_temporal_history();
                        for (int f = 0; f < 170 && !win.should_close(); ++f) {
                            win.poll_events();
                            const double u = f / 169.0;
                            promo_inspect_stage = "3D RAYMARCHED STORM CLOUDS";
                            st.look_yaw_deg = static_cast<float>(std::lerp(-34.0, 30.0, u * u * (3.0 - 2.0 * u)));
                            st.look_pitch_deg = -5.5f;
                            step_physics_frame(0.08 * std::sin(PI_D * u), 0.02, 0.82, 0.0);
                            save_sim_frame(true, true);
                            push_audio(false);
                        }
                    }
                    if (promo_clip == "weather_windshield_035") {
                        show_diagnostics = false;
                        promo_inspect_mode = PromoInspectMode::None;
                        promo_inspect_stage = nullptr;
                        wx_advance = 0.08f;
                        reg_atmo.set_season(2);
                        reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
                        reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true, wx_advance);
                        warm_scene(42.5313, 0.4768, 230.0, 160.0, 1500.0, true);
                        ac_hud.systems().reset_to_running_default();
                        ac_hud.reset_flight(42.5313, 0.4768, pack.sample_elevation(42.5313, 0.4768) + 230.0, 160.0, 78.0, false);
                        st.paused = false; st.view_mode = 0; st.throttle = 0.55; st.wiper_mode = 0;
                        sky_clouds.reset_temporal_history();
                        auto smooth_rng = [](int f, int f0, int f1, float a, float b) {
                            const float u = std::clamp(float(f - f0) / float(std::max(1, f1 - f0)), 0.0f, 1.0f);
                            return std::lerp(a, b, u * u * (3.0f - 2.0f * u));
                        };
                        for (int f = 0; f < 720 && !win.should_close(); ++f) {
                            win.poll_events();
                            if (f <= 95) wx_advance = smooth_rng(f, 0, 95, 0.08f, 0.58f);
                            else if (f <= 210) wx_advance = smooth_rng(f, 95, 210, 0.58f, 1.00f);
                            else wx_advance = 1.00f;
                            if (f == 370) st.wiper_mode = 3;
                            if (f < 110) {
                                st.look_yaw_deg = smooth_rng(f, 0, 109, 0.0f, 24.0f);
                                st.look_pitch_deg = smooth_rng(f, 0, 109, -5.5f, -3.5f);
                            } else if (f < 240) {
                                st.look_yaw_deg = smooth_rng(f, 110, 239, 24.0f, 66.0f);
                                st.look_pitch_deg = smooth_rng(f, 110, 239, -3.5f, 1.5f);
                            } else if (f < 310) {
                                st.look_yaw_deg = smooth_rng(f, 240, 309, 66.0f, 58.0f);
                                st.look_pitch_deg = 1.5f;
                            } else if (f < 400) {
                                st.look_yaw_deg = smooth_rng(f, 310, 399, 58.0f, 0.0f);
                                st.look_pitch_deg = smooth_rng(f, 310, 399, 1.5f, -6.0f);
                            } else if (f < 480) {
                                st.look_yaw_deg = smooth_rng(f, 400, 479, 0.0f, -12.0f);
                                st.look_pitch_deg = -6.0f;
                            } else if (f < 590) {
                                st.look_yaw_deg = smooth_rng(f, 480, 589, -12.0f, -60.0f);
                                st.look_pitch_deg = smooth_rng(f, 480, 589, -6.0f, -1.0f);
                            } else if (f < 655) {
                                st.look_yaw_deg = smooth_rng(f, 590, 654, -60.0f, 14.0f);
                                st.look_pitch_deg = smooth_rng(f, 590, 654, -1.0f, -5.5f);
                            } else {
                                st.look_yaw_deg = smooth_rng(f, 655, 719, 14.0f, 0.0f);
                                st.look_pitch_deg = -5.5f;
                            }
                            const double thr = (f >= 400 && f < 590) ? 0.95 : 0.62;
                            const double rcmd = (f >= 480 && f < 590) ? 0.22 : 0.0;
                            step_physics_frame(rcmd, 0.0, thr, 0.0);
                            if ((f <= 260 && (f % 4) == 0) || (f % 10) == 0) {
                                update_environment(true);
                            }
                            if (f == 0 || f == 120 || f == 240 || f == 360 || f == 480 || f == 600 || f == 719) {
                                std::printf("[WX-WINDSHIELD] f=%d wx=%.2f rain=%.2f mm/h yaw=%.1f wiper=%d\n",
                                            f, wx_advance, ac_hud.last_air().precipitation_mm_hr,
                                            st.look_yaw_deg, st.wiper_mode);
                                std::fflush(stdout);
                            }
                            save_sim_frame(false, false);
                            push_audio(true);
                        }
                    } else {
                        // Storm cockpit with the selected film buffer, wipers and airflow.
                        wx_advance = 0.96f;
                        sim_time += 45.0;
                        reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true, wx_advance);
                        warm_scene(42.5313, 0.4768, 180.0, 160.0, 900.0);
                        ac_hud.systems().reset_to_running_default();
                        ac_hud.reset_flight(42.5313, 0.4768, pack.sample_elevation(42.5313, 0.4768) + 180.0, 160.0, 58.0, false);
                        st.paused = false; st.view_mode = 0; st.throttle = 0.25; st.wiper_mode = 0;
                        sky_clouds.reset_temporal_history();
                        for (int f = 0; f < 300 && !win.should_close(); ++f) {
                            win.poll_events();
                            if (f < 80) promo_inspect_stage = "LOW SPEED WET FILM ACCUM";
                            else if (f < 185) promo_inspect_stage = "3D PANTOGRAPH WIPER SWEEP";
                            else promo_inspect_stage = "HIGH AIRSPEED + XWIND SHEAR";
                            if (f == 75) st.wiper_mode = 3;
                            const double thr = (f < 85) ? 0.30 : 1.0;
                            const double rcmd = (f >= 150 && f <= 265) ? 0.32 : 0.0;
                            st.look_yaw_deg = 0.0f; st.look_pitch_deg = -7.0f;
                            step_physics_frame(rcmd, 0.0, thr, 0.0);
                            save_sim_frame(true, false);
                            push_audio(true);
                        }
                    }
                    promo_inspect_mode = PromoInspectMode::None;
                    promo_inspect_stage = nullptr;
                } else if (promo_clip == "engine_aircraft_systems") {
                    const AirportInfo *es = pack.find_airport("ES-0205");
                    if (!es) return 1;
                    season_override = 2; tod_slot = 2; wx_advance = 0.25f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    show_diagnostics = true;
                    promo_inspect_mode = PromoInspectMode::AircraftSystems;
                    frontend.open_airport(*es);
                    const auto spot = frontend.parking_spot();
                    warm_scene(spot.lat, spot.lon, 25.0, spot.heading, 500.0);
                    frontend.open_airport(*es);
                    frontend.board(ac_hud, 14.0);
                    ac_hud.systems().reset_cold_and_dark();
                    ac_hud.systems().set_fuel_selector(nspain::FUEL_SEL_OFF);
                    auto &st = ac_hud.state();
                    st.paused = false; st.view_mode = 0; st.throttle = 0.0; st.mixture = 0.0; st.parking_brake = true;
                    sky_clouds.reset_temporal_history();
                    for (int f = 0; f < 600 && !win.should_close(); ++f) {
                        win.poll_events();
                        if (f < 110) promo_inspect_stage = "COLD & DARK -> MASTER BAT";
                        else if (f < 255) promo_inspect_stage = "PRIME + STARTER BUS SAG";
                        else if (f < 425) promo_inspect_stage = "LIVE BREAKER FAULT TRIP/RST";
                        else promo_inspect_stage = "MAG DROP + FLAPS + PITOT";

                        if (f == 30)  ac_hud.systems().set_fuel_selector(nspain::FUEL_SEL_BOTH);
                        if (f == 50)  ac_hud.systems().set_master_battery(true);
                        if (f == 75)  ac_hud.systems().set_master_alternator(true);
                        if (f == 90)  { ac_hud.systems().set_light_switch(0, true); ac_hud.systems().set_light_switch(2, true); ac_hud.systems().set_light_switch(4, true); }
                        if (f == 110) ac_hud.systems().set_avionics_master(true);
                        if (f == 125) st.mixture = 1.0;
                        if (f == 138 || f == 150) ac_hud.systems().actuate_primer();
                        if (f == 160) st.throttle = 0.16;
                        if (f >= 170 && f < 235) ac_hud.systems().set_magnetos(4); // Starter crank -> bus sags to ~18V
                        if (f == 235) ac_hud.systems().set_magnetos(3);
                        if (f == 255) {
                            ac_hud.systems().tune_nav_standby(1, 116.40); ac_hud.systems().swap_nav(1);
                            ac_hud.systems().set_pitot_heat_switch(true);
                            ac_hud.systems().set_light_switch(1, true);
                            ac_hud.systems().set_light_switch(3, true);
                        }
                        // Live breaker trip -> GNS430 & Landing Light physically go out on 3D cockpit + schematic!
                        if (f == 280) {
                            ac_hud.systems().trip_breaker(nspain::CB_AVIONICS_BUS_1);
                            ac_hud.systems().trip_breaker(nspain::CB_LAND_LIGHT);
                        }
                        if (f == 370) {
                            ac_hud.systems().set_breaker_pulled(nspain::CB_AVIONICS_BUS_1, false);
                            ac_hud.systems().set_breaker_pulled(nspain::CB_LAND_LIGHT, false);
                        }
                        // Magneto check (BOTH -> R -> L -> BOTH), Tank Selector LEFT, Flaps 20 deg!
                        if (f == 430) { st.throttle = 0.65; ac_hud.systems().set_fuel_selector(nspain::FUEL_SEL_LEFT); }
                        if (f == 460) ac_hud.systems().set_magnetos(1); // R mag check
                        if (f == 495) ac_hud.systems().set_magnetos(2); // L mag check
                        if (f == 525) { ac_hud.systems().set_magnetos(3); ac_hud.systems().set_flaps_target_deg(20.0); }
                        const double u = f / 599.0;
                        const double sm = u * u * (3.0 - 2.0 * u);
                        st.look_yaw_deg = static_cast<float>(std::lerp(12.0, -10.0, sm));
                        st.look_pitch_deg = static_cast<float>(std::lerp(-22.0, -14.0, sm));
                        step_physics_frame(0.0, 0.0, st.throttle, 1.0);
                        save_sim_frame(true, false);
                        push_audio(true);
                    }
                    promo_inspect_mode = PromoInspectMode::None;
                    promo_inspect_stage = nullptr;
                } else if (promo_clip == "engine_aircraft_physics") {
                    const AirportInfo *es = pack.find_airport("ES-0205");
                    const AirportInfo *leci = pack.find_airport("LECI");
                    if (!es || !leci) return 1;
                    season_override = 2; tod_slot = 2; wx_advance = 0.36f;
                    reg_atmo.set_season(2); reg_atmo.set_regime(WindRegime::CIERZO_NW);
                    physics_debug = true;
                    show_diagnostics = true;
                    promo_inspect_mode = PromoInspectMode::AircraftPhysics;
                    // Act 1 (0..140): Rough grass strip ES-0205 takeoff roll -> strut unloading WOW 1/1/1 -> 0/0/0 -> climb!
                    const double dn1 = (es->rwy_lat_b - es->rwy_lat_a) * 111132.0;
                    const double de1 = (es->rwy_lon_b - es->rwy_lon_a) * 111320.0 * std::cos(es->lat * DEG2RAD_D);
                    const double es_hdg = std::fmod(std::atan2(de1, dn1) * RAD2DEG_D + 360.0, 360.0);
                    warm_scene(es->rwy_lat_a, es->rwy_lon_a, 60.0, es_hdg, 1100.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().set_flaps_immediate_deg(10.0);
                    auto &st = ac_hud.state();
                    st.parking_brake = false;
                    ac_hud.reset_flight(es->rwy_lat_a, es->rwy_lon_a, es->rwy_elev_a + 1.0, es_hdg, 34.0, true);
                    st.paused = false; st.parking_brake = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.throttle = 1.0;
                    sky_clouds.reset_temporal_history();
                    for (int f = 0; f < 140 && !win.should_close(); ++f) {
                        win.poll_events();
                        const auto &fs = ac_hud.jsb_state();
                        promo_inspect_stage = fs.on_ground ? "GRASS ROLLOUT (WOW 1/1/1)" : "ROTATION & CLIMB (WOW 0/0/0)";
                        const double pcmd = (fs.ias_kt >= 52.0) ? 0.56 : 0.0;
                        const double u = f / 139.0;
                        st.look_yaw_deg = static_cast<float>(std::lerp(-34.0, 28.0, u * u * (3.0 - 2.0 * u)));
                        st.look_pitch_deg = -10.5f;
                        step_physics_frame(0.0, pcmd, 1.0, 0.0);
                        save_sim_frame(true, false);
                        push_audio(false);
                    }
                    // Act 2 (140..280): Intentional Power-Off Aerodynamic Stall (CL_max!) & Smooth Nose-Down Recovery
                    warm_scene(42.5313, 0.4768, 950.0, 160.0, 1000.0);
                    ac_hud.systems().set_flaps_immediate_deg(0.0);
                    ac_hud.reset_flight(42.5313, 0.4768, pack.sample_elevation(42.5313, 0.4768) + 950.0, 160.0, 62.0, false);
                    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f;
                    sky_clouds.reset_temporal_history();
                    for (int f = 0; f < 140 && !win.should_close(); ++f) {
                        win.poll_events();
                        const auto &fs = ac_hud.jsb_state();
                        const bool recover = (f >= 90);
                        promo_inspect_stage = recover ? "STALL RECOVERY (FULL PWR)" : (fs.stalled ? "STALLED AT CL_MAX!" : "APPROACH TO STALL (AoA UP)");
                        const double thr = recover ? 1.0 : 0.0;
                        const double pcmd = recover ? -0.35 : 0.92;
                        const double u = f / 139.0;
                        st.look_yaw_deg = static_cast<float>(std::lerp(42.0, -30.0, u * u * (3.0 - 2.0 * u)));
                        st.look_pitch_deg = -7.0f;
                        step_physics_frame(0.0, pcmd, thr, 0.0);
                        save_sim_frame(true, false);
                        push_audio(false);
                    }
                    // Act 3 (280..1100): Stabilized Flapped Approach, Flare & Wet Asphalt Oleo Strut Compression + Braking at LECI!
                    wx_advance = 0.64f;
                    reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                    reg_atmo.update_field(sky_clouds.atmo().sun_dir, sim_time, true, wx_advance);
                    const double dn2 = (leci->rwy_lat_b - leci->rwy_lat_a) * 111132.0;
                    const double de2 = (leci->rwy_lon_b - leci->rwy_lon_a) * 111320.0 * std::cos(leci->lat * DEG2RAD_D);
                    const double leci_hdg = std::fmod(std::atan2(de2, dn2) * RAD2DEG_D + 360.0, 360.0);
                    const double leci_rad = leci_hdg * DEG2RAD_D;
                    const double rwy_len_m = std::max(400.0, std::hypot(de2, dn2));
                    double mlat = 111132.0, mlon = 82000.0;
                    nspain::meters_per_degree(leci->rwy_lat_a, mlat, mlon);
                    const double app_lat = leci->rwy_lat_a + std::cos(leci_rad) * 40.0 / mlat;
                    const double app_lon = leci->rwy_lon_a + std::sin(leci_rad) * 40.0 / mlon;
                    warm_scene(app_lat, app_lon, 35.0, leci_hdg, 900.0);
                    ac_hud.systems().reset_to_running_default();
                    ac_hud.systems().set_flaps_immediate_deg(0.0);
                    st.parking_brake = false;
                    ac_hud.reset_flight(app_lat, app_lon, pack.sample_elevation(app_lat, app_lon) + 35.0, leci_hdg, 80.0, false);
                    ac_hud.systems().set_flaps_target_deg(20.0);
                    st.paused = false; st.view_mode = 1; st.chase_dist_m = 13.0f; st.throttle = 0.22;
                    bool td = false;
                    for (int f = 0; f < 820 && !win.should_close(); ++f) {
                        win.poll_events();
                        const auto &fs = ac_hud.jsb_state();
                        if (fs.on_ground) td = true;
                        promo_inspect_stage = td ? "ASPHALT STRUT + BRAKE" : "CROSSWIND APPROACH & FLARE";
                        const double rel_n = (fs.lat_deg - leci->rwy_lat_a) * 111132.0;
                        const double rel_e = (fs.lon_deg - leci->rwy_lon_a) * 111320.0 * std::cos(leci->rwy_lat_a * DEG2RAD_D);
                        const double along = rel_e * std::sin(leci_rad) + rel_n * std::cos(leci_rad);
                        const double xtrack = rel_e * std::cos(leci_rad) - rel_n * std::sin(leci_rad);
                        double thr = 0.20, brk = 0.0, pcmd = 0.0, rcmd = 0.0;
                        if (!td) {
                            const double aim_hdg = leci_hdg - std::atan2(xtrack, 220.0) * RAD2DEG_D;
                            rcmd = std::clamp(std::remainder(aim_hdg - fs.heading_deg, 360.0) * 0.035, -0.25, 0.25);
                            const double rwy_frac = std::clamp(along / rwy_len_m, 0.0, 1.0);
                            const double rwy_msl_here = leci->rwy_elev_a * (1.0 - rwy_frac) + leci->rwy_elev_b * rwy_frac + 0.35;
                            const double h_rwy = fs.alt_msl_m - rwy_msl_here;
                            thr = (h_rwy < 7.5) ? 0.0 : std::clamp(0.16 + (64.0 - fs.ias_kt) * 0.025, 0.0, 0.40);
                            const double tgt_vsi = std::lerp(-0.85, -3.3, std::clamp((h_rwy - 1.3) / 8.5, 0.0, 1.0));
                            pcmd = std::clamp((tgt_vsi - fs.vsi_mps) * 0.20, -0.35, 0.42);
                        } else {
                            thr = 0.0; pcmd = 0.0;
                            brk = (fs.ground_speed_mps > 1.8) ? 0.78 : 1.0;
                            const double herr = std::remainder(leci_hdg - fs.heading_deg, 360.0);
                            rcmd = std::clamp(herr * 0.06, -0.35, 0.35);
                        }
                        const double u = f / 819.0;
                        st.look_yaw_deg = static_cast<float>(std::lerp(24.0, -32.0, u * u * (3.0 - 2.0 * u)));
                        st.look_pitch_deg = -10.0f;
                        step_physics_frame(rcmd, pcmd, thr, brk);
                        save_sim_frame(true, false);
                        push_audio(false);
                    }
                    promo_inspect_mode = PromoInspectMode::None;
                    promo_inspect_stage = nullptr;
                } else {
                    std::fprintf(stderr, "[PROMO-CLIP] Unknown clip '%s'\n", promo_clip.c_str());
                    return 2;
                }

                if (!audio_timeline.empty()) {
                    const std::string audio_path = (std::filesystem::path(autotest_dir) / "cockpit_audio.wav").string();
                    AudioEngine::write_wav(audio_path, audio_timeline, kFrameDt);
                }
                std::printf("[PROMO-CLIP] %s | captured %d frames at %d FPS -> %s/frames\n",
                            promo_clip.c_str(), video_frame, kVideoFps, autotest_dir.c_str());
                return win.should_close() ? 1 : 0;
            }
            if (promo_video) {
                struct PromoVideoScene {
                    const char *name;
                    double lat0, lon0, lat1, lon1, agl_m, heading_deg;
                    int view_mode;
                    float look_yaw_deg, look_pitch_deg;
                    WindRegime regime;
                    float weather;
                    int season;
                    double warm_advance_s;
                    bool model_overlay;
                };
                static constexpr int kVideoFps = 30;
                static constexpr int kFramesPerScene = 75;
                const std::array<PromoVideoScene, 6> scenes{{
                    {"pyrenees_cockpit", 42.53131, 0.47676, 42.53280, 0.47490, 350.0, 315.0, 0, 0.0f, -5.0f,
                     WindRegime::PYRENEAN_THERMAL, 0.54f, 2, 8.0, false},
                    {"mediano_chase", 42.31200, 0.19400, 42.31370, 0.19550, 650.0, 24.0, 1, 38.0f, -10.0f,
                     WindRegime::FOEHN_SUR, 0.50f, 2, 10.0, false},
                    {"barcelona_beaches_chase", 41.36400, 2.19900, 41.36520, 2.19750, 900.0, 305.0, 1, -22.0f, -8.0f,
                     WindRegime::PYRENEAN_THERMAL, 0.48f, 2, 12.0, false},
                    {"costa_brava_chase", 41.95450, 3.24200, 41.95580, 3.24360, 560.0, 305.0, 1, -2.0f, -6.0f,
                     WindRegime::CIERZO_NW, 0.38f, 2, 10.0, false},
                    {"catalan_pyrenees_cockpit", 42.33870, 1.40920, 42.34020, 1.40750, 950.0, 350.0, 0, -18.0f, -9.0f,
                     WindRegime::WINTER_ICING, 0.80f, 0, 16.0, false},
                    {"storm_cockpit", 42.53131, 0.47676, 42.53230, 0.47540, 140.0, 160.0, 0, 0.0f, -6.0f,
                     WindRegime::CONVECTIVE_STORM, 0.94f, 2, 75.0, false}
                }};
                const auto frames_dir = std::filesystem::path(autotest_dir) / "frames";
                std::filesystem::create_directories(frames_dir);
                reg_atmo.set_manual_weather_override(true);
                std::vector<AudioState> audio_timeline;
                audio_timeline.reserve(scenes.size() * kFramesPerScene);
                int video_frame = 0;
                for (const auto &scene : scenes) {
                    profiler.set_scene(std::string("promo video ") + scene.name);
                    season_override = scene.season;
                    reg_atmo.set_season(scene.season);
                    reg_atmo.set_regime(scene.regime);
                    wx_advance = scene.weather;
                    const float aircraft_pitch = -2.5f;
                    const bool debug_model = scene.model_overlay;
                    const std::string preview_name = std::string("video_preview_") + scene.name + ".png";
                    snap(preview_name, scene.lat0, scene.lon0, scene.agl_m, scene.heading_deg,
                         aircraft_pitch, scene.view_mode, scene.warm_advance_s,
                         scene.look_yaw_deg, scene.look_pitch_deg, 0.0, 0.0, false,
                         debug_model, false);
                    FlightSimState &state = ac_hud.state();
                    state.paused = true;
                    state.speed_mps = 38.0;
                    state.look_yaw_deg = scene.look_yaw_deg;
                    state.look_pitch_deg = scene.look_pitch_deg;
                    for (int f = 0; f < kFramesPerScene && !win.should_close(); ++f) {
                        const double t = static_cast<double>(f) / static_cast<double>(kFramesPerScene - 1);
                        const double eased = t * t * (3.0 - 2.0 * t);
                        state.lat_deg = std::lerp(scene.lat0, scene.lat1, eased);
                        state.lon_deg = std::lerp(scene.lon0, scene.lon1, eased);
                        state.ground_m = pack.sample_elevation(state.lat_deg, state.lon_deg);
                        state.alt_msl_m = state.ground_m + scene.agl_m + 12.0 * std::sin(PI_D * t);
                        state.heading_deg = scene.heading_deg + 2.2 * std::sin(PI_D * t);
                        state.pitch_deg = aircraft_pitch + 0.8 * std::sin(2.0 * PI_D * t);
                        state.roll_deg = 5.5 * std::sin(2.0 * PI_D * t);
                        const double orbit_ease = t * t * (3.0 - 2.0 * t);
                        const float orbit_yaw = scene.view_mode == 1
                            ? static_cast<float>(std::lerp(-52.0, 52.0, orbit_ease)) : 0.0f;
                        state.look_yaw_deg = scene.look_yaw_deg + orbit_yaw +
                            2.0f * static_cast<float>(std::sin(PI_D * t));
                        state.look_pitch_deg = scene.look_pitch_deg + 1.0f * static_cast<float>(std::sin(PI_D * t));
                        state.aileron = 0.12 * std::sin(2.0 * PI_D * t);
                        state.rudder = -state.aileron * 0.45;
                        state.vel_east_mps = state.speed_mps * std::sin(state.heading_deg * DEG2RAD_D);
                        state.vel_north_mps = state.speed_mps * std::cos(state.heading_deg * DEG2RAD_D);
                        step_flight(1.0 / static_cast<double>(kVideoFps));
                        char frame_path[512];
                        std::snprintf(frame_path, sizeof(frame_path), "%s/frame_%05d.png",
                                      frames_dir.string().c_str(), video_frame++);
                        capture_frame(1.0 / static_cast<double>(kVideoFps), false, 128,
                                      frame_path, 50.0f, debug_model);

                        const LocalAirSample &air = ac_hud.last_air();
                        AudioState sound{};
                        sound.paused = false;
                        sound.engine_running = true;
                        sound.in_cockpit = true; // Keep a consistent cockpit perspective under the exterior montage.
                        sound.on_ground = false;
                        sound.master_volume = 0.78f;
                        sound.rpm = 2320.0f + 120.0f * static_cast<float>(std::sin(2.0 * PI_D * t));
                        sound.throttle = 0.68f + 0.10f * static_cast<float>(std::sin(2.0 * PI_D * t));
                        sound.ias_kt = 76.0f + 4.0f * static_cast<float>(std::sin(PI_D * t));
                        sound.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
                        sound.turb_rms = air.turb_rms;
                        sound.precip_mm_hr = air.precipitation_mm_hr;
                        sound.snow_factor = air.snow_factor;
                        sound.lightning_flash = air.lightning_flash;
                        audio_timeline.push_back(sound);
                    }
                    std::printf("[PROMO-VIDEO] %s | %d frames | %s view | weather=%s\n",
                                scene.name, kFramesPerScene, scene.view_mode == 0 ? "cockpit" : "exterior",
                                reg_atmo.regime_short());
                }
                const std::string audio_path = (std::filesystem::path(autotest_dir) / "cockpit_audio.wav").string();
                if (!audio_timeline.empty() && !AudioEngine::write_wav(audio_path, audio_timeline,
                                                                       1.0 / static_cast<double>(kVideoFps)))
                    std::fprintf(stderr, "[PROMO-VIDEO] Failed to write cockpit audio: %s\n", audio_path.c_str());
                profiler.finish();
                std::printf("[PROMO-VIDEO] Captured %d frames at %d FPS -> %s/frames\n",
                            video_frame, kVideoFps, autotest_dir.c_str());
                return win.should_close() ? 1 : 0;
            }
            if (cloud_qa) {
                reg_atmo.set_manual_weather_override(true);
                reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
                wx_advance = 0.60f;
                snap("promo_weather_clouds.png", 42.36000, 0.23500, 2620.0, 32.0, -5.0, 1,
                     50.0, -28.0f, -14.0f, 5.0, 0.0, false, true);
                reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
                wx_advance = 0.94f;
                snap("promo_weather_rain.png", 42.53131, 0.47676, 140.0, 160.0, -4.0, 0,
                     75.0, 0.0f, -4.0f, 0.0, 0.0, false);
                std::printf("[PROMO-QA] Cockpit rain sample: %.2f mm/h\n", ac_hud.last_air().precipitation_mm_hr);
            } else if (req_region == "es_catalonia_coast") {
                snap("promo_cockpit_barcelona_beaches.png", 41.3640, 2.1990, 900.0, 305.0, -2.0, 0,
                     0.0, 0.0f, -3.0f, 0.0, 0.0, false);
                snap("promo_chase_barcelona_beaches.png", 41.3640, 2.1990, 900.0, 305.0, -2.0, 1,
                     0.0, 0.0f, -7.0f, 0.0, 0.0, false);
                // Higher pass across Sa Tuna, Begur: the broad view makes the
                // cove and surrounding headland legible while shoreline tiles settle.
                snap("promo_cockpit_costa_brava.png", 41.9410, 3.2470, 480.0, 331.0, -2.0, 0,
                     0.0, 12.0f, -6.0f, 0.0, 0.0, false);
                snap("promo_chase_costa_brava.png", 41.9545, 3.2420, 600.0, 305.0, -2.0, 1,
                     0.0, 24.0f, -15.0f, -5.0, 0.0, false);
            } else if (req_region == "es_catalonia_pyrenees") {
                snap("promo_cockpit_catalan_pyrenees.png", 42.3387, 1.4092, 950.0, 350.0, -2.0, 0,
                     0.0, 0.0f, -3.0f, 0.0, 0.0, false);
                snap("promo_chase_catalan_pyrenees.png", 42.3387, 1.4092, 950.0, 350.0, -2.0, 1,
                     0.0, 0.0f, -7.0f, 0.0, 0.0, false);
            } else {
                snap("promo_cockpit_mediano.png", 42.31750, 0.20370, 600.0, 18.0, -3.0, 0,
                     0.0, 0.0f, -4.0f, 0.0, 0.0, false);
                snap("promo_chase_mediano.png", 42.31750, 0.20370, 600.0, 18.0, -3.0, 1,
                     0.0, 0.0f, -7.0f, 0.0, 0.0, false);
                snap("promo_cockpit_castejon.png", 42.53131, 0.47676, 350.0, 315.0, -3.0, 0,
                     0.0, 0.0f, -4.0f, 0.0, 0.0, false);
                snap("promo_chase_castejon.png", 42.53131, 0.47676, 350.0, 315.0, -3.0, 1,
                     0.0, 0.0f, -7.0f, 0.0, 0.0, false);
            }
            profiler.finish();
            if (win.should_close()) return 1;
            std::printf("[PROMO-QA] Captures complete for %s -> %s\n",
                        req_region.empty() ? "Aragon" : req_region.c_str(), autotest_dir.c_str());
            return 0;
        }

        if (!cloud_qa) {
        // 1. Aircraft Showcase & Northern Spain Visual Verification Shots!
        snap("shot_cockpit_3d_panel.png",    42.53131,  0.47676, 110.0, 160.0, -4.5, 0, 0.0,   0.0f, -11.0f, -14.0, -0.55, false);
        snap("shot_cockpit_aft.png",          42.53131,  0.47676, 110.0, 160.0,   0.0, 0, 0.0, 155.0f,    0.0f,   0.0,  0.00, false);
        snap("shot_cockpit_wing_view.png",   42.53131,  0.47676, 130.0, 160.0, -3.5, 0, 0.0,  62.0f,  -6.0f, -10.0, -0.30, false);
        snap("shot_aircraft_front34.png",    42.53131,  0.47676, 150.0, 160.0, -3.5, 1, 0.0, 144.0f,  -7.0f,  14.0,  0.65, false);
        snap("shot_aircraft_rear34.png",     42.53131,  0.47676, 140.0, 160.0, -4.0, 1, 0.0, -28.0f,  -8.0f, -16.0, -0.60, false);
        snap("shot_ES-0205.png",             42.53131,  0.47676,  95.0, 160.0, -5.5, 0);
        snap("shot_closeup_es0205.png",      42.52380,  0.48120,  22.0, 158.0, -9.0, 2);
        snap("shot_lidar_forest_close.png",  42.54388,  0.45465,  30.0, 315.0,  -6.0, 2);
        snap("shot_cockpit_final_26m.png",   42.52657,  0.47909,  40.0, 160.0, -6.0, 0);
        snap("shot_chase_c172s.png",         42.53131,  0.47676, 130.0, 160.0, -4.0, 1);
        snap("shot_water_mediano.png",       42.31200,  0.19400, 185.0,  18.0, -9.0, 2);
        snap("shot_clouds_pyrenees.png",     42.31200,  0.19400, 520.0,  82.0,  6.0, 2);
        snap("shot_clouds_pyrenees_t45.png", 42.31200,  0.19400, 520.0,  82.0,  6.0, 2, 45.0);
        snap("shot_city_zaragoza.png",       41.65250, -0.88150, 165.0,  26.0, -16.0, 2);
        snap("shot_closeup_zaragoza_55m.png",41.65380, -0.88060,  58.0,  22.0, -14.0, 2);
        snap("shot_city_huesca.png",         42.13550, -0.41100, 165.0,  20.0, -15.0, 2);
        snap("shot_closeup_village.png",     42.51120,  0.48920,  75.0,  18.0, -16.0, 2);
        snap("shot_LECI.png",                42.56920, -0.74299, 114.0,  90.0, -5.5, 0);
        reg_atmo.set_regime(WindRegime::KATABATIC_DAWN);
        snap("shot_fog_scattering.png",      42.53600,  0.46800, 210.0, 118.0, -3.0, 2);
        reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);

        // 1b. Pre-Baked 10-Time-of-Day Showcase (Dawn TOD0 -> Noon TOD5 -> Sunset TOD9!)
        tod_slot = 0;
        snap("shot_tod0_dawn.png",           42.51800,  0.48600, 180.0,  22.0, -10.0, 2);
        tod_slot = 5;
        snap("shot_tod5_noon.png",           41.65250, -0.88150, 165.0,  26.0, -16.0, 2);
        tod_slot = 9;
        snap("shot_tod9_sunset.png",         42.53600,  0.46800, 220.0, 265.0,  -4.0, 2);

        // 1c. SHARP Pre-Baked Ray-Traced Night Local Lights (Cities, Small Towns & Rural Roads!)
        tod_slot = 10;
        snap("shot_night_zaragoza.png",      41.65250, -0.88150, 165.0,  26.0, -18.0, 2);
        snap("shot_night_village_road.png",  42.51120,  0.48920,  85.0,  18.0, -18.0, 2);

        }

        // 1d. Flying THROUGH Volumetric Clouds & Weather Advancement Sequence (Approach -> Inside -> Breakout -> Rain Front!)
        tod_slot = 2;
        wx_advance = 0.28f;
        snap("shot_clouds_mediano.png",     42.31200,  0.19400,  470.0,  48.0,  +11.0, 2, 0.0, 0, 0, 0, 0, false);
        wx_advance = 0.37f;
        snap("shot_cloud_crest.png",       42.34000,  0.22000, 1810.0,  92.0,  -3.0, 2, 8.0, 0, 0, 0, 0, false);
        wx_advance = 0.48f;
        snap("shot_cloud_1_approach.png",    42.34000,  0.22000,  440.0,  32.0,  +7.0, 0);
        wx_advance = 0.72f;
        snap("shot_cloud_2_inside.png",      42.34800,  0.22600, 1820.0,  32.0,  +2.0, 0, 25.0);
        wx_advance = 0.62f;
        snap("shot_cloud_3_breakout.png",    42.36000,  0.23500, 3250.0,  32.0,  -7.0, 1, 50.0);
        wx_advance = 0.94f;
        reg_atmo.set_regime(WindRegime::CONVECTIVE_STORM);
        snap("shot_cloud_4_overcast_rain.png",42.53131, 0.47676,  140.0, 160.0,  -4.0, 0, 75.0);
        snap("shot_rain_mediano.png",      42.31200,  0.19400,  245.0,  48.0,  -4.0, 2, 0.0, 0, 0, 0, 0, false);
        reg_atmo.set_regime(WindRegime::PYRENEAN_THERMAL);
        wx_advance = 0.28f;
        tod_slot = 2;

        if (cloud_qa) {
            std::printf("[CLOUD-QA] COMPLETE.\n");
            return 0;
        }
        // 1e. Distance-tiered IGN PNOA online close-area ortho streaming (Z20@200m .. Z14@20km).
        pack.set_online_provider(OnlineOrthoProvider::PNOA);
        pack.prefetch_online_box(42.52380, 0.48120, 200.0, 20);
        pack.prefetch_online_box(42.52380, 0.48120, 500.0, 19);
        streamer.invalidate_close_pages();
        snap("shot_online_pnoa_z20.png", 42.52380, 0.48120, 22.0, 158.0, -9.0, 2);
        pack.set_online_provider(init_online);
        streamer.invalidate_close_pages();
        }

        // 2. Live Flight & HIGH-SPEED 350 KT Async Streaming p95 Benchmarks!
        auto bench = [&](const char *tag, double lat, double lon, double agl, double hdg, double pitch, bool fast_350kt) {
            transition_world(lat, lon);
            for (int q : {2, 1, 0}) {
                if (graphics_profile_override >= 0 && graphics_profile_override != q) continue;
                quality = q;
                GraphicsSettings bench_settings = graphics_settings;
                apply_graphics_profile(bench_settings, q);
                ac_hud.set_graphics_settings(bench_settings);
                reg_atmo.update_refinement_center(lat, lon);
                profiler.set_scene(std::string(tag) + " warmup");
                FlightSimState &s = ac_hud.state();
                s.view_mode = 0;
                s.paused = false;
                s.slew_fast = fast_350kt;
                double gnd = pack.sample_elevation(lat, lon);
                ac_hud.reset_flight(lat, lon, gnd + agl, hdg, 100.0, false);
                s.pitch_deg = pitch;
                sky_clouds.reset_temporal_history();
                for (int w = 0; w < 10; w++) {
                    win.poll_events();
                    capture_frame(1.0 / 60.0, debug_overlays, 128);
                    streamer.flush_pending_sync(20, 0.20);
                }
                for (int w = 0; w < 6; w++) {
                    win.poll_events();
                    step_flight(1.0 / 60.0);
                    capture_frame(1.0 / 60.0, debug_overlays, 128);
                }
                streamer.flush_pending_sync(20, 0.20);
                profiler.set_scene(tag);
                constexpr int N = 120;
                std::vector<double> ms;
                ms.reserve(N);
                double max_up_ms = 0.0;
                int up_cnt = 0;
                double t_start = PlatformWindow::now_sec();
                double prev = t_start;
                for (int f = 0; f < N; f++) {
                    win.poll_events();
                    step_flight(1.0 / 60.0);
                    capture_frame(1.0 / 60.0, debug_overlays);
                    double now = PlatformWindow::now_sec();
                    ms.push_back((now - prev) * 1000.0);
                    prev = now;
                    StreamStats ss = streamer.stats();
                    max_up_ms = std::max(max_up_ms, ss.last_upload_ms);
                    up_cnt += ss.uploads_this_frame;
                }
                double elapsed = prev - t_start;
                std::sort(ms.begin(), ms.end());
                double p95 = ms[static_cast<size_t>(N * 0.95)];
                double fps = static_cast<double>(N) / std::max(0.001, elapsed);
                static const char *kQN[3] = {"BALANCED", "HIGH", "ULTRA"};
                std::printf("[BENCH] %-24s %-8s: %5.1f fps (avg=%5.2f ms, p95=%5.2f ms | PBO uploads=%d max=%.2fms)\n",
                            tag, kQN[q], fps, 1000.0 / fps, p95, up_cnt, max_up_ms);
            }
        };

        bench("PYRENEES 100kt(ES-0205)", 42.5313,  0.4768, 120.0, 160.0, -4.0, false);
        bench("ZARAGOZA 100kt(79k GPU)", 41.6420, -0.8920, 260.0,  28.0, -4.0, false);
        bench("MEDIANO  100kt(WATER)",   42.3120,  0.1940, 185.0,  12.0, -4.0, false);
        bench("STRESS   350kt(STREAM)",  42.2000,  0.1000, 420.0,  15.0, -2.0, true);
        profiler.finish();
        std::printf("[AUTOTEST] COMPLETE.\n");
        return 0;
    }

    auto enter_region = [&](const AirportInfo &airport) {
        char title[128];
        std::snprintf(title, sizeof(title), "Loading %s - %s", airport.id.c_str(), airport.name.c_str());
        const auto *from = pack.find_region_at(pack.anchor_lat(), pack.anchor_lon());
        const auto *to = pack.find_region_by_id(airport.region_id);
        const double distance = nspain::haversine_m(airport.lat, airport.lon, pack.anchor_lat(), pack.anchor_lon());
        if (from != to || distance > 50000.0) {
            transition_world(airport.lat, airport.lon, title);
        } else {
            show_loading(title, "Clearing queued pages & syncing local ramp...", 0.55f);
            streamer.clear_pending_requests();
        }
        show_loading(title, "Preparing airfield ramp & vegetation...", 0.90f);
        const int vg_q = ac_hud.graphics_settings().vegetation_detail == 0
            ? ((quality == 0) ? 0 : (quality == 1 ? 2 : 3))
            : std::clamp(ac_hud.graphics_settings().vegetation_detail - 1, 0, 3);
        vegetation.prepare(pack, airport, vg_q);
        reg_atmo.sync_region(airport.lat, airport.lon);
        sky_clouds.reset_temporal_history();
    };

    std::vector<uint64_t> airfield_pages;
    auto prepare_airfield = [&](const AirportInfo &ap) {
        airfield_pages.clear();
        std::unordered_set<uint64_t> unique;
        auto cover = [&](double lat, double lon) {
            constexpr double span = AsyncTerrainStreamer::WORLD_SPAN_M;
            const double x = (lon - pack.anchor_lon()) * pack.anchor_m_lon() / span + .5;
            const double y = (lat - pack.anchor_lat()) * pack.anchor_m_lat() / span + .5;
            // CDLOD splits four siblings together. Queue the whole path up front.
            for (int lod = 1; lod <= AsyncTerrainStreamer::MAX_LOD; ++lod) {
                int width = 1 << lod;
                int qx = std::clamp(int(x * width), 0, width - 1) & ~1;
                int qy = std::clamp(int(y * width), 0, width - 1) & ~1;
                for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) {
                    QuadKey key{uint8_t(lod), uint16_t(qx + dx), uint16_t(qy + dy)};
                    if (unique.insert(key.pack()).second) airfield_pages.push_back(key.pack());
                }
            }
        };
        const auto &spot = frontend.parking_spot();
        for (double east : {-180.0, 0.0, 180.0})
            for (double north : {-180.0, 0.0, 180.0})
                cover(spot.lat + north / pack.anchor_m_lat(), spot.lon + east / pack.anchor_m_lon());
        cover(ap.rwy_lat_a, ap.rwy_lon_a);
        cover(ap.rwy_lat_b, ap.rwy_lon_b);
        pack.set_online_camera(spot.lat, spot.lon);
    };

    // Interactive Main Flight Loop
    bool prev_audio_grounded = true;
    uint32_t audio_td_seq = 0;
    double prev_walk_lat = 0.0, prev_walk_lon = 0.0;
    bool prev_walk_valid = false;
    auto push_audio_state = [&](double dt_sec, bool menu_or_paused) {
        if (!audio.is_active()) return;
        AudioState as{};
        as.paused = menu_or_paused;
        as.walking = frontend.walking();
        as.master_volume = std::clamp(ac_hud.graphics_settings().audio_volume_percent * 0.01f, 0.0f, 1.0f);
        const auto &st = ac_hud.state();
        const auto &jsb = ac_hud.jsb_state();
        const auto &sys = ac_hud.systems();
        const auto &air = ac_hud.last_air();
        as.in_cockpit = !as.walking && st.view_mode == 0;
        as.engine_running = sys.is_engine_running() && jsb.rpm > 120.0;
        as.starter_cranking = sys.is_starter_cranking();
        as.sputtering = sys.is_sputtering() || sys.is_fuel_starved();
        as.rpm = static_cast<float>(jsb.rpm);
        as.throttle = static_cast<float>(st.throttle);
        as.ias_kt = static_cast<float>(jsb.ias_kt);
        as.ground_speed_mps = static_cast<float>(jsb.ground_speed_mps);
        as.on_ground = jsb.on_ground;
        as.stall_warn = jsb.stall_warn || jsb.stalled;
        as.flaps_moving = sys.is_flaps_moving();
        as.avionics_powered = sys.is_avionics_bus_powered(0) || sys.is_avionics_bus_powered(1);
        as.wind_speed_mps = static_cast<float>(std::hypot(air.wind_east_mps, air.wind_north_mps));
        as.turb_rms = static_cast<float>(air.turb_rms);
        as.precip_mm_hr = static_cast<float>(air.precipitation_mm_hr);
        as.snow_factor = air.snow_factor;
        as.lightning_flash = air.lightning_flash;
        as.brake_amount = (st.service_brake || st.parking_brake) ? 0.8f : 0.0f;
        if (const AirportInfo *ap = pack.find_nearest_airport(st.lat_deg, st.lon_deg)) {
            as.ground_roughness = (ap->surface.find("grass") != std::string::npos ||
                                   ap->surface.find("turf") != std::string::npos) ? 0.24f : 0.06f;
        }
        if (!as.walking && !menu_or_paused && !prev_audio_grounded && jsb.on_ground) {
            ++audio_td_seq;
            as.touchdown_sink_mps = static_cast<float>(std::max(0.4, -jsb.vsi_mps));
        }
        prev_audio_grounded = jsb.on_ground;
        as.touchdown_seq = audio_td_seq;
        as.wheel_bias = static_cast<float>(std::clamp(st.roll_deg / 12.0 + st.aileron * 0.25, -0.5, 0.5));

        const Mat4 ac_rot = Mat4::rotate_yxz(
            static_cast<float>(-st.heading_deg * DEG2RAD_D),
            static_cast<float>(st.pitch_deg * DEG2RAD_D),
            static_cast<float>(-st.roll_deg * DEG2RAD_D)
        );
        Mat4 ear_rot = ac_rot;
        double listener_lat = st.lat_deg, listener_lon = st.lon_deg, listener_alt = st.alt_msl_m;
        Vec3 listener_vel_enu{static_cast<float>(jsb.vel_east_mps), static_cast<float>(jsb.vsi_mps), -static_cast<float>(jsb.vel_north_mps)};

        if (as.walking) {
            const auto &w = frontend.walker();
            const auto &p = frontend.parking_spot();
            const double de = (p.lon - w.lon) * pack.anchor_m_lon();
            const double dn = (p.lat - w.lat) * pack.anchor_m_lat();
            const double du = p.alt - w.alt;
            const Vec3 to_ac{static_cast<float>(de), static_cast<float>(du), static_cast<float>(-dn)};
            const float dist = length(to_ac);
            as.aircraft_dist_m = dist;
            ear_rot = Mat4::rotate_yxz(float(-w.heading * DEG2RAD_D), float(w.pitch * DEG2RAD_D), 0.0f);
            const Vec3 r_ear{ear_rot.m[0], ear_rot.m[1], ear_rot.m[2]};
            const Vec3 u_ear{ear_rot.m[4], ear_rot.m[5], ear_rot.m[6]};
            const Vec3 f_ear{-ear_rot.m[8], -ear_rot.m[9], -ear_rot.m[10]};
            const Vec3 dir = (dist > 0.2f) ? (to_ac / dist) : f_ear;
            as.aircraft_pan = std::clamp(dot(dir, r_ear), -1.0f, 1.0f);
            as.aircraft_elev = std::clamp(dot(dir, u_ear), -1.0f, 1.0f);
            as.aircraft_front = std::clamp(dot(dir, f_ear), -1.0f, 1.0f);
            listener_lat = w.lat;
            listener_lon = w.lon;
            listener_alt = w.alt;
            if (prev_walk_valid && dt_sec > 1e-4) {
                const double we = (w.lon - prev_walk_lon) * pack.anchor_m_lon();
                const double wn = (w.lat - prev_walk_lat) * pack.anchor_m_lat();
                const Vec3 w_vel{static_cast<float>(we / dt_sec), 0.0f, static_cast<float>(-wn / dt_sec)};
                as.walk_speed_mps = length(w_vel);
                as.aircraft_rel_speed_mps = dot(w_vel, dir);
                listener_vel_enu = w_vel;
            }
            prev_walk_lat = w.lat;
            prev_walk_lon = w.lon;
            prev_walk_valid = true;
        } else {
            prev_walk_valid = false;
            const Vec3 look_feel = (st.view_mode == 0 && !st.paused && ac_hud.graphics_settings().head_motion_mode > 0)
                ? ac_hud.cockpit_look_feel() : Vec3{0.0f, 0.0f, 0.0f};
            const Mat4 look_rot = Mat4::rotate_yxz(
                (st.look_yaw_deg + look_feel.x) * DEG2RAD_F,
                (st.look_pitch_deg + look_feel.y) * DEG2RAD_F,
                0.0f
            );
            ear_rot = ac_rot * look_rot;
            if (st.view_mode == 0) {
                as.aircraft_dist_m = 0.0f;
                const Vec3 r_h{look_rot.m[0], look_rot.m[1], look_rot.m[2]};
                const Vec3 u_h{look_rot.m[4], look_rot.m[5], look_rot.m[6]};
                const Vec3 f_h{-look_rot.m[8], -look_rot.m[9], -look_rot.m[10]};
                const Vec3 nose_dir = normalize(Vec3{0.0f, -0.18f, -1.0f});
                as.aircraft_pan = std::clamp(dot(nose_dir, r_h), -1.0f, 1.0f);
                as.aircraft_elev = std::clamp(dot(nose_dir, u_h), -1.0f, 1.0f);
                as.aircraft_front = std::clamp(dot(nose_dir, f_h), -1.0f, 1.0f);
                as.cockpit_stall_pan = std::clamp(dot(normalize(Vec3{-0.10f, 0.85f, -0.52f}), r_h), -1.0f, 1.0f);
                as.cockpit_avionics_pan = std::clamp(dot(normalize(Vec3{0.38f, -0.15f, -0.91f}), r_h), -1.0f, 1.0f);
                as.cockpit_flaps_pan = std::clamp(dot(normalize(Vec3{0.20f, 0.70f, 0.68f}), r_h), -1.0f, 1.0f);
                as.aircraft_rel_speed_mps = 0.0f;
            } else {
                const Vec4 cam_off4 = (st.view_mode == 1)
                    ? ear_rot.mul({0.0f, 1.65f, st.chase_dist_m, 0.0f})
                    : ac_rot.mul({st.free_cam_off_m.x, st.free_cam_off_m.y, st.free_cam_off_m.z, 0.0f});
                const Vec4 nose_w4 = ac_rot.mul({0.0f, -0.05f, -1.8f, 0.0f});
                const Vec3 to_nose{nose_w4.x - cam_off4.x, nose_w4.y - cam_off4.y, nose_w4.z - cam_off4.z};
                const float d_ext = length(to_nose);
                as.aircraft_dist_m = d_ext;
                const Vec3 r_e{ear_rot.m[0], ear_rot.m[1], ear_rot.m[2]};
                const Vec3 u_e{ear_rot.m[4], ear_rot.m[5], ear_rot.m[6]};
                const Vec3 f_e{-ear_rot.m[8], -ear_rot.m[9], -ear_rot.m[10]};
                const Vec3 dir = (d_ext > 0.2f) ? (to_nose / d_ext) : f_e;
                as.aircraft_pan = std::clamp(dot(dir, r_e), -1.0f, 1.0f);
                as.aircraft_elev = std::clamp(dot(dir, u_e), -1.0f, 1.0f);
                as.aircraft_front = std::clamp(dot(dir, f_e), -1.0f, 1.0f);
                // Free-camera stays world-anchored relative to flight velocity at flyby offset.
                if (st.view_mode == 2) {
                    as.aircraft_rel_speed_mps = std::clamp(dot(listener_vel_enu, -dir), -90.0f, 90.0f);
                } else {
                    as.aircraft_rel_speed_mps = 0.0f;
                }
            }
        }
        // Wind direction across listener ears + nearest AI aircraft 3D spatial flyby.
        const Vec3 r_ear_w{ear_rot.m[0], ear_rot.m[1], ear_rot.m[2]};
        const Vec3 f_ear_w{-ear_rot.m[8], -ear_rot.m[9], -ear_rot.m[10]};
        const Vec3 wind_enu{static_cast<float>(air.wind_east_mps), 0.0f, static_cast<float>(-air.wind_north_mps)};
        const float w_mag = length(wind_enu);
        as.wind_pan = (w_mag > 0.4f) ? std::clamp(-dot(wind_enu / w_mag, r_ear_w), -1.0f, 1.0f) : 0.0f;

        if (!cockpit_qa) {
            const auto tr = living_traffic.nearest_aircraft(listener_lat, listener_lon, listener_alt);
            if (tr.valid) {
                const Vec3 to_tr{tr.rel_east_m, tr.rel_up_m, -tr.rel_north_m};
                const float td = std::max(1.0f, tr.dist_m);
                const Vec3 tr_dir = to_tr / td;
                const Vec3 tr_vel{tr.vel_east_mps, tr.vel_up_mps, -tr.vel_north_mps};
                as.traffic_dist_m = td;
                as.traffic_pan = std::clamp(dot(tr_dir, r_ear_w), -1.0f, 1.0f);
                as.traffic_front = std::clamp(dot(tr_dir, f_ear_w), -1.0f, 1.0f);
                as.traffic_rel_speed_mps = std::clamp(dot(tr_vel - listener_vel_enu, -tr_dir), -120.0f, 120.0f);
                as.traffic_rpm = tr.rpm_hint;
                as.traffic_is_airliner = tr.is_airliner;
            }
        }
        audio.update_state(as);
    };

    const std::filesystem::path route_video_path = profile_file.empty()
        ? std::filesystem::path{} : (profile_file.parent_path() / "last_flight.nsroute");
    RouteVideoRecording recorded_route;
    double last_record_sim_t = -1.0;
    {
        RouteVideoRecording probe;
        if (!route_video_path.empty() && load_route_video(route_video_path, probe) && probe.frames.size() >= 2) {
            frontend.set_replay_available(true);
        }
    }
    auto exit_route_replay = [&]() {
        if (!route_play.active) return;
        route_play.active = false;
        ac_hud.state() = route_play.saved_state;
        ac_hud.state().menu_open = route_play.saved_menu_open;
        sim_time = route_play.saved_sim_time;
        if (nspain::haversine_m(ac_hud.state().lat_deg, ac_hud.state().lon_deg, pack.anchor_lat(), pack.anchor_lon()) > 35000.0) {
            transition_world(ac_hud.state().lat_deg, ac_hud.state().lon_deg);
        }
        sky_clouds.reset_temporal_history();
    };

    SimulationClock clock;
    int time_scale = 1;
    bool update_delivered = false;
    while (!win.should_close()) {
        double now = PlatformWindow::now_sec();
        const double frame_sec = now - last_t;
        double dt = std::clamp(frame_sec, 0.001, 0.05);
        last_t = now;

        frame_hist[hist_pos] = frame_sec * 1000.0;
        hist_pos = (hist_pos + 1) % static_cast<int>(frame_hist.size());
        std::vector<double> tmp = frame_hist;
        std::sort(tmp.begin(), tmp.end());
        cur_avg_ms = std::accumulate(tmp.begin(), tmp.end(), 0.0) / tmp.size();
        cur_p95_ms = tmp[static_cast<size_t>(tmp.size() * 0.95)];
        cur_fps = 1000.0 / std::max(0.1, cur_avg_ms);

        // Never warp pointer on X11/XWayland (XWarpPointer without grab causes runaway delta drift on Wayland);
        // mouse yoke uses zero-warp cursor-anchored deflection relative to the last center/click position.
        win.set_relative_mouse(false);
        win.poll_events();
        if (!update_delivered && update_checker.finished()) {
            frontend.set_update_notice(update_checker.notice());
            update_delivered = true;
        }
        // Mouse wheel zoom only in the cockpit: narrower FOV inspects instruments,
        // wider FOV restores situational awareness. R or a view change resets it.
        if (win.wheel_delta() != 0 && !frontend.walking() && !route_play.active &&
            !ac_hud.state().menu_open && ac_hud.state().view_mode == 0) {
            const float notches = std::clamp(static_cast<float>(win.wheel_delta()) / 120.0f, -6.0f, 6.0f);
            const float base = ac_hud.state().cockpit_fov_zoom_deg >= 0.0f
                ? ac_hud.state().cockpit_fov_zoom_deg
                : static_cast<float>(ac_hud.graphics_settings().cockpit_fov_deg);
            ac_hud.state().cockpit_fov_zoom_deg = std::clamp(base - notches * 3.0f, 16.0f, 72.0f);
        }
        const auto request = frontend.take_request();
        switch (request) {
            case GameFrontend::Request::Walk:
                if (const auto *airport = frontend.parked_airport()) {
                    enter_region(*airport);
                    const float wx_est = std::clamp((sky_clouds.atmo().cloud_cov - 0.16f) / 0.78f, 0.0f, 1.0f);
                    const LocalAirSample park_wx = reg_atmo.sample_at(airport->lat, airport->lon, airport->elev_m + 2.0,
                                                                      sky_clouds.atmo().sun_dir, sim_time, wx_est);
                    frontend.open_airport(*airport, &park_wx);
                    prepare_airfield(*airport);
                }
                break;
            case GameFrontend::Request::Board: {
                const float wx_est = std::clamp((sky_clouds.atmo().cloud_cov - 0.16f) / 0.78f, 0.0f, 1.0f);
                const auto &ps = frontend.parking_spot();
                const LocalAirSample park_wx = reg_atmo.sample_at(ps.lat, ps.lon, ps.alt,
                                                                  sky_clouds.atmo().sun_dir, sim_time, wx_est);
                frontend.board(ac_hud, park_wx.oat_c);
                ac_hud.state().cockpit_fov_zoom_deg = -1.0f;
                recorded_route = {};
                if (const auto *ap = frontend.parked_airport()) recorded_route.title = ap->id + " Flight";
                else recorded_route.title = "OpenSky Flight";
                last_record_sim_t = -1.0;
                sky_clouds.reset_temporal_history();
                break;
            }
            case GameFrontend::Request::Park:
                if (frontend.can_park(ac_hud)) {
                    if (const auto *airport = pack.find_nearest_airport(ac_hud.state().lat_deg, ac_hud.state().lon_deg)) {
                        const auto *departure = frontend.parked_airport();
                        enter_region(*airport);
                        if (!frontend.park(ac_hud, *airport)) break;
                        if (recorded_route.frames.size() >= 10 && !route_video_path.empty()) {
                            if (departure) recorded_route.title = departure->id + " -> " + airport->id;
                            if (save_route_video(route_video_path, recorded_route)) frontend.set_replay_available(true);
                        }
                        prepare_airfield(*airport);
                    }
                }
                break;
            case GameFrontend::Request::Editor:
                launch_world_editor();
                break;
            case GameFrontend::Request::WatchReplay: {
                RouteVideoRecording loaded;
                if (recorded_route.frames.size() >= 10) loaded = recorded_route;
                else if (!route_video_path.empty()) load_route_video(route_video_path, loaded);
                if (loaded.frames.size() >= 2) {
                    route_play.saved_state = ac_hud.state();
                    route_play.saved_sim_time = sim_time;
                    route_play.saved_walking = frontend.walking();
                    route_play.saved_menu_open = ac_hud.state().menu_open;
                    route_play.active_rec = std::move(loaded);
                    route_play.first_t = route_play.active_rec.frames.front().sim_t;
                    route_play.dur_t = route_play.active_rec.duration_sec();
                    route_play.cur_t = 0.0;
                    route_play.playing = true;
                    route_play.speed = 1.0f;
                    route_play.seek_t = -1.0;
                    route_play.last_action = GameFrontend::ReplayAction::None;
                    route_play.active = true;
                    ac_hud.state().menu_open = false;
                    ac_hud.state().paused = true;
                    ac_hud.state().view_mode = 1; // Cinematic chase orbit view
                    ac_hud.state().look_yaw_deg = 22.0f;
                    ac_hud.state().look_pitch_deg = -10.0f;
                    transition_world(route_play.active_rec.frames.front().lat_deg,
                                     route_play.active_rec.frames.front().lon_deg);
                    sky_clouds.reset_temporal_history();
                }
                break;
            }
            case GameFrontend::Request::Quit: win.request_close(); break;
            case GameFrontend::Request::None: break;
        }
        if (win.should_close()) break;

        if (route_play.active) {
            if (win.key_pressed(KEY_ESC) || route_play.last_action == GameFrontend::ReplayAction::Exit) {
                exit_route_replay();
                continue;
            }
            if (win.key_pressed(KEY_SPACE) || route_play.last_action == GameFrontend::ReplayAction::TogglePlay) {
                if (route_play.cur_t >= route_play.dur_t - 0.05 && !route_play.playing) route_play.cur_t = 0.0;
                route_play.playing = !route_play.playing;
            }
            if (win.key_pressed(KEY_1) || route_play.last_action == GameFrontend::ReplayAction::Speed05) route_play.speed = 0.5f;
            if (win.key_pressed(KEY_2) || route_play.last_action == GameFrontend::ReplayAction::Speed1) route_play.speed = 1.0f;
            if (win.key_pressed(KEY_3) || route_play.last_action == GameFrontend::ReplayAction::Speed2) route_play.speed = 2.0f;
            if (win.key_pressed(KEY_4) || route_play.last_action == GameFrontend::ReplayAction::Speed4) route_play.speed = 4.0f;
            if (win.key_pressed(KEY_LEFT) || route_play.last_action == GameFrontend::ReplayAction::Back10) {
                route_play.cur_t = std::max(0.0, route_play.cur_t - 10.0);
            }
            if (win.key_pressed(KEY_RIGHT) || route_play.last_action == GameFrontend::ReplayAction::Fwd10) {
                route_play.cur_t = std::min(route_play.dur_t, route_play.cur_t + 10.0);
            }
            if (route_play.seek_t >= 0.0) {
                route_play.cur_t = std::clamp(route_play.seek_t, 0.0, route_play.dur_t);
                route_play.seek_t = -1.0;
            }
            if (win.key_pressed(KEY_C) || route_play.last_action == GameFrontend::ReplayAction::SwitchView) {
                ac_hud.state().view_mode = (ac_hud.state().view_mode == 1) ? 0 : 1;
            }
            if (win.key_pressed(KEY_R)) {
                ac_hud.state().look_yaw_deg = 0.0f;
                ac_hud.state().look_pitch_deg = 0.0f;
            }
            if (win.mouse_right_down()) {
                ac_hud.state().look_yaw_deg = std::clamp(ac_hud.state().look_yaw_deg - win.mouse_dx() * 0.22f, -175.0f, 175.0f);
                ac_hud.state().look_pitch_deg = std::clamp(ac_hud.state().look_pitch_deg - win.mouse_dy() * 0.18f, -75.0f, 75.0f);
            }
            route_play.last_action = GameFrontend::ReplayAction::None;
            if (route_play.playing) {
                route_play.cur_t += dt * static_cast<double>(route_play.speed);
                if (route_play.cur_t >= route_play.dur_t) {
                    route_play.cur_t = route_play.dur_t;
                    route_play.playing = false;
                }
            }
            const double sample_t = route_play.first_t + route_play.cur_t;
            const RouteVideoFrame rf = sample_route_video(route_play.active_rec, sample_t);
            const RouteVideoFrame rf2 = sample_route_video(route_play.active_rec,
                                                           std::min(route_play.first_t + route_play.dur_t, sample_t + 0.5));
            const double vel_dt = std::max(0.05, rf2.sim_t - rf.sim_t);
            double r_mlat = 111132.0, r_mlon = 82600.0;
            nspain::meters_per_degree(rf.lat_deg, r_mlat, r_mlon);
            FlightSimState &rs = ac_hud.state();
            rs.lat_deg = rf.lat_deg;
            rs.lon_deg = rf.lon_deg;
            rs.alt_msl_m = rf.alt_msl_m;
            rs.ground_m = pack.sample_elevation(rf.lat_deg, rf.lon_deg);
            rs.heading_deg = rf.heading_deg;
            rs.pitch_deg = rf.pitch_deg;
            rs.roll_deg = rf.roll_deg;
            rs.throttle = rf.throttle;
            rs.aileron = rf.aileron;
            rs.elevator = rf.elevator;
            rs.rudder = rf.rudder;
            rs.speed_mps = rf.ias_kt * 0.514444;
            rs.vel_east_mps = (rf2.lon_deg - rf.lon_deg) * r_mlon / vel_dt;
            rs.vel_north_mps = (rf2.lat_deg - rf.lat_deg) * r_mlat / vel_dt;
            rs.visual_rpm_override = rf.rpm;
            rs.visual_flaps_deg = rf.flaps_deg;
            sim_time = sample_t;
            update_environment(false);
            step_flight_world_transition(rs.lat_deg, rs.lon_deg, rs.vel_east_mps, rs.vel_north_mps);
            render_one_frame(false, 1, "", 50.0f, true);
            push_audio_state(dt, true);
            continue;
        }

        if (frontend.walking() && win.key_pressed(KEY_ESC) && !airfield_pages.empty()) airfield_pages.clear();
        if (frontend.walking() && airfield_pages.empty()) frontend.step_walk(win, dt);
        if (frontend.walking() && !airfield_pages.empty()) {
            streamer.begin_frame(++frame_idx);
            streamer.pump_gpu_uploads(-10.0f, 2, 0.8);
            bool ready = true;
            for (uint64_t key : airfield_pages) {
                if (streamer.find_resident(key, float(sim_time)) >= 0) continue;
                streamer.request_page(key, 20000.0f - QuadKey::unpack(key).lod * 500.0f);
                ready = false;
            }
            if (ready) airfield_pages.clear();
        }
        if (ac_hud.state().menu_open && (!frontend.walking() || !airfield_pages.empty())) {
            clock.pause();
            if (now - menu_weather_poll >= 0.5) {
                update_environment();
                menu_weather_poll = now;
            }
            frontend.draw_menu(ac_hud, sky_clouds, win, !airfield_pages.empty(), tod_slot, &reg_atmo, sim_time);
            quality = ac_hud.graphics_settings().quality_preset;
            set_vsync(ac_hud.graphics_settings().vsync);
            const auto viewport = win.presentation_rect(output_w, output_h);
            sky_clouds.present(viewport.x, viewport.y, viewport.w, viewport.h, win.width(), win.height());
            const int limit = ac_hud.graphics_settings().fps_limit;
            pace_present(limit > 0 ? std::min(limit, 60) : 60);
            win.swap_buffers();
            const auto provider = ac_hud.graphics_settings().terrain_streaming ? OnlineOrthoProvider::PNOA : OnlineOrthoProvider::OFF;
            if (pack.online_provider() != provider) {
                pack.set_online_provider(provider);
                streamer.invalidate_close_pages();
            }
            push_audio_state(dt, true);
            continue;
        }
        // Time is monotonic: Esc opens the menu and pauses, P only accelerates
        // forward. There is no time-of-day scrub or weather override in gameplay.
        if (win.key_pressed(KEY_P)) {
            static constexpr int kTimeScales[] = {1, 2, 4, 8};
            int idx = 0;
            while (idx < 3 && time_scale > kTimeScales[idx]) ++idx;
            time_scale = kTimeScales[(idx + 1) % 4];
            std::printf("[TIME] Simulation speed %dx\n", time_scale);
        }
        if (frontend.walking()) {
            if (win.key_pressed(KEY_U)) audio.set_muted(!audio.is_muted());
            sim_time += clock.consume(frame_sec, time_scale);
            update_environment();
            render_one_frame(true);
            push_audio_state(dt, false);
            continue;
        }

        if (win.key_pressed(KEY_T)) frontend.toggle_tutorial();
        auto set_quality_preset = [&](int q) {
            auto s = ac_hud.graphics_settings();
            apply_graphics_profile(s, q);
            quality = s.quality_preset;
            set_vsync(s.vsync);
            ac_hud.set_graphics_settings(s);
            save_graphics_settings(s);
        };
        if (win.key_pressed(KEY_F1)) set_quality_preset(0);
        if (win.key_pressed(KEY_F2)) set_quality_preset(1);
        if (win.key_pressed(KEY_F3)) set_quality_preset(2);
        if (win.key_pressed(KEY_F5)) profiler.set_overlay(!profiler.overlay());
        if (win.key_pressed(KEY_F7)) physics_debug = !physics_debug;
        if (win.key_pressed(KEY_O)) { // Toggle distance-tiered PNOA online ortho streaming.
            auto settings = ac_hud.graphics_settings();
            settings.terrain_streaming = !settings.terrain_streaming;
            ac_hud.set_graphics_settings(settings);
            save_graphics_settings(settings);
            pack.set_online_provider(settings.terrain_streaming ? OnlineOrthoProvider::PNOA : OnlineOrthoProvider::OFF);
            streamer.invalidate_close_pages();
        }
        if (win.key_pressed(KEY_H)) show_diagnostics = !show_diagnostics;
        if (win.key_pressed(KEY_U)) {
            audio.set_muted(!audio.is_muted());
            std::printf("[AUDIO] %s\n", audio.is_muted() ? "Muted" : "Unmuted");
        }
        if (!ac_hud.state().menu_open && (win.key_pressed(KEY_ESC) || win.key_pressed(KEY_SPACE))) {
            ac_hud.state().menu_open = ac_hud.state().paused = true;
            clock.pause();
            continue;
        }
        // The simulation clock is monotonic: pause halts it and acceleration only
        // adds forward time. Physics is stepped in <=50 ms blocks so JSBSim keeps
        // its fixed 120 Hz integration rate at every speed.
        const bool time_running = !ac_hud.state().paused && !ac_hud.state().menu_open && !route_play.active;
        double simulated = 0.0;
        if (time_running) {
            int ticks = clock.consume_ticks(frame_sec, time_scale);
            while (ticks > 0) {
                const int block_ticks = std::min(ticks, 6);
                const double block = block_ticks * nspain::FlightModel::step_sec;
                sim_time += block;
                simulated += block;
                step_flight(block);
                if (ac_hud.state().paused) break;
                ticks -= block_ticks;
            }
        } else {
            clock.pause();
        }
        update_environment();
        frontend.step_flight(ac_hud, simulated);
        if (!ac_hud.state().menu_open && !ac_hud.state().paused && simulated > 0.0 &&
            (last_record_sim_t < 0.0 || sim_time - last_record_sim_t >= 0.20) &&
            recorded_route.frames.size() < 72000) {
            const auto &fs_rec = ac_hud.jsb_state();
            const auto &st_rec = ac_hud.state();
            recorded_route.frames.push_back({
                sim_time, fs_rec.lat_deg, fs_rec.lon_deg, fs_rec.alt_msl_m,
                fs_rec.heading_deg, fs_rec.pitch_deg, fs_rec.roll_deg,
                fs_rec.ias_kt, fs_rec.rpm, ac_hud.systems().get_flaps_actual_deg(),
                st_rec.throttle, st_rec.aileron, st_rec.elevator, st_rec.rudder
            });
            last_record_sim_t = sim_time;
            if (recorded_route.frames.size() >= 10) frontend.set_replay_available(true);
        }
        // Asynchronously stage & swap local terrain anchor on long cross-country legs with NO main-thread freeze.
        if (step_flight_world_transition(ac_hud.state().lat_deg, ac_hud.state().lon_deg,
                                         ac_hud.state().vel_east_mps, ac_hud.state().vel_north_mps)) {
            last_t = PlatformWindow::now_sec();
        }
        const bool show_flight_overlays = frontend.walking() || route_play.active ||
            ac_hud.graphics_settings().show_flight_hud || frontend.tutorial_open();
        render_one_frame(show_flight_overlays);
        push_audio_state(dt, ac_hud.state().paused || ac_hud.state().menu_open);
    }

    cancel_async_crossing();
    if (recorded_route.frames.size() >= 10 && !route_video_path.empty()) {
        save_route_video(route_video_path, recorded_route);
    }
    audio.shutdown();
    frontend.save_profile();
    profiler.finish();
    return 0;
}
