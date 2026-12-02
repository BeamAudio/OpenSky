# Weather system

OpenSky weather is a fully self-contained regional in-game model. There is no runtime network access, no Open-Meteo, and no external weather inference of any kind. The World screen's “now” and history values describe the latest **published model snapshot**. One `RegionalAtmosphere` / `WeatherPublication` drives the World map, the flight scene, clouds and airport/route briefings; the solver evolves wind, cloud, turbulence and precipitation from a fixed start date and the advancing simulation clock.

## Data flow

```mermaid
flowchart LR
    Clock[Fixed start date and advancing clock] --> Model[RegionalAtmosphere CPU worker]
    Manual[Manual weather: QA/replay only] -.-> Model
    Terrain[Installed region terrain and exposure] --> Model
    Model --> Snapshot[Published WeatherPublication]
    Snapshot --> Aircraft[Aircraft / wind / icing / runway]
    Snapshot --> Clouds[Clouds and precipitation renderer]
    Snapshot --> UI[World map, briefing, history and outlook]
```

### Seasonal boundary input

Dynamic weather blends three upstream air masses. Atlantic westerlies carry milder, moisture-bearing air. North African southerlies carry warmer, drier air and retain more influence aloft. Mediterranean easterlies favor humid low-level inflow, with greater influence in autumn. The simulation season and seeded, multi-hour circulation vary their strength and direction. These are climate parameters informed by observed Iberian circulation patterns. [Northern Iberian precipitation regimes](https://acp.copernicus.org/articles/21/10159/2021/index.html) · [African and oceanic advection over Spain](https://agupubs.onlinelibrary.wiley.com/doi/full/10.1029/2002JD002565)

The background refreshes at least every five simulated minutes. Every four solved seconds, the upwind cells receive the layer's background wind and temperature and humidity weighted by the air flowing in from each source. Outflow extrapolates the adjacent interior values. The inlet has zero surface rain. The solver makes rain from transported moisture and condensate, and dry air below clouds can evaporate it.

R0 uses its bundled land and sea mask with a coarse land-cover approximation. R1 uses detailed pack surface masks where available and the bundled terrain in gaps. A surface heat and water budget accounts for slope exposure to the sun, cloud shading, sensible heat, evaporation, and soil recharge from rain. Water responds more slowly to sunlight than dry land. The resulting temperature and pressure differences affect airflow alongside orographic lift and valley shelter. [FAO reference evapotranspiration](https://www.fao.org/4/X0490E/x0490e05.htm) · [Pyrenean daytime slope flows](https://journals.ametsoc.org/view/journals/apme/58/4/jamc-d-17-0268.1.xml) · [Cerdanya cold-air pools](https://rmets.onlinelibrary.wiley.com/doi/10.1002/joc.5236)

The initial near-surface air and water temperatures over the ocean use the Atlantic and Mediterranean reference climates. Flow and surface exchange then evolve that starting state. Daytime thermal lift compares a heated near-surface parcel with the local air above it. At regional resolution, the model scales lift by the portion of a grid cell occupied by a thermal core. The 600 m core width is a modeling approximation. [Doppler lidar measurements of thermals](https://acp.copernicus.org/articles/10/7845/2010/)

### Boundary input and the simulation clock

Each session starts at **09:00 UTC on 15 July 2026**. The simulated date determines the seasonal boundary input and the astronomical sun position. A full day takes five hours of unaccelerated play, with a compressed night. The World screen and cockpit clock display simulated UTC. `Esc` pauses gameplay, weather evolution and the calendar. `P` cycles 1×, 2×, 4× and 8× time.

`WeatherSource` is `Default`, `Dynamic` or `Manual`. Manual input, season and solar presets, solver seed, and `wx_advance` are QA/replay hooks.

### CPU model and snapshots

`RegionalAtmosphere` runs a **terrain-adaptive, eight-level** CPU field with a nominal 0.25-second step and logarithmic levels at approximately 10, 24, 57, 137, 328, 786, 1,880 and 4,500 m above ground. R0 uses one fixed Iberian domain, published as `ALL`, covering 11.25°W to 5.25°E and 34.75°N to 44.50°N. The base game ships the domain's coarse elevation and water mask as a crop of NOAA ETOPO 2022 at one arc-minute resolution. At the same simulation time and seed, the regional circulation, terrain and solar forcing are independent of installed scenery and aircraft position. [NOAA ETOPO 2022](https://doi.org/10.25921/fd45-gt74)

The R0 resolution is selected once from the bundled relief. R1 samples installed scenery from the current immutable `PackReader::WorldFrame` for local slopes and valley exposure. R1 advances against the R0 field as its boundary and recenters around the aircraft with handoff and stale-result rejection. Installing a scenery pack enables detailed terrain and R1 in that region. Cloud quality affects the rendering buffers only.

Warm-rain fallout and evaporation are integrated as competing first-order losses, so the column's water budget and surface rain rate are independent of the solver step. Gameplay keeps the small step for real-time accuracy; timelapse captures may advance the same model in large steps without draining clouds into vapor or producing negative rain.

The model evolves wind, temperature, moisture/cloud, turbulence and precipitation fields. Terrain exposure affects orographic uplift and sheltering. The renderer uploads a weather field to a 2D-array texture and samples it for clouds, wind, rain and related effects. Smaller texture or shader details improve visual sampling; they do not increase the CPU model's true spatial resolution.

The worker writes private solve buffers. Consumers read a published snapshot that includes its domain, input source, generation and solved simulation time. Terrain origin changes leave the geographic weather field and its outlook in place. Rendering converts the published weather coordinates to the current terrain origin.

## Player-facing weather

- **Airport briefing:** samples the active model at the selected airport and reports near-surface wind, temperature and pressure. It also shows the same column cloud cover and surface precipitation as the Cloud & Rain overlay when the airport is covered.
- **Map flowmap overlay:** maps surface wind, column cloud cover and surface precipitation in mm/h from the published regional field and any active local refinement. Cloud & Rain brings the Iberian climate domain into view from the globe and covers the solved grid beyond the installed relief.
- **History & outlook:** displays previous publications with their input sources. Select a +1, +3 or +5 simulation-minute outlook card to map the regional solver projection under fixed inputs. Select **Map now** to return to the live field.
- **Coverage:** an airport outside the active regional model domain is labelled as uncovered (`Airfield is outside the active regional model grid.`). Do not silently extrapolate a precise briefing beyond the active domain.

UI labels identify the dynamic in-game source, or `Manual weather` when a QA/replay session explicitly injected it. There are no external provider terms; data attribution is in [third-party licenses](../THIRD_PARTY_LICENSES.md).

### World map time lapse

Run `./run_sim.sh -- --weather-paired-timelapse <output-dir> --weather-video-seconds 10 --online-ortho off --offscreen` for matched World-map and scripted C172S cockpit frames. Both views use the same weather publication at every sample. The capture produces 150 image pairs at six simulated seconds per pair, covering 14 minutes and 54 seconds at 15 FPS, plus a CSV with the flight position and weather metrics.

Run `./run_sim.sh -- --weather-map-timelapse <output-dir> --weather storm --season summer --weather-video-seconds 12 --online-ortho off --offscreen` to capture published Cloud & Rain frames with a fixed overview of the Iberian domain. Each output frame advances two simulated seconds at the standard solver cadence. The output is a PNG sequence at 15 FPS, so a 12-second clip spans just under six simulation minutes. The source label identifies the QA `Manual` input used for the capture.

Run `./run_sim.sh -- --weather-map-region-timelapse <output-dir> --airport ES-0205 --graphics-profile ultra --offscreen` to record 15 simulated minutes in a fixed World view centered on the selected airfield. The 271 PNGs span the start through the final solved sample and `samples.csv` records the clock, publication generation and input source for each frame. This capture uses Dynamic weather with the default inputs.

Use `--promo-clip weather_iberia_map_035 --autotest <output-dir> --graphics-profile ultra --offscreen` to record seven in-game days of the Iberian World map. The QA run covers 126,000 solver seconds in 30-second steps and saves 141 snapshots at 900-second intervals. Gameplay uses 0.25-second solver steps. The trace includes calendar UTC, sun elevation, cloud cover, mean precipitation and land rain coverage.

### Headless Python World map

With a built OpenSky executable, Python with NumPy and Pillow, and FFmpeg on PATH, run from the repository root:

```sh
python tools/weather_map_timelapse.py --output /path/to/capture --hours 4 --sample-seconds 900 --airport ES-0205
```

The native process loads the installed packs and publishes the R0 grid without opening a window. Python renders the World map's relief, cloud cover and rain colors from those snapshots and exports a 60 fps MP4. The default preview publishes a field every 15 solver minutes with 30-second substeps. Use `--exact` for the standard 0.25-second step. Both modes use Dynamic weather and the game's calendar, sun and forcing.

The `native/` folder holds the sampled fields and a CSV with the solved time, UTC timestamp, summary, air-mass weights, and background wind, temperature and dew point. The vertical 60 fps export shows four samples per playback second by default and holds the final sample for two extra seconds. Use `--render-only` with that output directory to re-encode without solving again.

The in-game Iberian capture saves the same `native/` payload beside the World screenshots. Run the Python tool with `--render-only --engine-view` to export the game screenshots, or use `--render-only --separate-fields` to open with the initial conditions and show cloud cover and surface rain in separate panels.

### 3D model debug visualization

Use `--weather-model-debug` to project samples from the published local model into the flight scene at all eight terrain-following heights. Flowing pathline streamlines trace wind direction and curvature across valleys and ridges, while dot marker size represents cloud fraction and blue color indicates precipitation. When local refinement is active, the debug slice samples the finer tile and labels its grid. The legend identifies the input source and snapshot generation. Volumetric clouds render from the same published weather state.

The 3D debug view samples a 13 × 13 window for each layer (using every fourth solver cell) alongside 120 pre-seeded RK2 flow lines advected across all eight levels. Marker spacing follows the terrain-adaptive R0 grid and the current R1 tile resolution; the overlay labels the actual sample spacing, and its flow lines continuously trace the published wind between snapshots.

Use `--weather-model-video --portrait-promo --autotest <output-dir>` to capture a vertical top-down weather time-lapse. The default is 30 seconds at 24 FPS, showing 9 simulated minutes of the published eight-level field and accumulated flow paths. Select a site with `--weather-video-location pyrenees|mediano|barcelona|costa-brava|catalan-pyrenees|zaragoza` and set 10–120 output seconds with `--weather-video-seconds`. Local refinement resolution is chosen from the site's terrain automatically; there is no refinement option. The default site is the Pyrenees. The capture writes PNG frames and `cockpit_audio.wav`; encode as 1080×1920 H.264/AAC for social video. `--promo-video --portrait-promo --autotest <output-dir>` remains the separate scenery montage with orbiting exterior cameras and cockpit audio.

## Weather and aircraft behavior

The local sample supplies wind, temperature, humidity, pressure and turbulence to the JSBSim adapter. Precipitation and icing also influence surface grip, windshield effects and aircraft condition. The aircraft systems can model carburetor icing, pitot blockage and water contamination in fuel sumps.

### Parked exposure and engine symptoms

The piston systems deliberately produce periodic power sputter when stored fuel-sump water exceeds its threshold. The model currently pulses the engine-power multiplier on a roughly four-second cycle and exposes an in-cockpit caution. A render hitch alone does not set sump water or directly create this power multiplier.

Rain may affect a parked aircraft's condition during exposure. Opening a walkaround during rain no longer adds sump water on its own; contamination accrues through the existing prolonged-exposure path. Already-contaminated saves can still be drained at the walkaround sump station. If an engine begins sputtering, inspect the in-flight caution and fuel-sump condition before diagnosing a graphics stall.

## Resolution and known limits

R0 is a mesoscale model with eight logarithmic vertical levels and simplified exchanges, pressure balance, and precipitation physics. The synthetic wind and temperature inputs provide climatological contrasts. Quantitative agreement with observations, front placement, and local extremes still need validation. The R1 tile adds local wind and cloud detail around the aircraft. See the [flight/weather audit](2026-11-23_flight-weather-audit.md) for measurement history.

To improve flow readability without misrepresenting physics, first separate visual vector density from solver resolution. For true finer weather cells, measure worker time, publication backlog, memory and texture upload cost before increasing grid width/height; keep background solves off the render thread. Compare wind, temperature, cloud base and precipitation against time-matched observations or published regional model fields before calling the result realistic.

## Files to change

| Change | Primary files |
|---|---|
| Bundle the Iberian climate terrain | `tools/bake_iberia_climate_terrain.py`, `game/assets/weather/iberia_etopo60.png` |
| Change solver dynamics, cadence or region generation | `sim_engine/src/regional_atmosphere.*` |
| Change atmospheric sampling consumed by the aircraft | `sim_engine/src/aircraft_hud.cpp`, `engine/src/flight_model_jsb.cpp`, `engine/src/c172_systems.cpp` |
| Change cloud/rain field rendering | `sim_engine/src/volumetric_clouds.*`, related `sim_engine/shaders/` files |
| Change map weather, history, source and coverage labels | `sim_engine/src/game_frontend.cpp`, `sim_engine/shaders/frontend.frag` |

Keep the player-facing source label, snapshot generation/domain, and published solved time coherent whenever the model changes. Do not expose live raw input as historical model output.
