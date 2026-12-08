"""Generate the P2002 JSBSim model from the attached-flow polar and POH targets."""

import argparse
import csv
import math
from pathlib import Path
import xml.etree.ElementTree as ET


DISPLACEMENT_IN3 = 82.4
GEAR_RATIO = 2.42857143
CG = (1.97, 0, 1.12)
FLAPS = (0, 15/38, 1)


def add(parent, tag, value=None, **attrs):
    child = ET.SubElement(parent, tag, {key: str(val) for key, val in attrs.items()})
    if value is not None:
        child.text = f"{value:.8g}" if isinstance(value, float) else str(value)
    return child


def values(parent, items):
    for tag, value, *units in items:
        add(parent, tag, value, **({"unit": units[0]} if units else {}))


def location(parent, xyz, name=None):
    attrs = {"name": name} if name else {}
    values(add(parent, "location", unit="M", **attrs), zip(("x", "y", "z"), xyz))


def table(parent, rows, row_prop=None, col_prop=None, **attrs):
    elem = add(parent, "table", **attrs)
    if row_prop:
        add(elem, "independentVar", row_prop, lookup="row")
    if col_prop:
        add(elem, "independentVar", col_prop, lookup="column")
    add(elem, "tableData", "\n" + "\n".join("        " + " ".join(f"{n:.8g}" for n in row)
                                             for row in rows) + "\n      ")
    return elem


def write(parent, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    ET.indent(parent)
    ET.ElementTree(parent).write(path, encoding="utf-8", xml_declaration=True)


def make_engine(path):
    engine = ET.Element("piston_engine", name="OpenSky 912 ULS")
    values(engine, [
        ("maxhp", 98.5, "HP"), ("maxrpm", 5800), ("idlerpm", 1400),
        ("displacement", DISPLACEMENT_IN3, "IN3"), ("bore", 3.3071, "IN"),
        ("stroke", 2.40157, "IN"), ("cylinders", 4), ("cycles", 4),
        ("compression-ratio", 10.8), ("bsfc", .43, "LBS/HP*HR"),
        ("minmp", 10.8, "INHG"), ("maxmp", 29.92, "INHG"),
        ("sparkfaildrop", .04), ("starter-rpm", 1700), ("starter-torque", 16, "FT*LBS"),
    ])
    # The manual's 5.3 gal/h at 75% power constrains the steady-state specific
    # fuel consumption to about 0.43 lb/(hp h) at the project's 6 lb/gal fuel
    # density. JSBSim calibrates ISFC at full-rich FAR 0.0884; the Rotax's
    # automatic carburettors run at FAR ~0.078 (OpenSky mixture command 0.88),
    # so efficiency is scaled to give rated power there (FAR*ME/0.0884 ~ 1).
    table(engine, [(.05, 0), (.057, .40), (.065, .95), (.072, 1.13), (.078, 1.14),
                   (.083, 1.08), (.0884, 1), (.100, .85), (.114, .48), (.13, 0)],
          name="MIXTURE", type="internal")
    write(engine, path / "rotax_912_uls.xml")
    prop = ET.Element("propeller", name="Sierra 1.73 m fixed-pitch two blade")
    # Reflected prop + gearbox + Rotax flywheel inertia (I_prop + N^2 * I_eng).
    values(prop, [("diameter", 68.11024, "IN"), ("ixx", 1.14, "SLUG*FT2"), ("numblades", 2),
                  ("gearratio", GEAR_RATIO), ("minpitch", 19), ("maxpitch", 19), ("constspeed", 0)])
    # Engineering estimate for a cruise-pitched fixed prop, built from a power
    # coefficient and an efficiency curve (C_T = eta * C_P / J): ~5,100 engine rpm
    # static, ~5,550 rpm in the Vy climb, peak efficiency ~0.77 near cruise J.
    advance = (-.2, 0, .2, .4, .53, .6, .75, .9, .95, 1.05, 1.15, 1.3, 1.5, 1.7)
    thrust = (.112, .106, .099, .0839, .0766, .0703, .057, .0464, .0433, .0348, .0241, .0077, -.008, -.020)
    power = (.074, .0695, .066, .061, .058, .057, .0555, .055, .0545, .050, .042, .025, .004, -.018)
    for name, coeff in (("C_THRUST", thrust), ("C_POWER", power)):
        table(prop, zip(advance, coeff), name=name, type="internal")
    write(prop, path / "sierra_fixed_pitch.xml")


def make_airframe(root):
    header = add(root, "fileheader")
    values(header, [
        ("author", "OpenSky aircraft contributors"),
        ("description", "Original 600 kg fixed-gear Sierra model. OpenVSP attached-flow baseline and POH constraints."),
        ("license", "CC0-1.0"),
    ])
    metrics = add(root, "metrics")
    values(metrics, [("wingarea", 11.50, "M2"), ("wingspan", 8.60, "M"), ("chord", 1.37, "M"),
                     ("htailarea", 1.99, "M2"), ("htailarm", 4.13, "M"),
                     ("vtailarea", .81, "M2"), ("vtailarm", 3.82, "M")])
    location(metrics, CG, "AERORP")
    location(metrics, (2.30, -.245, 1.65), "EYEPOINT")
    location(metrics, CG, "VRP")
    mass = add(root, "mass_balance")
    # Dimension-scaled from the validated 172S inertias (948/1346/1967 slug*ft2
    # at 1043 kg, 11.0 m span, 8.28 m length): scale by the 600 kg mass ratio and
    # by (8.6/11.0)^2 for roll and (6.6/8.28)^2 for pitch/yaw. The previous
    # 355/495/770 values were far below any light-aircraft radius of gyration
    # and made the airframe respond several times faster than the 172S.
    values(mass, [("ixx", 455, "KG*M2"), ("iyy", 720, "KG*M2"), ("izz", 975, "KG*M2"),
                  ("ixz", 18, "KG*M2"), ("emptywt", 331, "KG")])
    # The POH loading arms use an aircraft-specific offset datum. Preserve
    # the published differences between the empty, fuel, seats and baggage arms.
    location(mass, (1.965, 0, 1.10), "CG")
    for name, weight, point in (
        ("Pilot", 90, (2.043, -.235, 1.26)), ("Copilot", 90, (2.043, .235, 1.26)),
        ("Baggage", 17.15, (2.443, 0, 1.14)),
    ):
        entry = add(mass, "pointmass", name=name)
        add(entry, "weight", weight, unit="KG")
        location(entry, point)
    gear = add(root, "ground_reactions")
    for name, kind, xyz, spring, damping, brakes, steer in (
        # Main springs are matched to the ~80% of the weight carried just aft of
        # the CG. At 2150 lb/ft the struts compressed 8 cm more than the nose
        # strut and parked the aircraft 1.3 deg nose-high; 2750 restores a
        # level stance without changing the nose gear.
        ("NOSE", "BOGEY", (.65, 0, 0), 1550, 195, "NONE", 22),
        ("LEFT_MAIN", "BOGEY", (2.27, -.925, 0), 2750, 320, "LEFT", 0),
        ("RIGHT_MAIN", "BOGEY", (2.27, .925, 0), 2750, 320, "RIGHT", 0),
        ("LEFT_TIP", "STRUCTURE", (2.64, -4.25, 1.38), 870, 140, "NONE", 0),
        ("RIGHT_TIP", "STRUCTURE", (2.64, 4.25, 1.38), 870, 140, "NONE", 0),
        ("TAIL", "STRUCTURE", (6.2, 0, 1.00), 680, 120, "NONE", 0),
    ):
        contact = add(gear, "contact", name=name, type=kind)
        location(contact, xyz)
        values(contact, [("static_friction", .86), ("dynamic_friction", .59), ("rolling_friction", .020),
                         ("spring_coeff", spring, "LBS/FT"), ("damping_coeff", damping, "LBS/FT/SEC"),
                         ("max_steer", steer, "DEG"), ("brake_group", brakes), ("retractable", 0)])
    propulsion = add(root, "propulsion")
    engine = add(propulsion, "engine", file="rotax_912_uls")
    add(engine, "feed", 0)
    add(engine, "feed", 1)
    prop = add(engine, "thruster", file="sierra_fixed_pitch")
    location(prop, (.23, 0, 1.186))
    values(add(prop, "orient", unit="DEG"), [("roll", 0), ("pitch", 0), ("yaw", 0)])
    add(prop, "sense", 1)
    add(prop, "p_factor", 4.4)
    for i, side in enumerate((-1, 1)):
        tank = add(propulsion, "tank", number=i, type="FUEL")
        location(tank, (1.773, side*1.04, 1.14))
        values(tank, [("capacity", 79.2, "LBS"), ("contents", 79.2, "LBS"), ("unusable-volume", .132, "GAL")])
    fcs = add(root, "flight_control", name="Sierra stick, pedals and electric flaps")
    inputs = add(fcs, "channel", name="Control deflections")
    command = add(inputs, "summer", name="Stabilator and anti-servo tab")
    values(command, [("input", "fcs/elevator-cmd-norm"), ("input", "fcs/pitch-trim-cmd-norm")])
    values(add(command, "clipto"), [("min", -1), ("max", 1)])
    add(command, "output", "sierra/stabilator-command")
    # The stabilator drives the whole horizontal tail, so its travel is much
    # smaller than a hinged elevator's. The earlier -23/+17 deg range gave
    # ~25 deg of pitch change from 20% stick in two seconds; -16/+12 keeps
    # full-stick authority while restoring a flyable gradient.
    for name, source, output, low, high in (
        ("Stabilator", "sierra/stabilator-command", "elevator", -16, 12),
        ("Left aileron", "fcs/aileron-cmd-norm", "left-aileron", -19, 20),
        ("Right aileron", "-fcs/aileron-cmd-norm", "right-aileron", -19, 20),
        ("Rudder", "fcs/rudder-cmd-norm", "rudder", -25, 25),
        ("Flap", "fcs/flap-cmd-norm", "flap", 0, 38),
    ):
        comp = add(inputs, "aerosurface_scale", name=name)
        add(comp, "input", source)
        if name == "Flap":
            add(comp, "zero_centered", "false")
            values(add(comp, "domain"), [("min", 0), ("max", 1)])
        values(add(comp, "range"), [("min", math.radians(low)), ("max", math.radians(high))])
        add(comp, "output", f"fcs/{output}-pos-rad")


def term(parent, *factors):
    if len(factors) == 1:
        add(parent, "value", factors[0])
        return
    mult = add(parent, "product")
    for value in factors:
        add(mult, "property" if isinstance(value, str) else "value", value)


def axis(parent, name, scale, derivatives=(), tab=None):
    func = add(add(parent, "axis", name=name), "function", name=f"aero/{name.lower()}/sierra")
    formula = add(func, "product")
    for factor in scale:
        add(formula, "property", factor)
    total = add(formula, "sum")
    for factors in derivatives:
        term(total, *factors)
    if tab is not None:
        table(total, tab, "aero/alpha-deg", "fcs/flap-cmd-norm")


def make_aero(root, polar_file):
    aero = add(root, "aerodynamics")
    values(add(aero, "alphalimits", unit="DEG"), [("min", -14), ("max", 20)])
    with polar_file.open(newline="") as src:
        polar = [{name: float(val) for name, val in row.items()} for row in csv.DictReader(src)]
    lift = [(-90, 0, 0, 0), (-26, -.66, -.54, -.37), (-16, -.98, -.80, -.54),
            (-10, -.634, -.46, -.28)]
    for row in polar:
        a, cl = row["alpha_deg"], row["cl"]
        lift.append((a, cl, cl+.21, cl+.52))
    lift += [(12, 1.21, 1.48, 1.72), (15, 1.46, 1.76, 2.00), (17, 1.63, 1.81, 1.74),
             (20, 1.87, 1.62, 1.40), (22, 1.53, 1.34, 1.19), (26, 1.28, 1.17, 1.09),
             (36, 1.12, 1.06, 1.02), (55, .81, .78, .77), (90, 0, 0, 0)]

    def profile_drag(alpha, cl, flap):
        baseline = .026 + .055*cl*cl
        configuration = .025*flap + .106*flap*flap
        separation = min(1.02, .00052 * max(0, abs(alpha)-(15-7*flap))**2)
        return baseline + configuration + separation

    drag = [(a, *(profile_drag(a, c, f) for c, f in zip(cfg, FLAPS))) for a, *cfg in lift]
    fs = ("aero/qbar-psf", "metrics/Sw-sqft")
    mac = fs + ("metrics/cbarw-ft",)
    b = fs + ("metrics/bw-ft",)
    alpha, beta = "aero/alpha-rad", "aero/beta-rad"
    p, q, r = "velocities/p-aero-rad_sec", "velocities/q-aero-rad_sec", "velocities/r-aero-rad_sec"
    b2v, c2v = "aero/bi2vel", "aero/ci2vel"
    aile, elev, rud = "fcs/left-aileron-pos-rad", "fcs/elevator-pos-rad", "fcs/rudder-pos-rad"
    axis(aero, "LIFT", fs, ((.29,elev), (5.2,q,c2v)), [FLAPS]+lift)
    axis(aero, "DRAG", fs, ((.19,beta,beta), (.15,elev,elev)), [FLAPS]+drag)
    axis(aero, "SIDE", fs, ((-.40,beta), (-.145,rud), (.17,r,b2v)))
    # Correct the polar's reference moment offset at the chosen CG. Tail
    # effectiveness and dynamic derivatives are engineering estimates.
    slope = (polar[-1]["cm"]-polar[0]["cm"])/math.radians(polar[-1]["alpha_deg"]-polar[0]["alpha_deg"])
    axis(aero, "PITCH", mac, ((.080,), (.55*slope,alpha), (-1.10,elev), (-11.6,q,c2v),
                              (-.086,"fcs/flap-cmd-norm")))
    axis(aero, "ROLL", b, ((-.078,beta), (-.46,p,b2v), (.095,r,b2v), (.125,aile), (.021,rud)))
    axis(aero, "YAW", b, ((.091,beta), (-.032,p,b2v), (-.25,r,b2v), (-.021,aile), (.082,rud)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("polar", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    root = ET.Element("fdm_config", name="OpenSky P2002 Sierra", version="2.0", release="BETA")
    make_airframe(root)
    make_aero(root, args.polar)
    write(root, args.destination / f"{args.destination.name}.xml")
    make_engine(args.destination / "engine")


if __name__ == "__main__":
    main()
