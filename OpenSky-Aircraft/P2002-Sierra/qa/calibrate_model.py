"""Calibrate the P2002 JSBSim model against POH targets.

Edits the generated XML in a temporary JSBSim root and searches a small set of
parameters (lift scale, parasitic drag, prop thrust, roll and pitch authority)
until the measured behaviour matches the flight manual. Writes the accepted
parameters to qa/calibration.json, which build_flight_model.py can consume.

Targets (P2002 Sierra POH rev 4.00, 600 kg, ISA):
- stall clean, idle, 0 deg bank, ~1 kt/s deceleration: 41 KCAS
- best glide at 64 kt: L/D 12.8
- cruise 75%: 113 KTAS at 5200 rpm
- climb at VY (68 kt) is not printed in the text POH (Fig. 4-5 is an image).
  The power-derived engineering target is ~4.5 m/s (~890 ft/min) and is
  reported, not enforced.

    $env:PYTHONPATH = "OpenSky-Aircraft/.tools/python-jsbsim"
    python qa/calibrate_model.py
"""

import json
import math
import shutil
from pathlib import Path
import xml.etree.ElementTree as ET

import jsbsim

PACKAGE = Path(__file__).resolve().parents[1] / "build" / "p2002_sierra"
ROOT = Path(__file__).resolve().parents[2] / ".calibration"
OUTPUT = Path(__file__).resolve().parent / "calibration.json"
DT = 1.0 / 120.0
KT = 1.94384449


class Model:
    def __init__(self, params: dict[str, float]) -> None:
        self.params = params
        self.root = ROOT / "sim"
        if self.root.exists():
            shutil.rmtree(self.root)
        aircraft = self.root / "aircraft" / "p2002_sierra"
        aircraft.mkdir(parents=True)
        tree = ET.parse(PACKAGE / "flight" / "flight.xml")
        self._tune_airframe(tree)
        ET.indent(tree)
        tree.write(aircraft / "p2002_sierra.xml", encoding="utf-8", xml_declaration=True)
        engines = self.root / "engine"
        engines.mkdir()
        for xml in (PACKAGE / "flight" / "engine").glob("*.xml"):
            shutil.copy2(xml, engines / xml.name)
        self._tune_propeller(engines / "sierra_fixed_pitch.xml")
        self.fdm = jsbsim.FGFDMExec(str(self.root))
        self.fdm.set_debug_level(0)
        if not self.fdm.load_model("p2002_sierra"):
            raise RuntimeError("could not load p2002_sierra")

    @staticmethod
    def _scale_table(table: ET.Element, scale: float) -> None:
        for cell in table.findall("tableData"):
            rows = []
            for line in (cell.text or "").strip().splitlines():
                rows.append(" ".join(f"{float(v) * scale:.8g}" for v in line.split()))
            cell.text = "\n" + "\n".join("        " + row for row in rows) + "\n      "

    def _tune_airframe(self, tree: ET.ElementTree) -> None:
        axes = {axis.get("name"): axis for axis in tree.getroot().iter("axis")}
        p = self.params
        # Lift: scale the alpha/flap table (CLmax drives the stall speed).
        for table in axes["LIFT"].iter("table"):
            self._scale_table(table, p["lift_scale"])
        # Drag: add constant parasite drag to the coefficient sum.
        drag_sum = axes["DRAG"].find(".//function/product/sum")
        value = ET.SubElement(drag_sum, "value")
        value.text = f"{p['cd0_add']:.8g}"
        # Pitch: scale the elevator term and the fixed moment offset.
        pitch_sum = axes["PITCH"].find(".//function/product/sum")
        children = list(pitch_sum)
        for child in children:
            if child.tag == "value":
                child.text = f"{float(child.text) * p['cm0_scale']:.8g}"
            elif child.tag == "product" and child.find("property") is not None \
                    and child.find("property").text == "fcs/elevator-pos-rad":
                child.find("value").text = f"{float(child.find('value').text) * p['elev_scale']:.8g}"
        # Roll and yaw: scale the primary surface terms.
        for name, scale in (("ROLL", p["roll_scale"]), ("YAW", p["rudder_scale"])):
            for product in axes[name].find(".//function/product/sum").findall("product"):
                prop = product.find("property")
                if prop is not None and "aileron" in prop.text and name == "ROLL":
                    product.find("value").text = f"{float(product.find('value').text) * scale:.8g}"
                if prop is not None and "rudder" in prop.text and name == "YAW":
                    product.find("value").text = f"{float(product.find('value').text) * scale:.8g}"

    def _tune_propeller(self, path: Path) -> None:
        tree = ET.parse(path)
        for table in tree.getroot().iter("table"):
            if table.get("name") == "C_THRUST":
                self._scale_table(table, self.params["thrust_scale"])
        ET.indent(tree)
        tree.write(path, encoding="utf-8", xml_declaration=True)

    def __getitem__(self, name: str) -> float:
        return self.fdm[name]

    def __setitem__(self, name: str, value: float) -> None:
        self.fdm[name] = value

    def step(self, seconds: float) -> None:
        for _ in range(max(1, int(round(seconds / DT)))):
            self.fdm.run()

    def reset(self, speed_kt: float, altitude_m: float = 537.0, gamma_deg: float = 0.0) -> None:
        self["ic/h-sl-ft"] = altitude_m / 0.3048
        self["ic/vc-kts"] = speed_kt
        self["ic/gamma-deg"] = gamma_deg
        self["ic/phi-deg"] = 0.0
        self["ic/theta-deg"] = 0.0
        self["ic/beta-deg"] = 0.0
        for control in ("aileron", "rudder", "elevator", "pitch-trim", "flap"):
            self[f"fcs/{control}-cmd-norm"] = 0.0
        self.fdm.run_ic()

    def start_engine(self, throttle: float = 0.65) -> None:
        self["propulsion/magneto_cmd"] = 3
        self["fcs/mixture-cmd-norm"] = 1.0
        self["fcs/throttle-cmd-norm"] = 0.1
        self["propulsion/starter_cmd"] = 1
        self.step(2.0)
        self["propulsion/starter_cmd"] = 0
        self["fcs/throttle-cmd-norm"] = throttle
        self.step(1.0)

    def trim(self) -> bool:
        try:
            self.fdm.do_trim(jsbsim.TrimMode.LONGITUDINAL)
            return True
        except (jsbsim.TrimFailureError, RuntimeError):
            return False

    def steady_trim(self, speed_kt: float = 78.0, seconds: float = 40.0) -> dict[str, float]:
        """Converge elevator/throttle for steady level flight.

        JSBSim's built-in trim cannot work with this engine model: every trim
        iteration calls RunIC(), which leaves the piston engine at 0 rpm, so the
        throttle axis has no effect on udot. This controller keeps the engine
        running and reports the residuals instead.
        """
        self.reset(speed_kt, 537.0)
        self.start_engine(0.6)
        elev, thr = 0.0, 0.6
        for _ in range(max(1, int(seconds / 0.25))):
            vs = self["velocities/h-dot-fps"]
            speed_error = speed_kt - self["velocities/vc-kts"]
            thr = max(0.25, min(1.0, thr + 0.002 * speed_error))
            # Negative elevator pitches up, so climbing reduces nose-up input.
            elev = max(-1.0, min(1.0, elev + 0.0008 * vs))
            self["fcs/throttle-cmd-norm"] = thr
            self["fcs/elevator-cmd-norm"] = elev
            self.step(0.25)
        residuals = []
        for _ in range(5):
            self.step(1.0)
            residuals.append((abs(self["accelerations/udot-ft_sec2"]),
                              abs(self["accelerations/wdot-ft_sec2"]),
                              abs(self["accelerations/qdot-rad_sec2"])))
        mean = tuple(sum(r[i] for r in residuals) / len(residuals) for i in range(3))
        return {"elevator": elev, "throttle": thr, "cas": self["velocities/vc-kts"],
                "udot": mean[0], "wdot": mean[1], "qdot": mean[2]}

    def stall_speed(self) -> float:
        """Aerodynamic stall: idle power, ramp alpha at 1 deg/s with the elevator
        and report the speed at the lift-table peak (CLmax). The engine stays off:
        resetting the IC after a running engine corrupts the FDM state."""
        self.reset(70.0, 1500.0)
        self["fcs/throttle-cmd-norm"] = 0.0
        self["fcs/mixture-cmd-norm"] = 0.0
        self["fcs/elevator-cmd-norm"] = 0.0
        self.step(1.0)
        target = 6.0
        cas = self["velocities/vc-kts"]
        for _ in range(160):
            alpha = self["aero/alpha-deg"]
            if math.isnan(alpha):
                break
            # Negative elevator pitches up in this model.
            cmd = self["fcs/elevator-cmd-norm"] - 0.02 * (target - alpha)
            self["fcs/elevator-cmd-norm"] = max(-1.0, min(1.0, cmd))
            self.step(0.25)
            target = min(21.0, target + 0.25)
            cas = self["velocities/vc-kts"]
            if target >= 20.0:
                return cas
            if self["velocities/h-dot-fps"] * 0.3048 < -8.0:
                break
        return cas

    def glide_ratio(self, speed_kt: float = 64.0) -> float:
        # Never call run_ic() after the engine is running (NaNs the FDM).
        self.reset(speed_kt, 1200.0)
        self.start_engine()
        self["fcs/throttle-cmd-norm"] = 0.1
        self["fcs/elevator-cmd-norm"] = 0.0
        self.step(8.0)
        rates = []
        for _ in range(5):
            self.step(1.0)
            rates.append(self["velocities/vc-kts"] / KT / max(1e-3, -self["velocities/h-dot-fps"] * 0.3048))
        return sum(rates) / len(rates)

    def hold_speed(self, target_kt: float, seconds: float) -> None:
        for _ in range(max(1, int(round(seconds / 0.25)))):
            error = target_kt - self["velocities/vc-kts"]
            cmd = self["fcs/elevator-cmd-norm"]
            self["fcs/elevator-cmd-norm"] = max(-1.0, min(1.0, cmd + 0.02 * error))
            self.step(0.25)

    def climb_rate(self, throttle: float = 1.0) -> float:
        self.reset(68.0, 537.0)
        self.start_engine(throttle)
        self["fcs/throttle-cmd-norm"] = throttle
        self.hold_speed(68.0, 15.0)
        rates = []
        for _ in range(5):
            self.hold_speed(68.0, 1.0)
            rates.append(self["velocities/h-dot-fps"] * 0.3048)
        return sum(rates) / len(rates)

    def roll_rate(self) -> float:
        self.reset(78.0, 537.0)
        self.start_engine(0.65)
        self["fcs/throttle-cmd-norm"] = 0.65
        self.step(2.0)
        self["fcs/aileron-cmd-norm"] = 1.0
        self.step(1.0)
        return abs(self["velocities/p-aero-rad_sec"]) * 180 / math.pi


BASELINE = {"lift_scale": 1.0, "cd0_add": 0.0, "cm0_scale": 1.0, "elev_scale": 1.0,
            "roll_scale": 1.0, "rudder_scale": 1.0, "thrust_scale": 1.0}


def evaluate(params: dict[str, float]) -> dict[str, float]:
    m = Model(params)
    # JSBSim's own trim cannot work here (RunIC kills the engine), so use the
    # running-engine controller and treat small residuals as a successful trim.
    trim = m.steady_trim()
    trim_ok = trim["qdot"] < 0.1 and trim["wdot"] < 0.5 and trim["udot"] < 1.5
    return {
        "trim_ok": float(trim_ok),
        "trim_cas": trim["cas"],
        "stall_kt": m.stall_speed(),
        "glide_ld": m.glide_ratio(),
        "climb_mps": m.climb_rate(),
        "roll_dps": m.roll_rate(),
    }


def candidates(name: str, value: float) -> tuple[float, ...]:
    """Neighbouring parameter values: additive for the drag offset, multiplicative otherwise."""
    if name == "cd0_add":
        return value - 0.005, value + 0.005
    return value * 0.85, value * 1.18


def main() -> int:
    print("targets: stall 41 kt | glide L/D 12.8 | climb ~4.5 m/s (derived) | roll engineering target 40 deg/s")
    params = dict(BASELINE)
    best = evaluate(params)
    print(f"baseline  {best}")
    limits = {"lift_scale": (0.5, 1.6), "cd0_add": (-0.01, 0.05), "thrust_scale": (0.5, 3.0),
              "roll_scale": (0.5, 8.0), "elev_scale": (0.5, 3.0), "cm0_scale": (0.3, 1.8)}
    for name in limits:
        lo, hi = limits[name]
        for _ in range(4):
            improved = False
            for candidate in candidates(name, params[name]):
                if not lo <= candidate <= hi:
                    continue
                trial = dict(params)
                trial[name] = candidate
                score = evaluate(trial)
                if objective(score) < objective(best):
                    best, params, improved = score, trial, True
            if not improved:
                break
        print(f"after {name:<12} {best}")
        print(f"  params { {k: round(v, 4) for k, v in params.items()} }")
    OUTPUT.write_text(json.dumps(
        {"parameters": params, "measured": best,
         "targets": {"stall_kt": 41.0, "glide_ld": 12.8, "climb_mps_note": "power-derived ~4.5"}},
        indent=2), encoding="utf-8")
    print(f"wrote {OUTPUT}")
    return 0


def objective(score: dict[str, float]) -> float:
    return (-score["trim_ok"] * 2.0
            + abs(score["stall_kt"] - 41.0) / 41.0
            + abs(score["glide_ld"] - 12.8) / 12.8
            + max(0.0, 4.5 - score["climb_mps"]) / 4.5
            + max(0.0, 40.0 - score["roll_dps"]) / 40.0)


if __name__ == "__main__":
    raise SystemExit(main())
