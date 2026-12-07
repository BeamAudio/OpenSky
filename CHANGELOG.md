# Changelog

## 0.3.7 (2026-12-04)

[Release notes and promo video](docs/RELEASE_0.3.7.md) · [opensky-promo-release-0.3.7.mp4](docs/videos/releases/0.3.7/opensky-promo-release-0.3.7.mp4)

- **Format-2 Aircraft Packages & Native Rotax 912 ULS Systems**: Added format-2 `aircraft.ini` support (`rotax_912_uls_v1`, configurable gear/parking geometry, independent ignition circuits, starter, choke, automatic pressure-compensated mixture, 14 V / 18 A generator, coolant thermals, and geared engine/prop RPM) plus isolated per-addon saves under `aircraft-profiles/pack-<id>/` (`--list-aircraft`, `--aircraft <id>`).
- **Pre-Baked Ultra Water Wave & Rain States**: Added original offline FFT wave-state and raindrop-impact atlas (`game/assets/pbr/water_wave_states.png` via `tools/bake_water_states.py`) with weather-coupled directional sea-state interpolation and upwind terrain wind-sheltering in `cdlod_terrain.frag`.
- **Data-Driven Regional Scenery & Atlas Support**: Added generic `<region_id>_style.json` parsing (`zones`, `vegetation_zones`, 3D `landmarks` + footprint exclusions), pack-bundled `<region_id>_atlas_{albedo,normal,orm}` loading, and cross-region overlapping city-chunk owner deduplication (`world_objects.cpp`).
- **Smoother Streaming & Vegetation Residency**: Added pause-safe transition timing, imagery-only refinement crossfades (`Z<=15` → `Z>=16`), smooth distance-decay vegetation capping, and batch residency fades.
- **F1 Balanced Renoir verification**: `pyrenees` 96.3 FPS (p95 18.88 ms), `zaragoza` 100.3 FPS (p95 21.15 ms), `mediano` 110.8 FPS (p95 17.11 ms), `stress_350kt` 111.5 FPS (p95 17.90 ms) — all ≥ 60 FPS with zero frames > 33.3 ms.

## 0.3.6 (2026-12-03)

[Release notes and promo video](docs/RELEASE_0.3.6.md) · [opensky-promo-release-0.3.6.mp4](docs/videos/releases/0.3.6/opensky-promo-release-0.3.6.mp4)

- **F3 Ultra Visual FX & Real-Time Sun Shadows**: 2048×2048 directional sun shadow map (`shadow_depth.frag`) casting 4-tap PCF shadows from buildings, landmarks, and the C172S exterior; live exterior SSR + dual-lobe clearcoat + chrome spinner + glossy cabin glazing + analytical high-wing/tail self-shadowing + panel/rivet normals (`aircraft.frag`); 512×256 terrain/water-aware IBL probe (`env_reflect.frag`); 3-octave wind-advected water ripples + rain ground wetness/puddles + lightning; 4-step city POM; F3 post-FX contact AO, sky-tinted cloud shadow umbra, crepuscular god rays, and highlight bloom.
- **100% Volumetric 3-Ring LiDAR-First Vegetation**: Pure volumetric raymarched canopies near & far (`near_cut = 0` on all tiers), early-rejecting on `sample_canopy_height`, full-segment road/landmark/building/water exclusions, serrated PNOA-anchored far crowns, and a 5-step sun-only vertex DEM ray (`< 900 m` F3).
- **Smooth Zero-Chop Streaming**: Priority-ordered PBO uploads, monotonic `first_drawn_time_sec` arrival fade, frame-paced Balanced uploads, triple-buffered `cdlod_terrain` instance SSBOs, and ring/double-buffered `WorldObjects` buffers (`car_ssbo_[3]`, `distant_city_cmd_[3]`, `road_vbo_[2]`, `lamp_ssbo_[2]`).
- **Catalan Scenery 1.0**: Regional packs (Coast + Pyrenees + Poblenou RTT supplement) with 42k+ refined buildings, photo-scanned PBR atlas, continuous mitered roads with talus verges, 6 hero landmarks, and habitat-accurate volumetric species distribution.
- **Unified graphics presets**: Balanced `F1` (adaptive 36–100%, ≥ 60 FPS baseline on Renoir iGPU), High `F2` (dGPU), Ultra `F3` (dGPU).
- **Fixed** `RegionalAtmosphere::stop_weather_worker()` CV deadlock on shutdown.
- **F1 Balanced Renoir verification**: `pyrenees` 69.0 FPS (p95 20.03 ms), `zaragoza` 68.1 FPS (p95 20.18 ms), `mediano` 72.1 FPS (p95 21.19 ms), `stress_350kt` 67.3 FPS (p95 22.47 ms) — all ≥ 60 FPS.

## 0.3.5 (2026-11-30)

[Release notes and videos](docs/RELEASE_0.3.5.md)

- The weather digital twin is now fully self-contained. There is no runtime network access, no Open-Meteo and no external weather inference. The regional model derives season, solar phase, wind, elevation and slope from a fixed start date and the advancing clock to resolve windward uplift and lee drying. `WeatherSource` is `Default`, `Dynamic` or `Manual` (QA/replay only).
- Dynamic weather blends offline Atlantic westerlies, warmer and drier North African southerlies, and humid Mediterranean easterlies. Seasonal wind, temperature, and moisture contrasts enter the regional grid and evolve through terrain and surface exchange. The solver produces precipitation from transported moisture and condensation.
- The World map displays the same cloud columns and surface precipitation that drive flight weather. Select a completed Outlook card to view the regional forecast at +1, +3 or +5 simulation minutes. The map shows the input source and leaves uncovered areas unshaded.
- Dynamic daytime uplift now follows the local temperature profile and scales with the fraction of a regional grid cell occupied by a thermal. This corrects the rain that previously spread over almost all Iberian land as the background air cooled.
- Flight clouds interpolate between successive regional and local model fields. Routine location checks preserve cloud systems, and cloud bases use a consistent altitude above mean sea level in flight physics and rendering.
- **One Iberian model:** the World map, flight and outlook share one `WeatherPublication`. Bundled elevation and coastline data supply the full peninsula-wide regional grid with any installed scenery set.
- **Eight atmospheric levels:** logarithmic spacing concentrates resolution near the ground. Pressure, wind, vertical moisture exchange and rain fallout use the new spacing. The legacy `.nswx` format, reader and baker have been removed.
- **Terrain-adaptive mesh:** R0 resolution follows the bundled relief. Installed packs supply detailed terrain for the aircraft-local R1 tile. Volumetric clouds and local winds gain detail around the aircraft. Cloud quality controls visual buffers.
- **Time** starts at 09:00 UTC on 15 July 2026. Weather, daylight and the World and cockpit clocks use the same gameplay time. `Esc` pauses it and `P` cycles 1×, 2×, 4× and 8×. Manual weather and date-related presets are available in QA and replay.
- **Clouds:** continuous IMC fill out to ~900 m, softer near extinction and higher dense-core opacity, detail erosion suppressed inside cloud cores, smoother temporal accumulation and opacity asymptotes, and wider bilateral upscale. Weather-parameter filtering no longer snaps after a hitch.
- **Autopilot:** smaller VS/ALT/HDG button steps with a softkey debounce, slower bank/VSI/pitch/surface rate limits, a pitch-target rate limiter, and hysteretic slow trim.
- **Online ortho:** PNOA imagery is requested out to 90 km with a coarse far tier, protected queue priority, and a shorter far-page rebuild retry.
- **Brakes:** explicit parking brake SET (`Shift+X` or 3D handle) / OFF (`X`), and a separate service brake (`B` hold or yoke trigger). Toe axes remain differential.
- **Cockpit rain:** Settings → Windshield FX quality offers Standard (256×160), High (384×240) and Ultra (512×320). The side glass uses the same resolution and the rear window uses half per axis. The effect uses pane-specific airflow and gravity, with wipers and a defroster on the windshield.
- **Post-process framebuffer fix:** post color and history attachments always share the same dimensions when the adaptive budget changes scene resolution, removing the top/right artefacts seen in some quality tiers.
- **Saitek/Logitech panel support:** new `saitek_panels.*` detects Pro Flight Switch, Multi and Radio panels over HID (SetupAPI/hid.dll on Windows, hidraw on Linux) and decodes their switch, button, mode and encoder reports. Verified against a physically connected Pro Flight Multi Panel (VID `06a3`, PID `0d06`, 4-byte input report with a constant trailing ID byte, 13-byte feature report) and Pro Flight Yoke (PID `0bac`).
- The Multi Panel display feature report is refreshed every 0.5 s. Windows uses overlapped HID input so an idle panel cannot block rendering.
- **Multi Panel display fix:** the 13-byte display feature report now starts with a zero report ID and writes the documented offsets. The readout follows the mode dial like the physical panel: ALT/V/S bugs with a signed V/S on the lower line, IAS target, heading bug or OBS on the upper line, plus the AP annunciator LEDs.
- **Yoke A1/A2 zoom and flap polarity:** the Saitek/Logitech yoke's A1/A2 triggers (raw buttons 8/9) now zoom the cockpit FOV like mouse-wheel notches, and the Pro Flight flap rocker is decoded with the correct polarity on both the yoke and the Multi Panel lever.
- **Multi Panel mapping:** the mode dial's ALT, VS, IAS, HDG and CRS positions drive the altitude bug, vertical-speed bug, IAS autothrottle target, heading bug and VOR OBS respectively. AP/HDG/NAV/ALT/VS/APR/REV buttons and the flaps/trim levers are mapped, and the panel shows live ALT, VSI and AP annunciators on its 13-byte display feature report. Switch panel toggles drive the aircraft electrical, fuel, de-ice, lighting, magneto/starter and systems; Multi panel buttons drive the autopilot and flaps/trim; Radio panel knobs tune COM/NAV actives and standbys. Decoders are covered by the runtime self-test. Dedicated instrument/backlit panels are detected but not yet driven.
- **Haze coupled to weather:** atmospheric extinction now derives from the published visibility, cloud cover, precipitation and the local solver's humidity/cloud/precipitation sample, instead of a fixed floor. Clear VFR is genuinely clear; fog thickens only when the weather model says it should.
- **Debug keys removed:** the runtime `N` season, `M`/`I` weather preview and `F6` weather-level shortcuts are gone. QA and replay modes retain scripted weather controls.
- **Four quality presets with native-resolution cockpit instruments.** F1 targets low GPU load, F2 adapts toward 60 FPS, and F3 and F4 offer uncapped High and supersampled Ultra settings.
- **Adaptive Balanced:** the frame budget now reacts to both frame time and CPU package temperature, starting to shed cloud steps, terrain LOD, city distance, vegetation and internal resolution before 90 °C, with a hard clamp at 90 °C, and restores quality when headroom returns.
- **Cloud flicker fixed:** adaptive resolution steps no longer reallocate cloud targets, and the post-TAA history is now blitted into the resized buffers instead of being discarded. The raymarch step count is held constant so pressure changes cannot rewrite the integration and jitter pattern. Cloud buffers are sized from output resolution and their own quality tier, so the field evolves continuously while the thermal budget steps scene resolution.


### Bugfixes

This patch includes the earlier region weather handoff and rain-map fixes, Saitek COM/NAV radio corrections, and the pending changes to parking altitude, cockpit reset, replay writes and weather source labels. Existing fleet saves from v1 through v4 still load.

1. Parking updates the saved base and logbook only after the save succeeds. A failed write leaves the flight active so the player can retry.
2. Long landmark names and passports with more than 128 entries survive a save and restart.
3. A save that fails validation leaves the previous fleet file intact.
4. Time parked with the master switch on drains the battery across restarts. Boarding still begins cold and dark.
5. Parked wind exposure preserves existing damage once the wind-damage limit is reached.
6. The parking brake stays set until released, and releasing it leaves held service-brake input active.
7. The Saitek Multi Panel encoder changes targets without selecting autopilot modes or enabling autothrottle. ALT and VS hold are mutually exclusive, and the course knob wraps through north.
8. A non-finite frame delta leaves the fixed-step simulation clock usable.
9. Text replays retain route point labels containing spaces.
10. Replays recover the exact fixed-step interval from both new and older traces.
11. Truncated or malformed text traces are rejected before playback.
12. Headless replay uses the weather regime stored in the trace and retains its manual input source during initialization. Scripted checks use the factory aircraft by default.
13. Route videos reject invalid timestamps and incomplete recordings. Concurrent writes use separate temporary files.
14. External weather feeds were removed: there is no network client, no Open-Meteo parsing and no live boundary expiry path. The clock-driven dynamic climate is the only gameplay input.
15. Manual weather is confined to QA/replay; normal sessions cannot select it and no player setting can change season, time of day or grid resolution.
16. The fixed start season resumes unchanged across restarts; no host-clock or provider inference remains.
17. Airport, route and walkaround briefings sample the published model. History cards retain each entry's input source, and headless runs publish local refinement maps.
18. Route wind summaries average east and north components across the covered waypoints.
19. Flight outside the active weather grid retains the regional boundary wind. Briefings continue to show the coverage limit.
20. Sea-level QNH uses the same interpolated layer height as the weather sample, including at and above the top layer.
21. Both side windows use the windshield’s water film, droplet and refraction model at the same resolution. Each side pane uses its full glass UVs and projects refraction through its own viewing angle. Water flows aft in flight and drains downward at low airspeed.
22. The World map displays published weather while gameplay time is paused. Cloud & Rain zooms to the model coverage, displays clouds and surface rain throughout the solved grid, and matches the airport briefing.
23. One continuous weather field covers all installed regions from the World map. Crossing a scenery region or changing the terrain origin preserves the existing weather field and outlook.
24. Regional clouds and rain evolve from transported moisture and condensation. Terrain still affects wind and uplift. The model smooths the elevation data into the gaps between packs to reduce artificial precipitation bands.
25. Warm-rain fallout and evaporation share an integrated first-order rate that preserves column water and keeps surface rain non-negative. Gameplay uses 0.25 s solver steps. The accelerated seven-day QA export uses 30 s solver steps and publishes 141 fields at 900 s intervals. Headless captures can retain the standard solver step with `--exact`.
26. Wind and moisture now vary across Iberia as seeded Atlantic fronts and the subtropical ridge evolve. The simulation also keeps the seasonal forcing continuous between calendar months.
27. Saitek HID reads retain stable buffers on Windows, and the first switch report applies the hardware's physical positions.

## 0.3.4 (2026-11-28)

- Added mouse-wheel cockpit zoom: scroll in the cockpit to inspect instruments at a narrower FOV or widen the view again, without changing the saved **Cockpit FOV** setting. `R` and view changes restore the configured FOV.
- Added attitude autotrim: releasing the mouse yoke airborne now captures the current bank and pitch as a hands-off hold target instead of instantly rolling level. `Z` toggles it, and while autotrim is engaged `Up`/`Down` trim pitch and `A`/`D` trim bank. The yoke rockers and 3D trim wheel still move the elevator trim tab directly.
- Smoothed autopilot responses: heading/NAV bank targets, vertical-speed requests, and roll/pitch/yaw surface commands are now rate-limited so mode or bug changes ease in instead of snapping the aircraft.
- Updated the in-game Controls page and flight-assist runtime checks for the new zoom, trim and autopilot smoothing behavior.
- Added an automatic, once-per-day GitHub Releases check in interactive runs. When a newer tag is published, the World screen shows its version and a short note with **Open release page** and **Dismiss** buttons; a compact notice also appears in flight. Nothing is downloaded or installed automatically, and the check runs on a background thread without blocking startup.

## 0.3.3 (2026-11-28)

- Tripled the default terrain mesh distance (`terrain_lod_percent` `100%` → `300%` for Balanced/High, `75%` → `225%` for Laptop, `225%` → `450%` for Max) and widened the Settings range to `50–450%`, so new terrain is built well before the aircraft reaches it.
- Fixed terrain and PNOA ortho imagery lagging behind the aircraft during long flights: the online tile download queue is now ranked by the nearer of the aircraft and a point ~25 s ahead along its velocity (capped at 4 km), the CDLOD velocity lookahead grows to `4 s + 0.11 s per m/s` (up to 24 s), online page refinement runs every 0.12 s and requeues 12 pages per pass, and the terrain upload budget scales up when many pages are queued and frame time has headroom.
- Doubled the resident terrain page cache (`512` → `1024` pages) so the larger LOD radius does not evict visible pages.
- Added Windows regional scenery add-on `.zip` packaging (`tools/package_windows.py --addons ...`) and published `catalonia-coast` / `catalonia-pyrenees` Windows archives.
- Note: an existing `%APPDATA%\opensky-vfr\graphics.ini` keeps its saved `terrain_lod_percent`; pick a quality preset (`F1`–`F4`) or set **Settings → Terrain mesh distance** to `300%` to adopt the new default.

## 0.3.2 (2026-11-27)

- Fixed wind seams between regional weather fields and preserved solved wind when the aircraft crosses into a new terrain frame. The World map now has separate Wind and Cloud & Rain overlays, and cloud initialization no longer adds artificial bands.
- Expanded `weather_detail` to 7 gradual volumetric cloud quality tiers (`Very Low` through `Ultra (Max Clouds)`, plus `Follow preset`) with `cloud_res_percent` scaling across 1080p–4K displays.
- Rebuilt volumetric cloud shading in `clouds_qres.frag` around a unified 3D Perlin-Worley/Worley density field coupled directly to the solved mesoscale weather field (`0.56*L1 + 0.44*L2` mid-cloud steering wind with 60 Hz continuous field-advection interpolation, downwind vertical shear, dynamic `2/3/4`-tap directional sun light marching driven by Settings & `FlightFrameBudget`, opaque zero-visibility IMC interiors, and smooth mountain-crest depth fusion in `post_tonemap.frag`).
- Added a real-time 2D `256x160` `GL_RGBA16F` shallow-water windshield fluid simulation (`windshield_rain_sim.frag`) driven by 3D body-frame airspeed, ambient crosswind/headwind, gravity projection, and clockwise propeller slipstream wash, plus articulated 3D conformal pantograph windshield wipers (`KEY_J` / panel switch) and metric object-space rain/fluid parity across lateral and rear cockpit windows.
- Updated `FlightFrameBudget` adaptive pixel scaling floor (`44%` / `36%` thermal) for Ryzen/Renoir 60 FPS consistency while preserving native output resolution for cockpit instruments.
- Added 5 `1080×1920` vertical @ 60 FPS engine showcase promo clips (`engine_load_balancing`, `engine_tile_loading`, `engine_weather_cloud_terrain`, `engine_aircraft_systems`, `engine_aircraft_physics`).
- Fixed acoustic CFL instability, Davies nested boundary coupling, and debug pathline visualization in local weather refinement (`192×192` / `384×384`), added dividing-streamline orographic terrain flow deflection, and updated the 9:16 vertical weather promo videos.
- Replaced World map wind arrows with an animated, zoom-adaptive GPU streamline flowmap across all installed `.nswx` regions.
- Replaced scrolling raindrop LUTs on cockpit glass with procedural optical convex-lens water beads and meandering stick-slip rivulets.
- Added live VSync and FPS limiter controls in **Settings** (`graphics.ini`).
- Added plug-and-play Linux `evdev` USB flight yoke, rudder pedal (with differential toe brakes), and throttle/mixture quadrant support with Direct/Assisted mode, deadzone, S-curve, axis invert, and Center calibration in **Settings** and **Controls**.
- Added folder-based aircraft packages with a manifest, package-local JSBSim data, exterior/cockpit GLB assets, configurable two-tank capacities, oil capacity, flap travel, electrical bus, and GLTF node mappings.
- Added aircraft discovery with `--list-aircraft`, selection with `--aircraft <id>`, and fleet profile v4 persistence while retaining v1-v3 readers.
- Generalized the shared light-piston systems class while preserving the factory C172S profile and saves.
- Updated the start menu, aircraft card, and Credits page for package-based aircraft and open-source attribution.
- Prepared Debian/Ubuntu desktop and region packages for Aragón and both Catalonia regions, with an app-menu icon, portable CPU flags, and per-user mod/cache paths.
- Added modding and contribution guides and an open-source release checklist. Removed the obsolete delivery plan.

### Current limitations

- Aircraft format 1 supports one piston engine, two fuel tanks, and the shared light-piston systems profile. Multi-engine, turbine, aircraft-specific systems, and Lua behavior are not implemented.
- C172 model attribution is documented; the region builder uses OurAirports and OpenStreetMap airport data and does not import ENAIRE AIP records. Weather is solved in-game with no external service. Baseline region packs are not in the source checkout. See the [GitHub publication status](docs/OPEN_SOURCE_RELEASE.md).
