"""Characterize the P2002 Sierra flight model in JSBSim.

Runs the generated aircraft through load/mass inspection, the built-in
longitudinal trim, hands-off stability, elevator/aileron/rudder response,
stall and climb tests, and prints an evidence table.

    $env:PYTHONPATH = "OpenSky-Aircraft/.tools/python-jsbsim"
    python qa/flight_test.py
"""

import math
from pathlib import Path

import jsbsim

from check_trim import stage_jsbsim_root

PACKAGE = Path(__file__).resolve().parents[1] / "build" / "p2002_sierra"
DT = 1.0 / 120.0


class Sierra:
    def __init__(self) -> None:
        root = stage_jsbsim_root(PACKAGE)
        self.fdm = jsbsim.FGFDMExec(str(root))
        self.fdm.set_debug_level(0)
        if not self.fdm.load_model("p2002_sierra"):
            raise RuntimeError("could not load p2002_sierra")
        self.reset(78.0, 537.0)
        self.start_engine()
        self.reset(78.0, 537.0)

    def __getitem__(self, name: str) -> float:
        return self.fdm[name]

    def __setitem__(self, name: str, value: float) -> None:
        self.fdm[name] = value

    def reset(self, speed_kt: float, altitude_m: float, gamma_deg: float = 0.0) -> None:
        self["ic/h-sl-ft"] = altitude_m / 0.3048
        self["ic/vc-kts"] = speed_kt
        self["ic/gamma-deg"] = gamma_deg
        self["ic/phi-deg"] = 0.0
        self["ic/theta-deg"] = 0.0
        self["ic/beta-deg"] = 0.0
        self["fcs/aileron-cmd-norm"] = 0.0
        self["fcs/rudder-cmd-norm"] = 0.0
        self["fcs/elevator-cmd-norm"] = 0.0
        self["fcs/pitch-trim-cmd-norm"] = 0.0
        self["fcs/flap-cmd-norm"] = 0.0
        self.fdm.run_ic()

    def start_engine(self) -> None:
        self["propulsion/magneto_cmd"] = 3
        self["fcs/mixture-cmd-norm"] = 1.0
        self["fcs/throttle-cmd-norm"] = 0.1
        self["propulsion/starter_cmd"] = 1
        self.step(2.0)
        self["propulsion/starter_cmd"] = 0
        self["fcs/throttle-cmd-norm"] = 0.65
        self.step(1.0)

    def controls(self, elevator: float = 0.0, aileron: float = 0.0,
                 rudder: float = 0.0, throttle: float = 0.65) -> None:
        self["fcs/elevator-cmd-norm"] = elevator
        self["fcs/aileron-cmd-norm"] = aileron
        self["fcs/rudder-cmd-norm"] = rudder
        self["fcs/throttle-cmd-norm"] = throttle

    def step(self, seconds: float) -> int:
        steps = max(1, int(round(seconds / DT)))
        for _ in range(steps):
            self.fdm.run()
        return steps

    def sample(self) -> dict[str, float]:
        return {
            "cas": self["velocities/vc-kts"],
            "alt": self["position/h-sl-ft"] * 0.3048,
            "alpha": self["aero/alpha-deg"],
            "pitch": self["attitude/pitch-rad"] * 180 / math.pi,
            "roll": self["attitude/roll-rad"] * 180 / math.pi,
            "q": self["velocities/q-aero-rad_sec"] * 180 / math.pi,
            "p": self["velocities/p-aero-rad_sec"] * 180 / math.pi,
            "r": self["velocities/r-aero-rad_sec"] * 180 / math.pi,
            "beta": self["aero/beta-deg"],
            "rpm": self["propulsion/engine/engine-rpm"],
            "vs": self["velocities/h-dot-fps"] * 0.3048,
        }


def report(name: str, detail: str) -> None:
    print(f"{name:<22} {detail}")


def main() -> int:
    s = Sierra()

    weight = s["inertia/weight-lbs"] * 0.45359237
    report("load", f"mass {weight:.0f} kg, wing {s['metrics/Sw-sqft'] * 0.092903:.1f} m2, "
                   f"engine running={s['propulsion/engine/set-running']:.0f}, rpm {s['propulsion/engine/engine-rpm']:.0f}")

    s.reset(78.0, 537.0)
    try:
        s.fdm.do_trim(jsbsim.TrimMode.LONGITUDINAL)
        report("built-in trim", f"status {s.fdm.get_trim_status()}")
    except jsbsim.TrimFailureError:
        report("built-in trim", "FAILED: udot not trimmable at 78 kt / 537 m")

    # Hands-off: throttle fixed, elevator set for a small nose-down moment.
    s.reset(78.0, 537.0)
    s.controls(elevator=0.064, throttle=0.7)
    start = s.sample()
    peak_q = 0.0
    for _ in range(30):
        s.step(1.0)
        peak_q = max(peak_q, abs(s.sample()["q"]))
    end = s.sample()
    report("hands-off 30 s", f"CAS {start['cas']:.0f}->{end['cas']:.0f} kt, "
                             f"alt {start['alt']:.0f}->{end['alt']:.0f} m, "
                             f"alpha {start['alpha']:.1f}->{end['alpha']:.1f} deg, "
                             f"peak q {peak_q:.1f} deg/s")

    # Elevator response (sign of the pitch command).
    for command in (0.2, -0.2):
        s.reset(78.0, 537.0)
        s.controls(throttle=0.7)
        s.step(1.0)
        before = s.sample()
        s.controls(elevator=command, throttle=0.7)
        s.step(2.0)
        after = s.sample()
        report(f"elevator {command:+.1f}", f"q {before['q']:+.1f}->{after['q']:+.1f} deg/s, "
                                          f"alpha {before['alpha']:.1f}->{after['alpha']:.1f} deg, "
                                          f"pitch {before['pitch']:.1f}->{after['pitch']:.1f} deg")

    # Aileron response.
    s.reset(78.0, 537.0)
    s.controls(throttle=0.7)
    s.step(1.0)
    s.controls(aileron=0.3, throttle=0.7)
    s.step(4.0)
    after = s.sample()
    report("aileron +0.3", f"roll rate {after['p']:+.0f} deg/s, bank {after['roll']:+.0f} deg (4 s)")

    # Rudder response.
    s.reset(78.0, 537.0)
    s.controls(throttle=0.7)
    s.step(1.0)
    s.controls(rudder=0.3, throttle=0.7)
    s.step(2.0)
    after = s.sample()
    report("rudder +0.3", f"yaw rate {after['r']:+.0f} deg/s, sideslip {after['beta']:+.1f} deg")

    # Power-off stall: hold full nose-up elevator and idle throttle.
    s.reset(78.0, 537.0)
    s.controls(throttle=0.0)
    s.step(1.0)
    s.controls(elevator=-0.2, throttle=0.0)  # negative command pitches up in this model
    min_cas, max_alpha, max_roll, max_pitch = 999.0, -999.0, 0.0, 0.0
    for _ in range(60):
        s.step(1.0)
        m = s.sample()
        min_cas = min(min_cas, m["cas"])
        max_alpha = max(max_alpha, m["alpha"])
        max_roll = max(max_roll, abs(m["roll"]))
        max_pitch = max(max_pitch, abs(m["pitch"]))
        if m["alt"] < 537.0 - 400.0:
            break
    report("power-off stall", f"min CAS {min_cas:.0f} kt, max alpha {max_alpha:.0f} deg, "
                              f"|bank| max {max_roll:.0f} deg, |pitch| max {max_pitch:.0f} deg")

    # Full-throttle climb from level flight. The stall test may have stopped the
    # engine, so restart it first; reset() preserves the running engine.
    s.start_engine()
    s.reset(78.0, 537.0)
    s.controls(elevator=-0.05, throttle=1.0)
    s.step(15.0)
    rates = []
    for _ in range(10):
        s.step(1.0)
        rates.append(s.sample()["vs"])
    end = s.sample()
    report("full-throttle climb", f"CAS {end['cas']:.0f} kt, climb {sum(rates) / len(rates):+.1f} m/s, "
                                  f"rpm {end['rpm']:.0f}, alpha {end['alpha']:.1f} deg")

    # Idle glide.
    s.reset(78.0, 537.0)
    s.controls(elevator=0.02, throttle=0.0)
    s.step(10.0)
    rates = []
    for _ in range(5):
        s.step(1.0)
        rates.append(s.sample()["vs"])
    end = s.sample()
    report("idle glide", f"CAS {end['cas']:.0f} kt, sink {sum(rates) / len(rates):+.1f} m/s")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
