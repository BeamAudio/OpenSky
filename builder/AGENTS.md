# builder/ Guidelines

`builder/` contains Python offline scenery compilers, data fetchers, the local World Editor UI, and pack validators.

## File Inventory

- **Orchestration & UI:** `build_region.py`, `build_region_gui.py`, `build_region_gui.html`, `gui_server.py`.
- **Core bakers:** `build_scenery.py` (`.nspack` terrain/ortho/surface/vegetation), `airports.py`, `water_mask.py`, `bake_map_relief.py` (`.relief.png`).
- **City, road & vegetation bakers:** `bake_static_cities.py` (`_cities.nscity` v3, `_city_sh.nsshd` v2, `_scenery.nsscn`), `bake_vegetation.py`, `fetch_pbr_assets.py`.
- **Validation & inspection:** `test_pack.py`, `pack_preview.py`.

## Strict Baking & Quality Rules

1. **Depth over breadth:** Never ship generic, repetitive, low-effort region packs. Every region pack must deliver high local fidelity across buildings, road styles, vegetation, and landmarks.
2. **Authentic regional architecture & height sanity:**
   - Bake pitched/hipped/lean-to roofs with proper eaves/overhangs and windowless stone/plaster gable infill across complex multi-vertex building footprints — never leave non-rectangular village houses flat-roofed or plastered with office-window grids.
   - Clamp heritage-zone OSM height outliers so un-tagged or mis-tagged multi-story towers do not spawn inside medieval or low-rise villages.
3. **Continuous, slope-draped regional roads:**
   - Road ribbons MUST use continuous mitered joins and terrain-draped embankment skirts so steep mountain roads (e.g., Pyrenean villages) never split or show triangle gaps.
   - Differentiate road and street styles by settlement/class (historic cobble/stone village lanes, urban avenues, coastal promenades, rural tracks, highways).
4. **LiDAR & land-cover vegetation fidelity:**
   - Valid LiDAR pixels with zero canopy MUST stay clear (do not fall back to land-cover trees over surveyed clearings).
   - Enforce strict exclusions for water bodies, runways, roads, and building footprints.
   - Record in pack metadata/docs whether species distributions are observed or visual approximations.
5. **10-TOD lighting & DSM night light bakes:** `bake_static_cities.py` bakes 10-time-of-day solar visibility, hemisphere Sky AO, and 0/5/10 m DSM night lighting into the compact 32-byte `CityVert` and `128x128` `.nsshd` tiles.
6. **License separation & protocol lockstep:**
   - Keep independently licensed supplements (e.g., CC BY 4.0 ICGC RTT) in separate sidecars from ODbL OSM-derived `.nscity`/`.nsscn` files.
   - Match `protocol/pack_format.py` exactly and run `builder/test_pack.py` (which enforces required IGN/OSM/third-party attribution in manifests).
7. **Keep outputs untracked:** Never commit `.cache/`, `.nspack`, `.nscity`, `.nsshd`, `.nsscn`, `.relief.png`, or temporary bakes into git.
