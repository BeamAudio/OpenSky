# engine/src/ Guidelines

`engine/src/` implements the deterministic flight simulation bridge, piston systems, geodesy, and physical flight hardware adapters.

## File Inventory

- `flight_model_jsb.*` — JSBSim executive wrapper, aircraft/engine package binding, 120 Hz fixed-step integration, weather/control transfer, and scenery ground callback.
- `c172_systems.*` — Piston aircraft systems. `single_piston_v1` models the fuel selector/tanks, 28 V electrical bus, starter, mixture, oil, carburetor heat/icing, sump water and wear; `rotax_912_uls_v1` models the carbureted 912 ULS with dual ignition circuits, choke, automatic mixture, 14 V / 18 A generator, coolant thermals and geared prop RPM.
- `geo_math.hpp` — WGS84, ENU local-distance, and geodetic math helpers shared with tests and runtime.
- `flight_yoke.*` — Multi-device USB yoke, rudder pedal, and throttle quadrant discovery, calibration, deadzone/S-curve, and Linux `evdev` input.
- `saitek_panels.*` — Saitek/Logitech Pro Flight Switch, Multi, and Radio panel HID enumeration and report codecs (`SetupAPI`/`hid.dll` on Windows, `hidraw` on Linux).
- `opentrack_udp.*` — OpenTrack head-tracking UDP listener and pose conversion.

## Strict Invariants

1. **120 Hz fixed-step physics:** `flight_model_jsb.*` advances JSBSim strictly in fixed 120 Hz steps driven by `SimulationClock`; never introduce variable-dt integration or render-rate coupling.
2. **Supported aircraft envelope:** Enforce one piston engine, one propeller, two fuel tanks, and at least three gear units for both native profiles (`single_piston_v1` and format 2 `rotax_912_uls_v1`).
3. **Pure-function hardware decoders & selftests:** Keep `saitek_panels.*` and `flight_yoke.*` report decoders deterministic and covered by `run_selftest()` (exercised by `--runtime-check`).
4. **Non-blocking HID I/O:** Windows HID reads MUST use overlapped/non-blocking I/O so an idle or disconnected panel never stalls rendering.
5. **No GPL aircraft assets:** Never import or reference GPL-licensed aircraft configurations or flight-model XMLs.
