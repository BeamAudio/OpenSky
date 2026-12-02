# packaging/ Guidelines

`packaging/` contains platform installer metadata used when building player-facing distribution packages.

## File Inventory

- `packaging/linux/opensky-vfr.desktop` — Linux desktop entry (`Exec=/usr/bin/opensky-vfr`, `TryExec=/opt/opensky-vfr/sim_engine/OpenSky`, `Path=/opt/opensky-vfr`).
- `packaging/linux/opensky-vfr.svg` — Linux application icon.

## Strict Rules

1. **Synchronization with `tools/package_deb.py`:** Any change to install paths, executable names, desktop categories, or icon names MUST match `tools/package_deb.py`.
2. **Clean install/uninstall:** Verify `.deb` desktop integration on Ubuntu/Debian (matching the documented glibc 2.38+ baseline) whenever modifying files in `packaging/`.
