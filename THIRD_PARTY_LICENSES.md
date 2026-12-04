# Licenses & Attribution

The project's own source code and original art assets are released under the **MIT License** (see `LICENSE`).
Third-party code, data and assets keep their own licenses, summarized below.
Redistribution follows each component's license, attribution duties, and any
separate API service terms. Do not treat the project MIT license as a license
for third-party scenery, models, or live data services.

## Trademark & Non-Affiliation Notice
OpenSky VFR is an independent open-source project and is not affiliated with,
endorsed by, or sponsored by any aircraft, engine, or avionics manufacturer.
The internal package directory id `c172s` is retained solely for saved-fleet
and scenery test compatibility; player-facing simulator titles use "OpenSky 172S".

Full bundled third-party license texts live under `LICENSES/`
(`LICENSES/CC-BY-4.0.txt`, `LICENSES/ODbL-1.0.txt`, `LICENSES/OFL-1.1.txt`) and
`engine/thirdparty/jsbsim/COPYING.LGPL-2.1`.

## Own Code
- `sim_engine/`, `engine/src/`, `builder/`, `protocol/`, `tools/`: MIT (see `LICENSE`).
- `game/aircraft/c172s/*`: OpenSky-authored aircraft manifest/configuration, CC0 1.0.
  No FlightGear GPL flight models, configs or textures are used.
- Project-generated architecture, vegetation, cockpit geometry and supporting atlases are produced by the checked-in `tools/export_glb_models.py`, `tools/build_c172s_cockpit.py` and related scripts. These project-authored source and generated assets use the repository MIT license unless a source is listed separately below.

## Hardware protocol references
The Saitek/Logitech Pro Flight Switch, Multi and Radio panel HID report layouts decoded in `engine/src/saitek_panels.cpp` were cross-checked against the public documentation and MIT/BSD-licensed drivers in [flightgear-saitek-pro-flight-switch-panel-hid-controller](https://github.com/Umleitungen/flightgear-saitek-pro-flight-switch-panel-hid-controller) (MIT) and [saitek-plugin-xplane](https://github.com/saitek-xplane/saitek-plugin-xplane) (BSD-3-Clause), plus [SaitekRadio](https://github.com/daibach142/SaitekRadio) (MIT). No source code from those projects is vendored here; only documented bit/report assignments are reproduced.

## Libraries

Weather is generated in-game by `RegionalAtmosphere` with bundled geographic data and an offline climate model.

| Component | License | Notes |
|---|---|---|
| JSBSim | LGPL-2.1-or-later | Upstream source pinned in `engine/thirdparty/jsbsim/UPSTREAM.md`, built as a separate `libJSBSim.so.1` by `sim_engine/Makefile`. `nspain_sim` links dynamically with `$ORIGIN` rpath; no static LGPL linking. License text: `engine/thirdparty/jsbsim/COPYING.LGPL-2.1`. |
| cgltf, stb_image, stb_image_write, stb_easy_font, miniz_tinfl, KHR/glcorearb | MIT / Public Domain | Headers under `sim_engine/third_party/`. |

## Geospatial Data
| Source | License | Obligations |
|---|---|---|
| IGN Spain PNOA / MDT05 / MDT25 / INSPIRE Hidrografía | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) | Attribution "© Instituto Geográfico Nacional de España" must appear in generated pack manifests **and** in the runtime UI. `builder/test_pack.py` enforces this. |
| OpenStreetMap buildings & roads | ODbL 1.0 | **Share-alike**: any distributed `.nsscn` / `.nscity` derived database must be offered under ODbL with © OpenStreetMap contributors attribution. Do not place it under MIT. |
| Institut Cartogràfic i Geològic de Catalunya (ICGC), Referencial Topogràfic Territorial | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) | © ICGC. The Poblenou del Delta supplement filters the surveyed building footprints and heights, converts them to game coordinates, adds approximate roof finishes, and bakes exclusion bounds. Its two RTT sidecars are independent of the ODbL files. [Dataset](https://www.icgc.cat/en/Geoinformation-and-Maps/Data-and-products/Cartographic-geoinformation/Territorial-Topographic-Reference) · [Reuse terms](https://www.icgc.cat/es/El-ICGC/Informacion-publica/Transparencia/Reutilizacion-de-la-informacion) |
| OurAirports | Public Domain | None. |
| NOAA NCEI ETOPO 2022 | [CC0 1.0](https://www.ncei.noaa.gov/metadata/geoportal/rest/metadata/item/gov.noaa.ngdc.mgg.dem%3Aetopo_2022/html) | `game/assets/weather/iberia_etopo60.png` crops the [60 arc-second surface grid](https://www.ngdc.noaa.gov/mgg/global/relief/ETOPO2022/data/60s/60s_surface_elev_gtif/ETOPO_2022_v1_60s_N90W180_surface.tif) and encodes ocean and land elevations for the offline Iberian weather mesh. Cite [NOAA NCEI 2022](https://doi.org/10.25921/fd45-gt74). |
| Natural Earth (1:50m land) | [Public Domain](https://www.naturalearthdata.com/about/terms-of-use/) | The globe uses a rasterized land mask from the Natural Earth 5.1.2 vector release. |
| Poly Haven PBR textures | CC0 1.0 | None. |
| AWS Terrarium (border DEM fallback) | Open data (Copernicus/SRTM) | Attribution outside Spain only. |

Generated packs (`packs/`), download caches (`builder/.cache/`, `cache/`)
and build artifacts are gitignored, so no unlicensed imagery is committed.

The Ultra water atlas `game/assets/pbr/water_wave_states.png` is an original OpenSky asset
generated by `tools/bake_water_states.py` from seeded synthetic waves and raindrop impacts.
The atlas uses no third-party imagery and is distributed under the project license.

## Frontend Typography

The interface and HUD bitmap atlases are rendered from League Spartan SemiBold by the League Spartan Project Authors. The variable font source and its SIL Open Font License 1.1 are included at `game/assets/ui/LeagueSpartan[wght].ttf` and `LICENSES/LeagueSpartan-OFL.txt`; upstream: [Google Fonts](https://github.com/google/fonts/tree/main/ofl/leaguespartan).

## 3D Aircraft Model
- **Exterior Aircraft Model (`game/assets/models/aircraft/c172s_exterior.glb`)**
  - Original Work: "Cessna 172" (creator title on Sketchfab) by [e737](https://sketchfab.com/e0057537) on [Sketchfab](https://sketchfab.com/3d-models/cessna-172-64cddaee5aff470682659a8c08525046)
  - Intermediate Optimization: `c172.glb` from [veyron007/AUREL](https://github.com/veyron007/AUREL/blob/main/public/models/README.md)
  - Original model license: [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) (full text in `LICENSES/CC-BY-4.0.txt`).
  - Modifications: re-oriented to `-Z` forward / `+X` right / `+Y` up, textures
    converted to standard Metallic-Roughness PNG/JPEG, propeller/spinner split
    into animated `PropHub`/`PropBlades` nodes, navigation/strobe/beacon lights added.
  - The [AUREL model attribution record](https://github.com/veyron007/AUREL/blob/main/public/models/README.md)
    identifies its `c172.glb` as the e737 Sketchfab model under CC BY 4.0.
    OpenSky reoriented and modified that model; this bundled copy retains the
    creator, source, license and modification notice above.
- **172S Cockpit (`game/assets/models/aircraft/c172s_cockpit.glb`)**
  - Generated from the project-authored procedural source in
    `tools/build_c172s_cockpit.py` and `tools/export_glb_models.py`; the editable
    `.blend` and generated GLB are included. They contain no imported third-party
    aircraft mesh or texture. The internal `c172s` id identifies the airframe class.

## Online Imagery Policy
Runtime and offline baking stream **IGN Spain PNOA only** (CC BY 4.0), at
distance-tiered zoom levels Z20..Z14 with baked autogen beyond 20 km.
Bing Maps VirtualEarth and Google Maps Satellite endpoints were removed from
`sim_engine/src/pack_reader.cpp`, `builder/build_region.py` and
`tools/compare_topdown_satellite.py`: their terms prohibit redistributable
tile caching and are incompatible with an open-source release. Cached tiles
from those providers were deleted. The QA comparison tool now uses IGN PNOA
WMS or user-supplied local captures.

## Explicitly Forbidden
Esri World Imagery / ArcGIS tiles, GPL aircraft models, configs or textures,
and any unlicensed copyrighted assets. The legacy Phase 0 Esri tile cache was
deleted and must never be reintroduced.
