# Changelog

## 0.3.5 (2026-11-30)

- The regional model uses the selected season, solar phase, wind, terrain elevation and slope to resolve windward uplift and lee drying. Open-Meteo supplies boundary conditions when live input is available.
- The World map displays the same cloud columns and surface precipitation that drive flight weather. Select a completed Outlook card to view the regional forecast at +1, +3 or +5 simulation minutes. The map shows the input source and season and leaves uncovered areas unshaded.
- Flight clouds interpolate between successive regional and local model fields. Routine location checks preserve cloud systems, and live cloud bases use a consistent altitude above mean sea level in flight physics and rendering.
- Season selection persists in Settings. Time presets jump to the selected solar phase during a session, and selecting Auto restores the advancing UTC solar cycle.
- **Weather simulation level:** the Settings slider now has five levels: regional only, local 192², local 384², dense 512×384 regional, and very dense 576×432 regional.
- **Time advancement:** presets jump to a time and the 5-hour day/night cycle keeps running in interactive play; QA/capture paths keep fixed, repeatable sun angles.
- **Clouds:** continuous IMC fill out to ~900 m, softer near extinction and higher dense-core opacity, detail erosion suppressed inside cloud cores, smoother temporal accumulation and opacity asymptotes, and wider bilateral upscale. Weather-parameter filtering no longer snaps after a hitch.
- **Autopilot:** smaller VS/ALT/HDG button steps with a softkey debounce, slower bank/VSI/pitch/surface rate limits, a pitch-target rate limiter, and hysteretic slow trim.
- **Online ortho:** PNOA imagery is requested out to 90 km with a coarse far tier, protected queue priority, and a shorter far-page rebuild retry.
- **Brakes:** explicit parking brake SET (`Shift+X` or 3D handle) / OFF (`X`), and a separate service brake (`B` hold or yoke trigger). Toe axes remain differential.
- **Cockpit rain:** side and rear panes now run their own 128×80 fluid PDE using the same model as the 256×160 windshield, with crosswind/gravity flow, no wipe holes, and the same bead/rivulet gating. The windshield's detail and wiper/defroster behaviour are preserved.
- **Post-process framebuffer fix:** post color and history attachments always share the same dimensions when the adaptive budget changes scene resolution, removing the top/right artefacts seen in some quality tiers.
- **Saitek/Logitech panel support:** new `saitek_panels.*` detects Pro Flight Switch, Multi and Radio panels over HID (SetupAPI/hid.dll on Windows, hidraw on Linux) and decodes their switch, button, mode and encoder reports. Verified against a physically connected Pro Flight Multi Panel (VID `06a3`, PID `0d06`, 4-byte input report with a constant trailing ID byte, 13-byte feature report) and Pro Flight Yoke (PID `0bac`).
- The Multi Panel display feature report is refreshed every 0.5 s. Windows uses overlapped HID input so an idle panel cannot block rendering.
- **Multi Panel display fix:** the 13-byte display feature report now starts with a zero report ID and writes the documented offsets. The readout follows the mode dial like the physical panel: ALT/V/S bugs with a signed V/S on the lower line, IAS target, heading bug or OBS on the upper line, plus the AP annunciator LEDs.
- **Yoke A1/A2 zoom and flap polarity:** the Saitek/Logitech yoke's A1/A2 triggers (raw buttons 8/9) now zoom the cockpit FOV like mouse-wheel notches, and the Pro Flight flap rocker is decoded with the correct polarity on both the yoke and the Multi Panel lever.
- **Multi Panel mapping:** the mode dial's ALT, VS, IAS, HDG and CRS positions drive the altitude bug, vertical-speed bug, IAS autothrottle target, heading bug and VOR OBS respectively. AP/HDG/NAV/ALT/VS/APR/REV buttons and the flaps/trim levers are mapped, and the panel shows live ALT, VSI and AP annunciators on its 13-byte display feature report. Switch panel toggles drive the aircraft electrical, fuel, de-ice, lighting, magneto/starter and systems; Multi panel buttons drive the autopilot and flaps/trim; Radio panel knobs tune COM/NAV actives and standbys. Decoders are covered by the runtime self-test. Dedicated instrument/backlit panels are detected but not yet driven.
- **Haze coupled to weather:** atmospheric extinction now derives from the published visibility, cloud cover, precipitation and the local solver's humidity/cloud/precipitation sample, instead of a fixed floor. Clear VFR is genuinely clear; fog thickens only when the weather model says it should.
- **Debug keys removed:** the runtime `N` season, `M`/`I` weather preview and `F6` weather-level debug shortcuts are gone; season and weather are configured from Settings.
- **Four quality presets with native-resolution cockpit instruments.** F1 targets low GPU load, F2 adapts toward 60 FPS, and F3 and F4 offer uncapped High and supersampled Ultra settings.
- **Adaptive Balanced:** the frame budget now reacts to both frame time and CPU package temperature, starting to shed cloud steps, terrain LOD, city distance, vegetation and internal resolution before 90 °C, with a hard clamp at 90 °C, and restores quality when headroom returns.
- **Cloud flicker fixed:** adaptive resolution steps no longer reallocate cloud targets, and the post-TAA history is now blitted into the resized buffers instead of being discarded. The raymarch step count is held constant so pressure changes cannot rewrite the integration and jitter pattern. Cloud buffers are sized from output resolution and their own quality tier, so the field evolves continuously while the thermal budget steps scene resolution.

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
- C172 model attribution is documented; the region builder uses OurAirports and OpenStreetMap airport data and does not import ENAIRE AIP records. Open-Meteo remains an optional service with separate terms and can be disabled at launch. Baseline region packs are not in the source checkout. See the [GitHub publication status](docs/OPEN_SOURCE_RELEASE.md).
