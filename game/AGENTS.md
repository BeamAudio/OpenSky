# game/ Guidelines

`game/` holds shipped aircraft definitions, runtime 3D/PBR/UI/weather assets, and the runtime library staging directory.

## Directory Layout

- `game/aircraft/c172s/` — Factory Cessna 172S package (`aircraft.ini`, `c172s.xml`, `engine/IO-360-L2A.xml`, `engine/mccauley_76.xml`).
- `game/assets/models/` — Runtime GLB models (`aircraft/`, `architecture/`, `vegetation/`) and editable `.blend` source (`c172s_cockpit_source.blend`).
- `game/assets/pbr/` — Runtime PBR material maps, building/foliage/detail atlases, rain masks, and color LUT.
- `game/assets/ui/` — Frontend bitmap font, `LeagueSpartan[wght].ttf`, and `globe_land.png` land mask.
- `game/assets/weather/` — Bundled `iberia_etopo60.png` (NOAA ETOPO 2022 CC0 crop) for the offline R0 Iberian weather domain.
- `game/bin/` — Runtime DLL/SO staging directory; keep only `.gitkeep` tracked in git.

## Strict Rules

1. **Strict `aircraft.ini` format-1 manifest:** Keep only supported manifest keys, relative paths (no `..` or absolute paths), and canonical `node.exterior_*` / `node.cockpit_*` GLTF bindings. Do not add unsupported `systems.lua` or `cockpit.lua` scripts.
2. **Provenance & zero prohibited licenses:** Every asset under `game/assets/` and `game/aircraft/` MUST be original or openly licensed and documented in [THIRD_PARTY_LICENSES.md](../THIRD_PARTY_LICENSES.md). GPL aircraft models/XMLs/textures and Esri imagery are strictly prohibited.
3. **Tiered asset discipline:** Keep `game/assets/pbr/` and `game/assets/models/` organized so `F1`/`F2` iGPU Balanced stays fast and lean in VRAM while `F3`/`F4` dGPU High/Ultra can load richer 3D architectural/vegetation models and higher-detail material atlases.
4. **No tracked binaries in `game/bin/`:** Never commit compiled `.dll` or `.so` files into `game/bin/`.
