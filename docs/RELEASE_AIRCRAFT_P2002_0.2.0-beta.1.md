# OpenSky P2002 Sierra `0.2.0-beta.1` (Standalone Aircraft Add-On)

`OpenSky-Aircraft-p2002_sierra-0.2.0-beta.1.zip` is an independent, user-installable aircraft add-on for OpenSky VFR. It installs into the per-user aircraft directory and never modifies or replaces base-game files.

## Release Artifact & Compatibility

- **Archive:** `OpenSky-Aircraft-p2002_sierra-0.2.0-beta.1.zip` (`13,370,591` bytes / `12.7 MiB`)
- **SHA-256:** `960FCEDFBE07D13FCA4F3D9CAF981C796FDD2B1B69C412A4A06007648AC153C2`
- **Package ID / Format:** `p2002_sierra` (`opensky-aircraft` format version `2`, `rotax_912_uls_v1` 14 V systems profile)
- **Minimum Simulator Version:** OpenSky VFR `0.3.7` (verified against `0.3.7.1`)
- **License / Provenance:** Original geometry, cockpit art, and calibrated JSBSim model (`CC0-1.0`); manufacturer references are not redistributed.

## What Changed from `0.2.0-beta`

1. **Pitch handling (`aero/build_flight_model.py`):**
   - Moments of inertia raised from `355/495/770` to `455/720/975 kg·m²`, dimension-scaled from the validated 172S values. The old figures were below any plausible light-aircraft radius of gyration.
   - Stabilator travel reduced from `-23/+17°` to `-16/+12°`. A `+0.2` stick pull over two seconds now produces `+19.6°` of pitch at a `12.8°/s` peak instead of `+24.4°` at `16.0°/s`.
2. **Parked stance:**
   - Main gear springs raised from `2150/285` to `2750/320 lb/ft` (spring/damping). The aircraft now rests at `0.55°` nose-high instead of `1.25°`, with the nose wheel on the ground.
3. **Verified, unchanged:** engine, propeller, and drag polar were not modified. Full-throttle climb measures `4.4 m/s` (`870 fpm`) at `70-80 KCAS` and maximum level speed `117.7 kt`, matching the flight manual (~`4.5 m/s`, ~`120 kt`). Roll authority is unchanged (`11.7°/s` at `0.3` aileron, `~42°/s` at full aileron).

Showcase media: the [`0.2.0-beta` promo video](https://github.com/BeamAudio/OpenSky/releases/download/aircraft-p2002-sierra-0.2.0-beta/OpenSky-Aircraft-p2002_sierra-0.2.0-beta-promo.mp4) remains representative; this update contains no visual changes.

## Installation

1. Close OpenSky VFR.
2. Extract the archive so `p2002_sierra/aircraft.ini` lives at:
   - **Linux:** `~/.config/opensky-vfr/aircraft/p2002_sierra/aircraft.ini`
   - **Windows:** `%APPDATA%\opensky-vfr\aircraft\p2002_sierra\aircraft.ini`
3. Verify discovery with `./sim_engine/OpenSky --list-aircraft` (or `OpenSky.exe --list-aircraft`).

## Verification

- `--list-aircraft` reports `p2002_sierra  OpenSky P2002 Sierra  rotax_912_uls_v1`.
- `test_flight_and_systems` passes, including `Ground balance & strut damping in 15 kt crosswind + taxi for C172S & P2002`.
- The Renoir `Balanced` (`F1`) gate from `0.2.0-beta` (`69.4 FPS`, `p95 19.33 ms` at `pyrenees`) is unchanged: this update touches no models, textures, or shaders.
