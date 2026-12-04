# Modding OpenSky

OpenSky mods are installed content folders. The runtime currently supports two content types: aircraft packages and regional scenery packs. Aircraft packages select a native systems profile and ship their flight model, 3D assets, and configuration.

Keep generated packs, downloaded data, caches and temporary bakes outside tracked source. Include attribution and redistribution rights for all content in a mod.

## Aircraft packages

### Install or select an aircraft

The simulator scans these locations:

- `game/aircraft/<id>/` for content shipped with the game or a developer checkout.
- `~/.config/opensky-vfr/aircraft/<id>/` on Linux.
- `%APPDATA%\opensky-vfr\aircraft\<id>\` on Windows.

List packages and start one explicitly:

```bash
./run_sim.sh --list-aircraft
./run_sim.sh --aircraft sample-aircraft
```

Use `run_sim.bat --list-aircraft` and `run_sim.bat --aircraft sample-aircraft` on Windows. The catalog can be listed before installing terrain. Each add-on has its own interactive save under `aircraft-profiles/pack-<id>/` in the configuration directory. The factory 172S can still read its existing `fleet.ini`. An add-on takes its previous shared save as an initial state only when that file belongs to the add-on.

### Package layout

```text
sample-aircraft/
├── aircraft.ini
├── flight/
│   ├── flight.xml
│   └── engine/
│       ├── sample-engine.xml
│       └── sample-propeller.xml
└── models/
    ├── exterior.glb
    └── cockpit.glb
```

`flight/` is the JSBSim model directory. Its main XML file has the same base name as the directory. Add every engine, propeller and other XML dependency referenced from that file. The loader requires a piston engine with a propeller, two fuel tanks and at least three gear units.

The manifest is strict and uses paths relative to the package. Start from the working [C172S manifest](../game/aircraft/c172s/aircraft.ini):

```ini
format = opensky-aircraft
version = 1
id = sample-aircraft
name = Sample Aircraft
manufacturer = Example Works
model = Trainer 100
registration = EC-ABC
systems_profile = single_piston_v1
min_sim_version = 0.3.7
flight_model_dir = flight
exterior_model = models/exterior.glb
cockpit_model = models/cockpit.glb
cockpit_eye_height_m = 0.62
max_flaps_deg = 25
left_tank_capacity_gal = 18
right_tank_capacity_gal = 18
oil_capacity_quarts = 6
bus_voltage = 14
node.exterior_Flap_L = LeftFlap
node.exterior_Flap_R = RightFlap
```

Keep only supported manifest keys. The package loader rejects absolute paths, path traversal, missing files, duplicate IDs and unknown keys. `@shared/...` resolves against shared game assets and is intended for built-in content; community packages should include the assets they need.

`min_sim_version` is optional. It declares the oldest simulator the add-on supports (for example `0.3.7` for a format 2 Rotax pack) so an independent aircraft release can state its compatibility. An older simulator refuses to load the package and reports the required version. Add-ons install beside the game and are not replaced by simulator updates.

### Models and cockpit nodes

Export exterior and cockpit models as GLB with textures embedded. The runtime animates recognized canonical nodes for control surfaces, flaps, doors and aircraft parts. Map a canonical role to your GLTF node with `node.exterior_<CanonicalName>` or `node.cockpit_<CanonicalName>` in the manifest. Unmapped model nodes remain static. The selected systems profile supplies the instrument signals and control behavior.

Test the manifest and package loader with `--list-aircraft`, then launch the aircraft with a fresh or isolated profile. Check that the startup model loads, control nodes animate, the engine can be started, and the package can taxi, take off, land and park. Use a separate test ID to keep development flights out of your release aircraft's save.

### Native aircraft systems profiles

Format 1 uses the legacy `single_piston_v1` profile. The loader also accepts it in format 2. Format 2 adds `rotax_912_uls_v1`, for the carbureted 912 ULS with a fixed-pitch propeller and the 18 A internal-generator installation. Avionics behavior and flight dynamics still depend on the pack's own model and equipment. A format 2 pack needs a simulator build that lists it with `--list-aircraft`.

A Rotax pack must specify `left_tank_capacity_gal`, `right_tank_capacity_gal`, `oil_capacity_quarts`, `max_flaps_deg`, and `max_flap_speed_kt` in indicated knots. It also must specify `parking_height_m` (height of the aircraft origin above level ground), `nose_gear_forward_m`, `main_gear_aft_m`, and `main_gear_half_track_m`. Use `bus_voltage = 14` for the charging bus and set the propeller reduction ratio in the JSBSim propeller XML.

The Rotax profile provides cockpit roles for `MasterStartSwitch`, `IgnitionLeft`, `IgnitionRight`, `FuelPumpSwitch`, `FuelValveLeft`, `FuelValveRight`, `ChokeKnob`, `ThrottleKnob`, `ThrottleKnobLeft`, `FlapLever`, `TrimWheel`, and `ParkingBrake`. Use the combined master/starter role or independent `BatteryMaster` and `StarterButton` nodes as fitted. The propeller animation uses propeller RPM and the tachometer uses engine RPM. The engine's thermal response and electrical load estimates need comparison with data from the modeled installation.

The manifest selects native profiles. It runs no add-on scripts.

## Regional content

The core game release includes Aragón as baseline scenery. Catalunya and other regional scenery packs install independently as regional add-on packs and do not replace that baseline.

Build a region using the World Editor or `builder/build_region.py`. Run the editor from the repository root:

```bash
./run_builder.sh
```

Or use a supported builder preset:

```bash
python3 builder/build_region.py --preset zaragoza-pyrenees-quick
```

For a custom region, provide licensed XYZ imagery and Terrarium elevation tiles, or choose an elevation-only build. Spanish presets use the approved IGN/OurAirports/OSM sources. OSM roads and settlements outside the bundled Spain extracts need a local `.pbf` extract. Keep source attribution in the pack manifest and preserve ODbL share-alike obligations for OSM-derived output.

The runtime loads `.nspack` and optional companions such as `.relief.png`, `_cities.nscity`, `_city_sh.nsshd` and `_scenery.nsscn`. Keep companions beside the pack when sharing it. Install user region packs under `~/.local/share/opensky-vfr/packs/`. The application also loads its shipped data directory and considers a user pack before a shipped copy with the same filename.

## Redistribute a mod

Publish the complete package folder, installation instructions, license/attribution file and a version number. State which game/package format the mod uses. Keep third-party licenses with the assets. Do not include Esri imagery, GPL aircraft models/configurations/textures, or any content without clear redistribution permission. See [third-party licenses](../THIRD_PARTY_LICENSES.md) before sharing.

### Package an independent release

Aircraft and terrain add-ons are versioned separately from the simulator and install beside it; a simulator update does not replace them.

```bash
# Aircraft add-on: validates the manifest, writes the zip, INSTALL.txt,
# COMPATIBILITY.txt and a SHA-256 checksum.
python tools/package_aircraft.py --package path/to/aircraft_package \
    --version 1.0.0 --min-sim-version 0.3.7

# Terrain add-on (Windows zip), independently versioned.
python tools/package_windows.py --addons navarra-basque --addons-only --pack-version 1.0.0

# Terrain add-on (Debian package).
python tools/package_deb.py --version 0.3.7 --addons navarra-basque --pack-version 1.0.0
```

Give each add-on release its own notes, compatibility statement (minimum simulator version and package format), checksum and promo media. The core game release ships only the Aragón baseline; never merge optional aircraft or regional packs into the core archive.

## Current limits

- The runtime requires a JSBSim-compatible flight model and the minimum aircraft hardware listed above.
- Region packs must match the versioned shared protocol; the builder and C++ reader are separate programs.
- Each selected aircraft uses the same saved-base and no-relocation rules.
- The native runtime supports Linux/X11 and Windows. See the [installation instructions](../README.md#installation).
