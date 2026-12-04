"""Check P2002 Sierra trim and short-period stability in JSBSim.

Loads the generated aircraft from build/p2002_sierra, sets the documented
preview condition, runs a longitudinal trim, then simulates a few seconds
and reports drift. Requires the bundled python-jsbsim:

    $env:PYTHONPATH = "OpenSky-Aircraft/.tools/python-jsbsim"
    python qa/check_trim.py --speed-kt 78 --altitude-m 537
"""

import argparse
import math
import shutil
from pathlib import Path

import jsbsim


def stage_jsbsim_root(source: Path) -> Path:
    """Arrange the OpenSky package into a standard JSBSim root layout."""
    root = source.parent / ".jsbsim-qa"
    if root.exists():
        shutil.rmtree(root)
    aircraft = root / "aircraft" / "p2002_sierra"
    aircraft.mkdir(parents=True)
    shutil.copy2(source / "flight" / "flight.xml", aircraft / "p2002_sierra.xml")
    engine = root / "engine"
    engine.mkdir()
    for xml in (source / "flight" / "engine").glob("*.xml"):
        shutil.copy2(xml, engine / xml.name)
    return root


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--speed-kt", type=float, default=78.0)
    parser.add_argument("--altitude-m", type=float, default=537.0)
    parser.add_argument("--fuel-lbs", type=float, default=None,
                        help="fuel per tank; default keeps the model contents")
    parser.add_argument("--flaps", type=float, default=0.0, help="0..1 flap command")
    parser.add_argument("--throttle", type=float, default=0.65)
    parser.add_argument("--run-seconds", type=float, default=5.0)
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    package = Path(__file__).resolve().parents[1] / "build" / "p2002_sierra"
    root = stage_jsbsim_root(package)
    fdm = jsbsim.FGFDMExec(str(root))
    fdm.set_debug_level(0)
    if not fdm.load_model("p2002_sierra"):
        print("ERROR: could not load p2002_sierra")
        return 1

    if args.fuel_lbs is not None:
        for tank in range(2):
            fdm[f"propulsion/tank[{tank}]/contents-lbs"] = args.fuel_lbs

    fdm["ic/h-sl-ft"] = args.altitude_m / 0.3048
    fdm["ic/vc-kts"] = args.speed_kt
    fdm["ic/gamma-deg"] = 0.0
    fdm["ic/phi-deg"] = 0.0
    fdm["ic/theta-deg"] = 0.0
    fdm["ic/beta-deg"] = 0.0
    fdm["fcs/flap-cmd-norm"] = args.flaps
    fdm.run_ic()

    # Start the Rotax the way the cockpit does: both magnetos, rich mixture,
    # starter, then set the test throttle. JSBSim needs the engine turning
    # before a longitudinal trim can balance thrust against drag.
    fdm["propulsion/magneto_cmd"] = 3
    fdm["fcs/mixture-cmd-norm"] = 1.0
    fdm["fcs/throttle-cmd-norm"] = 0.1
    fdm["propulsion/starter_cmd"] = 1
    for _ in range(int(2.0 / fdm.get_delta_t())):
        fdm.run()
    fdm["propulsion/starter_cmd"] = 0
    fdm["fcs/throttle-cmd-norm"] = args.throttle
    for _ in range(int(1.0 / fdm.get_delta_t())):
        fdm.run()

    # Restore the exact test condition now that the engine is running.
    fdm["ic/h-sl-ft"] = args.altitude_m / 0.3048
    fdm["ic/vc-kts"] = args.speed_kt
    fdm["ic/gamma-deg"] = 0.0
    fdm["ic/theta-deg"] = 0.0
    fdm.run_ic()

    mass_kg = fdm["inertia/weight-lbs"] * 0.45359237
    print(f"mass {mass_kg:.1f} kg   fuel {fdm['propulsion/tank[0]/contents-lbs']:.1f} lbs/tank")

    status = "not run"
    try:
        fdm.do_trim(jsbsim.TrimMode.LONGITUDINAL)
        status = str(fdm.get_trim_status())
    except jsbsim.TrimFailureError as exc:
        status = f"FAILED: {exc}"
    except Exception as exc:  # noqa: BLE001 - report whatever JSBSim raised
        status = f"FAILED: {type(exc).__name__}: {exc}"

    print(f"trim: {status}")
    print(f"  alpha      {fdm['aero/alpha-deg']:8.3f} deg")
    print(f"  elevator   {math.degrees(fdm['fcs/elevator-pos-rad']):8.3f} deg")
    print(f"  throttle   {fdm['fcs/throttle-cmd-norm']:8.3f}")
    print(f"  pitch      {fdm['attitude/pitch-rad'] * 180 / math.pi:8.3f} deg")
    print(f"  CAS        {fdm['velocities/vc-kts']:8.2f} kt")
    print(f"  altitude   {fdm['position/h-sl-ft'] * 0.3048:8.1f} m")
    print(f"  engine rpm {fdm['propulsion/engine/engine-rpm']:8.0f}")

    if args.run_seconds <= 0:
        return 0 if not status.startswith("FAILED") else 2

    dt = fdm.get_delta_t()
    steps = int(round(args.run_seconds / dt))
    cas0 = fdm["velocities/vc-kts"]
    alt0 = fdm["position/h-sl-ft"] * 0.3048
    for _ in range(steps):
        fdm.run()
    cas1 = fdm["velocities/vc-kts"]
    alt1 = fdm["position/h-sl-ft"] * 0.3048

    if not args.quiet:
        print(f"after {args.run_seconds:g}s: "
              f"CAS {cas0:.1f} -> {cas1:.1f} kt ({cas1 - cas0:+.1f}), "
              f"alt {alt0:.1f} -> {alt1:.1f} m ({alt1 - alt0:+.1f})")
    return 0 if not status.startswith("FAILED") else 2


if __name__ == "__main__":
    raise SystemExit(main())
