# OpenSky P2002 Sierra `0.2.0-beta` (Standalone Aircraft Add-On)

`OpenSky-Aircraft-p2002_sierra-0.2.0-beta.zip` is an independent, user-installable aircraft add-on for OpenSky VFR. It installs into the per-user aircraft directory and never modifies or replaces base-game files.

**Promo video:** [OpenSky-Aircraft-p2002_sierra-0.2.0-beta-promo.mp4](https://github.com/BeamAudio/OpenSky/releases/download/aircraft-p2002-sierra-0.2.0-beta/OpenSky-Aircraft-p2002_sierra-0.2.0-beta-promo.mp4) (`1080×1920`, `60 fps`, `H.264`, `50.0 s`, `129,068,305` bytes, SHA-256 `c6a5f802cdfd12f3d98289e9f0f64a7a3f6410310d0e403b16ef73d84f0a688c`, `48 kHz` stereo `AAC`; F3 Ultra daylight showcase starting cold-and-dark at `ES-0205` with systems startup, `AvionicsStack` glass GPS/autopilot checks, and Pyrenean departure).

## Release Artifact & Compatibility

- **Archive:** [OpenSky-Aircraft-p2002_sierra-0.2.0-beta.zip](https://github.com/BeamAudio/OpenSky/releases/download/aircraft-p2002-sierra-0.2.0-beta/OpenSky-Aircraft-p2002_sierra-0.2.0-beta.zip) (`13,367,520` bytes / `12.7 MiB`; full digests in `SHA256SUMS.txt`)
- **SHA-256:** `C50FCA6FB1A0A782A549B8B3D8ACF613E84BD0F2AF5C7F629B78E6E809B573E1`
- **Package ID / Format:** `p2002_sierra` (`opensky-aircraft` format version `2`, `rotax_912_uls_v1` 14 V systems profile)
- **Minimum Simulator Version:** OpenSky VFR [0.3.7](https://github.com/BeamAudio/OpenSky/releases/tag/v0.3.7) (see the [core release notes](https://github.com/BeamAudio/OpenSky/blob/v0.3.7/docs/RELEASE_0.3.7.md/v0.3.7))
- **License / Provenance:** Original geometry, cockpit art, and calibrated JSBSim model (`CC0-1.0`); manufacturer references are not redistributed.

## What Changed from `0.1.0-alpha` to `0.2.0-beta`

1. **Calibrated Rotax 912 ULS FDM & Ground Strut Damping (`aero/build_flight_model.py`):**
   - Fixed JSBSim `FGTrim` `udot` non-convergence (`ixx = 1.14` reflected prop+gearbox+flywheel inertia and `minmp = 10.8` INHG so idle holds cleanly under `FGPropulsion::GetSteadyState()`).
   - Fixed rudder yaw/side-force signs, calibrated cruise-pitched propeller `C_THRUST`/`C_POWER` tables, Rotax automatic mixture curve, baseline drag, and roll authority.
   - Calibrated tricycle strut spring and critical damping coefficients (`NOSE 1550/195`, `LEFT_MAIN`/`RIGHT_MAIN 2150/285`) alongside simulator ground-balance fixes so the airframe remains level in `15 kt` crosswinds and during grass taxi (`test_ground_balance_and_damping`).
2. **Centered Glass GPS, COM/NAV, 2-Axis Autopilot & XPDR (`AvionicsStack`):**
   - Integrated `AvionicsStack` into `cockpit.glb` (`9,091,848` bytes), `aircraft.ini`, and OpenSky's clickable 3D cockpit hotspots with 14 V bus scaling (`turn coordinator` / `autopilot` / `moving map`).
3. **Cobalt Blue & Copper Metallic Livery + PBR Bubble Canopy (`visual/build_cockpit.py`, `integration/aircraft.ini.in`):**
   - Added declarative airframe flags (`has_wipers = false`, `canopy_continuous = true`, `starts_cold_and_dark = true`, `registration = EC-P20`), 17 explicit `material.*` PBR detail classes, riveted aluminum Cobalt Blue + Copper Metallic fuselage coachlines (`u_ac_livery = 2.0`), bubble-canopy floor bounce lighting, and continuous canopy rain LUTs (`512×2048 RGBA`).
4. **AircraftEditor (`tools/aircraft_editor.py`) Workflow:**
   - Verified round-trip editing, unit-aware metric JSBSim XML inspection (`M2`/`M`/`KG`), subdirectory `flight_model_dir = flight` preservation, GLB node/material inspection, and standalone packaging (`tools/package_aircraft.py`).

## Observed Flight-Model Metrics (JSBSim 1.3.4 via `FlightModel`)

| Check | Observed `0.2.0-beta` | Target / POH |
|---|---|---|
| Airborne trim (`FGTrim`) | Converges at 78 kt & 105 kt (30 s hands-off `peak q = 0.0 deg/s`) | Convergent |
| 75% cruise (73.9 hp, 537 m) | **115.6 KTAS** (`5,566` engine RPM, `5.5 gph`) | ~113 KTAS |
| Full-throttle climb (70 KCAS, 537 m) | **+4.24 m/s** (`834 fpm`, `5,613` RPM) | ~4.5 m/s |
| Idle glide (64 KCAS) | **L/D 13.07** (`-2.68 m/s` sink) | 12.8 |
| Clean power-off stall | **41.2 KCAS** | 41 KCAS |
| Full aileron roll (78 kt) | **+44.6 deg/s** peak | ~40–45 deg/s |
| Rudder +0.3 (78 kt) | **+5.5 deg/s** yaw right (`beta -4.2 deg`) | Nose right |
| Rotax cold start (`--sierra-cold-start`) | `systems=1`, `JSBSim=1`, `2,806` engine RPM after 2 s | Pass |
| 15.5 kt crosswind parked & taxi (`test_ground_balance_and_damping`) | Static roll `< 2.0°`, taxi roll `< 2.2°`, all wheels planted (`wow=111`) | Level & stable |
| Renoir `Balanced` (`F1`) release gate (`--aircraft p2002_sierra --quick-profile`) | `pyrenees` **69.4 FPS** (`p95 19.33 ms`) · `zaragoza` **63.8 FPS** (`p95 19.51 ms`) · `mediano` **69.7 FPS** (`p95 18.89 ms`) · `stress_350kt` **70.9 FPS** (`p95 18.31 ms`), `69–87 °C` | `>= 60 FPS` |

## Installation

1. Close OpenSky VFR.
2. Extract `OpenSky-Aircraft-p2002_sierra-0.2.0-beta.zip` so `p2002_sierra/aircraft.ini` lives at:
   - **Linux:** `~/.config/opensky-vfr/aircraft/p2002_sierra/aircraft.ini`
   - **Windows:** `%APPDATA%\opensky-vfr\aircraft\p2002_sierra\aircraft.ini`
3. Verify discovery and fly:
   ```bash
   ./sim_engine/OpenSky --list-aircraft
   ./sim_engine/OpenSky --aircraft p2002_sierra
   ```
