# tools/ Guidelines

`tools/` contains offline asset generators, release packagers, performance profilers, and media capture scripts.

## Tool Inventory

- **3D & material/atlas generators:** `build_c172s_cockpit.py`, `build_regional_architecture_blender.py`, `export_glb_models.py`, `upgrade_building_atlas.py`, `upgrade_vegetation.py`, `bake_foliage_cluster_atlas.py`, `bake_satellite_detail_atlas.py`, `generate_windscreen_rain.py`, `bake_iberia_climate_terrain.py`, `generate_league_spartan_atlases.ps1`, `import_ccby_c172.py`.
- **Release packaging:** `package_windows.py` (Windows `.zip` + regional add-on `.zip`s), `package_deb.py` (Linux `.deb` packages), `package_aircraft.py` (standalone aircraft add-on `.zip` with compatibility note and SHA-256).
- **QA & promo media:** `summarize_profile.py`, `compare_topdown_satellite.py`, `capture_promo_clips.ps1`, `weather_map_timelapse.py`.

## Strict Authoring & Packaging Rules

1. **Tiered iGPU/dGPU asset quality:**
   - Author curated, region-specific building atlases, architectural meshes, road/curb materials, and botanical species meshes/atlases — never generic office-window grids or uniform puffball trees.
   - Ensure assets scale cleanly: compact baked atlases and proxy-friendly textures for Balanced (`F1`, >= 60 FPS Renoir), plus rich high-detail 3D models, multi-species foliage meshes, and higher-resolution maps for High (`F2`) and Ultra (`F3`).
2. **Version & separate terrain pack releases:**
   - `package_windows.py` reads `OPENSKY_VERSION_STRING` from `sim_engine/src/opensky_version.hpp`.
   - Terrain/region packs ship as **separate versioned releases** decoupled from core simulator releases; enforce the GitHub 2 GiB per-asset cap (`MAX_RELEASE_ASSET_BYTES`).
   - Bundle required `LICENSES/`, `THIRD_PARTY_LICENSES.md`, and regional attribution in every package.
3. **Release artifact hygiene:** Keep only the latest release `.zip`/`.deb` packages in `dist/` and on GitHub Releases; prune superseded packages after publishing.
4. **Promo video standards:** Capture scenic flight promos on the native GPU at Ultra (`F3`), around 500 m AGL for broad landscape views, 450% Ultra terrain LOD, and IGN PNOA orthophotos. Export `1080×1920` vertical at 60 fps with short, large League Spartan captions, stereo in-game audio under original/licensed music, and readable IGN PNOA + JSBSim credits. Keep promo flights focused on scenic multi-location cinematic cuts within the release's scope and do not show map or route-planning screens. Use full-resolution captured frames in screenshots and do not crop or downscale them.
5. **Provenance:** All generated/imported assets must have documented permissive/open licenses (CC0, CC BY 4.0, MIT, PD); GPL aircraft assets and Esri imagery are strictly prohibited.
