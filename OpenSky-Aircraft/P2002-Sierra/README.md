# OpenSky P2002 Sierra

An independent aircraft add-on project for OpenSky. The model represents the original fixed-gear, fixed-pitch 600 kg Sierra configuration. Geometry, cockpit art, and aircraft configuration are authored for this project. Manufacturer drawings, photographs, logos, and flight manuals are used as reference only and are not redistributed.

## Aircraft and aerodynamics

- The [OpenVSP model](aero/opensky-p2002-sierra.vsp3) describes the fuselage, low wing, stabilator, and fin. It uses the published 8.60 m span, 11.50 m² wing area, 5° dihedral, 0.60 taper, and 2.90 m stabilator span.
- The [VSPAERO attached-flow polar](aero/attached-flow.csv) has seven clean-airframe points from −4° through +8° angle of attack at Mach 0.15 and Reynolds 4.75 million. It has not been checked against flight data or a mesh-convergence study.
- The generated JSBSim model uses the polar as its clean-flight aerodynamic basis. Stall behavior, separated-flow coefficients, flap effects, propeller curves, mass moments, and control authority still contain engineering estimates. The aircraft is not a validated flight model.

## Appearance and cockpit

The original Blender exterior model includes the canopy, rear quarter windows, fixed landing gear, two-blade propeller, and separate primary control surfaces. The proportions were checked against the three-view dimensions in the flight manual. The 2008 Sierra photograph was used as a non-redistributed reference.

The cockpit is modeled around the original Sierra panel layout in flight manual figure 1-2. It includes a rounded instrument panel, pilot and copilot seats, four-point harness geometry, control sticks, pedals, dual ignition switches, separate fuel valves, throttle and choke controls, and the analog airspeed, altimeter, vertical speed, and engine gauges. Exported needle nodes use OpenSky's live instrument animation.

![OpenSky P2002 Sierra cockpit preview](visual/output/opensky-p2002-sierra-cockpit.png)

Rain maps are generated for the front windshield and the side and rear cabin glazing. The panes carry runtime rain UVs. The rain maps and UVs have not yet passed a live OpenSky rendering review. The Sierra flight manual documents a clear windshield and sliding canopy but no powered wiper, so this model includes no wiper.

## Installing an aircraft pack

The pack is designed to live as a self-contained folder in OpenSky's per-user aircraft directory. On Windows this is %APPDATA%/opensky-vfr/aircraft/p2002_sierra. On Linux it is ~/.config/opensky-vfr/aircraft/p2002_sierra. The folder contains aircraft.ini, flight/, models/, and rain/. The aircraft manifest and every asset path are relative to that folder.

The format 2 `rotax_912_uls_v1` systems profile and declarative PBR/canopy keys (`has_wipers`, `canopy_continuous`, `starts_cold_and_dark`, `material.*`) require OpenSky `0.3.7` or newer.

For `0.2.0-beta`, the add-on was calibrated, inspected, round-trip verified in `tools/aircraft_editor.py`, validated on Renoir `Balanced (F1)` (`66.3–90.2 FPS`), and packaged as standalone `dist/OpenSky-Aircraft-p2002_sierra-0.2.0-beta.zip` (see [../../docs/RELEASE_AIRCRAFT_P2002_0.2.0-beta.md](../../docs/RELEASE_AIRCRAFT_P2002_0.2.0-beta.md)).

See [qa/FLIGHT_TEST_RESULTS.md](qa/FLIGHT_TEST_RESULTS.md) and [qa/PERFORMANCE_IGPU.md](qa/PERFORMANCE_IGPU.md) for the `0.2.0-beta` verification records, and edit or package the installed add-on interactively with:

```bash
python3 tools/aircraft_editor.py
```

## Building the source models

Use Python 3.13 with OpenVSP 3.57.1 and Blender 4.5 or later. Set $vspHome to your local OpenVSP installation before running these commands from this directory.

```powershell
$vspHome = 'C:/path/to/OpenVSP-3.57.1-win64'
$env:PYTHONPATH = "$vspHome/python/openvsp;$vspHome/python/openvsp_config"
python aero/build_geometry.py aero/opensky-p2002-sierra.vsp3
python aero/run_polar.py aero/opensky-p2002-sierra.vsp3 aero/attached-flow.csv
blender --background --python visual/build_exterior.py -- visual/output
blender --background --python visual/build_cockpit.py -- visual/output/opensky-p2002-sierra-exterior.blend visual/output build/p2002_sierra/models --render
python aero/build_flight_model.py aero/attached-flow.csv build/p2002_sierra/flight
```

The Blender cockpit export expects the rain generator in the OpenSky source tree:

```powershell
python integration/build_rain_maps.py C:/path/to/OpenSky/tools/generate_windscreen_rain.py build/p2002_sierra/rain
```

The [aircraft manifest template](integration/aircraft.ini.in) describes a format 2 pack. The aircraft flight model, models, and rain folders are generated development outputs until flight, cockpit, wet-glass, and installation checks pass.

## References and licenses

- [Tecnam P2002 Sierra Flight Manual, revision 4.00](https://www.northcoastair.com/documents/Tecnam%20P2002%20Sierra%20Manuale.pdf), including figure 1-1, figure 1-2, and sections 1.3, 1.4, 1.7–1.9, 2.1.16, and 4.4. Used as a measurement and systems reference.
- [OpenVSP Python API](https://openvsp.org/pyapi_docs/latest/).
- [OpenSky 0.3.6](https://github.com/BeamAudio/OpenSky/releases/tag/v0.3.6) and its [aircraft-package loader](https://github.com/BeamAudio/OpenSky/blob/v0.3.6/sim_engine/src/aircraft_package.cpp).

Do not redistribute the reference manual, image, photographs, logos, or source aircraft models. All custom aircraft geometry and the generated cockpit textures in this project are original. Third-party aircraft pack contents must ship with a compatible license and attribution.
