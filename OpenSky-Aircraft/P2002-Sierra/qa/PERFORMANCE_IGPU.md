# P2002 Sierra iGPU performance validation

Device: AMD Radeon(TM) Graphics (Radeon Renoir iGPU), OpenGL 4.6, 1920x1080 output.
Simulator: OpenSky 0.3.7 local build, `--aircraft p2002_sierra`.
Command:

    OpenSky.exe --aircraft p2002_sierra --quick-profile .build/p2002-flight-profile \
        --graphics-profile balanced --soak-seconds 120 --packs-dir packs --no-audio

The 120 s soak gives terrain workers time to become resident before measurement
(the earlier run without it ended "Capture stopped early" after a 561 ms world
upload frame). The run completed: `[SOAK] Pack es_catalonia_pyrenees at frame 1370`,
`[SOAK] Terrain anchor committed at frame 1872`, `[PROFILE] Capture complete`, exit 0.

## Measured (Balanced F1, sustained_350kt, 7199 frame intervals)

| Metric | Value | Gate |
|---|---|---|
| Mean FPS | **56.8** | **FAIL** (>= 60 required) |
| p95 frame time | 21.92 ms | - |
| p99 frame time | 25.11 ms | - |
| Max frame time | 184.99 ms | 8 frames > 33.3 ms |
| GPU/package temperature | mean 90.6 C, max **94.2 C** | **FAIL** (90 C hard clamp, controlled temps required) |
| Adaptive scene resolution | 1273x716 - 1436x808 | within 36-100% |
| Terrain pages | 1477 built, final queue 399, resident L7/L8/L9 140/190/138 | - |

Stage breakdown: `present_ms` mean 6.87 (p95 19.2), terrain GPU 3.23 ms, upload GPU
3.73 ms, weather worker 73 ms/step, weather main 0.35 ms.

## Verdict

The P2002 aircraft add-on does not yet meet the mandatory Balanced (F1) release
gate on this device: 56.8 FPS mean is below 60, and package temperature reaches
94.2 C, above the 90 C clamp. The workload is the 350 kt sustained soak (a stress
profile), so a normal-flight route profile should be recorded as well before
concluding the final number.

## Follow-ups

1. Re-run a normal-flight profile once `--profile-route` can be combined with a
   terrain warm-up (currently `--soak-seconds` replaces the route runs).
2. Investigate the thermal ceiling: 2 terrain workers, 512 MB terrain storage and
   adaptive resolution at ~1273x716 still reach 94 C.
3. The cockpit GLB carries 25 materials but zero textures/images (flat PBR
   factors only), which also limits visual quality at any performance tier.
