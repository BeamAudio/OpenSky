# sim_engine/shaders/ Guidelines

All shaders in `sim_engine/shaders/` target OpenGL 4.6 (`#version 460 core`).

## Shader Inventory

- **Terrain:** `cdlod_terrain.vert`, `cdlod_terrain.frag`
- **Baked & instanced cities/buildings:** `city_baked.vert`, `city_baked.frag`, `city_baked_far.frag`, `building.vert`, `building.frag`, `bldg_lod1.vert`, `bldg_lod1.frag`, `bldg_shadow.vert`, `bldg_shadow.frag`, `landmark.vert`, `landmark.frag`
- **Roads & runways:** `road.vert`, `road.frag`, `runway.vert`, `runway.frag`
- **Vegetation:** `airfield_trees.vert`, `airfield_trees.frag`, `trees_3d.vert`, `trees_3d.frag`
- **Aircraft & cockpit FX:** `aircraft.vert`, `aircraft.frag`, `windshield_rain_sim.frag`
- **Traffic & precipitation:** `living_traffic.vert`, `living_traffic.frag`, `traffic.vert`, `traffic.frag`, `precip.vert`, `precip.frag`
- **Sky, clouds, reflections & post:** `sky.frag`, `clouds_qres.frag`, `env_reflect.frag`, `post_tonemap.frag`, `cull_instances.comp`
- **Frontend & HUD:** `fullscreen.vert`, `frontend.frag`, `hud.vert`, `hud.frag`

## Strict Shader Contracts

1. **Reverse-Z & Early-Z:** The renderer uses Reverse-Z (`1.0` near, `0.0` far). Proxy-raymarched shaders (`airfield_trees.frag`) MUST declare `layout(depth_less) out float gl_FragDepth;` and write valid conservative depth. Opaque near-field passes (`city_baked.frag`) must avoid `discard` so Hardware Early-Z stays intact.
2. **Unified lighting, shadow & fog parity:** `cdlod_terrain.frag`, `city_baked.frag`, `road.frag`, `runway.frag`, `airfield_trees.frag`, and `aircraft.frag` MUST share the same calibrated daylight curve, 10-TOD mountain/city shadow + Sky AO decoding, 0/5/10 m DSM night-light reconstruction, and 3-layer analytic height fog so terrain, roads, buildings, trees, and aircraft blend without popping.
3. **No tint-hack regionalism:** Do NOT fake regional architecture by applying flat color tints over a single mismatched institutional/office-window atlas (especially on rural stone walls or gable infill). Use proper atlas tiles/material channels and vertex/material flags baked by `builder/` and `tools/`.
4. **iGPU Balanced (`F1`) discipline vs dGPU High/Ultra (`F2`/`F3`) quality:**
   - Keep `F1` inner fragment loops lean (bounded texture taps, pure-ALU micro-detail, no heavy screen-space raymarching or per-fragment shadow-map cascades on foliage).
   - Gate expensive parallax/relief detail, multi-layer specular/clearcoat, denser cloud raymarching, and high-res water-film/refraction passes cleanly for `F2`/`F3`.
5. **Terrain micro-detail:** Keep procedural terrain micro-grain understated (within ±12% under 1 km) and avoid visible blotches, paver grids, or heavy rock stripes.
