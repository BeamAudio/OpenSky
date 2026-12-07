# sim_engine/shaders/ Guidelines

All shaders in `sim_engine/shaders/` target OpenGL 4.6 (`#version 460 core`).

## Shader Inventory

- **Terrain:** `cdlod_terrain.vert`, `cdlod_terrain.frag`
- **Baked & instanced cities/buildings:** `city_baked.vert`, `city_baked.frag`, `city_baked_far.frag`, `building.vert`, `building.frag`, `bldg_lod1.vert`, `bldg_lod1.frag`, `bldg_shadow.vert`, `bldg_shadow.frag`, `landmark.vert`, `landmark.frag`
- **Roads & runways:** `road.vert`, `road.frag`, `runway.vert`, `runway.frag`
- **Vegetation & ground:** `airfield_trees.vert`, `airfield_trees.frag`, `trees_3d.vert`, `trees_3d.frag`, `trees_3d_shadow.vert`, `trees_3d_shadow.frag`, `grass_scatter.comp`, `grass_3d.vert`, `grass_3d.frag`
- **Aircraft & cockpit FX:** `aircraft.vert`, `aircraft.frag` (dispatches to `aircraft_common.glsl`, `aircraft_ssr.glsl`, `aircraft_rain.glsl`, `aircraft_interior.glsl`), `windshield_rain_sim.frag`
- **Include support:** `sim_engine/src/gl_loader.cpp` expands relative `#include "file.glsl"` directives (max depth 8) at shader load time (`sun_shadow.glsl`, `aircraft_*.glsl`); keep `#version 460 core` and uniform/interface declarations in the root `.frag`/`.vert` before `#include`s.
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
   - F3-only near-ground foliage lighting in `airfield_trees.vert` / `trees_3d.vert` uses a single 5-step sun-only DEM ray (<900 m) on unit 5, while `airfield_trees.frag` switches to 1-tap far analytic crown impostors beyond `900 m` (`620 m` on F1) so long-range forests stay fast and F1/F2 stay untouched.
   - F3-only exterior aircraft SSR in `aircraft.frag` (`u_ext_ssr_enabled` + `u_ac_ultra`) samples the previous-frame resolved HDR buffer (`SkyAndClouds::world_hdr_tex()`, never the live `scene_col_` target) with `u_refl_vp` adjusted by `prev_cam_delta`. F3-only screen-space contact AO, crepuscular god rays, and highlight bloom in `post_tonemap.frag` MUST stay strictly behind `u_cloud_shadow_enable == 1` with zero F1/F2 cost.
   - `cdlod_terrain.vert` and `AirfieldVegetation::fade_params(veg_detail)` MUST share the same `u_veg_fade` (`start_dist, end_dist, start_agl, end_agl`) so 3D trees crossfade seamlessly with terrain canopy relief across all tiers.
   - `city_baked.frag`, `road.frag`, and `runway.frag` accept `u_wx_wetness` (`ac_hud.ground_wetness()`) for consistent rain-wet specular/IBL response.
5. **Terrain micro-detail:** Keep procedural terrain micro-grain understated (within ±12% under 1 km) and avoid visible blotches, paver grids, or heavy rock stripes.
