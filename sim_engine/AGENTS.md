# sim_engine/ Guidelines

`sim_engine/` contains the C++20 / OpenGL 4.6 simulator runtime, GLSL 460 shaders, and platform/build integration.

## Structure

- [sim_engine/src/AGENTS.md](src/AGENTS.md) — C++ runtime subsystems, threading, saves, weather, and iGPU/dGPU tiering rules.
- [sim_engine/shaders/AGENTS.md](shaders/AGENTS.md) — GLSL 460 shaders, reverse-Z/Early-Z invariants, lighting/fog parity, and tiering.
- `sim_engine/third_party/` — Vendored third-party libraries (`bc7enc`, `cgltf`, `miniz_tinfl`, `stb_*`, Khronos GL/KHR headers). Treat as read-only upstream code and preserve licenses (`bc7enc_LICENSE.txt`).
- `sim_engine/.build/` — Local build output directory; never commit.

## Build & Run

- **Linux (X11/GLX):**
  - Build: `make -C sim_engine -j"$(nproc)"` (set `CMAKE=/path/to/cmake` if needed; `PORTABLE=1` for generic `-mtune=generic`; `PLAYER_PACKAGE=1` for release builds).
  - Run from repository root: `./run_sim.sh`
- **Windows (native WGL via CMake + Ninja):**
  - Configure/build from repository root using root `CMakeLists.txt` (`OPENSKY_PLAYER_PACKAGE`, `OPENSKY_PORTABLE`).
  - `CMakeLists.txt` copies `libJSBSim.dll` and MinGW runtime DLLs next to `OpenSky.exe` and into `game/bin/`. Never commit built `.exe` or `.dll` files.

## Verification Entry Points

- `--runtime-checks` — Runs `runtime_checks.*` invariants (saves, world-frame snapshots, stale-work rejection, weather handoff, Saitek decoders).
- `--quick-profile` / `--profile-route <name>` — Comparable FPS & p95 frame-time profiling.
- `--autotest <dir>` — Automated GPU capture for visual verification (pair with `--offscreen` or `--portrait-promo` as needed).
- `--list-aircraft` — Validates `game/aircraft/` and user aircraft manifests.
