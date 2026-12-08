# P2002 Sierra flight-model test results

Measured through the dynamically linked `libJSBSim.so` (JSBSim `1.3.4`) against
`build/p2002_sierra/flight` (600 kg gross, clean configuration, 537 m field
elevation, mixture leaned as the `rotax_912_uls_v1` profile commands it).

## 0.3.7.1 update

| Item | Before | After | Target / POH |
|---|---|---|---|
| Pitch step, +0.2 stick / 2 s | +24.4 deg, 16.0 deg/s peak | **+19.6 deg, 12.8 deg/s peak** | Damped, comparable to the 172S (15.6 deg/s) |
| Moments of inertia (kg m2) | 355 / 495 / 770 | **455 / 720 / 975** | Dimension-scaled from the validated 172S inertias |
| Stabilator travel | -23 / +17 deg | **-16 / +12 deg** | Full authority at full stick, flyable gradient |
| Parked attitude | 1.25 deg nose-high | **0.55 deg nose-high** | Level stance on the authored gear |
| Main gear spring | 2150 lb/ft | **2750 lb/ft** | Static compression matched to the load split |
| Climb at full throttle | (unreliable test) | **4.4 m/s (870 fpm)** at 70-80 KCAS | ~4.5 m/s engineering target |
| Maximum level speed | (unreliable test) | **117.7 kt CAS at 84 hp** | ~120 kt |
| Roll step, +0.3 aileron | 11.7 deg/s | 11.7 deg/s | 40-45 deg/s at full aileron |

The engine, propeller and drag polar were **not** changed: measured climb and
level speed already match the POH, so there is no power deficit at the JSBSim
level. Part-throttle is nonlinear (75% lever is ~43% of rated power), which is
standard JSBSim manifold-pressure behaviour rather than a Sierra-specific loss.

## Remaining work

- The VSPAERO polar is still the only aerodynamic dataset; separated-flow,
  ground-effect and slipstream terms remain engineering estimates.
- Re-run the in-game acceptance captures after the inertia and stabilator
  changes (see `FLIGHT_MODEL_VALIDATION.md`).
