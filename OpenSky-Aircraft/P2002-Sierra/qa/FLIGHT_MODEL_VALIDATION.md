# Sierra flight model acceptance

The current build is an internal prototype. It loads from the per-user aircraft
directory, but JSBSim did not converge at the declared 78 kt and 537 m preview
condition. The only aerodynamic dataset in this project is the preliminary
unpowered clean polar. The final aircraft package and gameplay videos are
pending the checks below.

## 1. Freeze the standalone aircraft

- Check the exterior against the Sierra three-view and dimensions. Match the
  aerodynamic geometry to the exterior, including flap and aileron boundaries,
  the all-moving tail, rudder, fixed gear, and selected propeller.
- Confirm panel controls, analog instruments, fuel selection, dual ignition,
  electrical bus, starter, flaps, and glass water film in a live flight. The
  prototype uses the separate 14 V Rotax systems profile.
- Stage the manifest, original models, rain maps, licenses and aircraft-specific
  data under one package folder. Verify discovery beside the factory 172S from
  an isolated profile.

## 2. Run NASA OpenVSP and VSPAERO

Archive the frozen geometry, solver version, settings, CG reference, run logs,
and results together. Use coarse, medium and fine discretizations on the
baseline cases and compare force and moment coefficients and residual trends
before accepting a grid for the full sweep.

Cover clean, takeoff flap and landing flap configurations across their applicable
airspeeds, angles of attack and sideslip. Include control deflection sweeps,
static stability, pitch/roll/yaw derivatives, drag, propeller thrust and power,
and the effects of propeller slipstream on the wing and tail. Retain the
converged data and record any run with reversed signs, unresolved loads, or an
unstable solution.

VSPAERO is a potential-flow solver. Use flight-manual performance and available
measurements to constrain separated flow, stall, ground behavior and the engine
and propeller. Flag estimates and leave the package in development wherever a
testable performance target remains unresolved.

References: [NASA VSPAERO overview](https://www.nasa.gov/reference/openvsp-vspaero-basics/),
[NASA control surfaces guide](https://www.nasa.gov/reference/openvsp-subsurfaces/),
and [NASA propeller guide](https://www.nasa.gov/reference/openvsp-propellers/).

## 3. Accept the exported JSBSim model

Generate the release XML from the archived data after the OpenVSP runs and
calibration are complete. Check trim at the planned video condition and across
the working speed, mass and CG range. Check takeoff, climb, cruise, approach,
stall and recovery against published Sierra performance. Record the expected
and observed values, the configuration and the comparison tolerances.

The release archive, compatibility notes and new gameplay captures follow
successful integration and validation. Install the archive from a user aircraft
folder and verify that the base installation is untouched.
