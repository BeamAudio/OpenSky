# engine/ Guidelines

`engine/` contains OpenSky's flight dynamics adapter, piston aircraft systems, hardware I/O, unit tests, and the vendored JSBSim dependency.

## Structure

- [engine/src/AGENTS.md](src/AGENTS.md) — OpenSky-maintained flight model adapter, C172 systems, geodesy, and USB hardware drivers.
- [engine/tests/AGENTS.md](tests/AGENTS.md) — Unit tests for flight/systems and geodesy/pack protocols.
- `engine/thirdparty/jsbsim/` — Vendored upstream JSBSim 1.3.4 under **LGPL-2.1-or-later** (`COPYING.LGPL-2.1`, `UPSTREAM.md`).

## Strict Boundaries

1. **Zero UI or OpenGL dependencies:** Nothing in `engine/` may depend on OpenGL, X11, Win32 windowing, or UI state.
2. **Dynamic JSBSim linkage (LGPL):** JSBSim MUST remain dynamically linked as `libJSBSim` (`libJSBSim.so` / `libJSBSim.dll`). Never statically link JSBSim or strip its LGPL notices.
3. **Vendored upstream code:** Treat `engine/thirdparty/jsbsim/` as read-only upstream code. Any unavoidable local patch must be documented in `engine/thirdparty/jsbsim/UPSTREAM.md`.
