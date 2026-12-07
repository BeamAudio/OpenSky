# OpenSky VFR Northern Spain Terrain Pack 1.0

Independent regional scenery release for OpenSky VFR. This pack adds Navarra, La Rioja and the Basque coast, including Bilbao and San Sebastián, as a standalone add-on beside the core simulator. It does not replace the bundled Aragón baseline and does not require a simulator update.

## Contents

- Standalone regional scenery installers (`1.0_all.deb`) contain each region's `.nspack`, `.relief.png`, `_cities.nscity`, `_city_sh.nsshd`, `_scenery.nsscn`, atlas/style sidecars, `LICENSE`, and `THIRD_PARTY_LICENSES.md` (`depends: opensky-vfr >= 0.3.7`). Release assets (full digests in `SHA256SUMS.txt`):
  - [opensky-vfr-navarra-basque_1.0_all.deb](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/opensky-vfr-navarra-basque_1.0_all.deb) (`498 MiB`, `SHA-256 a3cd38eeaa83d7197a752a5e596df6ed2382a2cf494b7633a601dccbc08946a7`)
  - [opensky-vfr-asturias-cantabria_1.0_all.deb](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/opensky-vfr-asturias-cantabria_1.0_all.deb) (`443 MiB`, `SHA-256 457346925803bafc339d534142ec1524a7dd65cd5801db7378ae760f08ccecea`)
  - [opensky-vfr-galicia_1.0_all.deb](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/opensky-vfr-galicia_1.0_all.deb) (`638 MiB`, `SHA-256 56bfffbb257130395de128f3da008d86318db4c1fb815252a52cf77082dd11ba`)
  - [opensky-vfr-castilla-y-leon_1.0_all.deb](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/opensky-vfr-castilla-y-leon_1.0_all.deb) (`1.3 GiB`, `SHA-256 8818f9d6d0d43b26d099641426b7f19af7df39bc88de106ff114b6cfac455b97`)
  - [opensky-vfr-catalonia-coast_1.0_all.deb](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/opensky-vfr-catalonia-coast_1.0_all.deb) (`954 MiB`, `SHA-256 e63434fe05efc15c095578b6605fde0fb79199ae35f269fd27aa9064a5152f20`)
  - [opensky-vfr-catalonia-pyrenees_1.0_all.deb](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/opensky-vfr-catalonia-pyrenees_1.0_all.deb) (`405 MiB`, `SHA-256 a2eabb310a61606631b0dbe656997ff69222e5a5182ef52bfa2712b6f7c5b54c`)
  - [opensky-vfr-aragon-south_1.0_all.deb](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/opensky-vfr-aragon-south_1.0_all.deb) (`436 MiB`, `SHA-256 775a7ea0a4b1998a5b2e9e68f37337c589b27334cf4a7874c5fb5c434e418baaf`)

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

- `builder/test_pack.py` PASS (baseline check + pack validation).
- **Promo video:** [OpenSky-Terrain-1.0-northern-spain-promo.mp4](https://github.com/BeamAudio/OpenSky/releases/download/terrain-northern-spain-1.0/OpenSky-Terrain-1.0-northern-spain-promo.mp4) (`1080×1920`, `60 fps`, `20.0 s`, `36,626,253` bytes, `48 kHz` stereo `AAC`, `SHA-256 999fc40a3daca0096c4f3cc659472d1304749f2c69782931bf087435242b0fd7`; F3 Ultra showcase across Santander, San Sebastián, Picos de Europa / Covadonga, Rías Baixas Dynamic climate `15 July 2026, 09:00:40.567–09:00:44.567 UTC`, and Segovia).
- **Mandatory AMD Radeon Renoir Balanced (`F1`) release gate** (`--region es_navarra_euskadi --quick-profile --graphics-profile balanced --uncapped-profile`):
  - `bilbao_guggenheim`: **67.0 FPS** (`14.93 ms` mean, `p95 = 19.51 ms`, `max = 25.61 ms`, crossed=`no`)
  - `pamplona_core`: **66.1 FPS** (`15.12 ms` mean, `p95 = 19.30 ms`, `max = 23.00 ms`, crossed=`no`)
  - Thermal range across capture: **63–83 °C**.

## Data and credits

IGN Spain PNOA / MDT05 / MDT25 / INSPIRE Hidrografía (CC BY 4.0), OurAirports (Public Domain), OpenStreetMap contributors (ODbL 1.0 Share-Alike), Poly Haven (CC0), NOAA NCEI ETOPO 2022 (CC0), Natural Earth (Public Domain). See [third-party licenses](https://github.com/BeamAudio/OpenSky/blob/v0.3.7/THIRD_PARTY_LICENSES.md).
