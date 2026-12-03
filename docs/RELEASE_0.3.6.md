# OpenSky VFR 0.3.6 Release Notes

**Promo video:** [opensky-promo-release-0.3.6.mp4](videos/releases/0.3.6/opensky-promo-release-0.3.6.mp4) (`1080×1920`, 60 fps, stereo audio)

## Highlights

### F3 Ultra Visual FX & Real-Time Sun Shadows
- **Real-time 2048×2048 directional sun shadow map** (`shadow_depth.frag`, `shadow_city.vert`, `shadow_bldg.vert`, `shadow_simple.vert`): texel-snapped `540 m` shadow frustum casting 4-tap PCF sun shadows from `.nscity` buildings, instanced rural buildings, hero landmarks, and the C172S exterior onto terrain, roads, runways, buildings, and landmarks (strictly F3-only, zero cost on F1/F2).
- **Live aircraft exterior reflections & self-shadowing** (`aircraft.frag`): F3 single-trace 16-step SSR using previous-frame HDR + reprojection, dual-lobe clearcoat BRDF, chrome propeller spinner, glossy exterior cabin glazing (`C172_Details_CCBY`), analytical high-wing/tail/fuselage self-shadowing, and panel-seam/rivet normal perturbation.
- **512×256 (9-mip) terrain/water-aware IBL probe** (`env_reflect.frag`) driven by live PNOA ground albedo, water fraction, and camera AGL.
- **Terrain, city, road & post-FX upgrades**: 3-octave wind-advected water ripples, Schlick Fresnel, dual-lobe sun glints, rain ground wetness + puddles + lightning flashes (`cdlod_terrain.frag`), 4-step city POM (`city_baked.frag`), wet road/runway IBL (`road.frag`, `runway.frag`), landmark roof normal perturbation (`landmark.frag`), and F3 post-FX (`post_tonemap.frag`: Reverse-Z plane-invariant contact AO, sky-tinted cloud shadow umbra, 6-tap crepuscular god rays, linear-HDR highlight bloom).

### 100% Volumetric 3-Ring LiDAR-First Vegetation (`AirfieldVegetation`)
- **Pure volumetric raymarched canopies near & far** (`near_cut = 0.0` across all tiers — no near GLB tree pop-in), using a 3-ring LiDAR-first grid (`1.45 km` F1 / `2.1 km` Std / `2.5 km` F2 / `3.0 km` F3, up to `22,000` crowns on F3) with early-reject on `sample_canopy_height`.
- **Accurate placement across all tiers**: full-segment road grid indexing, hero landmark exclusion radii, and strict water, runway, road, and building footprint clearances while preserving valid zero-canopy LiDAR pixels.
- **Natural distant appearance & high performance**: serrated species-shaped far `crown_field` impostors anchored to PNOA imagery with softened hillside shading (eliminating dark polka-dot crowns) and a 5-step sun-only vertex DEM ray (`< 900 m` on F3).

### Smooth Zero-Chop Tile & Buffer Streaming
- **Priority-ordered PBO uploads** (lowest LOD first, then priority), real monotonic wall-clock `first_drawn_time_sec` arrival fade (`0.42–0.68 s`), `THREAD_PRIORITY_BELOW_NORMAL` workers, and frame-paced Balanced upload throttling.
- **Triple-buffered `cdlod_terrain` instance SSBOs & ring/double-buffered `WorldObjects` buffers** (`car_ssbo_[3]`, `distant_city_cmd_[3]`, `road_vbo_[2]`, `lamp_ssbo_[2]`) eliminating per-frame OpenGL buffer reallocation stalls.

### Catalan Scenery 1.0 & Unified Graphics Presets
- **Catalan Scenery 1.0** regional packs (Coast + Pyrenees + Poblenou ICGC RTT supplement): 42,362 refined buildings, photo-scanned CC0 Catalan architectural PBR atlas (`catalan_atlas_*`), continuous mitered road ribbons with downhill talus verges, 6 hero landmarks, and habitat-accurate volumetric species distribution.
- **Unified presets**: `F1` Balanced (adaptive 36–100%, ≥ 60 FPS baseline on AMD Radeon Renoir iGPU), `F2` High (dGPU), `F3` Ultra (dGPU).
- **Fixed** `RegionalAtmosphere::stop_weather_worker()` CV deadlock on shutdown.

## Performance Verification (AMD Radeon Renoir)

### Balanced (`F1`) — Mandatory Release Gate (`--quick-profile --graphics-profile balanced --uncapped-profile`)
| Route | Mean FPS | p95 Frame Time | Max Frame Time | Region Boundary |
|-------|----------|----------------|----------------|-----------------|
| `pyrenees` | **69.0 FPS** | 20.03 ms | 26.76 ms | no |
| `zaragoza` | **68.1 FPS** | 20.18 ms | 36.91 ms | no |
| `mediano` | **72.1 FPS** | 21.19 ms | 34.11 ms | no |
| `stress_350kt` | **67.3 FPS** | 22.47 ms | 28.97 ms | no |

All routes sustain ≥ 60 FPS mean in `Balanced` (`F1`) on AMD Radeon Renoir (note: Windows APU package temperature sensor reports `-1 °C`).

### Ultra (`F3`) — Dedicated GPU Tier (`--quick-profile --graphics-profile ultra --uncapped-profile`)
- Measured on Renoir iGPU (`world_gpu_ms`: `10.20 ms` pyrenees, `13.25 ms` zaragoza, `8.61 ms` mediano, `11.08 ms` stress_350kt; `12.7–14.2 FPS` on iGPU — targets dedicated GPU for 30–60+ FPS).

## Downloads

### Windows x64
- **Core simulator + Aragón baseline**: `OpenSky-0.3.6-win64.zip` (1571.06 MB)
- **Catalan Coast addon**: `OpenSky-0.3.6-win64-catalonia-coast.zip` (1157.98 MB)
- **Catalan Pyrenees addon**: `OpenSky-0.3.6-win64-catalonia-pyrenees.zip` (459.58 MB)
- **Navarra Basque addon**: `OpenSky-0.3.6-win64-navarra-basque.zip` (569.62 MB)

### Linux
Debian packages built on x86_64 Linux host (see `tools/package_deb.py`).

### Checksums (SHA-256)
```
EE847A27EC2073ED033B7A7EA1CAEC99F8D7205DA0B91981D69354A7174B0BEE  OpenSky-0.3.6-win64.zip
78A2D035BB1E06558DC9A700B4FE35D2E58EC3D4E1B75F9F18EF4B702E8F6DF9  OpenSky-0.3.6-win64-catalonia-coast.zip
3BE73815C199B98B46D5076C2B15988495DBFFCD785601D7189580EE3CE44FA3  OpenSky-0.3.6-win64-catalonia-pyrenees.zip
158BC92626B95378B9916921C1CF3133B02FE3684A4EC76CE3227F04C10D69AA  OpenSky-0.3.6-win64-navarra-basque.zip
```

## Installation (Windows)
1. Close OpenSky VFR.
2. Extract `OpenSky-0.3.6-win64.zip` into your installation folder beside `OpenSky.bat` (replaces `sim_engine/`, `game/assets/`).
3. Extract desired addon zip(s) into the same folder (files land under `packs/`).
4. Keep both Catalan Coast RTT sidecars together (`*_rtt_cities.nscity` + `*_rtt_footprints.nsscn`).
5. Start OpenSky — aircraft remains at saved stand.

## Credits & Licenses
- IGN Spain PNOA / MDT05 / MDT25 / INSPIRE Hidrografía (CC BY 4.0)
- ICGC Referencial Topogràfic Territorial (CC BY 4.0)
- OurAirports (Public Domain)
- OpenStreetMap (ODbL 1.0)
- Poly Haven (CC0)
- NOAA NCEI ETOPO 2022 (CC0)
- Natural Earth (Public Domain)
- JSBSim 1.3.4 (LGPL, dynamically linked)

See [THIRD_PARTY_LICENSES.md](../THIRD_PARTY_LICENSES.md) for full details.
