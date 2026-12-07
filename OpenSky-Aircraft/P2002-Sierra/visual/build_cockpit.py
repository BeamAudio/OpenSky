"""Build the Sierra's original analog cockpit and export the pack's two GLBs."""

import argparse
from math import cos, pi, radians, sin, sqrt
from pathlib import Path
import sys

import bmesh
import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_exterior import aim, material, mesh, oval, tube


CG = Vector((1.97, 0, 1.12))
PILOT_EYE = Vector((2.30, -.245, 1.65))
PANEL = 1.625
PANEL_ROTATION = (pi / 2, 0, pi / 2)


def cuboid(name, center, size, mat, radius=0):
    bpy.ops.mesh.primitive_cube_add(size=1, location=center)
    obj = bpy.context.object
    obj.name = name
    obj.dimensions = size
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    if radius:
        bevel = obj.modifiers.new("Rounded edges", "BEVEL")
        bevel.width, bevel.segments = radius, 3
        obj.modifiers.new("Weighted corner normals", "WEIGHTED_NORMAL")
    obj.data.materials.append(mat)
    return obj


def label(value, y, z, size, mat, depth=PANEL + .004):
    data = bpy.data.curves.new(value, "FONT")
    data.body = value
    data.size = size
    data.align_x = "CENTER"
    data.align_y = "CENTER"
    data.materials.append(mat)
    obj = bpy.data.objects.new(value, data)
    bpy.context.collection.objects.link(obj)
    obj.location = (depth, y, z)
    obj.rotation_euler = PANEL_ROTATION
    return obj


def dial_point(x, y, z, distance, degrees):
    angle = radians(degrees)
    return x, y + sin(angle) * distance, z + cos(angle) * distance


def face_ring(name, x, y, z, inner, outer, mat, start=0, stop=360, steps=64):
    points = []
    for step in range(steps + 1):
        angle = start + (stop - start) * step / steps
        points.extend((dial_point(x, y, z, inner, angle), dial_point(x, y, z, outer, angle)))
    faces = [(2*i, 2*i+1, 2*i+3, 2*i+2) for i in range(steps)]
    return mesh(name, points, faces, (mat,))


def centered_geometry(name, vertices, faces, mat, pivot):
    obj = mesh(name, [Vector(v) - Vector(pivot) for v in vertices], faces, (mat,))
    obj.location = pivot
    return obj


def pointer(name, x, y, z, length, width, mat, rest=0):
    center = (x, y, z)
    angle = radians(rest)
    corners = [(-width, -length*.22), (width, -length*.22),
               (width*.72, length*.71), (0, length), (-width*.72, length*.71)]
    coords = [(x, y+h*cos(angle)+v*sin(angle), z-h*sin(angle)+v*cos(angle)) for h, v in corners]
    return centered_geometry(name, coords, [(0, 1, 2, 3, 4)], mat, center)


def dial(title, y, z, radius, materials, graduations=(), scale=(), needle=None, arcs=(), tick_count=0):
    black, bezel, lettering, screw = (materials[key] for key in ("face", "bezel", "white", "metal"))
    oval(title + " case", (PANEL + .003, y, z), (.010, radius, radius), bezel)
    x = PANEL + .0133
    face_ring(title + " dial face", x, y, z, 0, radius*.91, black)
    face_ring(title + " retaining ring", x + .001, y, z, radius*.89, radius*.96, bezel)
    for angle in (45, 135, 225, 315):
        oval(title + " mounting screw", dial_point(PANEL + .003, y, z, radius*1.14, angle),
             (.0017, .0017, .0017), screw)
    for index, (angle, color) in enumerate(arcs):
        face_ring(title + f" range {index}", x+.0004, y, z, radius*.80, radius*.87,
                  materials[color], *angle, 32)
    if tick_count:
        start, stop = graduations
        for i in range(tick_count + 1):
            angle = start + (stop-start)*i/tick_count
            long_tick = i % (5 if tick_count >= 30 else 2) == 0
            face_ring(title + " tick", x+.001, y, z, radius*(.75 if long_tick else .81),
                      radius*.89, lettering, angle-.75, angle+.75, 1)
    for value, angle in scale:
        _, ly, lz = dial_point(x, y, z, radius*.61, angle)
        label(str(value), ly, lz, radius*.29, lettering, x+.0015)
    if title:
        label(title, y, z-radius*.35, radius*.205, lettering, x+.0015)
    if needle:
        pointer(*needle[:1], x+.003, y, z, radius*.76, radius*.035, lettering, *needle[1:])
        oval(title + " pivot cap", (x+.004, y, z), (.0022, radius*.10, radius*.10), bezel)


def blank_instrument(y, z, radius, materials):
    """Model the manual's factory T-marked blanking plates for optional gauges."""
    dial("", y, z, radius, materials)
    label("T", y, z, radius*.62, materials["white"], PANEL+.0148)


def cap(name, center, radius, mat, shaft):
    x, y, z = center
    oval(name + " stem", (x-.019, y, z), (.026, radius*.40, radius*.40), shaft)
    return oval(name, center, (.008, radius, radius), mat)


def switch(name, title, y, materials, z=1.145):
    cap(name + " mount", (PANEL+.005, y, z), .008, materials["bezel"], materials["metal"])
    obj = tube(name, [(PANEL+.009, y, z), (PANEL+.020, y, z-.009)], .0032, materials["metal"])
    set_origin(obj, (PANEL+.011, y, z-.004))
    label(title, y, z+.024, .0075, materials["white"])
    return obj


def set_origin(obj, pivot):
    obj.data.transform(Matrix.Translation(-Vector(pivot)))
    obj.location = pivot


def panel_outline(x):
    shoulder = [(.0, 1.524), (.085, 1.523), (.165, 1.520), (.215, 1.511),
                (.264, 1.488), (.311, 1.471), (.355, 1.449), (.390, 1.426),
                (.428, 1.395), (.455, 1.356), (.474, 1.313), (.480, 1.261),
                (.401, 1.261), (.401, 1.244), (.416, 1.234), (.416, 1.113)]
    return [(x, -y, z) for y, z in reversed(shoulder[1:])] + [(x, y, z) for y, z in shoulder]


def build_panel(m):
    outline = panel_outline(PANEL)
    back = [(x-.016, y, z) for x, y, z in outline]
    count = len(outline)
    faces = [tuple(range(count)), tuple(range(count, 2*count))]
    faces.extend((i, (i+1) % count, (i+1) % count+count, i+count) for i in range(count))
    panel = mesh("Arched instrument panel", outline+back, faces, (m["panel"],))
    bevel = panel.modifiers.new("Rolled panel edge", "BEVEL")
    bevel.width, bevel.segments = .0025, 3
    panel.modifiers.new("Weighted panel normals", "WEIGHTED_NORMAL")
    brow = outline[4:-4]
    tube("Padded instrument eyebrow", brow, .012, m["trim"])
    corners = [(1.48, y*.91, min(z, 1.466-abs(y)*.20)) for _, y, z in brow]
    mesh("Glare shield", brow+corners,
         [(i, i+1, i+1+len(brow), i+len(brow)) for i in range(len(brow)-1)], (m["trim"],))
    for y in (-.403, .403):
        dial("", y, 1.312, .033, m)
        for i in range(-2, 3):
            d = i*.008
            span = sqrt(.023**2-d*d)
            cuboid("Fresh air vent louvre", (PANEL+.017, y, 1.312+d), (.006, 2*span, .0036),
                   m["bezel"], .001)
    for side in (-1, 1):
        for y, z in ((.382, 1.172), (.171, 1.487), (.398, 1.281)):
            oval("Panel fastener", (PANEL+.002, side*y, z), (.0015, .0029, .0029), m["metal"])

    def asi(v):
        return 25+(v-20)*310/140

    dial("KNOTS", -.280, 1.391, .037, m, (25, 335),
         [(v, asi(v)) for v in range(20, 161, 20)], ("Needle_ASI",),
         [((asi(26), asi(67)), "white"), ((asi(39), asi(110)), "green"),
          ((asi(110), asi(138)), "yellow"), ((asi(138)-1.5, asi(138)+1.5), "red")], 28)
    dial("TURN COORD.", -.280, 1.305, .037, m)
    pointer("Card_TC", PANEL+.016, -.280, 1.310, .026, .004, m["white"], 90)
    cuboid("Slip tube", (PANEL+.018, -.280, 1.289), (.006, .038, .007), m["silver"], .0025)
    oval("Slip ball", (PANEL+.022, -.280, 1.289), (.003, .003, .003), m["bezel"])
    dial("ALT  FT", -.117, 1.391, .037, m, (0, 360), [(i, i*36) for i in range(10)],
         ("Needle_ALT_100",), tick_count=50)
    pointer("Needle_ALT_1000", PANEL+.015, -.117, 1.391, .017, .0019, m["silver"])
    dial("100 FT/MIN", -.117, 1.305, .037, m, (105, 435),
         [(v, 270+v*8.25) for v in (-20, -15, -10, -5, 0, 5, 10, 15, 20)],
         ("Needle_VSI",), tick_count=40)
    rpm_angle = lambda rpm: 230+rpm*260/7000
    dial("RPM × 1000", -.034, 1.475, .036, m, (230,490),
         [(i, rpm_angle(i*1000)) for i in range(8)], ("Needle_RPM",),
         [((rpm_angle(1400), rpm_angle(5500)), "green"),
          ((rpm_angle(5500), rpm_angle(5800)), "yellow"),
          ((rpm_angle(5800)-1.5, rpm_angle(5800)+1.5), "red")], 35)
    for y, z in ((-.199, 1.391), (-.199, 1.305), (-.117, 1.475), (-.034, 1.391), (-.034, 1.305)):
        blank_instrument(y, z, .036, m)

    cuboid("Covered radio bay", (PANEL+.002, .093, 1.378), (.009, .147, .230), m["bezel"], .002)
    for index in range(4):
        cuboid("Removable radio bay blank", (PANEL+.008, .093, 1.290+.055*index),
               (.004, .130, .051), m["face"], .001)
    # Integrated GNS430 / 2-axis autopilot / XPDR glass avionics stack flush on radio bay
    avn_mesh = mesh("AvionicsStack", [
        (PANEL + .0125, .025, 1.273),
        (PANEL + .0125, .161, 1.273),
        (PANEL + .0125, .161, 1.483),
        (PANEL + .0125, .025, 1.483),
    ], [(0, 1, 2, 3)], (m["avionics"],))
    uv_layer = avn_mesh.data.uv_layers.new(name="UVMap")
    for li, uv in zip(avn_mesh.data.polygons[0].loop_indices, ((0, 0), (1, 0), (1, 1), (0, 1))):
        uv_layer.data[li].uv = uv
    for y, title, z in ((-.19, "TRIM", 1.466), (.193, "FLAPS", 1.473)):
        cuboid(title+" indicator", (PANEL+.005, y, z), (.012, .023, .038), m["bezel"], .003)
        cuboid(title+" white index", (PANEL+.012, y, z), (.002, .012, .002), m["white"])
        label(title, y, z+.024, .007, m["white"])
    oval("Charging warning lamp", (PANEL+.007, .235, 1.474), (.006, .006, .006), m["red"])
    label("GEN", .235, 1.486, .007, m["white"])
    equipment = [
        ("CHT °C", .214, 1.412, (50, 100, 150), -90),
        ("OIL °C", .273, 1.412, (50, 100, 150), -90),
        ("OIL BAR", .332, 1.412, (0, 4, 8), -100),
        ("LH FUEL", .214, 1.354, ("E", "½", "F"), 11),
        ("FUEL BAR", .273, 1.354, (0, ".3", ".6"), -105),
        ("RH FUEL", .332, 1.354, ("E", "½", "F"), 11),
        ("VOLT", .273, 1.297, (8, 12, 16), -55),
        ("HOURS", .389, 1.379, (), None),
    ]
    for title, y, z, numbers, rest in equipment:
        dial(title, y, z, .023, m, (-105, 105), zip(numbers, (-100, 0, 100)),
             (title+" pointer", rest) if rest is not None else None, tick_count=12 if numbers else 0)
    label("0000.0", .389, 1.384, .010, m["white"], PANEL+.016)
    for y in (.215, .331):
        blank_instrument(y, 1.297, .023, m)
    for j in range(2):
        for i in range(5):
            cap("Fuse carrier", (PANEL+.009, .278+i*.022, 1.137+j*.014), .0045, m["bezel"], m["metal"])
    label("FUSES", .322, 1.171, .0075, m["white"])
    cap("MasterStartSwitch", (PANEL+.016, -.359, 1.148), .014, m["bezel"], m["metal"])
    label("MASTER", -.359, 1.174, .008, m["white"])
    for name, title, y in (("FlapLever", "FLAPS", -.309), ("FuelPumpSwitch", "FUEL PUMP", -.270),
                           ("IgnitionLeft", "IGN A", -.126), ("IgnitionRight", "IGN B", -.101),
                           ("ThrottleFrictionLock", "FRICTION", -.047), ("NavSwitch", "NAV", .238),
                           ("LandingSwitch", "LAND", .214), ("StrobeSwitch", "STROBE", .190)):
        switch(name, title, y, m)
    cap("StarterButton", (PANEL+.016, -.074, 1.148), .007, m["red"], m["metal"])
    label("START", -.074, 1.174, .0075, m["white"])
    for name, title, y, z, r, color in (
        ("ThrottleKnobLeft", "THROTTLE", -.353, 1.294, .011, "bezel"),
        ("ThrottleKnob", "THROTTLE", .0, 1.158, .016, "bezel"),
        ("ChokeKnob", "CHOKE", -.210, 1.094, .011, "bezel"),
        ("CabinHeatKnob", "CABIN HEAT", -.363, 1.094, .012, "red"),
        ("CarbHeatKnob", "CARB HEAT", .051, 1.146, .009, "yellow"),
    ):
        cap(name, (PANEL+.027, y, z), r, m[color], m["metal"])
        label(title, y, z+.022, .0075, m["white"])
    cuboid("Magnetic compass case", (1.59, 0, 1.567), (.072, .065, .069), m["bezel"], .012)
    oval("Compass opening", (PANEL+.005, 0, 1.570), (.006, .025, .019), m["face"])
    label("27   W   30", 0, 1.570, .0095, m["white"], PANEL+.0115)
    cuboid("Compass lubber line", (PANEL+.013, 0, 1.567), (.002, .001, .017), m["yellow"])
    for i in range(12):
        cuboid("Defrost outlet", (1.553, (i-5.5)*.019, 1.499), (.020, .013, .0015), m["bezel"], .0005)


def build_cabin(m):
    cuboid("Carpeted cabin floor", (2.12, 0, .785), (1.24, .81, .046), m["carpet"], .020)
    cuboid("Center tunnel", (2.18, 0, .889), (1.00, .144, .17), m["trim"], .027)
    cuboid("Rear baggage bulkhead", (2.977, 0, 1.116), (.045, .78, .65), m["carpet"], .022)
    steel, rubber = m["metal"], m["bezel"]
    for side, name in ((-1, "Pilot"), (1, "Copilot")):
        y = side*.235
        yz = [(1.53, side*.367, .793), (2.79, side*.390, .793), (2.77, side*.487, 1.245),
              (2.02, side*.501, 1.231), (1.55, side*.425, 1.229)]
        mesh(f"{name} side lining", yz, [(0,1,2,3,4)], (m["trim"],))
        tube(f"{name} canopy sill lining", yz[2:], .018, m["panel"])
        cuboid(f"{name} arm rest", (2.23, side*.460, 1.162), (.32, .085, .046), m["trim"], .021)
        tube(f"{name} canopy hand grip", [(2.30, side*.485, 1.307), (2.30, side*.454, 1.307),
             (2.45, side*.454, 1.307), (2.45, side*.484, 1.307)], .007, rubber)
        for rail in (-1, 1):
            cuboid("Seat rail", (2.53, y+rail*.112, .875), (.39, .027, .031), steel, .004)
        cuboid(f"{name} seat base", (2.486, y, 1.035), (.397, .347, .127), m["fabric"], .063)
        back = cuboid(f"{name} backrest", (2.694, y, 1.267), (.116, .339, .493), m["fabric"], .053)
        back.rotation_euler.y = .17
        for bolster in (-1, 1):
            z_axis = (2.632, y+bolster*.13, 1.063), (2.701, y+bolster*.137, 1.439)
            tube("Side bolster", z_axis, .031, m["trim"])
            tube("Stitched piping", [(x-.022, py, z) for x, py, z in z_axis], .0014, m["stitch"])
        strap_y = y+side*.146
        mesh("Shoulder harness webbing",
             [(2.736, strap_y-.019, 1.499), (2.736, strap_y+.019, 1.499),
              (2.610, y-side*.117+.019, 1.110), (2.610, y-side*.117-.019, 1.110)],
             [(0, 1, 2, 3)], (m["belt"],))
        cuboid("Harness buckle", (2.609, y-side*.118, 1.117), (.018, .052, .045), steel, .005)
        cuboid("Harness release", (2.596, y-side*.118, 1.121), (.012, .033, .018), m["red"], .004)
        pivot = (2.10, y, .873)
        stick = tube("Stick shaft", [pivot, (2.071, y, 1.010), (2.102, y, 1.164)], .012, steel)
        grip = oval("Control grip", (2.111, y, 1.199), (.025, .029, .067), rubber)
        trigger = oval("Push-to-talk", (2.084, y, 1.223), (.009, .010, .013), m["red"])
        join_objects([stick, grip, trigger], "Stick"+name, pivot)
        oval("Control boot", pivot, (.060, .055, .029), m["trim"])
        for pedal, suffix in ((-.065, "L"), (.065, "R")):
            p = (1.713, y+pedal, .866)
            obj = cuboid(f"RudderPedal_{suffix}" if side < 0 else f"Right seat pedal {suffix}",
                         p, (.038, .076, .110), steel, .007)
            obj.rotation_euler.y = -.15
            for i in range(4):
                cuboid("Pedal grip ridge", (p[0]+.019, p[1], p[2]+(i-1.5)*.020),
                       (.012, .056, .005), rubber, .0015)
        pivot = (2.240, side*.394, 1.120)
        y = pivot[1]
        cuboid("Fuel valve surround", pivot, (.085, .035, .066), m["bezel"], .010)
        valve = oval("FuelValveLeft" if side < 0 else "FuelValveRight",
                     (pivot[0], y-side*.019, pivot[2]), (.034, .017, .012), m["red"])
        valve.rotation_euler.z = side*.10
    cap("ParkingBrake", (2.014, 0, .996), .022, rubber, steel)
    cuboid("TrimWheel", (2.404, 0, .995), (.040, .028, .021), rubber, .005)


def join_objects(objects, name, pivot):
    bpy.ops.object.select_all(action="DESELECT")
    for obj in objects:
        obj.select_set(True)
    bpy.context.view_layer.objects.active = objects[0]
    bpy.ops.object.join()
    obj = bpy.context.object
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    obj.name = name
    set_origin(obj, pivot)
    return obj


def rain_glazing():
    front = bpy.data.objects["Fixed windshield"]
    sides = [bpy.data.objects[n] for n in ("Sliding canopy glazing", "Rear quarter glazing starboard",
                                          "Rear quarter glazing port")]
    for obj in [front]+sides:
        uv = obj.data.uv_layers.new(name="Rain film")
        low = min(v.co.x for v in obj.data.vertices)
        high = max(v.co.x for v in obj.data.vertices)
        for polygon in obj.data.polygons:
            for loop in polygon.loop_indices:
                x, y, z = obj.data.vertices[obj.data.loops[loop].vertex_index].co
                if obj == front:
                    u, v = .5+y/1.028, (x-low)/(high-low)
                else:
                    # The shader chooses the side or rear film from each face's normal.
                    u, v = (x-low)/(high-low), (z-1.25)/.66
                uv.data[loop].uv = (min(.999, max(.001, u)), min(.999, max(.001, v)))
    front.name = "Windshield"
    return front, join_objects(sides, "Cabin glazing", (0,0,0))


def prepare_exterior_rig():
    objects = bpy.data.objects
    for suffix in ("L", "R"):
        side = -1 if suffix == "L" else 1
        for name, pivot in ((f"Wing_{suffix}", (1.714, 0, 1.068)),
                            (f"Flap_{suffix}", (2.51, side*.65, 1.128)),
                            (f"Aileron_{suffix}", (2.54, side*2.7, 1.300))):
            set_origin(objects[name], pivot)
    for name, parts, pivot in (
        ("Elevator", ["All-moving stabilator L", "All-moving stabilator R"], (6.04, 0, 1.132)),
        ("TrimTab", ["Anti-servo trim tab L", "Anti-servo trim tab R"], (6.447, 0, 1.132)),
        ("PropBlades", ["Fixed-pitch propeller blade A", "Fixed-pitch propeller blade B"], (.230, 0, 1.187)),
        ("NoseGear", ["Nose wheel fairing", "Nose visible suspension", "Nose hub", "Nose rubber wheel"], (.65, 0, .17)),
        ("Gear_L", ["Left wheel fairing", "Left visible suspension", "Left hub", "Left rubber wheel"], (2.27, -.925, .205)),
        ("Gear_R", ["Right wheel fairing", "Right visible suspension", "Right hub", "Right rubber wheel"], (2.27, .925, .205)),
    ):
        join_objects([objects[p] for p in parts], name, pivot)
    set_origin(objects["Rudder"], (6.15, 0, 1.40))
    objects["Polished propeller spinner"].name = "PropHub"
    set_origin(objects["PropHub"], (.230, 0, 1.187))
    for actual, expected in (("Navigation lens L", "NavLightRed"), ("Navigation lens R", "NavLightGreen"),
                             ("Port wing landing light lens", "LandingLight")):
        obj = objects[actual]
        obj.name = expected
        lens = obj.data.materials[0].copy()
        shader = lens.node_tree.nodes.get("Principled BSDF")
        shader.inputs["Emission Color"].default_value = lens.diffuse_color
        shader.inputs["Emission Strength"].default_value = .35
        obj.data.materials[0] = lens


def consolidate_panel(before):
    preserve = {
        "Card_TC", "Needle_ASI", "Needle_ALT_100", "Needle_ALT_1000", "Needle_VSI", "Needle_RPM",
        "MasterStartSwitch", "FlapLever", "FuelPumpSwitch", "IgnitionLeft", "IgnitionRight",
        "StarterButton",
        "ThrottleKnobLeft", "ThrottleKnob", "ChokeKnob", "CarbHeatKnob",
    }
    batch = [obj for obj in bpy.context.scene.objects if obj.name not in before and obj.name not in preserve]
    for obj in batch:
        obj.select_set(True)
    bpy.context.view_layer.objects.active = batch[0]
    bpy.ops.object.convert(target="MESH")
    join_objects(list(bpy.context.selected_objects), "Instrument panel and lettering", (PANEL,0,0))


def export_glb(path, center):
    change_basis = Matrix.Rotation(-pi/2, 4, "Z")
    transform = change_basis @ Matrix.Translation(-center)
    for obj in list(bpy.context.scene.objects):
        if obj.type != "MESH":
            continue
        bpy.ops.object.select_all(action="DESELECT")
        obj.select_set(True)
        bpy.context.view_layer.objects.active = obj
        bpy.ops.object.transform_apply(location=False, rotation=True, scale=True)
        obj.data.transform(change_basis)
        obj.location = transform @ obj.location
        shader = obj.data.materials[0].node_tree.nodes.get("Principled BSDF") if obj.data.materials else None
        if shader and shader.inputs["Transmission Weight"].default_value > .8:
            mat = obj.data.materials[0]
            mat.surface_render_method = "BLENDED"
            shader.inputs["Transmission Weight"].default_value = 0
            shader.inputs["Alpha"].default_value = .085
            mat.use_backface_culling = False
    bpy.ops.object.select_all(action="DESELECT")
    for obj in bpy.context.scene.objects:
        obj.select_set(obj.type == "MESH" and obj.name != "Preview background")
    bpy.ops.export_scene.gltf(filepath=str(path), use_selection=True, export_apply=True,
                              export_format="GLB", export_yup=True)


def preview(output, side):
    camera = bpy.context.scene.camera
    camera.data.type = "PERSP"
    camera.data.lens = 18.5 if not side else 22
    camera.data.clip_start = .016
    camera.location = PILOT_EYE if not side else (2.78, .041, 1.65)
    aim(camera, (.85, -.135, 1.30) if not side else (1.48, -.058, 1.25))
    scene = bpy.context.scene
    scene.render.resolution_x, scene.render.resolution_y = 1500, 1000
    scene.cycles.samples = 32
    scene.cycles.use_denoising = True
    scene.render.filepath = str(output)
    bpy.ops.render.render(write_still=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exterior", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("models", type=Path)
    parser.add_argument("--render", action="store_true")
    args = parser.parse_args(sys.argv[sys.argv.index("--")+1:])
    args.output.mkdir(parents=True, exist_ok=True)
    args.models.mkdir(parents=True, exist_ok=True)
    bpy.ops.wm.open_mainfile(filepath=str(args.exterior.resolve()))
    prepare_exterior_rig()
    export_glb(args.models / "exterior.glb", CG)

    bpy.ops.wm.open_mainfile(filepath=str(args.exterior.resolve()))
    prepare_exterior_rig()
    for obj in list(bpy.context.scene.objects):
        if obj.name.startswith(("Upholstered seat", "Instrument coaming")):
            bpy.data.objects.remove(obj, do_unlink=True)
    cowl = bpy.data.objects["Cowling and aluminum fuselage"]
    topology = bmesh.new()
    topology.from_mesh(cowl.data)
    bmesh.ops.delete(topology, geom=[v for v in topology.verts if v.co.x > 1.54], context="VERTS")
    topology.to_mesh(cowl.data)
    topology.free()
    rain_glazing()
    descriptions = {
        "panel": ("Satin charcoal powder coat", (.039, .048, .057), .45, .05),
        "bezel": ("Anodized black instrument fittings", (.017, .022, .027), .36, .34),
        "face": ("Non-reflective black dials", (.010, .013, .017), .76, 0),
        "white": ("Warm white instrument printing", (.85, .86, .76), .62, 0),
        "silver": ("White nickel dial and pedal inlays", (.59, .64, .69), .36, .35),
        "metal": ("Brushed stainless cabin hardware", (.30, .33, .36), .32, .75),
        "red": ("Red indicator and safety controls", (.63, .025, .021), .37, .1),
        "yellow": ("Amber operational limits", (.86, .59, .033), .43, .03),
        "green": ("Green normal operating range", (.08, .53, .23), .46, .03),
        "trim": ("Charcoal cabin vinyl and rubber", (.047, .057, .065), .67, 0),
        "fabric": ("Petrol blue woven upholstery", (.048, .092, .127), .87, 0),
        "carpet": ("Black-gray cabin carpeting", (.039, .045, .050), .95, 0),
        "stitch": ("Grey seat thread and piping", (.20, .24, .25), .96, 0),
        "belt": ("Graphite harness webbing", (.080, .088, .09), .81, 0),
    }
    mats = {key: material(*value) for key, value in descriptions.items()}
    mats["avionics"] = material("AvionicsStack", (1.0, 1.0, 1.0), .20, .08)
    bpy.ops.object.select_all(action="DESELECT")
    before = {obj.name for obj in bpy.context.scene.objects}
    build_panel(mats)
    bpy.ops.object.select_all(action="DESELECT")
    consolidate_panel(before)
    build_cabin(mats)
    bpy.context.preferences.filepaths.save_version = 0
    bpy.ops.wm.save_as_mainfile(filepath=str(args.output / "opensky-p2002-sierra-cockpit.blend"))
    if args.render:
        preview(args.output / "opensky-p2002-sierra-cockpit.png", False)
        preview(args.output / "opensky-p2002-sierra-cabin.png", True)
    export_glb(args.models / "cockpit.glb", PILOT_EYE)


if __name__ == "__main__":
    main()
