# GitHub publication status

## Source repository

**Ready for public source hosting.** OpenSky's project code and original assets are under the repository MIT license. JSBSim remains dynamically linked under LGPL-2.1-or-later, and the third-party notices identify the external model, font, data and library terms. The repository is already public at [BeamAudio/OpenSky](https://github.com/BeamAudio/OpenSky).

The cockpit and the architecture/vegetation models are generated from checked-in project source. The C172 exterior model retains its creator/source attribution, CC BY 4.0 license link and modification notice. Current airport-pack generation uses OurAirports and OpenStreetMap; ENAIRE AIP is reference material only and is not imported. The README credits IGN for PNOA imagery in promotional captures. See [third-party notices](../THIRD_PARTY_LICENSES.md).

## Player-facing game release

- The source checkout does not contain generated region packs (`packs/` is gitignored). A clean clone therefore needs region data built or installed before launching interactively.
- Both native Linux/X11/GLX and native Windows/WGL builds are supported; Windows x64 archives (`tools/package_windows.py`) and Debian/Ubuntu `.deb` packages (`tools/package_deb.py`) are published separately from optional aircraft and regional terrain releases.
- Every release requires automated checks (`--runtime-check`, unit tests, `builder/test_pack.py`), live AMD Radeon Renoir `Balanced` (`F1`) `>= 60 FPS` profiling, and a `1080×1920` 60 fps `F3` Ultra promo video.

## Runtime services and data

Weather is generated in-game and is fully offline; no live weather service or API terms apply. Online PNOA imagery can be disabled separately with Settings or `./run_sim.sh --online-ortho off`.

Any distributed OSM-derived region pack must carry ODbL attribution and its share-alike terms. Keep the required IGN attribution with PNOA and elevation data. Recheck provider terms against the actual release contents.
