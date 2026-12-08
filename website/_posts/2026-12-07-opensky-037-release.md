---
layout: post
title: "OpenSky VFR 0.3.7, P2002 Sierra 0.2.0-beta & Northern Spain 1.0 are released"
version: "0.3.7"
category: Release
date: 2026-12-07T17:30:39Z
description: "The 0.3.7 core simulator, the standalone P2002 Sierra add-on, and the Northern Spain terrain channels are published with verified assets and 60 FPS Renoir F1 performance."
permalink: /releases/0.3.7/
---

`0.3.7` is now the stable core release on `main`, published alongside two independent add-on channels: the **P2002 Sierra `0.2.0-beta`** aircraft and the **Northern Spain `1.0`** regional scenery installers. Each channel installs independently — none replace base-game files.

**Amended release:** the 0.3.7 core package now includes faster camera-centered terrain warmup at startup and region changes, alongside the verified F2/F3 dGPU visual upgrade — GPU-instanced 3D ground cover, close-range `L10` terrain PBR with parallax occlusion, richer 3D canopies and real-time tree shadows. F1 Balanced was re-verified on the clean portable release build. The `v0.3.7` tag and core assets were updated in place; the P2002 and Northern Spain add-on releases are unchanged.

## What shipped

- **Core — [OpenSky VFR 0.3.7](https://github.com/BeamAudio/OpenSky/releases/tag/v0.3.7):** format-2 aircraft packages with native Rotax 912 ULS systems, isolated per-add-on fleet saves, volumetric mountain rock PBR, pre-baked Ultra water/rain states, data-driven regional scenery, smoother PNOA streaming, and nearby L1–L6 terrain pages queued while the horizon page warms.
- **Aircraft — [P2002 Sierra 0.2.0-beta](https://github.com/BeamAudio/OpenSky/releases/tag/aircraft-p2002-sierra-0.2.0-beta):** calibrated Rotax FDM, `AvionicsStack` glass GPS/COM/2-axis AP/XPDR, cobalt/copper PBR livery, continuous bubble-canopy rain glass, and format-2 `min_sim_version = 0.3.7`.
- **Scenery — [Northern Spain Terrain Pack 1.0](https://github.com/BeamAudio/OpenSky/releases/tag/terrain-northern-spain-1.0):** standalone installers for Navarra/Basque Country, Asturias/Cantabria, Galicia, Castilla y León, Catalonia Coast and Pyrenees, and Aragón South.

## Verified before publication

- Engine unit tests (`test_flight_and_systems`, `test_geo_and_pack`) and `--runtime-check` pass.
- Mandatory AMD Radeon Renoir `Balanced` (`F1`) release gate sustained **67.2–80.7 FPS mean** across `pyrenees`, `zaragoza`, `mediano`, and `stress_350kt` (`p95 14.72–18.06 ms`; no region crossings; `93.0 °C` peak package temperature).
- F1, F2, and F3 Pyrenees captures were generated from the clean release build and visually reviewed.
- All three promo recordings are `1080×1920` at `60 fps` with stereo audio.
- Published asset SHA-256 digests are listed in each release's `SHA256SUMS.txt`; the core `deb` and all add-on archives match the documented hashes.

Full notes and checksums: [core](https://github.com/BeamAudio/OpenSky/blob/v0.3.7/docs/RELEASE_0.3.7.md) · [aircraft](https://github.com/BeamAudio/OpenSky/blob/v0.3.7/docs/RELEASE_AIRCRAFT_P2002_0.2.0-beta.md) · [scenery](https://github.com/BeamAudio/OpenSky/blob/v0.3.7/docs/RELEASE_TERRAIN_NORTHERN_SPAIN_1.0.md)
