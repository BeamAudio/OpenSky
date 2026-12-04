"""Build the OpenSky P2002 Sierra's preliminary model in OpenVSP (SI units)."""

import argparse
from math import atan, degrees
from pathlib import Path

import openvsp_config

openvsp_config._IGNORE_IMPORTS = True
import openvsp as vsp

WING_SPAN = 8.60
WING_AREA = 11.50
WING_TAPER = 0.60
WING_ROOT_CHORD = 2 * WING_AREA / (WING_SPAN * (1 + WING_TAPER))
WING_TIP_CHORD = WING_ROOT_CHORD * WING_TAPER
WING_MAC = 2 * WING_ROOT_CHORD * (1 + WING_TAPER + WING_TAPER**2) / (3 * (1 + WING_TAPER))
PROP_FLANGE_X = 0.27  # Approximate station from the three-view.
REFERENCE_CG = (PROP_FLANGE_X + 1.70, 0.0, 1.12)
LIFTING_SURFACES = vsp.SET_FIRST_USER
BODY_SURFACES = vsp.SET_FIRST_USER + 1


def set_parms(geom, group, **values):
    for name, value in values.items():
        parm = vsp.FindParm(geom, name, group)
        if not parm:
            raise RuntimeError(f"OpenVSP parameter not found: {group}.{name}")
        vsp.SetParmVal(parm, float(value))


def wing(name, x, z, semispan, root, tip, tip_offset, thickness, camber,
         dihedral=0, fin=False):
    geom = vsp.AddGeom("WING")
    vsp.SetGeomName(geom, name)
    set_parms(geom, "XForm", X_Rel_Location=x, Z_Rel_Location=z,
              X_Rel_Rotation=90 if fin else 0)
    if fin:
        set_parms(geom, "Sym", Sym_Planar_Flag=vsp.SYM_NONE)
    vsp.SetDriverGroup(geom, 1, vsp.SPAN_WSECT_DRIVER, vsp.ROOTC_WSECT_DRIVER,
                       vsp.TIPC_WSECT_DRIVER)
    set_parms(geom, "XSec_1", Span=semispan, Root_Chord=root, Tip_Chord=tip,
              Sweep=degrees(atan(tip_offset / semispan)), Sweep_Location=0,
              Dihedral=dihedral)
    for section in range(2):
        section_group = f"XSecCurve_{section}"
        set_parms(geom, section_group, ThickChord=thickness, Camber=camber,
                  CamberLoc=0.4)
    vsp.SetSetFlag(geom, LIFTING_SURFACES, True)
    vsp.Update()
    return geom


def fuselage():
    # Stations estimated from the manual's side and top views. Columns are
    # distance aft of spinner tip, width, height, and center above ground.
    stations = [
        (0.00, 0.00, 0.00, 1.22),
        (0.12, 0.20, 0.18, 1.22),
        (0.27, 0.35, 0.28, 1.22),
        (0.48, 0.52, 0.46, 1.15),
        (0.85, 0.71, 0.65, 1.12),
        (1.11, 0.93, 0.80, 1.13),
        (1.76, 1.09, 1.14, 1.19),
        (2.27, 1.11, 1.24, 1.23),
        (2.69, 1.08, 1.20, 1.21),
        (3.17, 0.84, 0.98, 1.14),
        (3.75, 0.64, 0.82, 1.12),
        (4.39, 0.49, 0.66, 1.10),
        (5.00, 0.36, 0.55, 1.10),
        (5.65, 0.27, 0.40, 1.10),
        (6.16, 0.20, 0.27, 1.12),
        (6.40, 0.13, 0.16, 1.13),
        (6.51, 0.00, 0.00, 1.13),
    ]
    length = stations[-1][0]
    geom = vsp.AddGeom("FUSELAGE")
    vsp.SetGeomName(geom, "Fuselage and canopy envelope")
    set_parms(geom, "Design", Length=length)
    surf = vsp.GetXSecSurf(geom, 0)
    while vsp.GetNumXSec(surf) < len(stations):
        vsp.InsertXSec(geom, vsp.GetNumXSec(surf) - 2, vsp.XS_ELLIPSE)
    for index, (x, width, height, z) in enumerate(stations):
        set_parms(geom, f"XSec_{index}", XLocPercent=x / length, ZLocPercent=z / length)
        if width:
            vsp.SetXSecWidthHeight(vsp.GetXSec(surf, index), width, height)
    vsp.SetSetFlag(geom, BODY_SURFACES, True)
    vsp.Update()
    return geom


def build(path):
    vsp.ClearVSPModel()
    vsp.SetSetName(LIFTING_SURFACES, "Lifting surfaces")
    vsp.SetSetName(BODY_SURFACES, "Fuselage")
    fuselage()
    main = wing("Main wing", 1.68, 1.07, WING_SPAN / 2, WING_ROOT_CHORD,
                WING_TIP_CHORD, 0.20, thickness=0.15, camber=0.025, dihedral=5)
    tail = wing("All-moving horizontal tail", 5.92, 1.11, 1.45, 0.69, 0.67,
                0.015, thickness=0.10, camber=0)
    fin = wing("Vertical fin", 4.93, 1.33, 1.10, 1.46, 0.63, 1.05,
               thickness=0.10, camber=0, fin=True)
    for geom, expected in ((main, WING_SPAN), (tail, 2.90), (fin, 1.10)):
        span = vsp.GetParmVal(geom, "TotalSpan", "WingGeom")
        if abs(span - expected) > 0.001:
            raise RuntimeError(f"Span mismatch for {vsp.GetGeomName(geom)}: {span}")
    area = vsp.GetParmVal(main, "TotalArea", "WingGeom")
    if abs(area - WING_AREA) > 0.001:
        raise RuntimeError(f"Wing area mismatch: {area}")
    path.parent.mkdir(parents=True, exist_ok=True)
    vsp.WriteVSPFile(str(path), vsp.SET_ALL)
    if not path.is_file():
        raise RuntimeError(f"Could not write {path}")
    return main


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    build(args.output.resolve())
    print(vsp.GetVSPVersion())
    print(f"Wing: {WING_SPAN:.2f} m span, {WING_AREA:.2f} m² planform, {WING_MAC:.3f} m MAC")


if __name__ == "__main__":
    main()
