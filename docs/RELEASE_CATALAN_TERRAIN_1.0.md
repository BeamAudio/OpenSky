# OpenSky VFR Catalan Terrain Pack 1.0

The Catalan Coast and Catalan Pyrenees packs give five parts of Catalonia distinct silhouettes from low altitude. Calella de Palafrugell has whitewashed fishing houses and clay roofs. Empordà has warmer masonry. Eixample blocks have floor bands and inset rooftop structures. Poblenou fills out its low street blocks with 82 surveyed buildings. Pyrenean villages have stone walls, timber detail, and pitched slate roofs. [Regional references and external-camera promo](CATALAN_SCENERY.md)

The two city bakes refine 21,451 building records in the Coast archive and 20,911 in the Pyrenees archive, clamping historic village heights (such as Poblenou del Delta <= 7.2 m) and replacing flat polygonal village caps with pitched roofs. The archive boundaries overlap. The Poblenou supplement keeps its ICGC survey data in two separately attributed files (83 surveyed buildings) and skips survey footprints that substantially overlap the base city mesh.

Buildings use a photo-scanned CC0 Catalan architectural PBR atlas (`game/assets/pbr/catalan_atlas_*`), regional roads use continuous mitered ribbons with downhill rocky talus verges, and Catalan hero landmarks (Sagrada Família, Torre Glòries, Sant Climent & Santa Maria de Taüll, Castell de Peratallada, Sant Pere de Calella, Església de Poblenou) render with carved stone/plaster/slate PBR and mountain-shadow coupling. Trees respect 10-TOD mountain shadows (`u_mtn_gi`), follow habitat and elevation mixes across the coast, delta, inland, and high valleys (with 3D multi-species GLB trees on High `F2` / Ultra `F3`), preserve zero-canopy LiDAR pixels, and clear water, runways, roads, and building footprints.

On AMD Radeon Renoir in the unified **Balanced (`F1`)** adaptive mode (`36–100%` resolution scale), all five Catalan routes sustain above 60 FPS uncapped (`73.4–93.9 FPS`; `59.2 FPS` at 60 FPS cap on `eixample_low`) with controlled package temperatures (`75.8–78.8 °C` max, `crossed=no`), while **High (`F2`)** and **Ultra (`F3`)** unlock 3D species trees, parallax masonry, and denser clouds for dedicated GPUs.

## Install

1. Close OpenSky VFR on Windows.
2. Extract the Windows runtime update into the installation folder beside `OpenSky.bat`, allowing replacements in `sim_engine/` and `game/assets/` (atlas textures and 3D vegetation models).
3. Extract the Coast archive, the Pyrenees archive, or both into the same folder. The scenery files land under `packs`. Keep both Coast RTT sidecars together.
4. Start OpenSky as usual. The aircraft remains at its saved stand.

The new city files use the existing v3 format. The updated runtime supplies the photo-scanned façade and roof materials, 3D species vegetation, unified `Balanced (F1) / High (F2) / Ultra (F3)` quality tiers, and support for the supplemental Poblenou file pair. Existing packs remain usable.

## Data and credits

The Poblenou supplement uses the ICGC Referencial Topogràfic Territorial building layer, filtered to buildings with usable survey heights in the village. OpenSky adds visual roof finishes and derives conservative exclusion bounds from the surveyed footprints. The plant species mixes are visual approximations using the pack's LiDAR and land cover for placement. [ICGC survey](https://www.icgc.cat/en/Geoinformation-and-Maps/Data-and-products/Cartographic-geoinformation/Territorial-Topographic-Reference) · [Licenses and attribution](../THIRD_PARTY_LICENSES.md)
