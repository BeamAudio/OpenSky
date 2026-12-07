# P2002 Sierra iGPU performance validation (`0.2.0-beta`)

Device: AMD Radeon Graphics (`radeonsi, renoir`, ACO, DRM 3.61), OpenGL 4.6, 1920×1080 output.
Simulator: OpenSky 0.3.7 local build, `--aircraft p2002_sierra`.
Command:

```bash
./sim_engine/OpenSky --aircraft p2002_sierra --quick-profile .build/qa_p2002_f1 --graphics-profile balanced --uncapped-profile
```

## Measured (`Balanced F1`, uncapped route profile)

| Route | Frames | Mean FPS | Mean Frame Time | p95 | Max | Gate (`>= 60 FPS`) |
|---|---|---|---|---|---|---|
| `pyrenees` | 239 | **69.4** | 14.41 ms | 19.33 ms | 21.96 ms | **PASS** |
| `zaragoza` | 239 | **63.8** | 15.67 ms | 19.51 ms | 25.69 ms | **PASS** |
| `mediano` | 239 | **69.7** | 14.34 ms | 18.89 ms | 20.82 ms | **PASS** |
| `stress_350kt` | 239 | **70.9** | 14.11 ms | 18.31 ms | 21.33 ms | **PASS** |

- APU/package temperature logged during capture: **69–87 °C**.
- Note: initial `p95 = 18.31–19.51 ms` and `max = 20.82–25.69 ms` measurements reflect `--quick-profile` after the `0.3.7` terrain-ahead lookahead prefetch and ground-balance updates.
- `F3 Ultra` cockpit (`--cockpit-qa`) and scenic captures (`ultra-benasque.png`, `ultra-la-seu-durgell.png`, `ultra-picos-de-europa.png`, `ultra-ria-de-vigo.png`) were visually inspected for cockpit PBR detail classes (`17` explicit `material.*` entries across `25` cockpit materials), `AvionicsStack` glass display, and seamless continuous bubble-canopy rain.

## Verdict

**PASS** — `p2002_sierra` `0.2.0-beta` meets the mandatory Renoir `Balanced (F1)` >= 60 FPS and controlled-temperature release gate across all four routes.
