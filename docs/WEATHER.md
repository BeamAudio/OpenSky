# Weather system

OpenSky weather is a regional in-game model. The World screen's “now” and history values describe the latest **published model snapshot**, not a direct readout of a remote feed. Open-Meteo can provide live boundary conditions; the local solver evolves the conditions that are then used by flight dynamics, clouds, surface wetness and airport/route briefings.

## Data flow

```mermaid
flowchart LR
    Climate[Season and solar phase] --> Model[RegionalAtmosphere CPU worker]
    OpenMeteo[Open-Meteo current conditions] --> Boundary[Live boundary conditions]
    Boundary --> Model
    Manual[Manual weather regime] --> Model
    Terrain[Region terrain and exposure] --> Model
    Model --> Snapshot[Published WeatherSnapshot]
    Snapshot --> Aircraft[Aircraft / wind / icing / runway]
    Snapshot --> Clouds[Clouds and precipitation renderer]
    Snapshot --> UI[World map, briefing, history and outlook]
```

### Seasonal boundary input

The runtime derives background temperature, moisture, wind and precipitation from season, solar phase, latitude and the selected regime. Wind projected onto the smoothed terrain slope increases lift and cloud on windward slopes and dries the lee. The legacy weather library reader remains available for installed .nswx data.

### Live boundary input

When live mode is enabled, the weather client requests current conditions from Open-Meteo near the aircraft. The fetched conditions initialize or refresh the model's regional boundary input; they are not copied directly into every airport cell. A successful fetch is refreshed periodically; on failure or stale data the simulator falls back to the seasonal climate. Disable the live feed at launch with `./run_sim.sh --no-live-weather`. See [Open-Meteo documentation](https://open-meteo.com/en/docs) for current feed and attribution terms; the [third-party notices](../THIRD_PARTY_LICENSES.md) describe the separate data and API service terms.

### CPU model and snapshots

`RegionalAtmosphere` runs a **384 × 288 × 4** CPU field with a nominal 0.25-second model step. Its four terrain-following layers are approximately 10, 550, 1,800 and 4,500 m above ground. Across the default corridor, horizontal spacing is roughly 400–430 m per cell, depending on latitude and domain extent.

The model evolves wind, temperature, moisture/cloud, turbulence and precipitation fields. Terrain exposure affects orographic uplift and sheltering. The renderer uploads a weather field to a 2D-array texture and samples it for clouds, wind, rain and related effects. Smaller texture or shader details improve visual sampling; they do not increase the CPU model's true spatial resolution.

The **Weather grid resolution** setting keeps that regional field intact and can add an aircraft-following local solver tile over an 8 × 8 km area. Standard detail uses 192 × 192 cells (about 42 m per cell); Fine uses 384 × 384 cells (about 21 m). The tile samples elevation from the current immutable `WorldFrame`, derives local slopes and valley exposure, and advances against the regional field as its boundary condition. The aircraft physics and cloud renderer blend back to the regional values near the tile edge. Local refinement is off by default; the two modes add approximately 33% and 133% of the regional solver work, respectively. The tile recenters as the aircraft travels, so memory and solve work stay bounded.

The worker writes private solve buffers. Consumers read a published snapshot that includes its domain, input source, generation and solved simulation time. A domain change increments the generation; results from an old region are discarded before publication. This keeps the aircraft, renderer and World menu on a coherent weather state.

## Player-facing weather

- **Airport briefing:** samples the active model at the selected airport and reports local wind, temperature, pressure, cloud and precipitation when that point is covered.
- **Map flowmap overlay:** maps surface wind, column cloud cover and surface precipitation in mm/h from the published regional field and any active local refinement.
- **History & outlook:** displays previous publications. Select a +1, +3 or +5 simulation-minute outlook card to map the regional solver projection under fixed inputs. Select **Map now** to return to the live field.
- **Coverage:** an airport outside the active regional model domain is labelled as uncovered (`Airfield is outside the active regional model grid.`). Do not silently extrapolate a precise briefing beyond the active domain.

When live conditions are not available, UI labels identify the seasonal climate or manual source. Attribution and provider terms are in [third-party licenses](../THIRD_PARTY_LICENSES.md).

### 3D model debug visualization

Use `--weather-model-debug` to project samples from the published local model into the flight scene at all four terrain-following heights. Flowing pathline streamlines trace wind direction and curvature across valleys and ridges, while dot marker size represents cloud fraction and blue color indicates precipitation. When local refinement is active, the debug slice samples the finer tile and labels its grid. The legend identifies the input source and snapshot generation. Volumetric clouds render from the same published weather state.

The 3D debug view samples a 13 × 13 window for each layer (using every fourth solver cell) alongside 98 pre-seeded RK2 flow lines advected across all four levels. Marker spacing is about 1.7 km on the regional grid, 168 m in Standard local mode, and 84 m in Fine mode. The overlay labels the current sample spacing, and its flow lines continuously trace the published wind between snapshots.

Use `--weather-model-video --portrait-promo --autotest <output-dir>` to capture a vertical top-down weather time-lapse. The default is 30 seconds at 24 FPS, showing 9 simulated minutes of the published four-layer field and accumulated flow paths. Select a site with `--weather-video-location pyrenees|mediano|barcelona|costa-brava|catalan-pyrenees|zaragoza`, set 10–120 output seconds with `--weather-video-seconds`, and select `--weather-refinement off|standard|fine` for the local tile. The default site is the Pyrenees; the default refinement mode comes from Graphics settings. The capture writes PNG frames and `cockpit_audio.wav`; encode as 1080×1920 H.264/AAC for social video. `--promo-video --portrait-promo --autotest <output-dir>` remains the separate scenery montage with orbiting exterior cameras and cockpit audio.

## Weather and aircraft behavior

The local sample supplies wind, temperature, humidity, pressure and turbulence to the JSBSim adapter. Precipitation and icing also influence surface grip, windshield effects and aircraft condition. The aircraft systems can model carburetor icing, pitot blockage and water contamination in fuel sumps.

### Parked exposure and engine symptoms

The piston systems deliberately produce periodic power sputter when stored fuel-sump water exceeds its threshold. The model currently pulses the engine-power multiplier on a roughly four-second cycle and exposes an in-cockpit caution. A render hitch alone does not set sump water or directly create this power multiplier.

Rain may affect a parked aircraft's condition during exposure. Opening a walkaround during rain no longer adds sump water on its own; contamination accrues through the existing prolonged-exposure path. Already-contaminated saves can still be drained at the walkaround sump station. If an engine begins sputtering, inspect the in-flight caution and fuel-sump condition before diagnosing a graphics stall.

## Resolution and known limits

The 384 × 288 × 4 field is a mesoscale model for a regional corridor, not a high-resolution weather radar. A default cell spans hundreds of metres; narrow valley gusts and sharp boundaries can therefore be smoothed unless the optional aircraft-local tile is enabled. Cloud-noise detail can make the sky look more intricate than the physical wind field actually is.

The model currently has a small number of vertical levels and simplified exchanges, pressure balance and precipitation. Its live regional boundary may miss fronts or differences across the Pyrenees. Baked precipitation is an estimate. Use the dated [flight/weather audit](2026-11-23_flight-weather-audit.md) for the current validation gaps and measurement history.

To improve flow readability without misrepresenting physics, first separate visual vector density from solver resolution. For true finer weather cells, measure worker time, publication backlog, memory and texture upload cost before increasing grid width/height; keep background solves off the render thread. Compare wind, temperature, cloud base and precipitation against time-matched observations or published regional model fields before calling the result realistic.

## Files to change

| Change | Primary files |
|---|---|
| Bake weather library or change source metadata | `builder/bake_weather.py`, `protocol/weather_format.py` |
| Change binary layout | `protocol/weather_format.h`, `protocol/weather_format.py`, `sim_engine/src/weather_library.*` |
| Change solver dynamics, cadence or region generation | `sim_engine/src/regional_atmosphere.*` |
| Change atmospheric sampling consumed by the aircraft | `sim_engine/src/aircraft_hud.cpp`, `engine/src/flight_model_jsb.cpp`, `engine/src/c172_systems.cpp` |
| Change cloud/rain field rendering | `sim_engine/src/volumetric_clouds.*`, related `sim_engine/shaders/` files |
| Change map weather, history, source and coverage labels | `sim_engine/src/game_frontend.cpp`, `sim_engine/shaders/frontend.frag` |

Keep the player-facing source label, snapshot generation/domain, and published solved time coherent whenever the model changes. Do not expose live raw input as historical model output.
