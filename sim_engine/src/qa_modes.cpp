#include "sim_app.hpp"

#include "app_paths.hpp"
#include "fleet_profile.hpp"
#include "regional_scenery.hpp"
#include "runtime_checks.hpp"
#include "simulation_clock.hpp"
#include "simulation_date_time.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace nsim {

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

} // namespace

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

int SimApp::run_weather_map_export() {
pack_.set_online_provider(OnlineOrthoProvider::OFF);
const auto *airport = pack_.find_airport(cfg_.req_airport.empty() ? "ES-0205" : cfg_.req_airport);
if (!airport) {
    std::fprintf(stderr, "[WX-EXPORT] Select an installed airfield with --airport.\n");
    return 1;
}
pack_.reanchor_to(airport->lat, airport->lon);
RegionalAtmosphere weather;
weather.configure_map_export(cfg_.accelerated_weather_map_export);
weather.set_solver_seed(0x1725, true);
if (!weather.init(&pack_, false)) return 1;
return export_weather_map(pack_, *airport, weather, cfg_.weather_map_export_dir,
                          cfg_.weather_map_export_duration, cfg_.weather_map_export_interval,
                          -1, 0.28f, WeatherSource::Dynamic,
                          [](int, double, double, double) { return true; });
}

int SimApp::run_iberia_map_capture() {
if (!start_ap_) return 1;
const std::filesystem::path output(cfg_.autotest_dir);
std::filesystem::create_directories(output);
std::ofstream trace(output / "samples.csv");
if (!trace) return 1;
trace << "frame,simulation_seconds,utc_minute,generation,source,utc,sun_elevation_deg,"
         "cloud_percent,mean_rain_mm_h,land_rain_1mmh_percent\n";
const auto source = cfg_.weather_arg == "auto" ? WeatherSource::Dynamic : WeatherSource::Manual;
if (source == WeatherSource::Manual || cfg_.season_override >= 0) {
    const auto geo = reg_atmo_.map_grid().geo;
    const auto sun = simulation_sun(simulation_date_time(0.0, cfg_.season_override),
                                    geo.y + 0.5 / geo.w, geo.x + 0.5 / geo.z);
    reg_atmo_.update_field(sun.direction, 0.0, true, wx_advance_);
}
frontend_.set_demo_view(0, start_ap_->lat, start_ap_->lon, 1.0f, start_ap_->id, false);
frontend_.focus_weather(reg_atmo_.map_grid().geo);
return export_weather_map(pack_, *start_ap_, reg_atmo_, output / "native", 126000, 900,
                          cfg_.season_override, wx_advance_, source,
                          [&](int frame, double at, double sun_lat, double sun_lon) {
    char name[32], utc[40];
    std::snprintf(name, sizeof(name), "weather_%04d.png", frame);
    if (!frontend_.capture_world(ac_hud_, sky_clouds_, win_, tod_slot_, &reg_atmo_, (output / name).string(), at))
        return false;
    const auto date = simulation_date_time(at, cfg_.season_override);
    date.format_utc(utc, sizeof(utc));
    const auto sun = simulation_sun(date, sun_lat, sun_lon);
    const auto &map = reg_atmo_.map_grid();
    trace << frame << ',' << at << ',' << date.utc_minute() << ',' << reg_atmo_.model_generation() << ','
          << weather_source_label(reg_atmo_.model_source()) << ',' << utc << ',' << sun.elevation_deg << ','
          << map.mean_cloud * 100.0f << ',' << map.mean_precip_mm_hr << ',' << map.land_rain_coverage * 100.0f
          << std::endl;
    return bool(trace);
});
}

int SimApp::run_weather_map_timelapse() {
constexpr int fps = 15;
constexpr double model_duration = 900.0;
constexpr int regional_intervals = 270;
const double seconds_per_frame = cfg_.regional_weather_timelapse ? model_duration / regional_intervals : 2.0;
const int steps_per_frame = cfg_.regional_weather_timelapse ? 5 : 4;
if (!start_ap_) return 1;
frontend_.set_demo_view(0, start_ap_->lat, start_ap_->lon,
                       cfg_.regional_weather_timelapse ? 38.0f : 1.0f, start_ap_->id, false);
if (!cfg_.regional_weather_timelapse) frontend_.focus_weather(reg_atmo_.map_grid().geo);
const std::filesystem::path output(cfg_.weather_map_timelapse_dir);
std::filesystem::create_directories(output);
std::ofstream trace;
const bool trace_enabled = cfg_.regional_weather_timelapse;
if (trace_enabled) {
    trace.open(output / "samples.csv");
    if (!trace) return 1;
    trace << "frame,simulation_seconds,utc_minute,generation,source\n";
}
const int frames = cfg_.regional_weather_timelapse ? regional_intervals + 1 : fps * cfg_.weather_video_seconds;
double at = 0.0;
for (int frame = 0; frame < frames; ++frame) {
    if (frame > 0) {
        at = frame * seconds_per_frame;
        for (int step = 1; step <= steps_per_frame; ++step) {
            const double time = (frame - 1 + double(step) / steps_per_frame) * seconds_per_frame;
            const auto sun = simulation_sun(simulation_date_time(time, cfg_.season_override), start_ap_->lat, start_ap_->lon);
            reg_atmo_.update_field(sun.direction, time, false, wx_advance_);
        }
    }
    char name[32];
    std::snprintf(name, sizeof(name), "weather_%04d.png", frame);
    const auto path = output / name;
    if (!frontend_.capture_world(ac_hud_, sky_clouds_, win_, tod_slot_, &reg_atmo_, path.string(), at)) return 1;
    if (trace_enabled) {
        const auto date = simulation_date_time(at, cfg_.season_override);
        trace << frame << ',' << at << ',' << date.utc_minute() << ','
              << reg_atmo_.model_generation() << ',' << weather_source_label(reg_atmo_.model_source());
        trace << '\n';
    }
    if (frame % fps == 0 || frame + 1 == frames) {
        std::printf("[WEATHER-MAP] Frame %d/%d, T+%.0f s, generation %llu\n",
                    frame + 1, frames, at, static_cast<unsigned long long>(reg_atmo_.model_generation()));
        std::fflush(stdout);
        if (trace_enabled) trace.flush();
    }
}
return 0;
}

int SimApp::run_world_qa() {
if (!start_ap_) return 1;
const FlightSimState before = ac_hud_.state();
const auto *parked = frontend_.parked_airport();
frontend_.focus_map(*start_ap_);
const bool captured = frontend_.capture_world(ac_hud_, sky_clouds_, win_, tod_slot_, &reg_atmo_, cfg_.world_qa_png);
const auto &after = ac_hud_.state();
const bool stayed_put = before.lat_deg == after.lat_deg && before.lon_deg == after.lon_deg &&
    before.alt_msl_m == after.alt_msl_m && parked == frontend_.parked_airport();
if (!stayed_put) std::fprintf(stderr, "[WORLD] Map browsing moved the aircraft\n");
return captured && stayed_put ? 0 : 1;
}

int SimApp::run_paired_weather_timelapse() {
if (!start_ap_) return 1;
// Keep the 60 Hz aircraft/weather integration; only the expensive paired
// UI/cockpit render sampling is reduced for long QA timelapses.
constexpr int fps = 15;
constexpr double seconds_per_frame = 60.0;
constexpr double flight_step = 1.0 / 60.0;
constexpr int flight_ticks_per_weather_update = 45;
constexpr int flight_ticks_per_frame = static_cast<int>(seconds_per_frame / flight_step);
constexpr double heading = 155.0;
constexpr double airspeed = 100.0;
const double altitude = std::max(3200.0, start_ap_->elev_m + 1200.0);
const auto output = std::filesystem::path(cfg_.weather_map_timelapse_dir);
std::filesystem::create_directories(output / "world");
std::filesystem::create_directories(output / "flight");
std::ofstream trace(output / "samples.csv");
if (!trace) return 1;
trace << "frame,simulation_seconds,weather_generation,latitude,longitude,altitude_msl_m,regional_cloud_pct,regional_mean_rain_mm_hr,regional_rainy_cells_pct,local_rainy_cells_pct\n";
frontend_.set_demo_view(0, start_ap_->lat, start_ap_->lon, 1.0f, start_ap_->id, false);
frontend_.focus_weather(reg_atmo_.map_grid().geo);
ac_hud_.reset_flight(start_ap_->lat, start_ap_->lon, altitude, heading, airspeed, false);
ac_hud_.state().view_mode = 0;
ac_hud_.state().menu_open = ac_hud_.state().paused = false;
update_environment();
// Give the ordinary terrain streamer a continuous first view to fill.
render_one_frame(false, 4);
streamer_.flush_pending_sync(64, 1.0);
const auto rainy_area = [](const WeatherMapGrid &grid) {
    if (grid.pixels.empty()) return 0.0;
    size_t count = 0;
    for (size_t i = 3; i < grid.pixels.size(); i += 4)
        count += grid.pixels[i] > 0x3266; // RGBA16F rain above 0.2 mm/h
    return 400.0 * count / grid.pixels.size();
};
const int frames = fps * cfg_.weather_video_seconds;
for (int frame = 0; frame < frames; ++frame) {
    if (frame > 0) {
        for (int tick = 1; tick <= flight_ticks_per_frame; ++tick) {
            const auto &state = ac_hud_.jsb_state();
            const double roll = std::clamp(std::remainder(heading - state.heading_deg, 360.0) / 28.0, -0.50, 0.50);
            const double target_vsi = std::clamp((altitude - state.alt_msl_m) * 0.025, -3.0, 3.0);
            const double pitch = std::clamp((target_vsi - state.vsi_mps) * 0.18, -0.40, 0.40);
            const double throttle = std::clamp(0.68 + (airspeed - state.ias_kt) * 0.035, 0.28, 1.0);
            sim_time_ += flight_step;
            ac_hud_.step_autonomous_assist(flight_step, roll, pitch, throttle, 0.0,
                                         sky_clouds_.atmo(), reg_atmo_, sim_time_);
            if (tick % flight_ticks_per_weather_update == 0) {
                // Snap exact weather cadence boundaries to the QA tick schedule.
                sim_time_ = (frame - 1) * seconds_per_frame + tick * flight_step;
                update_environment();
            }
        }
    }
    const auto &state = ac_hud_.jsb_state();
    if (state.on_ground || ac_hud_.state().paused) {
        std::fprintf(stderr, "[WEATHER-PAIR] Scripted flight stopped at T+%.1f s\n", sim_time_);
        return 1;
    }
    step_flight_world_transition(state.lat_deg, state.lon_deg, state.vel_east_mps, state.vel_north_mps);
    char name[32];
    std::snprintf(name, sizeof(name), "weather_%04d.png", frame);
    const auto cockpit_path = output / "flight" / name;
    render_one_frame(true, 4, cockpit_path.string());
    if (!std::filesystem::exists(cockpit_path) ||
        !frontend_.capture_world(ac_hud_, sky_clouds_, win_, tod_slot_, &reg_atmo_,
                                (output / "world" / name).string(), sim_time_)) return 1;
    const auto &map = reg_atmo_.map_grid();
    trace << frame << ',' << sim_time_ << ',' << reg_atmo_.model_generation() << ',' <<
        state.lat_deg << ',' << state.lon_deg << ',' << state.alt_msl_m << ',' <<
        map.mean_cloud * 100.0f << ',' << map.mean_precip_mm_hr << ',' << rainy_area(map) << ',' <<
        rainy_area(reg_atmo_.local_map_grid()) << '\n';
    if (frame % fps == 0 || frame + 1 == frames) {
        std::printf("[WEATHER-PAIR] Frame %d/%d, T+%.0f s, generation %llu\n",
            frame + 1, frames, sim_time_, static_cast<unsigned long long>(reg_atmo_.model_generation()));
        trace.flush();
    }
}
profiler_.finish();
return 0;
}

int SimApp::run_quick_profile() {
tod_slot_ = (cfg_.weather_arg == "fog") ? 0 : 2;
const int profile_frames = is_catalan_scenery_pack(cfg_.req_region) ? 600 : 240;
bool matched_profile_route = cfg_.profile_route.empty();
const auto route = [&](const char *name, double lat, double lon, double agl, double heading, bool stress = false) {
    if (!cfg_.profile_route.empty() && cfg_.profile_route != name) return;
    matched_profile_route = true;
    profiler_.set_scene(std::string(name) + "_warmup");
    transition_world(lat, lon);
    ac_hud_.systems().reset_to_running_default();
    ac_hud_.reset_flight(lat, lon, pack_.sample_elevation(lat, lon) + agl, heading, 100.0, false);
    ac_hud_.state().slew_fast = stress;
    sky_clouds_.reset_temporal_history();
    for (int i = 0; i < 240 && !win_.should_close(); ++i) {
        win_.poll_events();
        step_flight(1.0 / 60.0);
        if (i < 40 && !stress && streamer_.stats().queued_jobs > 0)
            streamer_.flush_pending_sync(48, 0.20);
        capture_frame(1.0 / 60.0, cfg_.debug_overlays);
    }
    profiler_.set_scene(name);
    const auto &state = ac_hud_.state();
    const auto *initial_region = pack_.find_region_at(state.lat_deg, state.lon_deg);
    bool crossed_region = false;
    for (int i = 0; i < profile_frames && !win_.should_close(); ++i) {
        win_.poll_events();
        step_flight(1.0 / 60.0);
        crossed_region |= pack_.find_region_at(state.lat_deg, state.lon_deg) != initial_region;
        capture_frame(1.0 / 60.0, cfg_.debug_overlays);
    }
    std::printf("[PROFILE-ROUTE] %s | region=%s | crossed=%s\n", name,
                initial_region ? initial_region->region_id.c_str() : "none", crossed_region ? "yes" : "no");
    if (!win_.should_close()) {
        profiler_.set_scene(std::string(name) + "_capture");
        capture_frame(1.0 / 60.0, cfg_.debug_overlays, 1, cfg_.profile_dir + "/" + name + ".png");
    }
};
if (cfg_.soak_seconds > 0) {
    constexpr double step = 1.0 / 60.0;
    constexpr double lat = 42.53, lon = 0.60;
    transition_world(lat, lon);
    ac_hud_.reset_flight(lat, lon, 2100.0, 90.0, 100.0, false);
    auto &state = ac_hud_.state();
    state.slew_fast = true;
    const auto *previous_region = pack_.find_region_at(lat, lon);
    profiler_.set_scene("sustained_350kt_warmup");
    for (int frame = 0; frame < (cfg_.soak_seconds + 4) * 60 && !win_.should_close(); ++frame) {
        if (frame == 240) profiler_.set_scene("sustained_350kt");
        win_.poll_events();
        state.heading_deg = std::fmod(state.heading_deg + 0.20 * step, 360.0);
        step_flight(step);
        const auto *region = pack_.find_region_at(state.lat_deg, state.lon_deg);
        if (region && region != previous_region) {
            std::printf("[SOAK] Pack %s at frame %d\n", region->region_id.c_str(), frame);
            previous_region = region;
        }
        const bool committed = step_flight_world_transition(
            state.lat_deg, state.lon_deg, state.vel_east_mps, state.vel_north_mps);
        if (committed)
            std::printf("[SOAK] Terrain anchor committed at frame %d\n", frame);
        capture_frame(step, cfg_.debug_overlays);
    }
    if (!win_.should_close()) {
        profiler_.set_scene("sustained_350kt_capture");
        capture_frame(step, cfg_.debug_overlays, 1, cfg_.profile_dir + "/sustained_350kt.png");
    }
    cancel_async_crossing();
} else if (cfg_.req_region == "es_catalonia_coast") {
    route("barcelona_downtown", 41.3680, 2.1550, 290.0, 38.0);
    // Also grab an external chase shot over Eixample / Barcelona skyline for visual inspection.
    if (!win_.should_close() && (cfg_.profile_route.empty() || cfg_.profile_route == "barcelona_downtown")) {
        ac_hud_.state().view_mode = 1;
        ac_hud_.state().look_yaw_deg = -18.0f;
        ac_hud_.state().look_pitch_deg = -14.0f;
        sky_clouds_.reset_temporal_history();
        for (int f = 0; f < 4; ++f) {
            win_.poll_events();
            capture_frame(1.0 / 60.0, false, 1, (f == 3) ? (cfg_.profile_dir + "/barcelona_chase.png") : "");
        }
        ac_hud_.state().view_mode = 0;
        ac_hud_.state().look_yaw_deg = 0.0f;
        ac_hud_.state().look_pitch_deg = 0.0f;
    }
    route("valles_sabadell", 41.5220, 2.1050, 250.0, 175.0);
    route("girona_city", 41.9680, 2.8120, 240.0, 52.0);
    route("eixample_low", 41.39485, 2.16740, 108.0, 102.0);
    route("calella_low", 41.88805, 3.18722, 102.0, 294.0);
    route("peratallada_low", 41.97620, 3.09180, 94.0, 315.0);
    route("poblenou_low", 40.64360, 0.68550, 96.0, 25.0);
} else if (cfg_.req_region == "es_catalonia_pyrenees") {
    route("taull_low", 42.52120, 0.84910, 170.0, 245.0);
    route("la_seu_valley", 42.3411, 1.4301, 290.0, 72.0);
} else if (cfg_.req_region == "es_navarra_euskadi") {
    route("bilbao_guggenheim", 43.2687, -2.9340, 220.0, 285.0);
    route("pamplona_core", 42.8197, -1.6413, 200.0, 310.0);
} else if (cfg_.req_region == "es_picos_europa") {
    route("santander_bay", 43.4692, -3.7662, 220.0, 245.0);
    route("picos_covadonga", 43.3085, -5.0538, 280.0, 210.0);
} else if (cfg_.req_region == "es_galicia") {
    route("vigo_ria", 42.2400, -8.7200, 240.0, 20.0);
    route("santiago_core", 42.8806, -8.5446, 200.0, 340.0);
} else if (cfg_.req_region == "es_castilla_y_leon") {
    route("segovia_alcazar", 40.9500, -4.1250, 220.0, 280.0);
    route("burgos_cathedral", 42.3408, -3.7044, 220.0, 260.0);
} else if (cfg_.req_region == "es_aragon_south") {
    route("teruel_mudejar", 40.3430, -1.1074, 210.0, 300.0);
    route("albarracin_valley", 40.4068, -1.4427, 220.0, 260.0);
} else {
    route("pyrenees", 42.53131, 0.47676, 120.0, 160.0);
    route("zaragoza", 41.6420, -0.8920, 260.0, 28.0);
    route("mediano", 42.3120, 0.1940, 185.0, 12.0);
    route("stress_350kt", 42.2000, 0.1000, 420.0, 15.0, true);
}
if (!matched_profile_route) {
    std::fprintf(stderr, "[PROFILE] Unknown route '%s' for the selected region\n", cfg_.profile_route.c_str());
    return 2;
}
if (cfg_.debug_overlays && !win_.should_close()) {
    profiler_.set_scene("debug_chase");
    ac_hud_.state().view_mode = 1;
    ac_hud_.state().look_yaw_deg = -32.0f;
    ac_hud_.state().look_pitch_deg = -8.0f;
    weather_debug_level_ = 0;
    sky_clouds_.reset_temporal_history();
    capture_frame(1.0 / 60.0, true, 1, cfg_.profile_dir + "/debug_chase.png");
}
profiler_.finish();
std::printf("[PROFILE] Capture %s -> %s\n", win_.should_close() ? "stopped early" : "complete", cfg_.profile_dir.c_str());
return win_.should_close() ? 1 : 0;
}

int SimApp::run_region_test() {
std::filesystem::create_directories(cfg_.region_test_dir);
pack_.set_online_provider(OnlineOrthoProvider::OFF);
tod_slot_ = 2; // Crisp morning/midday VFR light
wx_advance_ = 0.28f;
ac_hud_.state().menu_open = false;
ac_hud_.state().paused = false;
ac_hud_.state().parking_brake = false;
ac_hud_.systems().reset_to_running_default();
ac_hud_.systems().set_flaps_target_deg(0.0);

auto wait_tiles = [&](int frames) {
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < frames && !win_.should_close(); ++f) {
        double f0 = PlatformWindow::now_sec();
        win_.poll_events();
        capture_frame(1.0 / 60.0, false, 64);
        streamer_.flush_pending_sync(16, 0.25);
        double sp = (1.0 / 60.0) - (PlatformWindow::now_sec() - f0);
        if (sp > 0.001) std::this_thread::sleep_for(std::chrono::duration<double>(sp));
    }
};

// 1. REAL TAKEOFF & DEPARTURE from Castejon de Sos (ES-0205 RWY 16 Grass Strip, open valley departure)
if (const AirportInfo *es = pack_.find_airport("ES-0205")) {
    const double dn = (es->rwy_lat_a - es->rwy_lat_b) * 111132.0;
    const double de = (es->rwy_lon_a - es->rwy_lon_b) * 111320.0 * std::cos(es->rwy_lat_b * DEG2RAD_D);
    const double rwy_hdg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
    const double start_lat = es->rwy_lat_b + (es->rwy_lat_a - es->rwy_lat_b) * 0.08;
    const double start_lon = es->rwy_lon_b + (es->rwy_lon_a - es->rwy_lon_b) * 0.08;
    ac_hud_.state().view_mode = 0;
    ac_hud_.state().look_yaw_deg = 0.0f; ac_hud_.state().look_pitch_deg = -2.0f;
    ac_hud_.reset_flight(start_lat, start_lon, es->rwy_elev_b + 1.0, rwy_hdg, 0.0, true);
    ac_hud_.state().paused = false; ac_hud_.state().parking_brake = false;
    wait_tiles(16);
    capture_frame(1.0 / 60.0, true, 1, cfg_.region_test_dir + "/01_castejon_grass_lineup.png");

    double liftoff_ias = 0.0, roll_dist_m = 0.0, max_hdg_dev = 0.0, max_climb_fpm = 0.0;
    bool lifted = false;
    bool captured_climb = false;
    constexpr double dt = 1.0 / 60.0;
    for (int step = 0; step < 34 * 60 && !win_.should_close(); ++step) {
        sim_time_ += dt;
        const auto &fs = ac_hud_.jsb_state();
        // Rotate at 53 kt and hold Vy climb attitude (~+7.5 deg) -> steady 650-850 fpm departure!
        double pitch_cmd = (fs.on_ground && fs.ias_kt < 53.0) ? 0.0
                           : ((fs.ias_kt < 66.0) ? 0.56 : 0.68);
        ac_hud_.step_autonomous_assist(dt, 0.0, pitch_cmd, 1.0, 0.0, sky_clouds_.atmo(), reg_atmo_, sim_time_);
        const auto &ns = ac_hud_.jsb_state();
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
            win_.poll_events();
            update_environment();
            render_one_frame(true, 4);
            double sp = (1.0 / 60.0) - (PlatformWindow::now_sec() - f0);
            if (sp > 0.001) std::this_thread::sleep_for(std::chrono::duration<double>(sp));
        }
        if (lifted && !captured_climb && ns.agl_m > 65.0) {
            captured_climb = true;
            update_environment();
            render_one_frame(true, 1, cfg_.region_test_dir + "/02_castejon_departure_climb.png");
            break;
        }
    }
    std::printf("[FLIGHT-DEMO TAKEOFF ES-0205] lifted=%d roll=%.0fm liftoff=%.1fkt max_hdg_dev=%.1fdeg max_climb=%.0ffpm final_agl=%.1fm\n",
                lifted ? 1 : 0, roll_dist_m, liftoff_ias, max_hdg_dev, max_climb_fpm, ac_hud_.jsb_state().agl_m);
}

// 2. ALL-REGION VISUAL INSPECTION TOUR across Northern Spain (Aragon Pack)
auto tour_snap = [&](const char *fname, double lat, double lon, double agl, double hdg) {
    const double d = nspain::haversine_m(lat, lon, pack_.anchor_lat(), pack_.anchor_lon());
    if (d <= 55000.0 || !transition_world(lat, lon)) streamer_.clear_pending_requests();
    ac_hud_.state().view_mode = 0; ac_hud_.state().look_yaw_deg = 0.0f; ac_hud_.state().look_pitch_deg = -4.0f;
    ac_hud_.reset_flight(lat, lon, pack_.sample_elevation(lat, lon) + agl, hdg, 100.0, false);
    ac_hud_.state().paused = true;
    wait_tiles(16);
    capture_frame(1.0 / 60.0, true, 1, cfg_.region_test_dir + "/" + fname);
    std::printf("[FLIGHT-DEMO REGION] Captured %s (%.4f, %.4f @ %.0fm AGL)\n", fname, lat, lon, agl);
};
tour_snap("03_mediano_reservoir.png", 42.3120,  0.1940, 180.0, 15.0);
tour_snap("04_huesca_lehc.png",       42.0810, -0.3234, 155.0, 310.0);
tour_snap("05_zaragoza_city.png",     41.6420, -0.8920, 240.0, 28.0);

// 3. REAL APPROACH, FLARE & LANDING onto Santa Cilia (LECI paved runway)
if (const AirportInfo *leci = pack_.find_airport("LECI")) {
    if (nspain::haversine_m(leci->lat, leci->lon, pack_.anchor_lat(), pack_.anchor_lon()) <= 45000.0 ||
        !transition_world(leci->lat, leci->lon)) streamer_.clear_pending_requests();
    const double dn = (leci->rwy_lat_b - leci->rwy_lat_a) * 111132.0;
    const double de = (leci->rwy_lon_b - leci->rwy_lon_a) * 111320.0 * std::cos(leci->rwy_lat_a * DEG2RAD_D);
    const double rwy_hdg = std::fmod(std::atan2(de, dn) * RAD2DEG_D + 360.0, 360.0);
    const double rwy_rad = rwy_hdg * DEG2RAD_D;
    const double init_dist = 920.0;
    const double init_lat = leci->rwy_lat_a - std::cos(rwy_rad) * init_dist / 111132.0;
    const double init_lon = leci->rwy_lon_a - std::sin(rwy_rad) * init_dist / (111320.0 * std::cos(leci->rwy_lat_a * DEG2RAD_D));
    ac_hud_.state().view_mode = 0; ac_hud_.state().look_yaw_deg = 0.0f; ac_hud_.state().look_pitch_deg = -2.0f;
    ac_hud_.systems().set_flaps_immediate_deg(20.0);
    ac_hud_.reset_flight(init_lat, init_lon, leci->rwy_elev_a + 64.0, rwy_hdg, 58.0, false);
    ac_hud_.state().paused = false; ac_hud_.state().parking_brake = false;
    wait_tiles(12);

    bool captured_final = false, touched = false;
    double td_fpm = 0.0, td_ias = 0.0, td_g = 1.0, td_lat = 0.0, td_lon = 0.0, rollout_m = 0.0;
    double prev_vsi = 0.0;
    constexpr double dt = 1.0 / 60.0;
    for (int step = 0; step < 52 * 60 && !win_.should_close(); ++step) {
        sim_time_ += dt;
        const auto &fs = ac_hud_.jsb_state();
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
        ac_hud_.step_autonomous_assist(dt, roll_cmd, pitch_cmd, thr_cmd, brk_cmd, sky_clouds_.atmo(), reg_atmo_, sim_time_);
        const auto &ns = ac_hud_.jsb_state();
        if (!captured_final && !touched && d_thr < 380.0) {
            captured_final = true;
            update_environment();
            render_one_frame(true, 1, cfg_.region_test_dir + "/06_leci_short_final.png");
        }
        if (!touched && ns.on_ground) {
            touched = true;
            td_fpm = std::abs(std::min(0.0, prev_vsi)) * 196.85;
            td_ias = ns.ias_kt;
            td_g = ns.g_load;
            td_lat = ns.lat_deg; td_lon = ns.lon_deg;
            update_environment();
            render_one_frame(true, 1, cfg_.region_test_dir + "/07_leci_touchdown.png");
        }
        if (step % 2 == 0) {
            double f0 = PlatformWindow::now_sec();
            win_.poll_events();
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
                touched ? 1 : 0, td_fpm, td_ias, td_g, rollout_m, ac_hud_.jsb_state().ground_speed_mps * 1.94384);
}
std::printf("[FLIGHT-DEMO] COMPLETE -> %s\n", cfg_.region_test_dir.c_str());
return 0;
}

int SimApp::run_gpu_replay() {
FlightReplayTrace trace;
if (!load_flight_replay(cfg_.replay_flight_path, trace)) {
    std::fprintf(stderr, "[REPLAY] Failed to load trace: %s\n", cfg_.replay_flight_path.c_str());
    return 1;
}
const AirportInfo *dep = pack_.find_airport(trace.start_airport);
if (!dep) {
    std::fprintf(stderr, "[REPLAY] Missing departure airport %s\n", trace.start_airport.c_str());
    return 1;
}
tod_slot_ = 2;
wx_advance_ = trace.wx_advance;
reg_atmo_.set_solver_seed(20261125, false);
reg_atmo_.set_manual_weather_override(true);
reg_atmo_.set_regime(static_cast<WindRegime>(trace.weather_regime));
reg_atmo_.set_season(trace.season);
transition_world(dep->lat, dep->lon);
reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, 0.0, true, wx_advance_);

ScopedTempDir replay_tmp("opensky-gpu-replay-XXXXXX");
if (replay_tmp.dir.empty()) return 1;
const auto profile_path = replay_tmp.dir / "fleet.ini";
AircraftSession replay_session;
if (!prepare_replay_session(pack_, trace, profile_path, replay_session, ac_hud_, 15.0)) {
    std::fprintf(stderr, "[REPLAY] Failed to prepare replay session at %s\n", trace.start_airport.c_str());
    return 1;
}
const double start_fuel =
    replay_session.profile().care_.left_fuel_gal + replay_session.profile().care_.right_fuel_gal;
sim_time_ = 0.0;

std::ofstream cross_csv;
const std::string &trace_dir = cfg_.profile_dir.empty() && !cfg_.cockpit_qa ? cfg_.autotest_dir : cfg_.profile_dir;
if (!trace_dir.empty()) {
    cross_csv.open(std::filesystem::path(trace_dir) / "crossing_frames.csv");
    cross_csv << "frame,sim_t,wall_ms,transition_ms,render_ms,lat_deg,lon_deg,agl_m,region_id,"
                 "anchor_drift_m,resident,pending,max_active_lod,res_l7,res_l8,res_l9,gpu_storage_mb\n";
}

BoundaryMetrics boundary{};
if (const auto *r0 = pack_.find_region_at(dep->lat, dep->lon)) boundary.start_region = r0->region_id;
else boundary.start_region = "es_aragon_pyrenees";

const double run_t0 = PlatformWindow::now_sec();
std::vector<double> all_wall_ms, win_wall_ms;
all_wall_ms.reserve(trace.steps.size());
double max_all_trans_ms = 0.0, max_win_trans_ms = 0.0;
int gt33_all = 0, gt33_win = 0;
bool settled_sharp = false;

profiler_.set_scene("crossing_replay");
const double target_frame_s = 1.0 / std::clamp(win_.refresh_hz(), 30.0, 60.0);
double next_wx_t = 45.0;

for (size_t i = 0; i < trace.steps.size() && !win_.should_close(); ++i) {
    const ReplayStep &rs = trace.steps[i];
    const double loop_t0 = PlatformWindow::now_sec();
    win_.poll_events();

    sim_time_ += rs.dt;
    const bool due_wx = sim_time_ >= next_wx_t;
    if (due_wx) next_wx_t = sim_time_ + 45.0;
    if (due_wx || (i & 15ULL) == 0) update_environment(due_wx);
    const double phys_t0 = profiler_.cpu_start();
    apply_replay_step(ac_hud_, replay_session, rs, sky_clouds_.atmo(), reg_atmo_, sim_time_);
    profiler_.cpu_end(FlightProfiler::InputPhysics, phys_t0);

    const auto &flight = ac_hud_.jsb_state();
    const auto *cur_reg = pack_.find_region_at(flight.lat_deg, flight.lon_deg);
    const std::string reg_name = cur_reg ? cur_reg->region_id : "outside";
    const int cur_lod_before = terrain_.last_stats().max_active_lod;
    if (!boundary.crossed_region && cur_reg && cur_reg->region_id != boundary.start_region) {
        boundary.crossed_region = true;
        boundary.crossed_to_region = cur_reg->region_id;
        boundary.cross_sim_time_s = sim_time_;
        boundary.cross_wall_ms = (PlatformWindow::now_sec() - run_t0) * 1000.0;
        boundary.pre_cross_max_lod = std::max(7, cur_lod_before);
        std::printf("[BOUNDARY-CROSS] step=%zu sim_t=%.2fs -> %s at (%.4f, %.4f) pre_lod=%d\n",
                    i, sim_time_, boundary.crossed_to_region.c_str(),
                    flight.lat_deg, flight.lon_deg, boundary.pre_cross_max_lod);
    }

    const double tr_t0 = PlatformWindow::now_sec();
    const bool did_commit = step_flight_world_transition(
        flight.lat_deg, flight.lon_deg, flight.vel_east_mps, flight.vel_north_mps);
    if (did_commit) next_wx_t = sim_time_ + 45.0;
    const double tr_ms = (PlatformWindow::now_sec() - tr_t0) * 1000.0;
    if (did_commit && boundary.crossed_region && boundary.commit_wall_ms < 0.0 &&
        pack_.find_region_at(pack_.anchor_lat(), pack_.anchor_lon()) == cur_reg) {
        boundary.commit_wall_ms = (PlatformWindow::now_sec() - run_t0) * 1000.0;
    }

    const bool pace_realtime =
        (sim_time_ < 20.0) || (flight.lon_deg >= 0.610 && flight.lon_deg <= 0.720) ||
        (trace.route.empty() ? false
            : nspain::haversine_m(flight.lat_deg, flight.lon_deg, trace.route.back().lat, trace.route.back().lon) < 3500.0);
    const bool render_step = pace_realtime || (i & 1ULL) == 0 || did_commit || async_cross_.active;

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

    const StreamStats ss = streamer_.stats();
    const CdlodDrawStats ts = terrain_.last_stats();
    const double drift_m = nspain::haversine_m(flight.lat_deg, flight.lon_deg, pack_.anchor_lat(), pack_.anchor_lon());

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
        boundary.crossed_region ? (sim_time_ >= boundary.cross_sim_time_s - 30.0 && sim_time_ <= boundary.cross_sim_time_s + 60.0)
                                : (flight.lon_deg >= 0.56);
    if (in_boundary_win && render_step) {
        win_wall_ms.push_back(wall_ms);
        max_win_trans_ms = std::max(max_win_trans_ms, tr_ms);
        if (wall_ms > 33.333) ++gt33_win;
    }

    if (render_step && cross_csv.is_open()) {
        cross_csv << frame_idx_ << ',' << sim_time_ << ',' << wall_ms << ',' << tr_ms << ',' << rend_ms << ','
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
    pack_, replay_session, ac_hud_, profile_path, trace, start_fuel, boundary.crossed_region);
audio_.shutdown();
profiler_.finish();
return persist_ok ? 0 : 1;
}

int SimApp::run_topdown_qa() {
std::filesystem::create_directories(cfg_.topdown_dir);
quality_ = 1; // HIGH detail for satellite QA comparison
tod_slot_ = 2;
wx_advance_ = 0.22f;
reg_atmo_.set_regime(WindRegime::CIERZO_NW); // Crisp clear air for clean top-down fidelity measurement!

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
const float aspect = static_cast<float>(output_w_) / output_h_;
std::FILE *mf = std::fopen((cfg_.topdown_dir + "/meta.json").c_str(), "wb");
if (mf) std::fprintf(mf, "{\n  \"sites\": [\n");

const int nsites = static_cast<int>(sizeof(kSites) / sizeof(kSites[0]));
for (int i = 0; i < nsites; i++) {
    const auto &site = kSites[i];
    FlightSimState &s = ac_hud_.state();
    s.paused = true;
    s.slew_fast = false;
    s.view_mode = 2; // Free external camera (no cockpit/aircraft blocking nadir!)
    if (nspain::haversine_m(site.lat, site.lon, pack_.anchor_lat(), pack_.anchor_lon()) > 40000.0) {
        transition_world(site.lat, site.lon);
    }
    double gnd = pack_.sample_elevation(site.lat, site.lon);
    ac_hud_.reset_flight(site.lat, site.lon, gnd + site.agl_m, 0.0, 0.0, false);
    s.pitch_deg = -89.95; // Exact North-Up straight down nadir!
    s.roll_deg = 0.0;
    s.look_yaw_deg = 0.0f;
    s.look_pitch_deg = 0.0f;
    reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true);
    step_flight(1.0 / 60.0);
    sky_clouds_.reset_temporal_history();
    for (int w = 0; w < 12; w++) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, false, 64, "", td_fov);
        streamer_.flush_pending_sync(16, 0.25);
    }
    std::string png_name = std::string(site.name) + ".png";
    std::string png_path = cfg_.topdown_dir + "/" + png_name;
    for (int f = 0; f < 4; f++) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, false, 64, (f == 3) ? png_path : "", td_fov);
    }
    double half_n_m = site.agl_m * std::tan(0.5 * td_fov * DEG2RAD_D);
    double half_e_m = half_n_m * aspect;
    double dlat = half_n_m / pack_.anchor_m_lat();
    double dlon = half_e_m / pack_.anchor_m_lon();
    if (mf) {
        std::fprintf(mf,
            "    {\"name\":\"%s\",\"label\":\"%s\",\"image\":\"%s\",\"lat\":%.6f,\"lon\":%.6f,"
            "\"ground_m\":%.2f,\"agl_m\":%.2f,\"fov_deg\":%.2f,\"width\":%d,\"height\":%d,"
            "\"min_lat\":%.7f,\"max_lat\":%.7f,\"min_lon\":%.7f,\"max_lon\":%.7f,"
            "\"span_e_m\":%.2f,\"span_n_m\":%.2f}%s\n",
            site.name, site.label, png_name.c_str(), site.lat, site.lon,
            gnd, site.agl_m, td_fov, output_w_, output_h_,
            site.lat - dlat, site.lat + dlat, site.lon - dlon, site.lon + dlon,
            half_e_m * 2.0, half_n_m * 2.0, (i + 1 < nsites) ? "," : "");
    }
    std::printf("[TOPDOWN] %-18s | gnd=%6.1fm agl=%6.1fm | span=%.0fx%.0fm | cars=%d | canopy=material-pass\n",
                site.name, gnd, site.agl_m, half_e_m * 2.0, half_n_m * 2.0, objects_.active_cars());
}
if (mf) {
    std::fprintf(mf, "  ]\n}\n");
    std::fclose(mf);
}
profiler_.finish();
std::printf("[TOPDOWN] COMPLETE -> %s/meta.json\n", cfg_.topdown_dir.c_str());
return 0;
}

int SimApp::run_airport_qa() {
std::filesystem::create_directories(cfg_.airport_qa_dir);
quality_ = 1;
tod_slot_ = 2;
wx_advance_ = 0.22f;
reg_atmo_.set_regime(WindRegime::CIERZO_NW);

auto capture_airport_ground = [&](const char *ap_id, const char *tag) {
    const AirportInfo *ap = pack_.find_airport(ap_id);
    if (!ap) return;
    transition_world(ap->lat, ap->lon);
    frontend_.open_airport(*ap);
    const int vg_q = ac_hud_.graphics_settings().vegetation_detail == 0
        ? ((quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3))
        : std::clamp(ac_hud_.graphics_settings().vegetation_detail - 1, 0, 3);
    vegetation_.prepare(pack_, *ap, vg_q);
    sky_clouds_.reset_temporal_history();
    for (int w = 0; w < 14; ++w) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, false, 64, "", 58.0f);
        streamer_.flush_pending_sync(16, 0.25);
    }
    for (int f = 0; f < 4; ++f) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, false, 64, (f == 3) ? (cfg_.airport_qa_dir + "/" + tag + "_walk.png") : "", 58.0f);
    }
    // Also capture cockpit view from the aircraft parked beside the terrain-clear runway!
    frontend_.board(ac_hud_);
    ac_hud_.state().mouse_yoke_enabled = true;
    sky_clouds_.reset_temporal_history();
    for (int w = 0; w < 10; ++w) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, true, 64, "", 50.0f);
        streamer_.flush_pending_sync(16, 0.25);
    }
    for (int f = 0; f < 4; ++f) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, true, 64, (f == 3) ? (cfg_.airport_qa_dir + "/" + tag + "_cockpit.png") : "", 50.0f);
    }
    // Low chase view down the departure runway to inspect surface, markers, fences, buildings, and trees!
    ac_hud_.state().view_mode = 1;
    ac_hud_.state().look_yaw_deg = 22.0f;
    ac_hud_.state().look_pitch_deg = -10.0f;
    sky_clouds_.reset_temporal_history();
    for (int f = 0; f < 4; ++f) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, false, 64, (f == 3) ? (cfg_.airport_qa_dir + "/" + tag + "_runway.png") : "", 52.0f);
    }
    const auto ts = terrain_.last_stats();
    const auto ss = streamer_.stats();
    std::printf("[AIRPORT-QA] Captured %s (%s, srf=%s, hdg=%.0f) | terrain nodes=%d maxL=%d resident=%d gnd=%.1fm\n",
                ap->id.c_str(), ap->name.c_str(), ap->surface.c_str(), ac_hud_.state().heading_deg,
                ts.visible_nodes, ts.max_active_lod, ss.resident_pages, pack_.sample_elevation(ap->lat, ap->lon));
};
if (!cfg_.req_airport.empty()) {
    capture_airport_ground(cfg_.req_airport.c_str(), cfg_.req_airport.c_str());
} else {
    capture_airport_ground("ES-0205", "castejon_es0205");
    capture_airport_ground("LECI", "santa_cilia_leci");
    capture_airport_ground("LEHC", "huesca_lehc");
}
std::printf("[AIRPORT-QA] COMPLETE -> %s\n", cfg_.airport_qa_dir.c_str());
return 0;
}

void SimApp::autotest_snap(const std::string &fname, double lat, double lon, double agl, double hdg, double pitch, int vmode,
                           double time_advance, float look_yaw, float look_pitch,
                           double roll, double ail, bool draw_hud,
                           bool weather_model_overlay, bool save_capture,
                           double ias_kt) {
FlightSimState &s = ac_hud_.state();
profiler_.set_scene(cfg_.promo_only ? fname + " warmup" : fname);
s.paused = true;
s.slew_fast = false;
s.view_mode = vmode;
if (cfg_.promo_only && vmode == 1) s.chase_dist_m = 24.0f;
const bool reanchored = cfg_.promo_only || nspain::haversine_m(lat, lon, pack_.anchor_lat(), pack_.anchor_lon()) > 40000.0;
if (reanchored) transition_world(lat, lon);
double gnd = pack_.sample_elevation(lat, lon);
if (cfg_.promo_only) {
    // At photo altitude, prioritize the foreground visible below
    // the nose rather than the ground directly below the aircraft.
    double metres_lat, metres_lon;
    nspain::meters_per_degree(lat, metres_lat, metres_lon);
    const double azimuth = (hdg - look_yaw) * DEG2RAD_D;
    const double forward_m = std::max(220.0, agl * 2.0);
    const double focus_lat = lat + std::cos(azimuth) * forward_m / metres_lat;
    const double focus_lon = lon + std::sin(azimuth) * forward_m / metres_lon;
    pack_.set_online_camera(focus_lat, focus_lon);
    if (cfg_.scenic_stills) {
        pack_.prefetch_online_box(focus_lat, focus_lon, 4200.0, 14);
        pack_.prefetch_online_box(focus_lat, focus_lon, 2300.0, 16);
        pack_.prefetch_online_box(focus_lat, focus_lon, 1100.0, 18);
    }
}
ac_hud_.reset_flight(lat, lon, gnd + agl, hdg, ias_kt, false);
// Ordinary QA shots share one region anchor. Promo shots move
// across large areas, so transition_world reanchors and cancels
// stale work while preserving the target site's prewarm requests.
if (!reanchored) streamer_.clear_pending_requests();
s.pitch_deg = pitch;
s.roll_deg = roll;
s.aileron = ail;
s.rudder = -ail * 0.45;
s.look_yaw_deg = look_yaw;
s.look_pitch_deg = look_pitch;
sim_time_ += time_advance;
reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true);
step_flight(1.0 / 60.0);
s.roll_deg = roll;
s.aileron = ail;
s.rudder = -ail * 0.45;
s.look_yaw_deg = look_yaw;
s.look_pitch_deg = look_pitch;
sky_clouds_.reset_temporal_history();
// Drain all 9 CDLOD split passes (L2 -> L9), TOD shadow refreshes & local tree cells cleanly for steady-state visual inspection!
const int warm_frames = cfg_.cockpit_qa ? 5 : (cfg_.promo_only ? 20 : 14);
const int max_qa_warm = cfg_.cockpit_qa ? 16 : 64;
const double warm_started = PlatformWindow::now_sec();
const bool wants_z20 = pack_.online_provider() == OnlineOrthoProvider::PNOA && agl <= 1150.0;
const double promo_wait_sec = cfg_.scenic_stills ? 60.0 : (wants_z20 ? 15.0 : 7.0);
bool imagery_ready = false;
scenic_preparing_ = cfg_.scenic_stills;
for (int w = 0; !win_.should_close() && (cfg_.promo_only || w < max_qa_warm); w++) {
    win_.poll_events();
    step_flight(1.0 / 60.0);
    if (cfg_.cockpit_qa) streamer_.flush_pending_sync(16, 0.12);
    else if (cfg_.promo_only) streamer_.flush_pending_sync(48, 0.12);
    else streamer_.flush_pending_sync(48, 0.25);
    capture_frame(1.0 / 60.0, draw_hud, 128, "", 50.0f, weather_model_overlay);
    const StreamStats ready = streamer_.stats();
    const double elapsed = PlatformWindow::now_sec() - warm_started;
    if (cfg_.promo_only) {
        const int target_tiles = ready.z20_tiles_ready + ready.z20_tiles_missing;
        imagery_ready = !wants_z20 || target_tiles == 0 ||
            (ready.z20_tiles_ready * 100 >= target_tiles * 92);
        if (cfg_.scenic_stills) {
            const auto detail = terrain_.last_stats();
            const int fine_nodes = detail.visible_by_lod[7] + detail.visible_by_lod[8] +
                                   detail.visible_by_lod[9];
            imagery_ready = fine_nodes >= 14 && detail.max_active_lod >= 8;
        }
        const bool cache_settled = (ready.queued_jobs == 0) || (ready.resident_pages >= ready.max_pages - 32);
        if (elapsed >= promo_wait_sec ||
            (w + 1 >= warm_frames && elapsed >= 3.0 && imagery_ready && cache_settled &&
             terrain_.last_stats().max_active_lod >= (wants_z20 ? 8 : 7))) break;
    } else if (w + 1 >= warm_frames &&
               ((ready.queued_jobs == 0 && terrain_.last_stats().max_active_lod >= (cfg_.cockpit_qa ? 6 : 7)) ||
                elapsed >= (cfg_.cockpit_qa ? 1.5 : 5.0))) {
        break;
    }
}
scenic_preparing_ = false;
if (!cfg_.cockpit_qa) {
    const int vg_q = ac_hud_.graphics_settings().vegetation_detail == 0
        ? ((quality_ == 0) ? 0 : (quality_ == 1 ? 2 : 3))
        : std::clamp(ac_hud_.graphics_settings().vegetation_detail - 1, 0, 3);
    vegetation_.prepare_near(pack_, lat, lon, vg_q);
}
if (win_.should_close()) return;
if (cfg_.promo_only) profiler_.set_scene(fname);
const std::string p = save_capture ? cfg_.autotest_dir + "/" + fname : std::string{};
const int settle_frames = cfg_.promo_only ? 30 : 10;
for (int f = 0; f < settle_frames; f++) {
    win_.poll_events();
    step_flight(1.0 / 60.0);
    capture_frame(1.0 / 60.0, draw_hud, 128, (save_capture && f == settle_frames - 1) ? p : "",
                  50.0f, weather_model_overlay);
}
StreamStats ss = streamer_.stats();
CdlodDrawStats cd = terrain_.last_stats();
if (cfg_.promo_only) {
    std::printf("[PROMO-QA] %s | PNOA Z20: %d complete pages, %d/%d source tiles ready | %s\n",
                fname.c_str(), ss.z20_pages, ss.z20_tiles_ready,
                ss.z20_tiles_ready + ss.z20_tiles_missing,
                imagery_ready ? "warm-up ready" : "warm-up reached time limit");
}
std::printf("[AUTOTEST] %s | gnd=%.1fm | CDLOD=%d(L%d) nodes7-9=%d/%d/%d | cache=%d/%d pages7-9=%d/%d/%d jobs=%d worker=%.0fms | canopy=material-pass | cars=%d\n",
            fname.c_str(), gnd, cd.visible_nodes, cd.max_active_lod,
            cd.visible_by_lod[7], cd.visible_by_lod[8], cd.visible_by_lod[9], ss.resident_pages, ss.max_pages,
            ss.resident_by_lod[7], ss.resident_by_lod[8], ss.resident_by_lod[9], ss.queued_jobs, ss.avg_worker_ms,
            objects_.active_cars());
}

int SimApp::run_autotest_suite() {
std::filesystem::create_directories(cfg_.autotest_dir);
tod_slot_ = 2;
wx_advance_ = 0.28f;

if (!cfg_.bench_only && !cfg_.cloud_qa && !cfg_.cockpit_qa && !cfg_.promo_only) {
// Export whole-corridor 50km Pyrenees 10-TOD Shadow & Valley Sky-AO Map for direct visual inspection!
{
    int sw = pack_.corridor_dem_w(), sh = pack_.corridor_dem_h();
    const auto &gi = pack_.corridor_gi_u32();
    if (static_cast<int>(gi.size()) == sw * sh) {
        std::ofstream pf(cfg_.autotest_dir + "/corridor_shadows_10tod.ppm", std::ios::binary);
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
    if (!cfg_.bench_only) {
        if (cfg_.cloud_stability_qa) {
reg_atmo_.set_manual_weather_override(true);
reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
wx_advance_ = 0.94f;
autotest_snap("storm_view.png", 42.53131, 0.47676, 135.0, 118.0, 22.0, 2,
     0.0, 0.0f, 0.0f, 0.0, 0.0, false);
constexpr double inside_lat = 42.34800, inside_lon = 0.22600;
autotest_snap("storm_inside_probe.png", inside_lat, inside_lon, 1000.0, 32.0, 2.0, 2,
     25.0, 0.0f, 0.0f, 0.0, 0.0, false, false, false);
const double inside_ground = pack_.sample_elevation(inside_lat, inside_lon);
const float layer_bottom_msl = sky_clouds_.atmo().cloud_base_m;
const float layer_top_msl = layer_bottom_msl + sky_clouds_.atmo().cloud_thick_m;
const double inside_agl = std::clamp(
    0.5 * (static_cast<double>(layer_bottom_msl) + layer_top_msl) - inside_ground,
    100.0, 5000.0);
std::printf("[CLOUD-QA] Interior camera %.0fm AGL within %.0f–%.0fm MSL\n",
            inside_agl, layer_bottom_msl, layer_top_msl);
autotest_snap("storm_inside_view.png", inside_lat, inside_lon, inside_agl, 32.0, 2.0, 2,
     0.0, 0.0f, 0.0f, 0.0, 0.0, false);
// Hold the last weather upload, simulation time and camera. The
// geometry projection still cycles through all eight TAA phases.
for (int frame = 0; frame < 72 && !win_.should_close(); ++frame) {
    const bool moving_weather = frame >= 24;
    const bool moving_camera = frame >= 48;
    char filename[32];
    const char *phase = moving_camera ? "moving" : moving_weather ? "evolving" : "fixed";
    std::snprintf(filename, sizeof(filename), "/storm_%s_%02d.png", phase, frame % 24);
    win_.poll_events();
    if (moving_weather) {
        if (moving_camera) {
            ac_hud_.state().look_yaw_deg = static_cast<float>((frame - 48) * 0.5 - 6.0);
        }
        step_flight(1.0 / 60.0);
        capture_frame(1.0 / 60.0, false, 1, cfg_.autotest_dir + filename);
    } else {
        render_one_frame(false, 1, cfg_.autotest_dir + filename);
    }
}
profiler_.finish();
return win_.should_close() ? 1 : 0;
        }

        if (cfg_.scenic_stills) {
cfg_.season_override = 2;
reg_atmo_.set_season(2);
reg_atmo_.set_manual_weather_override(true);
reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
tod_slot_ = 7;
wx_advance_ = 0.22f;
autotest_snap("ultra-benasque.png", 42.5892, 0.5193, 560.0, 20.0, -2.0, 1,
     0.0, -6.0f, -8.0f, 7.0, 0.0, false);
tod_slot_ = 5;
wx_advance_ = 0.20f;
autotest_snap("ultra-la-seu-durgell.png", 42.3370, 1.4240, 520.0, 76.0, -2.0, 1,
     0.0, 6.0f, -11.0f, -6.0, 0.0, false);
tod_slot_ = 6;
wx_advance_ = 0.25f;
autotest_snap("ultra-picos-de-europa.png", 43.2260, -4.8420, 650.0, 142.0, -2.0, 1,
     0.0, 8.0f, -7.0f, -10.0, 0.0, false);
tod_slot_ = 8;
wx_advance_ = 0.24f;
autotest_snap("ultra-ria-de-vigo.png", 42.2202, -8.7840, 570.0, 323.0, -2.0, 1,
     0.0, 12.0f, -9.0f, 6.0, 0.0, false);
profiler_.finish();
return win_.should_close() ? 1 : 0;
        }

        if (cfg_.season_qa) {
static constexpr const char *kSeasonNames[4] = {"winter", "spring", "summer", "autumn"};
for (int s = 0; s < 4 && !win_.should_close(); ++s) {
    cfg_.season_override = s;
    reg_atmo_.set_season(s);
    wx_advance_ = 0.28f;
    tod_slot_ = 2;
    sky_clouds_.reset_temporal_history();
    // Same Pyrenean forest approach and alpine horizon in each
    // season; only the baked regional season and terrain response change.
    autotest_snap(std::string("season_") + kSeasonNames[s] + "_canopy.png",
         42.54388, 0.45465, 30.0, 315.0, -6.0, 2, 0.0, 0.0f, 0.0f, 0.0, 0.0, false);
    autotest_snap(std::string("season_") + kSeasonNames[s] + "_alpine.png",
         42.53131, 0.47676, 1850.0, 8.0, -5.0, 2, 0.0, 0.0f, 0.0f, 0.0, 0.0, false);
}
profiler_.finish();
std::printf("[SEASON-QA] Four-season canopy and alpine captures complete -> %s\n", cfg_.autotest_dir.c_str());
return 0;
        }

        if (cfg_.cockpit_qa) {
ac_hud_.systems().reset_to_running_default();
autotest_snap("cockpit_forward.png", 42.53131, 0.47676, 110.0, 160.0, -3.0, 0, 0.0, 0.0f, -7.0f, 0.0, -0.25, false);
autotest_snap("cockpit_panel.png", 42.53131, 0.47676, 110.0, 160.0, -3.0, 0, 0.0, -13.0f, -27.0f, 0.0, -0.25, false);
autotest_snap("cockpit_side.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0, 82.0f, -16.0f, 0.0, 0.0, false);
autotest_snap("cockpit_aft_left.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0, 155.0f, -12.0f, 0.0, 0.0, false);
autotest_snap("cockpit_aft_right.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0, -155.0f, -12.0f, 0.0, 0.0, false);
// Compare the same forward pane in a local convective shower. Rain
// coverage is driven from the regional sample, not a shader-only toggle.
reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
wx_advance_ = 0.94f;
sim_time_ += 45.0;
reg_atmo_.update_field(sky_clouds_.atmo().sun_dir, sim_time_, true, wx_advance_);
autotest_snap("cockpit_rain.png", 42.53131, 0.47676, 110.0, 160.0, -3.0, 0, 45.0,
     0.0f, -7.0f, 0.0, -0.25, false);
autotest_snap("cockpit_side_rain.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0,
     82.0f, -16.0f, 0.0, 0.0, false);
autotest_snap("cockpit_other_side_rain.png", 42.53131, 0.47676, 110.0, 160.0, 0.0, 0, 0.0,
     -82.0f, -16.0f, 0.0, 0.0, false);
autotest_snap("cockpit_side_rain_parked.png", 42.53131, 0.47676, 2.0, 160.0, 0.0, 0, 0.0,
     82.0f, -16.0f, 0.0, 0.0, false, false, true, 0.0);
autotest_snap("cockpit_rain_parked.png", 42.53131, 0.47676, 2.0, 160.0, 2.0, 0, 0.0,
     0.0f, -7.0f, 0.0, 0.0, false, false, true, 0.0);
autotest_snap("cockpit_rain_banked.png", 42.53131, 0.47676, 150.0, 160.0, 10.0, 0, 0.0,
     0.0f, -7.0f, 38.0, 0.0, false, false, true, 110.0);
std::printf("[COCKPIT-QA] Local forward-pane rain sample: %.2f mm/h\n",
            ac_hud_.last_air().precipitation_mm_hr);
reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
wx_advance_ = 0.28f;
profiler_.finish();
std::printf("[COCKPIT-QA] Cockpit view captures complete -> %s\n", cfg_.autotest_dir.c_str());
return 0;
        }

        if (cfg_.promo_only) {
            if (cfg_.weather_model_video) return run_weather_model_video();
            if (!cfg_.promo_clip.empty()) return run_promo_clip();
            if (cfg_.promo_video) return run_promo_video();
            if (cfg_.cloud_qa) {
    reg_atmo_.set_manual_weather_override(true);
    reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
    wx_advance_ = 0.60f;
    autotest_snap("promo_weather_clouds.png", 42.36000, 0.23500, 2620.0, 32.0, -5.0, 1,
         50.0, -28.0f, -14.0f, 5.0, 0.0, false, true);
    reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
    wx_advance_ = 0.94f;
    autotest_snap("promo_weather_rain.png", 42.53131, 0.47676, 140.0, 160.0, -4.0, 0,
         75.0, 0.0f, -4.0f, 0.0, 0.0, false);
    std::printf("[PROMO-QA] Cockpit rain sample: %.2f mm/h\n", ac_hud_.last_air().precipitation_mm_hr);
} else if (cfg_.req_region == "es_catalonia_coast") {
    autotest_snap("promo_cockpit_barcelona_beaches.png", 41.3640, 2.1990, 900.0, 305.0, -2.0, 0,
         0.0, 0.0f, -3.0f, 0.0, 0.0, false);
    autotest_snap("promo_chase_barcelona_beaches.png", 41.3640, 2.1990, 900.0, 305.0, -2.0, 1,
         0.0, 0.0f, -7.0f, 0.0, 0.0, false);
    // Higher pass across Sa Tuna, Begur: the broad view makes the
    // cove and surrounding headland legible while shoreline tiles settle.
    autotest_snap("promo_cockpit_costa_brava.png", 41.9410, 3.2470, 480.0, 331.0, -2.0, 0,
         0.0, 12.0f, -6.0f, 0.0, 0.0, false);
    autotest_snap("promo_chase_costa_brava.png", 41.9545, 3.2420, 600.0, 305.0, -2.0, 1,
         0.0, 24.0f, -15.0f, -5.0, 0.0, false);
} else if (cfg_.req_region == "es_catalonia_pyrenees") {
    autotest_snap("promo_cockpit_catalan_pyrenees.png", 42.3387, 1.4092, 950.0, 350.0, -2.0, 0,
         0.0, 0.0f, -3.0f, 0.0, 0.0, false);
    autotest_snap("promo_chase_catalan_pyrenees.png", 42.3387, 1.4092, 950.0, 350.0, -2.0, 1,
         0.0, 0.0f, -7.0f, 0.0, 0.0, false);
} else {
    autotest_snap("promo_cockpit_mediano.png", 42.31750, 0.20370, 600.0, 18.0, -3.0, 0,
         0.0, 0.0f, -4.0f, 0.0, 0.0, false);
    autotest_snap("promo_chase_mediano.png", 42.31750, 0.20370, 600.0, 18.0, -3.0, 1,
         0.0, 0.0f, -7.0f, 0.0, 0.0, false);
    autotest_snap("promo_cockpit_castejon.png", 42.53131, 0.47676, 350.0, 315.0, -3.0, 0,
         0.0, 0.0f, -4.0f, 0.0, 0.0, false);
    autotest_snap("promo_chase_castejon.png", 42.53131, 0.47676, 350.0, 315.0, -3.0, 1,
         0.0, 0.0f, -7.0f, 0.0, 0.0, false);
}
profiler_.finish();
if (win_.should_close()) return 1;
std::printf("[PROMO-QA] Captures complete for %s -> %s\n",
            cfg_.req_region.empty() ? "Aragon" : cfg_.req_region.c_str(), cfg_.autotest_dir.c_str());
return 0;
        }

        if (!cfg_.cloud_qa) {
        // 1. Aircraft Showcase & Northern Spain Visual Verification Shots!
        autotest_snap("shot_cockpit_3d_panel.png",    42.53131,  0.47676, 110.0, 160.0, -4.5, 0, 0.0,   0.0f, -11.0f, -14.0, -0.55, false);
        autotest_snap("shot_cockpit_aft.png",          42.53131,  0.47676, 110.0, 160.0,   0.0, 0, 0.0, 155.0f,    0.0f,   0.0,  0.00, false);
        autotest_snap("shot_cockpit_wing_view.png",   42.53131,  0.47676, 130.0, 160.0, -3.5, 0, 0.0,  62.0f,  -6.0f, -10.0, -0.30, false);
        autotest_snap("shot_aircraft_front34.png",    42.53131,  0.47676, 150.0, 160.0, -3.5, 1, 0.0, 144.0f,  -7.0f,  14.0,  0.65, false);
        autotest_snap("shot_aircraft_rear34.png",     42.53131,  0.47676, 140.0, 160.0, -4.0, 1, 0.0, -28.0f,  -8.0f, -16.0, -0.60, false);
        autotest_snap("shot_ES-0205.png",             42.53131,  0.47676,  95.0, 160.0, -5.5, 0);
        autotest_snap("shot_closeup_es0205.png",      42.52380,  0.48120,  22.0, 158.0, -9.0, 2);
        autotest_snap("shot_lidar_forest_close.png",  42.54388,  0.45465,  30.0, 315.0,  -6.0, 2);
        autotest_snap("shot_cockpit_final_26m.png",   42.52657,  0.47909,  40.0, 160.0, -6.0, 0);
        autotest_snap("shot_chase_c172s.png",         42.53131,  0.47676, 130.0, 160.0, -4.0, 1);
        autotest_snap("shot_water_mediano.png",       42.31200,  0.19400, 185.0,  18.0, -9.0, 2);
        autotest_snap("shot_clouds_pyrenees.png",     42.31200,  0.19400, 520.0,  82.0,  6.0, 2);
        autotest_snap("shot_clouds_pyrenees_t45.png", 42.31200,  0.19400, 520.0,  82.0,  6.0, 2, 45.0);
        autotest_snap("shot_city_zaragoza.png",       41.65250, -0.88150, 165.0,  26.0, -16.0, 2);
        autotest_snap("shot_closeup_zaragoza_55m.png",41.65380, -0.88060,  58.0,  22.0, -14.0, 2);
        autotest_snap("shot_city_huesca.png",         42.13550, -0.41100, 165.0,  20.0, -15.0, 2);
        autotest_snap("shot_closeup_village.png",     42.51120,  0.48920,  75.0,  18.0, -16.0, 2);
        autotest_snap("shot_LECI.png",                42.56920, -0.74299, 114.0,  90.0, -5.5, 0);
        reg_atmo_.set_regime(WindRegime::KATABATIC_DAWN);
        autotest_snap("shot_fog_scattering.png",      42.53600,  0.46800, 210.0, 118.0, -3.0, 2);
        reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);

        // 1b. Pre-Baked 10-Time-of-Day Showcase (Dawn TOD0 -> Noon TOD5 -> Sunset TOD9!)
        tod_slot_ = 0;
        autotest_snap("shot_tod0_dawn.png",           42.51800,  0.48600, 180.0,  22.0, -10.0, 2);
        tod_slot_ = 5;
        autotest_snap("shot_tod5_noon.png",           41.65250, -0.88150, 165.0,  26.0, -16.0, 2);
        tod_slot_ = 9;
        autotest_snap("shot_tod9_sunset.png",         42.53600,  0.46800, 220.0, 265.0,  -4.0, 2);

        // 1c. SHARP Pre-Baked Ray-Traced Night Local Lights (Cities, Small Towns & Rural Roads!)
        tod_slot_ = 10;
        autotest_snap("shot_night_zaragoza.png",      41.65250, -0.88150, 165.0,  26.0, -18.0, 2);
        autotest_snap("shot_night_village_road.png",  42.51120,  0.48920,  85.0,  18.0, -18.0, 2);

        }

        // 1d. Flying THROUGH Volumetric Clouds & Weather Advancement Sequence (Approach -> Inside -> Breakout -> Rain Front!)
        tod_slot_ = 2;
        wx_advance_ = 0.28f;
        autotest_snap("shot_clouds_mediano.png",     42.31200,  0.19400,  470.0,  48.0,  +11.0, 2, 0.0, 0, 0, 0, 0, false);
        wx_advance_ = 0.37f;
        autotest_snap("shot_cloud_crest.png",       42.34000,  0.22000, 1810.0,  92.0,  -3.0, 2, 8.0, 0, 0, 0, 0, false);
        wx_advance_ = 0.48f;
        autotest_snap("shot_cloud_1_approach.png",    42.34000,  0.22000,  440.0,  32.0,  +7.0, 0);
        wx_advance_ = 0.72f;
        autotest_snap("shot_cloud_2_inside.png",      42.34800,  0.22600, 1820.0,  32.0,  +2.0, 0, 25.0);
        wx_advance_ = 0.62f;
        autotest_snap("shot_cloud_3_breakout.png",    42.36000,  0.23500, 3250.0,  32.0,  -7.0, 1, 50.0);
        wx_advance_ = 0.94f;
        reg_atmo_.set_regime(WindRegime::CONVECTIVE_STORM);
        autotest_snap("shot_cloud_4_overcast_rain.png",42.53131, 0.47676,  140.0, 160.0,  -4.0, 0, 75.0);
        autotest_snap("shot_rain_mediano.png",      42.31200,  0.19400,  245.0,  48.0,  -4.0, 2, 0.0, 0, 0, 0, 0, false);
        reg_atmo_.set_regime(WindRegime::PYRENEAN_THERMAL);
        wx_advance_ = 0.28f;
        tod_slot_ = 2;

        if (cfg_.cloud_qa) {
std::printf("[CLOUD-QA] COMPLETE.\n");
return 0;
        }
        // 1e. Distance-tiered IGN PNOA online close-area ortho streaming (Z20@200m .. Z14@20km).
        pack_.set_online_provider(OnlineOrthoProvider::PNOA);
        pack_.prefetch_online_box(42.52380, 0.48120, 200.0, 20);
        pack_.prefetch_online_box(42.52380, 0.48120, 500.0, 19);
        streamer_.invalidate_close_pages();
        autotest_snap("shot_online_pnoa_z20.png", 42.52380, 0.48120, 22.0, 158.0, -9.0, 2);
        pack_.set_online_provider(cfg_.init_online);
        streamer_.invalidate_close_pages();
        }

        // 2. Live Flight & HIGH-SPEED 350 KT Async Streaming p95 Benchmarks!
        auto bench = [&](const char *tag, double lat, double lon, double agl, double hdg, double pitch, bool fast_350kt) {
transition_world(lat, lon);
for (int q : {2, 1, 0}) {
    if (cfg_.graphics_profile_override >= 0 && cfg_.graphics_profile_override != q) continue;
    quality_ = q;
    GraphicsSettings bench_settings = ac_hud_.graphics_settings();
    apply_graphics_profile(bench_settings, q);
    ac_hud_.set_graphics_settings(bench_settings);
    reg_atmo_.update_refinement_center(lat, lon);
    profiler_.set_scene(std::string(tag) + " warmup");
    FlightSimState &s = ac_hud_.state();
    s.view_mode = 0;
    s.paused = false;
    s.slew_fast = fast_350kt;
    double gnd = pack_.sample_elevation(lat, lon);
    ac_hud_.reset_flight(lat, lon, gnd + agl, hdg, 100.0, false);
    s.pitch_deg = pitch;
    sky_clouds_.reset_temporal_history();
    for (int w = 0; w < 10; w++) {
        win_.poll_events();
        capture_frame(1.0 / 60.0, cfg_.debug_overlays, 128);
        streamer_.flush_pending_sync(20, 0.20);
    }
    for (int w = 0; w < 6; w++) {
        win_.poll_events();
        step_flight(1.0 / 60.0);
        capture_frame(1.0 / 60.0, cfg_.debug_overlays, 128);
    }
    streamer_.flush_pending_sync(20, 0.20);
    profiler_.set_scene(tag);
    constexpr int N = 120;
    std::vector<double> ms;
    ms.reserve(N);
    double max_up_ms = 0.0;
    int up_cnt = 0;
    double t_start = PlatformWindow::now_sec();
    double prev = t_start;
    for (int f = 0; f < N; f++) {
        win_.poll_events();
        step_flight(1.0 / 60.0);
        capture_frame(1.0 / 60.0, cfg_.debug_overlays);
        double now = PlatformWindow::now_sec();
        ms.push_back((now - prev) * 1000.0);
        prev = now;
        StreamStats ss = streamer_.stats();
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
        profiler_.finish();
        std::printf("[AUTOTEST] COMPLETE.\n");
        return 0;
}

} // namespace nsim
