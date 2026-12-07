# P2002 Sierra flight-model test results (`0.2.0-beta`)

Tested through OpenSky's `FlightModel` + dynamically linked `libJSBSim.so` (JSBSim `1.3.4`) against `build/p2002_sierra/flight` (`600 kg` gross, sea-level standard atmosphere, `537 m` field elevation, clean configuration).

| Test | `0.2.0-beta` Result | Target / POH |
|---|---|---|
| Built-in trim (`FGTrim`, 78 kt / 537 m) | **PASS** (`thr 0.68`, `trim -0.076`, `vs 0.00 m/s`) | Convergent |
| Built-in trim (`FGTrim`, 105 kt / 537 m) | **PASS** (`thr 0.84`, `trim -0.214`, `vs 0.00 m/s`) | Convergent |
| Hands-off 30 s (78 kt & 105 kt) | `78.0 -> 78.0 kt`, `105.0 -> 105.0 kt`, `537 -> 537 m`, `peak q 0.0 deg/s` | Stable |
| 75% cruise (`73.9 hp`, 537 m) | **115.6 KTAS** (`112.5 KCAS`, `5,566` engine RPM, `5.5 gph`) | ~113 KTAS |
| Full-throttle level (537 m) | **121.4 KTAS** (`5,809` engine RPM, `83.9 hp`) | ~120 KTAS |
| Full-throttle climb (66 / 70 KCAS, 537 m) | **+4.19 m/s** (`825 fpm`) / **+4.24 m/s** (`834 fpm`) | ~4.5 m/s |
| Idle glide (64 KCAS) | **L/D 13.07** (`-2.68 m/s` sink, `2,116` RPM) | 12.8 |
| Power-off stall (idle, level) | **41.2 KCAS** | 41 KCAS |
| Aileron `+1.0` (78 kt, 1.5 s) | **+44.6 deg/s** peak roll rate, `+56.3 deg` bank | ~40–45 deg/s |
| Rudder `+0.3` (78 kt, 2 s) | **+5.5 deg/s** yaw rate (nose right), `beta -4.2 deg` | Nose right |
| Elevator `+0.2` / `-0.2` (pilot pull `+`) | `q +6.8 deg/s` (`pitch +13.0 deg`) / `q -5.7 deg/s` (`pitch -4.3 deg`) | +pull = nose up |
| Rotax cold start (`--sierra-cold-start`) | `systems=1`, `JSBSim=1`, `2,806` engine RPM, `0.85 gph` after 2 s | Pass |

## Key Fixes Applied in `0.2.0-beta`

1. **Fixed `FGTrim` `udot` non-convergence:** Reflected prop + gearbox + Rotax flywheel inertia (`ixx = 1.14 SLUG*FT2`) and `minmp = 10.8 INHG` prevent `FGPropulsion::GetSteadyState()` (`dt = 0.5 s`) from stalling the engine at `throttle = 0.0`.
2. **Calibrated Rotax 912 ULS + fixed-pitch prop:** Updated cruise-pitched `C_THRUST`/`C_POWER` curves and Rotax automatic mixture curve (`FAR ~0.078`), bringing 75% cruise to `115.6 KTAS` and climb to `+4.24 m/s`.
3. **Corrected control signs & roll authority:** Fixed rudder yaw/side-force signs to match JSBSim's `+right pedal = +yaw` convention and tuned aileron authority (`0.125`) for `+44.6 deg/s` roll rate.
