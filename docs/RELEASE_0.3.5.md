# OpenSky VFR 0.3.5

OpenSky now generates weather across Iberia from its own simulation clock and bundled elevation and coastline data. The World map shows cloud cover and surface rain from the model that drives flight weather. Select an Outlook card to see the model's projection at +1, +3, or +5 simulation minutes.

The regional model uses eight terrain-following levels. Detailed scenery supports a finer weather grid around the aircraft, and flight clouds interpolate between model updates. Crossing a scenery boundary preserves the weather field. Cockpit rain now runs on the windshield, side windows, and rear glass. This release also adds explicit parking and service brake controls and Logitech/Saitek Pro Flight panel support. [Weather system](WEATHER.md) · [Full changelog](../CHANGELOG.md#035-2026-11-30)

The seeded climate now varies across Iberia, with Atlantic fronts, the subtropical ridge, and separate airflow and moisture at each height. Daytime thermals use the local temperature profile and the fraction of a regional grid cell occupied by a thermal. On Windows, Saitek panels now apply their physical switch positions on the first report and keep pending HID reads in stable storage.

## Videos

The videos are vertical 1080×1920 at 60 fps. The two maps use the same 141 published Dynamic weather snapshots from 15–22 July 2026 in the game. The run advances 35 solver hours with 30-second QA steps and saves a snapshot every 15 solver minutes.

- **V0.3.5 FEATURES, 54 s.** The Instagram edit opens with quick cuts from the cloud deck to cockpit rain and the Basque coast. It follows Iberia’s starting air masses through the World map, local winds over the Pyrenees, and clouds and rain in flight. Flybys over Hondarribia and Taüll lead back into the Pyrenees and the final World map. [Watch the release promo](videos/releases/0.3.5/opensky-promo-weather_release_035-cinematic.mp4)
- **Iberian World map, 37.25 s.** Native GPU screenshots show the game's Cloud & Rain overlay over seven in-game days. Each weather publication stays on screen for a quarter of a second, followed by a two-second hold on the final map. [Watch the in-game map](videos/releases/0.3.5/opensky-promo-weather_iberia_map_035.mp4)
- **Iberian cloud and rain fields, 45.25 s.** The opening shows the seed, grid, initial air-mass weights, background temperature, dew point and wind. The panels show cloud cover and surface precipitation from the same published fields. [Watch the separate fields](videos/releases/0.3.5/opensky-promo-weather_fields_035.mp4)
- **Wind over the ridges, 5 s.** A Dynamic flight and overhead view of Castejón de Sos introduce the eight atmospheric layers and the finer weather grid around the aircraft. [Watch the Pyrenean wind clip](videos/releases/0.3.5/opensky-promo-weather_wind_035.mp4)
- **Above the clouds, 5 s.** A Manual storm fixture over Mediano makes the volumetric cloud deck visible from above. [Watch the cloud deck](videos/releases/0.3.5/opensky-promo-weather_cloud_structure_035.mp4)
- **Cockpit rain, 12 s.** A Manual storm fixture at Castejón de Sos shows the aircraft's side glass and windshield as rain increases and the wipers engage. The shot advances at 1×. [Watch the cockpit demo](videos/releases/0.3.5/opensky-promo-weather_windshield_035.mp4)
- **Regional scenery, 5.10 s.** The capture preloads the terrain along each camera path before the flybys over Hondarribia and Taüll. [Watch the flybys](videos/releases/0.3.5/opensky-promo-regional_scenery_035.mp4)

Scenery imagery and elevation relief © Instituto Geográfico Nacional de España, rendered in OpenSky under CC BY 4.0. Flight dynamics by JSBSim, LGPL-2.1-or-later. The release promo cuts on the beat of an original score and mixes it with stereo in-game audio. [Data and software credits](../THIRD_PARTY_LICENSES.md)

## Install

- **Windows x64.** Extract the base ZIP and run `OpenSky.bat`. Extract optional scenery ZIPs into the same game folder.
- **Linux amd64.** The `.deb` was built on Ubuntu 24.04 and requires glibc 2.38 or newer. Install it with `sudo apt install ./opensky-vfr_0.3.5_amd64.deb`. Optional scenery packages can go in the same command.

The base download includes Aragón. Optional scenery covers the Catalan coast and Pyrenees, Navarra, and the Basque Country.
