# OpenSky VFR

> **Free, open-source VFR free-roam flight sandbox (`0.3.7.1`) for Linux and Windows** — built with C++20, OpenGL 4.6, dynamically linked JSBSim `1.3.4` (`120 Hz`), a self-contained 8-level Iberian weather solver, and real-time CDLOD + IGN PNOA terrain streaming.

[![OpenSky](https://beamaudio.github.io/OpenSky/assets/images/ultra-picos-de-europa.webp)](https://beamaudio.github.io/OpenSky/assets/images/ultra-picos-de-europa.webp)

**[Website & Release Feed](https://beamaudio.github.io/OpenSky/)** · **[Releases](https://github.com/BeamAudio/OpenSky/releases)** · **[Architecture](docs/ARCHITECTURE.md)** · **[Systems](docs/SYSTEMS.md)** · **[Weather Model](docs/WEATHER.md)** · **[Modding Guide](docs/MODDING.md)** · **[Licenses](THIRD_PARTY_LICENSES.md)**

---

## Product Loop & Core Invariants

OpenSky models single-aircraft ownership across Northern Spain and the Pyrenees:

- **One aircraft, discovered world:** In core installs you start in your **OpenSky 172S** (`EC-VFR`, `single_piston_v1`) parked at **Castejón de Sos (`ES-0205`)**. There are no mission boards, economy loops, or paid tie-downs.
- **Informational World map:** Browsing airfields, relief terrain, live weather flowmaps, and route waypoints never teleports or slews your aircraft. Newly installed region packs expand where you can fly without altering your saved base or airframe condition.
- **Walkaround & care:** Walk around 6 exterior stations (`chocks`, `tie-downs`, `pitot cover`, fuel tanks/sumps, oil dipstick, airframe wear), manage mixture/magnetos/carb heat/circuit breakers, and repair wear at equipped airfields.
- **Temporary base parking:** Landing alone does not move your saved home stand. You must taxi clear of the runway, shut down, and complete a validated save (`fleet.ini` / `aircraft-profiles/pack-<id>/`). Leaving mid-flight keeps your previous stand; v1–v4 saves stay readable and unreadable saves are never overwritten.

---

## Release Architecture (`0.3.7.1` + Independent Add-ons)

Core simulator builds, aircraft packs, and optional regional scenery packs release on independent schedules so updating the simulator never overwrites add-ons:

| Channel | Current Version | Contents & Path |
|---|---|---|
| **Core Simulator** | **`0.3.7.1`** | `OpenSky` runtime (`sim_engine`), bundled **OpenSky 172S** (`game/aircraft/c172s/`), Iberian `R0` weather domain (`game/assets/weather/iberia_etopo60.png`), and the bundled **Aragón** baseline (`es_aragon_pyrenees`). |
| **Aircraft Add-on** | **`P2002 Sierra 0.2.0-beta`** | Low-wing two-seat cruiser (`format = 2`, `rotax_912_uls_v1`, `min_sim_version = 0.3.7`, fixed-pitch prop, 14 V bus, bubble-canopy optical rain glass with no wiper, cobalt/copper PBR livery, and centered `AvionicsStack` moving-map GPS, COM/NAV, KAP-140 2-axis AP & XPDR). Installs to `~/.config/opensky-vfr/aircraft/p2002_sierra/` (Linux) or `%APPDATA%\opensky-vfr\aircraft\p2002_sierra\` (Windows). |
| **Regional Terrain Packs** | **`Catalan 1.0` · `Northern Spain 1.0`** | Optional `.nspack` + city/relief/vegetation sidecars (Catalunya Pyrenees & Coast; Galicia, Asturias, Cantabria, País Vasco, Navarra). Installs to `~/.local/share/opensky-vfr/packs/` (Linux) or `%LOCALAPPDATA%\opensky-vfr\packs\` (Windows) without replacing Aragón. |

Launch any installed aircraft directly:

```bash
./run_sim.sh --list-aircraft
./run_sim.sh --aircraft p2002_sierra
```

---

## Flight Physics, Weather & Visual Tiering

### 120 Hz JSBSim Flight & Ground Handling
- Fixed `120 Hz` integration (`SimulationClock`, wall deltas capped at `50 ms`) completely decoupled from frame rate or capture output rate.
- Wind-compensated ground initialization (`ground velocity` independent of local wind), airport runway centerline & graded apron/taxiway pad queries (`PackReader::query_runway` / `query_airport_pad`), speed-ramped bumpiness suppression while parked, calibrated strut damping across both `C172S` and `P2002 Sierra`, and rotary/centrally-coupled braking (`rotax_912_uls_v1`) vs differential toe-brake support (`single_piston_v1`).
- Study-level 2-axis autopilot (`HDG`/`NAV`/`APR`, `ALT`/`VS`), autotrim (`Z`), clickable 3D cockpit hotspots, GNS 430 moving map, and dynamically linked **LGPL `libJSBSim` (`1.3.4`)**.

### Self-Contained 8-Level Weather (`RegionalAtmosphere`)
- **Offline by design:** Zero runtime weather APIs or external meteorological feeds. All sessions begin on **`15 July 2026` at `09:00 UTC`** with astronomical sunlight (`Esc` pauses time; `P` cycles `1×/2×/4×/8×`).
- **Terrain-adaptive `R0/R1` mesh:** Evolves regional Atlantic, North African, and Mediterranean air masses across the fixed Iberian `R0` domain (`ALL`, `11.25°W–5.25°E`, `34.75°N–44.50°N`, bundled NOAA ETOPO 2022 1-arcmin elevation & coastline) plus aircraft-local `R1` valley tiles at **8 logarithmic vertical levels (`~10 to 4,500 m AGL`)** with a nominal `0.25 s` solver step.
- **Coherent publication:** One `WeatherPublication` feeds the World map 3D-lit cloud/rain flowmap overlay, airport briefings, `+1 / +3 / +5 min` fixed-input outlook, volumetric 3D clouds, emergent rain, turbulence, airframe icing, runway friction, and optical windshield/canopy rain film.

### Graphics Tiers (`F1` Balanced / `F2` High / `F3` Ultra)
- **`F1 Balanced` (iGPU baseline — AMD Radeon Renoir gate):** Adaptive internal scene scale (`36–100%`), native-resolution cockpit panel rendering, 10-TOD baked valley shadows/AO, forward heading terrain-ahead CDLOD prefetch (`L7–L9` PNOA Z20–14), and no full-res depth copies or foliage shadow maps. Measured uncapped on **AMD Radeon Graphics (`radeonsi, renoir`, `1920×1080`)**:
  - `pyrenees`: **72.2 FPS mean** (`13.85 ms`, `p95 = 17.01 ms`)
  - `zaragoza`: **67.2 FPS mean** (`14.88 ms`, `p95 = 18.06 ms`)
  - `mediano`: **77.5 FPS mean** (`12.90 ms`, `p95 = 15.48 ms`)
  - `stress_350kt`: **80.7 FPS mean** (`12.39 ms`, `p95 = 14.72 ms`)
  - Thermal telemetry during profiling: **93.0 °C package peak**.
- **Nearby terrain warmup:** Startup and region transitions queue a camera-centered L1–L6 hierarchy while the full-view root page loads, shortening the synchronous terrain wait and letting local detail continue streaming in the background.
- **`F2 High` & `F3 Ultra` (Dedicated GPUs & showcase):** Genuine higher-tier 3D assets, real multi-species trees and canopies, Basílica del Pilar & Zaragoza landmarks, dual-scale triplanar mountain rock PBR albedo + normal + crevice AO, 8-state FFT wave water, aircraft exterior/interior SSR, GPU-instanced 3D ground cover (grass, ferns, scrub, scree) with road/runway/building exclusion, close-range `L10` terrain with parallax occlusion and height-lerped biome surfaces, real-time 3D tree sun shadows with F3 contact shadows, and hardware ray-tracing paths where exposed (`graceful fallback otherwise`).

---

## Controls & Hardware

### Walkaround, Systems & Flight
| Context | Keys / Input | Action |
|---|---|---|
| **Walkaround** | `W / A / S / D` (+ `Shift`) | Walk around the 6 inspection spots |
| | Drag / Arrows | Look around |
| | `E` / `Enter` | Inspect nearest station / board aircraft |
| | `Esc` | Close panel / return to World |
| **Systems & Care** | `Tab` / `K` | Clickable Systems Kneeboard / Quick Start & Shutdown |
| | `1` / `2` | Master (`BAT + ALT`) / Avionics Master |
| | `3` / Hold `4` | Magnetos (`OFF/R/L/BOTH`) / Starter |
| | `5` / `6` | Mixture Lean / Rich (`0%` cutoff) |
| | `7` / `8` | Carb Heat / Prime (stopped) or Pitot Heat (running) |
| **Flying & Camera** | `W / S` | Throttle (`S` at idle brakes smoothly) |
| | `A / D` · `Up / Down` · `Q / E` | Roll · Pitch · Rudder / Nosewheel Steering |
| | `F / V` · `X` / `Shift+X` · Hold `B` | Flaps down/up · Parking brake OFF/SET · Wheel brakes |
| | `Y` / `Z` / `T` | Mouse Yoke / Autotrim Hold / Controls Overlay |
| | `C` / `R` / Right-drag / Wheel | Cycle view / Center / Free-look / Cockpit zoom |
| | `PgUp/PgDn` · `Home/End` · `Arrows` · `Backspace` | Adjust seat or Chase/Free camera / Reset |
| | `P` / `Esc` | Time compression (`1×–8×`) / Pause & Menu |

### Plug-and-Play Flight Hardware
- **USB Yokes, Joysticks, Quadrants & Pedals:** Linux `evdev` and Windows DirectInput with deadzone, S-curve response, inversion, center calibration, and Direct Yoke vs Flight Assist modes (`Settings`).
- **Logitech / Saitek Pro Flight Panels:** Native USB HID support for **Switch**, **Multi (AP)**, and **Radio** panels (`/dev/hidraw*` on Linux with VID `06a3` udev access; SetupAPI/`hid.dll` on Windows).
- **Head Tracking:** UDP **OpenTrack** receiver (`engine/src/opentrack_udp.*`).

---

## Building from Source

### Linux (`X11 / GLX`)
Requires a C++20 compiler (`g++`), `cmake`, `make`, and X11 development headers (`OpenGL` functions load at runtime and `libasound.so.2` loads via `dlopen` for ALSA audio):

```bash
make -C sim_engine -j"$(nproc)"
./run_sim.sh
```

Set `CMAKE=/path/to/cmake`, `PORTABLE=1` for `-mtune=generic`, or `PLAYER_PACKAGE=1` for player release builds.

### Windows (`Native WGL via CMake + Ninja`)
Build from a MinGW64 / Ninja toolchain matching [CMakeLists.txt](CMakeLists.txt):

```powershell
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
.\sim_engine\OpenSky.exe
```

`CMakeLists.txt` copies `libJSBSim.dll` and MinGW runtime DLLs next to `OpenSky.exe` and into `game/bin/`. Launch `./sim_engine/OpenSky` with `--graphics-profile balanced|high|ultra`, `--aircraft <id>`, `--list-aircraft`, or `--runtime-check`.

### Scenery Builder & Add-on Tools
- Build or edit regions with `./run_builder.sh` (`builder/build_region.py --preset zaragoza-pyrenees-quick`) and validate with `python3 builder/test_pack.py`.
- Inspect, calibrate, or package custom aircraft with `python3 tools/aircraft_editor.py` and `python3 tools/package_aircraft.py`.

---

## Verification & Quality Gates

All engine and runtime changes adhere to [CONTRIBUTING.md](CONTRIBUTING.md) and [docs/DEVELOPMENT_PROTOCOLS.md](docs/DEVELOPMENT_PROTOCOLS.md):

```bash
make -C sim_engine flight-test                 # 120 Hz JSBSim, Rotax/C172 systems & ground balance (-UNDEBUG)
./sim_engine/.build/test_geo_and_pack          # Geodesy & .nspack format invariants (-UNDEBUG)
./sim_engine/OpenSky --runtime-check           # Saves, parking, replay, world frames & Saitek decoders
./sim_engine/OpenSky --quick-profile .build/qa_f1 --graphics-profile balanced --uncapped-profile
```

---

## Licensing & Attribution

OpenSky VFR source code (`sim_engine/`, `engine/src/`, `builder/`, `protocol/`, `tools/`) and original 3D/cockpit art are licensed under the **MIT License** ([LICENSE](LICENSE)). Aircraft configuration manifests authored under `game/aircraft/c172s/` and `OpenSky-Aircraft/P2002-Sierra/integration/` are CC0 1.0 unless noted otherwise. Third-party components retain their respective terms ([THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)):

- **JSBSim `1.3.4`**: LGPL-2.1-or-later, dynamically linked via `$ORIGIN` (`engine/thirdparty/jsbsim/`).
- **IGN Spain PNOA / MDT05 / MDT25 / INSPIRE Hidrografía**: CC BY 4.0 (`© Instituto Geográfico Nacional de España`).
- **ICGC Referencial Topogràfic Territorial**: CC BY 4.0 (isolated in separate sidecars).
- **OpenStreetMap**: ODbL 1.0 (`share-alike` for distributed `.nsscn` / `.nscity` extracts).
- **NOAA NCEI ETOPO 2022 (`iberia_etopo60.png`)**, **Poly Haven**, **OurAirports**, **Natural Earth**: CC0 1.0 / Public Domain.
- **League Spartan font**: SIL Open Font License 1.1 (`game/assets/ui/LeagueSpartan[wght].ttf`).
