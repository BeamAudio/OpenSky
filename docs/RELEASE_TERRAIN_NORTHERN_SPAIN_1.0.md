# OpenSky VFR Northern Spain Terrain Pack 1.0

Independent regional scenery release for OpenSky VFR. This pack adds Navarra, La Rioja and the Basque coast, including Bilbao and San Sebastián, as a standalone add-on beside the core simulator. It does not replace the bundled Aragón baseline and does not require a simulator update.

## Contents

`OpenSky-Terrain-1.0.0-navarra-basque.zip` contains the `es_navarra_euskadi` region:

- `es_navarra_euskadi.nspack` — elevation, IGN PNOA ortho imagery and surface layers
- `es_navarra_euskadi.relief.png` — World-map relief sidecar
- `es_navarra_euskadi_cities.nscity` + `es_navarra_euskadi_city_sh.nsshd` — baked city mesh and shadows
- `es_navarra_euskadi_scenery.nsscn` — landmarks, roads and scenery
- `es_navarra_euskadi_atlas_{albedo,normal,orm}` + `es_navarra_euskadi_style.json` — regional PBR atlas and zone/habitat definitions
- `LICENSE`, `THIRD_PARTY_LICENSES.md`, `LICENSES/`, `INSTALL.txt`

`builder/test_pack.py packs/es_navarra_euskadi.nspack` validates the archive: 6,895 terrain tiles, 7 airports, 361,880 city buildings in 24,347 chunks, 375,931 scenery buildings and 164,000 road records, with sampled tiles CRC-clean and a centre elevation of 966.16 m. The same command builds the Picos de Europa, Galicia and Castilla y León channels (`--addons asturias-cantabria`, `galicia`, `castilla-y-leon`).

## Install

1. Close OpenSky VFR.
2. Extract the archive so the files under `packs/` merge into either the installation's `packs/` folder or `%LOCALAPPDATA%\opensky-vfr\packs\` on Windows (`~/.local/share/opensky-vfr/packs/` on Linux).
3. Start OpenSky. The region is discovered automatically; user-installed packs take precedence over a shipped copy with the same filename.

## Compatibility

- Region pack format 1, read by OpenSky VFR 0.3.7 and later.
- Independent of aircraft add-ons and of the core simulator version beyond the shared pack protocol.
- Existing packs remain installed; this archive never patches base-game files.

## Verification

- `builder/test_pack.py` PASS (see above).
- SHA-256: `52ED4ED51B78E510222E2F00D4DC60DDBC0FBF8F543EDE958BC16E2F893D2479`
- Size: 639.3 MiB.
- The mandatory AMD Radeon Renoir Balanced (`F1`) profile for this region and its 60 FPS release gate still need to be recorded before publishing, together with the promo video.

## Data and credits

IGN Spain PNOA / MDT05 / MDT25 / INSPIRE Hidrografía (CC BY 4.0), OurAirports (Public Domain), OpenStreetMap contributors (ODbL 1.0 Share-Alike), Poly Haven (CC0), NOAA NCEI ETOPO 2022 (CC0), Natural Earth (Public Domain). See [third-party licenses](../THIRD_PARTY_LICENSES.md).
