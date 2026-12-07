# sim_engine/src/ Guidelines

`sim_engine/src/` implements the simulator executable, frame loop, streaming, rendering, weather solver, audio, UI, and persistence.

## Subsystem Map

- **Entry & loop:** `main.cpp` (thin entry point), `app_cli.*` (`AppConfig` & CLI parsing), `sim_app.*` (`SimApp` subsystem lifecycle, world transitions, interactive loop), `qa_modes.cpp` (`--selftest`, `--quick-profile`, `--autotest`, `--topdown`, `--airport-qa`, `--region-test`, `--replay`, `--weather-map-timelapse`), `promo_capture.cpp` (`--promo-clip` scripted 60 fps captures), `math3d.hpp`.
- **Ownership & saves:** `aircraft_session.*` (boarding, walkaround, landing/parking base rules), `fleet_profile.*` (atomic saves, v1–v4 readers, unreadable save preservation), `aircraft_condition.hpp`, `aircraft_package.*` (format-1/2 aircraft manifest loader with `rotax_912_uls_v1` and `min_sim_version` gating).
- **Timing & version:** `simulation_clock.hpp` (120 Hz fixed-step accumulator, 50 ms max wall-time clamp), `simulation_date_time.hpp` (`09:00 UTC 15 July 2026` start), `opensky_version.hpp` (`OPENSKY_VERSION_STRING` single source of truth), `update_checker.*`.
- **Terrain & packs:** `pack_reader.*` (`.nspack` reader, `WorldFrame` immutable snapshots, companion sidecar discovery), `async_streamer.*` (prioritized L7–L9 PNOA + terrain worker staging), `cdlod_terrain.*` (CDLOD mesh & material bindings).
- **World scenery & traffic:** `regional_scenery.hpp` (region/settlement style selectors), `world_objects.*` (baked `.nscity` / `.nsshd` / `.nsscn` streaming, landmarks, roads), `airfield_vegetation.*` (vegetation placement & rendering), `living_traffic.*`.
- **Weather & clouds:** `regional_atmosphere.*` (self-contained Iberian R0/R1 8-level solver, `WeatherPublication`), `weather_dynamics.*`, `weather_snapshot.hpp`, `volumetric_clouds.*` (sky, volumetric clouds, reflections, post-tonemap).
- **Cockpit, UI & audio:** `aircraft_hud.*` (lifecycle, state, 2D HUD), `aircraft_flight_control.cpp` (flight assist, autopilot, yoke/Saitek polling, physics stepping, breakup/collisions), `aircraft_avionics.cpp` (GNS 430 / Davtron / steam-gauge textures), `aircraft_rain_fx.cpp` (windshield fluid sim, wipers, precip streaks), `aircraft_renderer.cpp` (3D GLB drawing, damage rig, shadows, parked aircraft), `cockpit_interaction.cpp` (3D clickable hotspots), `game_frontend.*` (World map, `.relief.png`, route planner, weather outlook, settings), `frontend_font_metrics.hpp`, `audio_engine.*`.
- **Platform, settings & QA:** `platform_window.*`, `platform_io.*`, `gl_loader.*`, `app_paths.hpp`, `graphics_settings.hpp` (`F1–F3` presets: Balanced adaptive / High / Ultra & per-subsystem quality), `flight_frame_budget.hpp` (adaptive Balanced budget & thermal clamp), `flight_profiler.*`, `flight_replay.*`, `debug_overlays.cpp`, `runtime_checks.*`.

## Strict Invariants

1. **Single source of version truth:** `opensky_version.hpp` MUST keep `OPENSKY_VERSION_STRING` as strict `"X.Y.Z"` (no `-rc` or `-pre` suffix) so root `CMakeLists.txt` parses it cleanly.
2. **Clock & physics isolation:** Never advance simulation time or JSBSim from render callbacks. `SimulationClock` clamps per-frame wall delta to 50 ms and releases whole 120 Hz steps.
3. **Immutable world frames & generation tokens:** Terrain and weather workers must operate on immutable `PackReader::WorldFrame` snapshots and stamp results with generation tokens; `main.cpp` must reject stale results across region transitions.
4. **Atomic & backward-compatible persistence:** `fleet_profile.*` must validate before writing atomically via temp file + replace, retain v1–v4 readers, and never overwrite unreadable saves. Only `AircraftSession` may update the saved base after a clear-of-runway park succeeds.
5. **iGPU Balanced (`F1`) vs dGPU High/Ultra (`F2`/`F3`) tiering:**
   - `F1` (Balanced) must sustain >= 60 FPS and controlled temperatures on AMD Radeon Renoir: keep `FlightFrameBudget` responsive (`36–100%` adaptive scale), avoid full-res depth copies and SSAO on `F1`, and avoid real-time shadow maps on dense foliage.
   - `F2`/`F3` (`graphics_settings.hpp`: `world_detail`, `vegetation_detail`, `terrain_detail`, `weather_detail`, `aircraft_detail`) should unlock genuine higher-tier 3D assets, species vegetation meshes, richer architectural/road detail, and higher-grade FX without regressing `F1` frame times or draw budgets.
6. **Regional scenery scoping & license separation:** `regional_scenery.hpp` and `world_objects.*` must scope settlement styles tightly by actual terrain/settlement coordinates so one style never bleeds across an entire pack. Keep independently licensed supplements (e.g., CC BY 4.0 ICGC RTT `_rtt_cities.nscity` / `_rtt_footprints.nsscn`) cleanly separated from ODbL OSM files, and keep readers compatible with earlier pack versions.
7. **Non-blocking audio & I/O:** Audio callbacks must never touch OpenGL or JSBSim; HID/HTTP checks must never stall the render thread.
8. **Build-list parity:** Every `.cpp` added or removed in `sim_engine/src/` MUST be kept in exact sync between `sim_engine/Makefile` and root `CMakeLists.txt`.
