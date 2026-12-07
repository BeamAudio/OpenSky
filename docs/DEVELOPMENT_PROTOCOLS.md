# OpenSky VFR Development & Agent Protocols

This document defines the mandatory engineering procedures, module boundaries, and verification gates for human contributors and coding agents working on OpenSky VFR. It complements the project constitution in [AGENTS.md](../AGENTS.md) and the per-directory `AGENTS.md` guides.

---

## 0. Lean & Visually Simple Codebase Principle

- **Optimize for instant onboarding:** Keep the codebase as lean and visually simple as possible—flat, direct, self-contained modules with obvious control flow and minimal indirection so developers and agents know where and how to write for it in minutes rather than weeks.
- **No unnecessary abstraction:** Prefer plain structs, direct function calls, and short single-purpose files over deep class hierarchies, template magic, or wrapper layers.

---

## 1. Module Boundaries & Size Discipline

- **Target size:** Keep each `.cpp`, `.hpp`, and `.glsl`/`.frag` module focused on one responsibility and under **~1,000 lines** (exceptions require a clear architectural justification).
- **Never dump new features into `main.cpp`:** `main.cpp` is strictly an entry-point wrapper (`resolve_windows_working_root`, `parse_app_cli`, `SimApp::run`).
  - CLI parsing and `AppConfig` belong in `sim_engine/src/app_cli.*`.
  - Application lifecycle, runtime orchestration, and the interactive loop belong in `sim_engine/src/sim_app.*`.
  - Automated QA modes (`--selftest`, `--weather-map-timelapse`, `--quick-profile`, `--region-test`, `--replay`, `--topdown`, `--airport-qa`, `--autotest`) belong in `sim_engine/src/qa_modes.cpp`.
  - Scripted promo video sequences (`--promo-clip`) belong in `sim_engine/src/promo_capture.cpp`.
- **Aircraft & cockpit boundaries:**
  - `aircraft_hud.*` owns lifecycle, state, and 2D HUD rendering.
  - `aircraft_flight_control.cpp` owns flight assist, autopilot, hardware input polling, physics stepping, and structural breakup/collisions.
  - `aircraft_avionics.cpp` owns GNS 430 / Davtron / steam-gauge texture synthesis.
  - `aircraft_rain_fx.cpp` owns windshield/canopy rain simulation, wipers, and precipitation streaks.
  - `aircraft_renderer.cpp` owns 3D GLB drawing, damage rigging, shadow rendering, and parked aircraft.
  - `cockpit_interaction.cpp` owns 3D clickable cockpit hotspots and pointer projection.
  - `debug_overlays.cpp` owns profiler/physics/weather debug overlays.
- **Shader modularity:** Use `#include "file.glsl"` (resolved relative to the including shader by `sim_engine/src/gl_loader.cpp`) to keep complex fragment shaders like `aircraft.frag` split into cohesive `.glsl` modules.
- **Build system sync:** Every `.cpp` added to or removed from `sim_engine/src/` or `engine/src/` MUST be updated identically in both `sim_engine/Makefile` and root `CMakeLists.txt` in the same commit.

---

## 2. Agent Execution Protocol

1. **Read before editing:** Read root `AGENTS.md`, this file, and the local directory's `AGENTS.md` before modifying any subsystem.
2. **Grep all callers:** Before changing any shared function, struct, uniform, or manifest key, search all call sites across `sim_engine/`, `engine/`, `builder/`, and `tools/`.
3. **Preserve tier isolation:** `F2` (`High`) and `F3` (`Ultra`) enhancements MUST NEVER regress `F1` (`Balanced`) frame times, draw calls, or VRAM budgets.
4. **Update docs with structure changes:** If you add/split modules, CLI flags, manifest keys, or sidecar formats, update the relevant `AGENTS.md` and `docs/` in the same change.
5. **Report exact evidence:** Only report builds, tests, or captures as passing if you ran them after your final edit and observed all cases pass. Explicitly state anything skipped or unverified.

---

## 3. Mandatory Pre-Merge Verification Matrix (Definition of Done)

| Domain | Mandatory Checks |
|---|---|
| **`engine/` (flight, systems, geodesy, pack)** | Compile and pass `test_flight_and_systems` (`make -C sim_engine flight-test`) and `test_geo_and_pack` (both built with `-UNDEBUG` / `/UNDEBUG`). |
| **`sim_engine/` (runtime C++ / shaders)** | Clean Linux build `make -C sim_engine -j"$(nproc)"`; `Makefile` ↔ `CMakeLists.txt` source-list sync; `./sim_engine/OpenSky --runtime-check` (and `--runtime-check-gpu` when display is available). |
| **Visual / shader changes** | Live GPU `--autotest` captures on target hardware comparing `F1`/`F2`/`F3` without regressions. |
| **Performance-sensitive / release changes** | AMD Radeon Renoir `Balanced` (`F1`) gate: `--quick-profile --graphics-profile balanced` sustaining **>= 60 FPS mean** and controlled temperatures (`<= 90 °C`). |
| **Weather solver / QA** | `WeatherSource::Manual` strictly isolated to QA/replay/promo; R0/R1 consistency preserved (`--outlook-check` / runtime checks). |
| **Aircraft add-ons** | `tools/package_aircraft.py` validation + staged re-validation; zero `@shared/` references; `min_sim_version` set; running-engine level-flight calibration (never JSBSim `do_trim()` on 0-RPM piston engines). |
| **Region packs** | `builder/test_pack.py` pass; `<region_id>_style.json` + PBR atlas sidecars present; strict license separation (ODbL vs CC BY 4.0). |

---

## 4. Non-Realtime `F3` Ultra Promo Capture & Website Sync Protocol

- **Vertical 60 fps social-media format:** All release and feature promo videos MUST be exported **vertical `1080×1920` (`9:16`) at 60 fps** for social media distribution, opening and closing with the animated [opensky.jpg](../opensky.jpg) logo via `tools/finish_50s_promo.py` + `tools/promo_branding.py`, including explanatory HUD overlays and 3D feature explainer renders (`tools/promo_3d_explainers.py`) for non-visible systems (120 Hz JSBSim, CDLOD streaming, 8-level weather solver), audible stereo in-game audio + energetic original score, and readable IGN PNOA + JSBSim credits.
- **Non-realtime `F3` Ultra capture (iGPU laptops):** Capture loops MUST advance simulation, physics (`120 Hz` via `2 × 1/120 s` substeps), weather, and streaming/fade timers by a **fixed `1/60 s` step per output frame**, completely decoupled from wall-clock elapsed time (`fixed_capture = true` in `AsyncTerrainStreamer::begin_frame`).
- Never allow wall-clock render stalls to skip terrain crossfades, desynchronize audio timelines, or drop weather solver steps during scripted capture.
- **GitHub Pages sync:** At every release or vlog update, run `python3 tools/sync_website_github.py --check` (automated in `.github/workflows/pages.yml` on `release` events and `main` pushes) so the website's downloads, release cards, and vertical 60 fps reels stay synchronized with GitHub.
