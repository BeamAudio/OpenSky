"""Run a steady, unpowered, clean-configuration VSPAERO polar."""

import argparse
import csv
from math import isfinite
from pathlib import Path
import shutil
import tempfile

from build_geometry import BODY_SURFACES, LIFTING_SURFACES, REFERENCE_CG
from build_geometry import WING_AREA, WING_MAC, WING_SPAN, vsp


def configure(name, ints, doubles):
    vsp.SetAnalysisInputDefaults(name)
    for key, value in ints.items():
        vsp.SetIntAnalysisInput(name, key, [value])
    for key, value in doubles.items():
        vsp.SetDoubleAnalysisInput(name, key, [value])


def solve(model, output):
    with tempfile.TemporaryDirectory(prefix="opensky-p2002-aero-") as work:
        geometry = Path(work) / model.name
        shutil.copyfile(model, geometry)
        vsp.ClearVSPModel()
        vsp.ReadVSPFile(str(geometry))
        vsp.Update()
        mesh_inputs = {"GeomSet": BODY_SURFACES, "ThinGeomSet": LIFTING_SURFACES}
        configure("VSPAEROComputeGeometry", mesh_inputs, {})
        if not vsp.ExecAnalysis("VSPAEROComputeGeometry"):
            raise RuntimeError("VSPAERO could not generate the aerodynamic mesh")

        ints = {**mesh_inputs, "RefFlag": 0, "AlphaNpts": 7, "BetaNpts": 1,
                "MachNpts": 1, "NCPU": 4, "WakeNumIter": 8, "ReCrefNpts": 1}
        xcg, ycg, zcg = REFERENCE_CG
        doubles = {
            "Sref": WING_AREA, "bref": WING_SPAN, "cref": WING_MAC,
            "Xcg": xcg, "Ycg": ycg, "Zcg": zcg,
            "AlphaStart": -4, "AlphaEnd": 8, "BetaStart": 0, "BetaEnd": 0,
            "MachStart": 0.15, "MachEnd": 0.15, "ReCref": 4.75e6, "ReCrefEnd": 4.75e6,
            "Vinf": 51.04, "Vref": 51.04, "Rho": 1.225,
        }
        configure("VSPAEROSweep", ints, doubles)
        if not vsp.ExecAnalysis("VSPAEROSweep"):
            raise RuntimeError("VSPAERO sweep failed")
        result = vsp.FindLatestResultsID("VSPAERO_Polar")
        if not result:
            raise RuntimeError("VSPAERO did not return a polar")
        fields = {"alpha_deg": "Alpha", "cl": "CLtot", "cdi": "CDi", "cdi_wake": "CDiw", "cm": "CMytot"}
        data = {}
        for label, field in fields.items():
            values = vsp.GetDoubleResults(result, field)
            if len(values) != ints["AlphaNpts"] or not all(isfinite(x) for x in values):
                available = ", ".join(vsp.GetAllDataNames(result))
                raise RuntimeError(f"Bad polar field {field}. Available fields: {available}")
            data[label] = values
        rows = list(zip(*data.values(), strict=True))
        if tuple(data["alpha_deg"]) != (-4, -2, 0, 2, 4, 6, 8):
            raise RuntimeError("The polar does not contain the requested angles")
        if any(b <= a for a, b in zip(data["cl"], data["cl"][1:])):
            raise RuntimeError("The attached-flow lift curve is not monotonic")
        output.parent.mkdir(parents=True, exist_ok=True)
        with output.open("w", newline="", encoding="utf-8") as file:
            table = csv.writer(file, lineterminator="\n")
            table.writerow(data)
            table.writerows(tuple(f"{x:.8g}" for x in row) for row in rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("geometry", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    solve(args.geometry.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
