# OpenSky: The Open Flight Simulator

OpenSky is a free, open-source flight simulator for Windows and Linux. It is designed around visual flight rules (VFR) and also supports flying by instruments with simulated cockpit and navigation systems.

[Download OpenSky](https://github.com/BeamAudio/OpenSky/releases/latest) · [Build on Linux](#linux-build-from-source) · [Flight gallery](https://beamaudio.github.io/OpenSky/#videos) · [Release journal](https://beamaudio.github.io/OpenSky/releases/)

- **Physics-based weather simulation.** The regional model simulates how wind and moisture interact with terrain to shape clouds, turbulence, and precipitation. Weather is generated in-game without a live weather feed.
- **Real-time terrain streaming.** Terrain, aerial imagery, and scenery load as you fly, with finer detail near the aircraft.
- **General aviation.** Fly with JSBSim flight dynamics, simulated cockpit systems, and a persistent logbook.

The World map lets you browse airfields and plan a route. Land, taxi clear of the runway, and park to save your next departure point. The save keeps the aircraft's location, heading, condition, fuel, and logbook.

## Latest in-game preview

The F3 Ultra gallery shows full-resolution captures from the latest development build. The OpenSky P2002 Sierra pictured over Santander is a development aircraft. Its standalone pack is pending full systems and flight model validation.

[![OpenSky P2002 Sierra development preview above Santander, captured at 1080×1920 in F3 Ultra](https://beamaudio.github.io/OpenSky/assets/images/opensky-037-santander-f3.png)](https://beamaudio.github.io/OpenSky/assets/images/opensky-037-santander-f3.png)

[See the full gallery](https://beamaudio.github.io/OpenSky/#images-title) · [Watch the published flight recordings](https://beamaudio.github.io/OpenSky/#videos) · [Read the 0.3.7 development update](https://beamaudio.github.io/OpenSky/releases/0.3.7-preview/)

## Project status

- **Supported development runtime:** C++20, OpenGL 4.6, Linux/X11/GLX.
- **Aircraft simulation:** upstream JSBSim, dynamically linked under LGPL; the game advances it at 120 Hz independently of rendering.
- **Release scenery baseline:** The Windows download includes Aragón. Catalunya and other regions are available as separate scenery add-ons.
- **Windows 10 / 11:** use the [prebuilt Windows x64 release](https://github.com/BeamAudio/OpenSky/releases/latest) or [build natively](#windows-native-build).
- **Open-source release:** see the [release checklist](docs/OPEN_SOURCE_RELEASE.md) and [third-party notices](THIRD_PARTY_LICENSES.md).

## Screenshots

Captured in OpenSky at 1920×1080 with Ultra quality and a 200% terrain LOD radius. Aerial imagery © Instituto Geográfico Nacional de España (PNOA).

| Castejón de Sos — cockpit | Castejón de Sos — chase view |
|---|---|
| ![OpenSky 172S cockpit above Castejón de Sos](docs/images/promo_cockpit_castejon.png) | ![OpenSky 172S over the Castejón de Sos valley](docs/images/promo_chase_castejon.png) |

| Barcelona coast — cockpit | Barcelona coast — chase view |
|---|---|
| ![Cockpit view along Barcelona's coast](docs/images/promo_cockpit_barcelona_beaches.png) | ![Chase view above Barcelona and its harbor](docs/images/promo_chase_barcelona_beaches.png) |

| Costa Brava, Begur — cockpit | Costa Brava, Begur — chase view |
|---|---|
| ![View of the Costa Brava from the 172S cockpit](docs/images/promo_cockpit_costa_brava.png) | ![172S banking above the cliffs and coves near Begur](docs/images/promo_chase_costa_brava.png) |

| Catalan Pyrenees — cockpit | Catalan Pyrenees — chase view |
|---|---|
| ![Cockpit view toward the Catalan Pyrenees](docs/images/promo_cockpit_catalan_pyrenees.png) | ![Chase view across the Catalan Pyrenees](docs/images/promo_chase_catalan_pyrenees.png) |

| Mediano reservoir — cockpit | Mediano reservoir — chase view |
|---|---|
| ![Cockpit view over Mediano reservoir in Aragón](docs/images/promo_cockpit_mediano.png) | ![172S above Mediano reservoir in Aragón](docs/images/promo_chase_mediano.png) |

### Weather in flight

These scenes use preset inputs to the regional weather model. The first view shows 3D wind flow at multiple heights in a published snapshot. Marker size shows cloud fraction and blue marks precipitation. Volumetric clouds use the same weather state. The cockpit view shows precipitation reaching the windshield.

| 3D weather-model layers over the Pyrenees | Model-driven rain near Castejón de Sos |
|---|---|
| ![3D wind vectors across four published weather-model layers over the Pyrenees](docs/images/promo_weather_clouds.png) | ![Rain on the 172S windshield near Castejón de Sos](docs/images/promo_weather_rain.png) |

### Engine showcase videos (`1080×1920` vertical @ 60 FPS)

Five `1080×1920` vertical @ 60 FPS technical clips recorded directly from the simulator (`OpenSky.exe --promo-clip ...`) with live synchronized stereo audio:

- [Load balancing & adaptive resolution (`FlightFrameBudget` keeping Balanced 60 FPS on integrated Radeon GPU)](docs/videos/general-promo/opensky-engine-01-load-balancing.mp4)
- [Async terrain & city streaming (`AsyncTerrainStreamer` CDLOD L7–L9 pages & 350 kt urban chunks)](docs/videos/general-promo/opensky-engine-02-tile-loading.mp4)
- [Weather, clouds, terrain & windshield rain (`384×384` solver, orographic clouds & 2D GPU water-film/wipers)](docs/videos/general-promo/opensky-engine-03-weather-cloud-terrain.mp4)
- [Aircraft systems simulation (cold & dark 28V electrical bus, starter voltage dip, avionics & checklist)](docs/videos/general-promo/opensky-engine-04-aircraft-systems.mp4)
- [Aircraft physics simulation (120 Hz JSBSim 6-DOF vectors, `WOW` strut compression, takeoff & braking)](docs/videos/general-promo/opensky-engine-05-aircraft-physics.mp4)

### Promo flight videos

Fly over fishing villages, inland stone towns, Barcelona, the Ebro Delta, and the Pyrenean valleys in the [Catalan scenery showcase](docs/CATALAN_SCENERY.md).

See the [0.3.5 release videos](docs/RELEASE_0.3.5.md#videos) for the versioned weather and scenery clips.

All six 1080×1920 vertical regional promos below were captured at **60 fps** using real 120 Hz JSBSim physics, live streamed IGN PNOA ortho imagery, and in-game audio:

- [Galicia coast (`STG` VOR — A Coruña harbor & Atlantic coastline)](docs/videos/general-promo/opensky-promo-galicia-coast.mp4)
- [Picos de Europa convective weather (`ASN` VOR — animated windshield raindrop impacts & streaks)](docs/videos/general-promo/opensky-promo-picos-ridge-weather.mp4)
- [Basque Country departure (`LEBB` Bilbao — rolling takeoff, climbout & 2-axis autopilot engage)](docs/videos/general-promo/opensky-promo-basque-bilbao-takeoff.mp4)
- [Castilla y León & Teruel (`VLL` / `TER` — live OLED `VOR1` tracking, `ALT ARM` capture & golden-hour chase)](docs/videos/general-promo/opensky-promo-castilla-aragon-autopilot.mp4)
- [Full ownership loop (`ES-0205` -> `LECI` — 3D walkaround, highlighted cold-start sequence, takeoff & landing)](docs/videos/general-promo/opensky-promo-ownership-loop.mp4)

Additional clips:

- [Original 15-second vertical flight promo (Aragón & Catalunya)](docs/videos/general-promo/opensky-flight-promo-vertical.mp4)
- [15-second top-down weather-model time-lapse](docs/videos/general-promo/opensky-weather-model-topdown-vertical.mp4)
- [20-second local refinement: Pyrenees valley](docs/videos/general-promo/opensky-weather-pyrenees-local-20s.mp4)
- [20-second local refinement: Embalse de Mediano](docs/videos/general-promo/opensky-weather-mediano-local-20s.mp4)
- [20-second local refinement: Costa Brava](docs/videos/general-promo/opensky-weather-costa-brava-local-20s.mp4)

Scenery imagery in these captures: © Instituto Geográfico Nacional de España (IGN), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/); PNOA imagery has been cropped and rendered in the simulator. Source: [IGN Spain PNOA](https://pnoa.ign.es/pnoa-imagen/visualizadores-y-servicios-web). City and building data © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright), ODbL 1.0.

## Installation

### Linux (Ubuntu / Debian `.deb` packages)

Check [GitHub Releases](https://github.com/BeamAudio/OpenSky/releases) for prebuilt `.deb` installers. If the release has no Linux packages, use the [Linux source build instructions](#linux-build-from-source). When `.deb` packages are available:

1. Download `opensky-vfr_<version>_amd64.deb` (includes the simulator, JSBSim, and Aragón baseline) plus any desired regional `.deb` add-ons:
   - `opensky-vfr-catalonia-coast` — Barcelona, Girona, Tarragona & Costa Brava
   - `opensky-vfr-catalonia-pyrenees` — Lleida, Andorra & Catalan Pyrenees
   - `opensky-vfr-navarra-basque` — Navarra, Rioja & Basque Coast
   - `opensky-vfr-asturias-cantabria` — Picos de Europa, Asturias & Cantabria
   - `opensky-vfr-galicia` — Galicia & Atlantic Coast
   - `opensky-vfr-aragon-south` — Southern Aragón & Teruel
   - `opensky-vfr-castilla-y-leon` — Castilla y León (Meseta Norte & Duero)
2. Install the downloaded `.deb` files:

   ```bash
   sudo apt install ./opensky-vfr*.deb
   ```

3. Launch **OpenSky VFR** from your application menu or run `opensky-vfr`.

> Note: The published `.deb` builds target Debian 13+ / Ubuntu 24.04+ (`libc6 >= 2.38`, `libstdc++6 >= 14`). On Ubuntu 22.04, Debian 12, Fedora, or Arch, build from source below.

### Linux (build from source)

1. **Install build, runtime, and scenery-builder dependencies:**

   ```bash
   sudo apt update && sudo apt install -y \
     build-essential cmake git libx11-dev libgl-dev libxrandr2 \
     libasound2-dev libasound2-plugins curl \
     python3 python3-venv python3-tk \
     python3-numpy python3-pil python3-scipy python3-requests python3-pyosmium
   ```

   > On other Linux distributions (Fedora, Arch, etc.), install a C++20 compiler (`g++`), `make`, `cmake`, `git`, X11 and OpenGL 4.6 development headers, `libXrandr`, ALSA runtime libraries (`alsa-lib`), `curl`, and Python 3 (with `tk`, plus `pip install numpy pillow scipy requests osmium` inside a virtual environment).

2. **Clone and build OpenSky:**

   ```bash
   git clone https://github.com/BeamAudio/OpenSky.git
   cd OpenSky
   make -C sim_engine -j"$(nproc)"
   ```

   Use `CMAKE=/path/to/cmake` if CMake is outside `PATH`. Building compiles the bundled JSBSim library (`game/bin/libJSBSim.so.1`) and `sim_engine/OpenSky`.

3. **Install regional scenery packs:**

   The git checkout does not ship prebuilt `.nspack` scenery files. Download and bake the Aragón and Catalunya regions into `packs/`:

   ```bash
   ./install_region.sh zaragoza-pyrenees-quick catalonia-pyrenees catalonia-coast
   ```

   Use `./install_region.sh presets` to list all Spanish presets and quality tiers, or `./run_builder.sh` for the graphical World Editor. Shared `.nspack` packs and their companion files can also be placed in `~/.local/share/opensky-vfr/packs/`.

4. **Launch OpenSky:**

   ```bash
   ./run_sim.sh
   ```

### Windows (prebuilt `.zip` release)

Get the prebuilt Windows x64 archive from the [latest OpenSky release](https://github.com/BeamAudio/OpenSky/releases/latest):

1. Download and extract `OpenSky-<version>-win64.zip` (includes `OpenSky.exe`, `libJSBSim.dll`, runtime DLLs, shaders, C172S aircraft, and Aragón Pyrenees baseline scenery).
2. To add Catalonia (or any other regional `.zip` add-on such as `OpenSky-<version>-win64-catalonia-coast.zip` and `OpenSky-<version>-win64-catalonia-pyrenees.zip`), extract the add-on `.zip` directly into your `OpenSky-<version>-win64` folder so its `packs/` files merge into `packs/` (or copy the files inside `packs/` into `%LOCALAPPDATA%\opensky-vfr\packs\`).
3. Double-click `OpenSky.bat` to launch.

### Windows (native build)

Build in an MSYS2 UCRT64 environment with the MinGW-w64 C++ compiler, CMake and Ninja.

```bash
cmake -S . -B sim_engine/.build/win-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build sim_engine/.build/win-release --target OpenSky --parallel
```

Keep the built `sim_engine/OpenSky.exe` and its runtime DLLs together. Put the regional packs and sidecars in `packs/` and launch `run_sim.bat` from the checkout.

### Windows 10 / 11 (via WSL2)

On **Windows 10 (build 19044+)** or **Windows 11**, you can also run the Linux build through **WSL2** with **WSLg** graphics:

1. Install or update your Windows **GPU drivers** (AMD, NVIDIA, or Intel) so WSLg provides hardware-accelerated OpenGL.
2. Open **PowerShell as Administrator** and install WSL2 with Ubuntu:

   ```powershell
   wsl --install -d Ubuntu-24.04
   ```

   Reboot if prompted, then open **Ubuntu** from the Start menu and create your Linux username and password.
3. Inside the **Ubuntu** terminal, follow steps 1–4 of **Linux (build from source)** above (`sudo apt update ...`, `git clone ...`, `make -C sim_engine -j"$(nproc)"`, `./install_region.sh ...`, and `./run_sim.sh`).

**WSL2 caveats:**
- **OpenGL 4.6 required:** if your GPU driver / WSLg Mesa version exposes an older OpenGL version or software rendering (`llvmpipe`), startup may fail or performance may be low (check inside Ubuntu with `glxinfo -B | grep "OpenGL"`, from `sudo apt install mesa-utils`).
- **USB flight yokes and pedals:** Windows does not forward USB HID devices to Linux `/dev/input/event*` automatically. Keyboard, mouse, and **Cursor Yoke (`Y`)** work out of the box; plug-and-play USB yoke support currently targets native Linux.

### First flight

On a new save the aircraft is based at Castejón de Sos. Open **World** to explore installed airports and landmarks. Select an airfield or landmark and add route points if you want a plan. Choose **Walk to aircraft** to inspect and board at the saved stand. After landing, taxi clear of the runway, shut down, and use **Esc → Park** to save a temporary base.

Weather is fully self-contained and offline; there is no live feed. Online PNOA imagery is controlled separately in Settings or with `./run_sim.sh --online-ortho off`. Press `Esc` to pause and `P` to accelerate time (1x/2x/4x/8x); the simulation starts at a fixed date and only moves forward.

A first-flight guide introduces these steps. During flight the interface overlays are hidden by default; turn them back on in **Settings → In-flight overlays**, or press `T` to show the controls guide. Display mode can be set to windowed, fullscreen, or fullscreen windowed in Settings (applied on restart), while **VSync**, **FPS limit**, and **Flight Yoke & Pedals** settings apply live.

There are three quality presets, all with cockpit instruments at 100% output resolution:
- **F1 iGPU Power Saving** — lowest scene resolution and world detail for minimum power draw.
- **F2 Balanced 60 FPS** (default) — higher scene and terrain detail with adaptive tuning: the frame budget lowers internal resolution, cloud steps, city distance and vegetation density when frame time or package temperature rises, and restores them when there is headroom. It begins shedding load before 90 °C and hard-clamps at 90 °C to avoid thermal throttling.
- **F3 High** uses native scene resolution, TAA, high scenery and cloud detail, and an uncapped frame rate.
- **F4 Ultra** supersamples the scene at 150% linear resolution and uses the highest cloud tier.

The function keys apply the same presets as the graphics settings screen.

## Architecture

```mermaid
flowchart LR
    Builder[Builder and World Editor] --> Protocol[Pack protocols]
    Protocol --> Packs[Regional scenery packs]
    Packs --> Reader[PackReader and immutable WorldFrame]
    Reader --> Streamer[Async terrain streamer]
    Streamer --> Renderer[OpenGL terrain and world renderer]
    Main[Simulation loop] --> Clock[120 Hz simulation clock]
    Clock --> Aircraft[AircraftAndHud and piston systems]
    Aircraft --> JSBSim[JSBSim flight dynamics]
    Clock --> Weather[Fixed-date dynamic climate] --> Model[RegionalAtmosphere worker]
    Model --> Snapshot[Published weather snapshots]
    Snapshot --> Aircraft
    Snapshot --> Renderer
    Session[AircraftSession and fleet profile] --> Aircraft
    Frontend[GameFrontend] --> Session
    Main --> Frontend
```

`sim_engine/` owns the player executable, world rendering, asset streaming, interface and runtime coordination. `engine/` contains the JSBSim adapter, aircraft systems and geodesy. `builder/` turns licensed source data into installable scenery packs. `protocol/` defines the pack formats shared by the C++ reader and Python builder. See the [architecture](docs/ARCHITECTURE.md) and [system responsibilities](docs/SYSTEMS.md).

## The game engine

OpenSky's goal is that anyone with a laptop can play. The engine targets 60 FPS or better on AMD Radeon Renoir integrated graphics, with higher quality tiers available for discrete GPUs.

The renderer streams nearby terrain pages around the aircraft and reuses them as the player moves. A bounded worker pool reads and prepares pages; GPU uploads are budgeted across frames. The terrain uses CDLOD, array textures, mipmapped imagery, baked relief, weather-aware lighting and distance-based detail. The cockpit is rendered at the output resolution while the exterior scene follows the selected quality tier.

The main loop polls controls, advances simulation time in fixed 1/120-second steps, updates weather and aircraft state, then renders. A render call does not itself move the aircraft forward in simulation time. Region transitions pass through the central world-frame path so delayed terrain and weather jobs cannot publish results for an obsolete region.

See [system descriptions](docs/SYSTEMS.md) for aircraft ownership, terrain streaming, rendering, audio, traffic, saves and QA tools. The maintained source file map is in [file reference](docs/FILE_REFERENCE.md).

## Weather system

Weather displayed as current or historical comes from a published in-game model snapshot. There is no external feed: the self-contained model evolves wind, cloud, turbulence and precipitation through four terrain-following vertical layers with orographic deflection and valley channeling from a fixed start date and the advancing clock. The World screen maps surface wind, column cloud cover and surface precipitation inside the published model domain. Its legend identifies the input source. Select a completed Outlook card to map +1, +3 or +5 simulation minutes under fixed inputs, or select **Map now** to return to current weather.

The regional CPU grid covers the entire Iberian Peninsula using bundled elevation and coastline data. Atlantic, North African and Mediterranean inflow drives the same regional model with any installed scenery set. Eight logarithmically spaced levels cover 10 to 4,500 m AGL. Installed packs supply terrain for the aircraft-following R1 tile. The debug animation traces pathlines through published winds. See the [weather system](docs/WEATHER.md).

## Make and install mods

Aircraft are distributed as self-contained folders with a manifest, JSBSim flight data and exterior/cockpit GLB models. The current package format has a shared single-piston systems profile. It does not execute aircraft scripts yet, so a model and scripts alone are not currently a complete aircraft mod. Region mods are `.nspack` files with optional relief, city and scenery companions.

- [Aircraft package format and first package](docs/MODDING.md#aircraft-packages)
- [Building a region pack](docs/MODDING.md#regional-content)
- [Current format limits and the planned script API](docs/MODDING.md#current-limits)

OpenSky is based in Spain, with Aragón and Catalunya together in the baseline release. The World Editor lets users build and install additional licensed regions anywhere in the world. Compatible regions do not change the game's ownership rules. Generated packs, caches and temporary bakes belong outside tracked source.

## Project guides

| Guide | What it covers |
|---|---|
| [Architecture](docs/ARCHITECTURE.md) | Runtime layers, data flow, ownership and thread boundaries |
| [Systems](docs/SYSTEMS.md) | What each game subsystem does and where to change it |
| [Weather system](docs/WEATHER.md) | Inputs, solver, snapshots, rendering, limitations and attribution |
| [Modding](docs/MODDING.md) | Aircraft packages, region packs, installation and current limits |
| [File reference](docs/FILE_REFERENCE.md) | Maintained source, shader, tool, protocol and asset responsibilities |
| [Contributing](CONTRIBUTING.md) | Build workflow, code rules and verification commands |
| [Open-source release checklist](docs/OPEN_SOURCE_RELEASE.md) | Distribution, platform status, asset rights and release checks |

## Controls

| Input | Action |
|---|---|
| `W` / `S` | Increase / reduce throttle |
| `A` / `D` | Roll left / right |
| `↑` / `↓` | Pitch down / up |
| `Q` / `E` | Rudder left / right |
| `X` | Release parking brake; hold for wheel brakes |
| `F` / `V` | Flaps down / up |
| `C` | Cycle cockpit, chase and free camera |
| Right mouse drag | Look around |
| `Esc` / `Space` | Pause and open the World screen |
| `T` | Toggle the in-flight controls guide |
| `F1`–`F3` | Change graphics quality preset |

The in-game **Controls** page lists additional cockpit, camera and system keys.

### USB flight yokes, pedals, and throttles

OpenSky supports plug-and-play USB HID flight yokes, joysticks, rudder pedals (including differential toe brakes), and throttle quadrants on Linux via `evdev` (`/dev/input/event*`):

- **Multi-device support:** use a flight yoke together with separate USB rudder pedals and throttle/mixture quadrants simultaneously.
- **Settings & calibration:** configure **Mode (`Direct Yoke` vs `Flight Assist`)**, **Deadzone**, **S-Curve**, axis **Invert** toggles, **Rescan**, and one-click **Center Yoke** zero-point tare calibration in **Settings**.
- **Buttons & POV hat:** trigger/south grip applies wheel brakes, thumb button toggles parking brake, rocker switches adjust elevator trim and flaps, and the POV hat pans the view. On the Pro Flight Yoke the **A1/A2 triggers (raw buttons 8/9) zoom the cockpit view in/out**, and the flap rocker uses the correct Saitek polarity.
- **Cursor yoke (`Y`):** available anytime when flying with a mouse or trackpad.
- **Saitek/Logitech Pro Flight panels:** the Switch, Multi and Radio panels are detected over HID on Windows and Linux. The Multi panel's mode dial drives the altitude/VS/IAS/heading/course bugs, its buttons drive the autopilot and autothrottle, its flaps/trim levers move the surfaces, and its display shows the tuned bug and AP annunciators. If the LEDs stay dark on Windows while the buttons work, disable `EnhancedPowerManagementEnabled` for the panel's USB device (VID `06A3` / PID `0D06`) and replug it — Windows USB power management is a known cause of blank Saitek displays.

## Data and licenses

OpenSky uses openly licensed or documented sources and retains required attribution. Inputs include IGN Spain PNOA, MDT05/MDT25 and INSPIRE Hidrografía (CC BY 4.0), OurAirports (public domain), OpenStreetMap (ODbL) and Poly Haven (CC0). Weather is generated in-game with no external service. See [third-party licenses](THIRD_PARTY_LICENSES.md) and the [airport source notes](docs/airport-data-sources.md). Esri imagery, GPL aircraft assets and assets without documented redistribution rights are not allowed in release packages.

Project code and original game assets are MIT licensed (`LICENSE`). Bundled third-party license texts live in `LICENSES/` (`CC-BY-4.0.txt`, `ODbL-1.0.txt`, `OFL-1.1.txt`) and `engine/thirdparty/jsbsim/COPYING.LGPL-2.1`. Generated OpenStreetMap-derived packs (`.nscity`, `.nsscn`) are offered under ODbL 1.0 Share-Alike.

OpenSky VFR is an independent open-source simulation project and is not affiliated with or endorsed by any aircraft or avionics manufacturer. Weather is a self-contained in-game model and never contacts an external service.
