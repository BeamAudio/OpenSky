# OpenSky VFR Project Guidelines

OpenSky VFR is an open-source, free-roam VFR flight sandbox built with C++20, OpenGL 4.6, and dynamically linked JSBSim. This document is the authoritative project constitution. Every source directory also carries its own `AGENTS.md` with strict local invariants.

## Directory Guide Index

- [sim_engine/AGENTS.md](sim_engine/AGENTS.md) — Native C++20 / OpenGL 4.6 runtime build, packaging flags, and QA entry points.
- [sim_engine/src/AGENTS.md](sim_engine/src/AGENTS.md) — Runtime architecture, fixed-step simulation, streaming, weather, saves, and iGPU/dGPU tiering.
- [sim_engine/shaders/AGENTS.md](sim_engine/shaders/AGENTS.md) — GLSL 460 rendering passes, reverse-Z, Early-Z, fog/lighting calibration, and shader tiering.
- [engine/AGENTS.md](engine/AGENTS.md) — Boundary between OpenSky flight/hardware code and vendored LGPL JSBSim.
- [engine/src/AGENTS.md](engine/src/AGENTS.md) — 120 Hz JSBSim adapter, `single_piston_v1` systems, geodesy, and USB yoke/Saitek/OpenTrack I/O.
- [engine/tests/AGENTS.md](engine/tests/AGENTS.md) — Engine unit tests (`-UNDEBUG`/`/UNDEBUG` invariant) and regression gates.
- [builder/AGENTS.md](builder/AGENTS.md) — Region pack bakers, city/road/vegetation pipelines, and `test_pack.py` validation.
- [protocol/AGENTS.md](protocol/AGENTS.md) — Shared C++/Python `.nspack` binary format and backward-compatibility rules.
- [tools/AGENTS.md](tools/AGENTS.md) — 3D/atlas asset generators, Windows/Debian packagers, profilers, and promo video tools.
- [game/AGENTS.md](game/AGENTS.md) — Shipped aircraft manifest rules, runtime PBR/model/UI/weather assets, and provenance.
- [packaging/AGENTS.md](packaging/AGENTS.md) — Linux desktop integration metadata synchronized with `tools/package_deb.py`.
- Architecture & system references: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) · [docs/SYSTEMS.md](docs/SYSTEMS.md) · [docs/WEATHER.md](docs/WEATHER.md) · [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)

---

## 1. Product Loop & Ownership Invariants

- **Free-roam VFR sandbox:** The player owns one Cessna 172S, starts at Castejón de Sos (`ES-0205`), and discovers the world by flying. Missions, jobs, and permanent parking purchases are outside this loop.
- **Temporary base parking:** A landing can establish a temporary base only after the aircraft parks clear of the runway and the save succeeds. Boarding starts at the saved stand. Preserve the aircraft's position, heading, condition, fuel, and logbook across restarts. Leaving before a successful park keeps the previous base, and a failed park must be retryable.
- **Informational World map:** Map browsing, airport selection, landmarks, and route planning are informational. They never relocate the aircraft. Instant relocation, slew, and staging belong strictly in explicit QA and replay modes. A newly installed region adds places to explore without changing ownership or saved parking.

## 2. Simulation Clock & Self-Contained Weather Model

- **Single simulation clock:** Weather, aircraft, and scenery share one simulation clock with a fixed start date (`09:00 UTC` on `15 July 2026`). Gameplay can pause (`Esc`) and accelerate forward (`P`). Keep UTC astronomical sunlight and the short night, including sunset and sunrise. Rendering consumes simulation time and never advances it.
- **Self-contained weather:** No runtime weather feeds, Open-Meteo, or external weather inference. Keep elevation and coastline data bundled with the climate model. IGN PNOA streaming is a scenery input and has no role in the weather solver.
- **Published snapshots & QA-only inputs:** Represent current and historical weather from a published in-game snapshot. Label its source as `Default`, `Dynamic`, or `Manual`. Manual weather, `set_solver_seed`, `set_season`, `set_slot`, `set_regime`, and `wx_advance` are QA or replay inputs. The player has no weather, season, time-of-day, or solver grid settings.
- **Coherent Iberian R0/R1 model:** Use one `RegionalAtmosphere` and one coherent `WeatherPublication` for World, flight, diagnostics, and weather outlook. Keep its sun, simulation time, season, slot, regime, source, forcing, summary, climate, seed, step size, grid, solved time, generation, region, `map`, `local_map`, local field, and handoff consistent. Ship the fixed Iberian R0 domain (`domain_id_="ALL"`) and its coarse climate terrain (`game/assets/weather/iberia_etopo60.png`) with the base game. A single scenery pack must get the same R0 weather as a full install; packs supply detailed scenery and R1 terrain.
- **Air masses & emergent precipitation:** Drive the regional climate with offline Atlantic, North African, and Mediterranean air masses. Let seasonal wind, temperature, and moisture contrasts propagate through the solver. Keep precipitation emergent from transport, condensation, and surface exchange.
- **Terrain-adaptive mesh & boundary blend:** The mesh uses a coarse R0 regional field and an aircraft-local R1 tile with eight logarithmically spaced vertical levels from 10 to 4,500 m AGL. Rugged terrain earns finer horizontal spacing than flat ground. Retain the blend at the R0/R1 boundary for wind, cloud, turbulence, and precipitation. Diagnostics should read the published blend and discard trails when the terrain origin changes.
- **Volumetric clouds & outlook:** Preserve evolving volumetric clouds and the coupling between winds, pressure, terrain lift, temperature, moisture, and precipitation. `WeatherOutlook` projects the current state at +1, +3, and +5 simulation minutes under fixed inputs. Show when a selected airfield is outside coverage.
- **Visual-only settings:** Cloud quality and windshield FX quality affect visual buffers only. The windshield setting adjusts the water-film resolution and applies to side and rear panes at their documented ratios. It does not configure the atmospheric mesh or change the weather sampled by JSBSim.

## 3. Hardware & Tiered Quality Philosophy (iGPU Balanced + dGPU High/Ultra)

- **Balanced (`F1`) — iGPU baseline:** Sustaining **60 FPS or better with controlled temperatures on AMD Radeon Renoir** is a non-negotiable baseline, using adaptive internal scene resolution (`36–100%`) and top visual craftsmanship: baked 10-TOD lighting/shadows/AO, crisp PNOA orthophotos, authentic regional buildings and roofs, clean continuous road geometry, natural-scale canopies, and native-resolution cockpit instruments. Avoid full-resolution depth copies and SSAO on `F1`, and avoid real-time shadow maps for large populations of alpha-tested foliage. (`High` `F2` and `Ultra` `F3` target dedicated GPUs and are not bound to 60 FPS on iGPU.)
- **High / Ultra (`F2` / `F3`) — Dedicated GPU tier:** Bumping up quality MUST deliver genuinely **much higher quality assets, 3D architectural models (roofs, eaves, balconies, shutters, chimneys, landmarks), real 3D multi-species vegetation, higher-detail road/curb/surface work, higher-resolution textures/atlases, denser volumetric clouds, and richer lighting/windshield/water FX** — never merely higher render scale or draw distance on identical flat boxes and uniform blobs.
- **Strict isolation:** Adding High/Ultra assets, meshes, or shader passes MUST NEVER regress `F1` frame times, draw call counts, or VRAM budgets.

## 4. Regional Scenery & Depth-Over-Breadth Mandate

- **Depth over breadth:** Do not produce lots of thin, generic region packs. Every region pack must have very high local attention to detail across **architecture, road styles, vegetation, landmarks, and terrain harmony**.
- **Place-specific architecture:** Use place-specific references for regional houses and landmarks (matching recurring form, materials, roof character, eaves, openings, and scale). Scope styles by actual terrain and settlement type so they do not spread indiscriminately across a large pack. Clamp heritage-zone height outliers so modern multi-story blocks do not spawn inside historic villages.
- **Regional road & street styles:** Roads must hug terrain slopes cleanly with continuous mitered joins and embankment skirts (zero hillside triangle gaps). Differentiate regional road and street treatments (historic village stone/cobble lanes, urban avenues/boulevards, coastal promenades, rural tracks, national highways) with appropriate markings and verges.
- **Habitat-accurate vegetation:** Choose crown types, trunks, and species mixes by habitat and elevation (e.g., Atlantic oak/beech in the Basque Country; maritime pine/cork oak on the Catalan coast; willow/palm/delta scrub in the Ebro Delta; Scots pine/mountain pine/silver fir in the Pyrenees). Preserve placement supported by LiDAR or land cover: valid zero-canopy LiDAR pixels must remain clear, and exclusions for water, runways, roads, and building footprints are mandatory. Record whether a species distribution is observed or a visual approximation.
- **Prohibited visual shortcuts:**
  - Never plaster sterile office/apartment window grids across rural or historic villages.
  - Never rely on flat shader color tints over generic geometry/atlases as a substitute for authentic regional materials and silhouettes.
  - Never ship gapped/floating road ribbons, out-of-scale modern towers in medieval cores, uniform puffball trees, procedural blotches, street paver grids, or heavy rock stripes.
- **Natural scale & maps:** Target ~50° vertical cockpit FOV, mature tree canopies ~6–13.5 m, and road vehicles ~3.2 m. Use interlocking canopy silhouettes, soft under-canopy shadows, understated terrain grain within ±12% under 1 km, and consistent haze across terrain, buildings, roads, trees, and runways. Use baked `.relief.png` sidecars in World with a shared palette, uploaded once with mipmaps. Use IGN PNOA orthophotos in flight and prioritize `L7–L9` streaming near the aircraft.
- **Compatibility & provenance:** Keep new reference-based art original. Retain attribution for imagery, footprints, terrain, and reusable assets. Prefer upgrades that read with installed packs; if a change requires a rebake, document which sidecars are affected and keep readers for earlier formats.

## 5. Runtime, Persistence, and Performance

- **Platforms & builds:** Develop the C++20 / OpenGL 4.6 runtime on Linux/X11/GLX and keep the native Windows/WGL path usable. Build on Linux with `make -C sim_engine -j"$(nproc)"` and launch `./run_sim.sh` from the repository root (`CMAKE=/path/to/cmake` when needed). For native Windows, use the CMake/Ninja workflow in [README.md](README.md) and launch the built executable with its runtime DLLs.
- **Ownership, saves & JSBSim:** `AircraftSession` owns fleet rules. `fleet_profile` validates and writes saves atomically. Retain old readers (including v1–v4) and preserve unreadable saves. Scripted runs use isolated profiles. Keep JSBSim at 120 Hz, dynamically linked under LGPL.
- **Jobs & packs:** Terrain jobs hold immutable `PackReader::WorldFrame` snapshots. Centralize region transitions and reject stale terrain and weather results before publication. Keep pack formats in `protocol/` and producers in `builder/`. Store generated packs, captures, caches, and temporary bakes outside tracked source.
- **Budgets & scheduling:** Use `F1–F3` (`Balanced` adaptive / `High` / `Ultra`) to control internal scene resolution and asset/shader tiers, fit the native window to the monitor work area, and aim for at least 720p logical space on HiDPI displays. Prefer baked lighting, inexpensive shader approximations, and offline/startup texture synthesis. Bound street traffic density by segment length. Bake night lighting across DSM slices at 0, 5, and 10 m. Schedule expensive sky and reflection work for significant weather changes or at most 0.5 Hz. Treat 60 fps video output and 60 fps runtime performance as separate measurements.

## 6. Branching, Releases & Separate Terrain Pack Distribution

- **Branching & versioning:** `main` tracks the latest released simulator. Active development lives on `prerelease/<next-version>`. `sim_engine/src/opensky_version.hpp` (`OPENSKY_VERSION_STRING`) is the single source of truth for the simulator version and MUST remain strict `X.Y.Z` semver (required by `CMakeLists.txt`).
- **Separate terrain pack releases:** Terrain and regional scenery packs ship as **independent versioned releases** separate from core simulator releases (each with its own version, release notes, checksums, compatibility note, and showcase video). The Aragón baseline remains bundled with the core simulator.
- **Release artifact hygiene:** Keep only the latest release `.zip` and `.deb` packages locally in `dist/` and on GitHub Releases. Prune superseded `.zip`/`.deb` archives while preserving release tags, release notes, and showcase media.
- **Release performance gate (mandatory):** Every simulator release AND every terrain pack release MUST comply with **>= 60 FPS and controlled temperatures on this device (AMD Radeon Renoir iGPU) in `Balanced` (`F1`) mode**, verified by live `--quick-profile --graphics-profile balanced` measurements before release.
- **Release videos (mandatory):** Every simulator release AND every terrain pack release needs a promo video showcasing its player-observable additions (or corrected behaviors for bug fixes). Capture on the native GPU at Ultra, 200% terrain LOD radius, and IGN PNOA orthophotos in flight. Export vertical (`1080×1920`) at 60 fps with short, large League Spartan captions checked at phone size, audible stereo in-game audio under an original or properly licensed soundtrack, and readable IGN PNOA + JSBSim credits. For weather footage, label source, location, simulation interval, and any Manual QA fixtures, and distinguish solver advances from cuts/repeated frames/playback speed. Check duration, frame rate, dimensions, stereo audio, attribution, and intended shots before handoff.

## 7. Verification & Visual QA

- **Visual changes:** Capture live GPU screenshots with `--autotest` on the target platform and compare the same locations against cockpit, aerial, or local reference material.
- **Performance comparisons:** Use comparable terrain residency and settings; report mean FPS, frame time p95, and whether the capture crossed a region boundary. Prior evidence is in [docs/2026-11-23_opensky-engine-audit.md](docs/2026-11-23_opensky-engine-audit.md) and [docs/2026-11-23_flight-weather-audit.md](docs/2026-11-23_flight-weather-audit.md).
- **Automated checks:** Run engine unit tests (`test_flight_and_systems`, `test_geo_and_pack`), `--runtime-check`, and `builder/test_pack.py` for pack changes.

## 8. Licenses and Provenance

Use openly licensed or documented assets and follow [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md). Approved sources include IGN Spain PNOA / MDT05 / MDT25 / INSPIRE Hidrografía (CC BY 4.0), ICGC Referencial Topogràfic Territorial (CC BY 4.0, kept in separate sidecars from ODbL files), OurAirports (Public Domain), OpenStreetMap (ODbL 1.0 share-alike), Poly Haven (CC0), NOAA NCEI ETOPO 2022 (CC0), and Natural Earth (Public Domain). Esri imagery, GPL aircraft models, configurations or textures, and assets without documented redistribution terms are strictly prohibited.
