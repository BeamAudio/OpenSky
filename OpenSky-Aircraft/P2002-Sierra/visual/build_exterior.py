"""Author and render the original OpenSky P2002 Sierra visual exterior in Blender."""

import argparse
from math import cos, pi, sin, sqrt
from pathlib import Path
import sys

import bmesh
import bpy
from mathutils import Quaternion, Vector


def material(name, color, roughness, metallic=0, coat=0, transmission=0):
    mat = bpy.data.materials.new(name)
    mat.diffuse_color = (*color, 1)
    mat.use_nodes = True
    shader = mat.node_tree.nodes.get("Principled BSDF")
    shader.inputs["Base Color"].default_value = (*color, 1)
    shader.inputs["Roughness"].default_value = roughness
    shader.inputs["Metallic"].default_value = metallic
    shader.inputs["Coat Weight"].default_value = coat
    shader.inputs["Transmission Weight"].default_value = transmission
    shader.inputs["IOR"].default_value = 1.46
    return mat


def painted_fuselage(pearl, navy, accent):
    mat = pearl.copy()
    mat.name = "Fuselage paint and continuous coachline"
    nodes = mat.node_tree.nodes
    links = mat.node_tree.links
    coordinates = nodes.new("ShaderNodeTexCoord")
    axes = nodes.new("ShaderNodeSeparateXYZ")
    links.new(coordinates.outputs["Object"], axes.inputs[0])

    def math_node(operation, a, b):
        node = nodes.new("ShaderNodeMath")
        node.operation = operation
        for socket, value in zip(node.inputs, (a, b)):
            if isinstance(value, (int, float)):
                socket.default_value = value
            else:
                links.new(value, socket)
        return node.outputs[0]

    x, z = axes.outputs["X"], axes.outputs["Z"]
    rise = math_node("MAXIMUM", math_node("SUBTRACT", 1, math_node("MULTIPLY", x, 1 / 1.45)), 0)
    line = math_node("ADD", 1.15, math_node("ADD", math_node("MULTIPLY", rise, .032),
                                           math_node("MULTIPLY", x, -.018 / 6.55)))
    offset = math_node("SUBTRACT", z, line)
    stripe = math_node("MULTIPLY", math_node("GREATER_THAN", offset, 0), math_node("LESS_THAN", offset, .082))
    nose = math_node("MULTIPLY", math_node("LESS_THAN", x, 1.11), math_node("GREATER_THAN", z, 1.330))
    blue = math_node("MAXIMUM", stripe, nose)
    copper = math_node("MULTIPLY", math_node("GREATER_THAN", offset, -.025), math_node("LESS_THAN", offset, -.006))

    def color_of(source):
        return source.node_tree.nodes.get("Principled BSDF").inputs["Base Color"].default_value

    def mix(factor, color_a, color_b):
        node = nodes.new("ShaderNodeMixRGB")
        links.new(factor, node.inputs[0])
        for slot, color in zip((1, 2), (color_a, color_b)):
            if isinstance(color, bpy.types.NodeSocket):
                links.new(color, node.inputs[slot])
            else:
                node.inputs[slot].default_value = color
        return node.outputs[0]

    color = mix(blue, mix(copper, color_of(pearl), color_of(accent)), color_of(navy))
    links.new(color, nodes.get("Principled BSDF").inputs["Base Color"])
    return mat


def mesh(name, verts, faces, materials, tags=None):
    data = bpy.data.meshes.new(name)
    data.from_pydata(verts, [], faces)
    for mat in materials:
        data.materials.append(mat)
    for index, polygon in enumerate(data.polygons):
        polygon.use_smooth = True
        if tags is not None:
            polygon.material_index = tags[index]
    topology = bmesh.new()
    topology.from_mesh(data)
    bmesh.ops.recalc_face_normals(topology, faces=list(topology.faces))
    topology.to_mesh(data)
    topology.free()
    data.update()
    obj = bpy.data.objects.new(name, data)
    bpy.context.collection.objects.link(obj)
    return obj


def interpolate(stations, x):
    if x <= stations[0][0]:
        return stations[0][1:]
    if x >= stations[-1][0]:
        return stations[-1][1:]
    for i, current in enumerate(stations[:-1]):
        nxt = stations[i + 1]
        if x <= nxt[0]:
            break
    before = stations[max(0, i - 1)]
    after = stations[min(i + 2, len(stations) - 1)]
    step = nxt[0] - current[0]
    t = (x - current[0]) / step
    h00, h10 = 2 * t**3 - 3 * t**2 + 1, t**3 - 2 * t**2 + t
    h01, h11 = -2 * t**3 + 3 * t**2, t**3 - t**2
    return tuple(
        h00 * a + h10 * step * (b - p) / (nxt[0] - before[0])
        + h01 * b + h11 * step * (q - a) / (after[0] - current[0])
        for p, a, b, q in zip(before[1:], current[1:], nxt[1:], after[1:])
    )


def loft(name, stations, materials, rings=96, sides=72, power=.86):
    points, faces = [], []
    start, end = stations[0][0], stations[-1][0]
    for i in range(rings + 1):
        x = start + (end - start) * i / rings
        radius, bottom, top, y = interpolate(stations, x)
        mid, vertical = (top + bottom) / 2, max(.0001, (top - bottom) / 2)
        for j in range(sides):
            theta = 2 * pi * j / sides
            c, s = cos(theta), sin(theta)
            points.append((x, y + max(.0001, radius) * (abs(c)**power if c >= 0 else -abs(c)**power),
                           mid + vertical * (abs(s)**power if s >= 0 else -abs(s)**power)))
    for i in range(rings):
        for j in range(sides):
            a, b, c, d = i * sides + j, i * sides + (j + 1) % sides, (i + 1) * sides + (j + 1) % sides, (i + 1) * sides + j
            faces.append((a, b, c, d))
    faces.extend((tuple(reversed(range(sides))), tuple(range(rings * sides, (rings + 1) * sides))))
    return mesh(name, points, faces, materials)


def tube(name, points, radius, mat):
    curve = bpy.data.curves.new(name, "CURVE")
    curve.dimensions = "3D"
    curve.resolution_u = 1
    curve.bevel_resolution = 2
    curve.bevel_depth = radius
    spline = curve.splines.new("POLY")
    spline.points.add(len(points) - 1)
    for item, xyz in zip(spline.points, points):
        item.co = (*xyz, 1)
    obj = bpy.data.objects.new(name, curve)
    bpy.context.collection.objects.link(obj)
    curve.materials.append(mat)
    return obj


def oval(name, center, radii, mat, rotation=None):
    bpy.ops.mesh.primitive_uv_sphere_add(segments=32, ring_count=16, location=center)
    obj = bpy.context.object
    obj.name = name
    obj.scale = radii
    if rotation is not None:
        obj.rotation_mode = "QUATERNION"
        obj.rotation_quaternion = rotation
    obj.data.materials.append(mat)
    for face in obj.data.polygons:
        face.use_smooth = True
    return obj


def suspension(name, upper, lower, width, length, mat):
    start, end = Vector(upper), Vector(lower)
    center = (start + end) / 2
    direction = end - start
    oval(name, center, (length, width, direction.length * .62), mat,
         direction.to_track_quat("Z", "Y"))


def airfoil(q, thickness, camber):
    q = max(0, min(1, q))
    bump = 5 * thickness * (.2969 * sqrt(q) - .1260 * q - .3516 * q**2 + .2843 * q**3 - .1036 * q**4)
    mean = camber * 4 * q * (1 - q)
    return mean, max(.00012, bump)


def section_panel(name, stations, low, high, material_, side=1, vertical=False, camber=.012):
    vertices, faces = [], []
    n = 86
    for row in stations:
        span, lead, chord, up, thick = row[:5]
        end = row[5] if len(row) == 6 else high
        q_values = [low + (end - low) * (1 - cos(pi * i / 42)) / 2 for i in range(43)]
        profile = [(q, 1) for q in q_values] + [(q, -1) for q in reversed(q_values)]
        for q, sign in profile:
            mid, depth = airfoil(q, thick, camber)
            local = chord * (mid + sign * depth)
            vertices.append((lead + q * chord, local if vertical else span * side,
                             span if vertical else up + local))
    for i in range(len(stations) - 1):
        for j in range(n):
            k = (j + 1) % n
            faces.append((i * n + j, i * n + k, (i + 1) * n + k, (i + 1) * n + j))
    faces.extend((tuple(reversed(range(n))), tuple(range((len(stations) - 1) * n, len(stations) * n))))
    return mesh(name, vertices, faces, (material_,))


def canopy(stations, fuselage, glass, opaque, trim):
    x0, x1 = stations[0][0], stations[-1][0]

    def point(x, angle):
        width, sill, ridge = interpolate(stations, x)
        theta = angle * pi / 180
        return x, width * cos(theta), sill + max(.0001, ridge - sill) * max(0, sin(theta))**.80

    def patch(name, start, end, lower, upper, mat, slices=48):
        points, faces = [], []
        rings = max(3, round((end - start) * 55))
        stride = slices + 1
        for i in range(rings + 1):
            x = start + (end - start) * i / rings
            a, b = lower(x), upper(x)
            for j in range(stride):
                points.append(point(x, a + (b - a) * j / slices))
            if i:
                for j in range(slices):
                    a = (i - 1) * stride + j
                    faces.append((a, a + 1, a + 1 + stride, a + stride))
        mesh(name, points, faces, (mat,))

    def sill_strip(name, start, end, edge):
        patch(name + " port sill", start, end, lambda x: 180 - edge(x), lambda _: 180, opaque, 10)
        patch(name + " starboard sill", start, end, lambda _: 0, edge, opaque, 10)

    def windshield_edge(x):
        return 6 + 6 * (1.87 - x)

    def slider_edge(x):
        return 7 + 4 * (x - 1.93)

    def quarter_bottom(x):
        return 17 + 22 * (x - 2.79)

    def quarter_top(x):
        return 66 - 43 * (x - 2.79)

    for label, start, end in (
        ("Windshield foot", x0, 1.15), ("Windshield arch", 1.87, 1.93),
        ("Sliding canopy aft frame", 2.67, 2.79), ("Aft cabin deck", 3.49, x1)
    ):
        patch(label, start, end, lambda _: 0, lambda _: 180, opaque, 92)
    patch("Fixed windshield", 1.15, 1.87, windshield_edge, lambda x: 180 - windshield_edge(x), glass, 84)
    sill_strip("Windshield", 1.15, 1.87, windshield_edge)
    patch("Sliding canopy glazing", 1.93, 2.67, slider_edge, lambda x: 180 - slider_edge(x), glass, 84)
    sill_strip("Sliding canopy", 1.93, 2.67, slider_edge)
    sill_strip("Rear quarter", 2.79, 3.49, quarter_bottom)
    patch("Rear quarter glazing starboard", 2.79, 3.49, quarter_bottom, quarter_top, glass, 27)
    patch("Rear quarter glazing port", 2.79, 3.49, lambda x: 180 - quarter_top(x),
          lambda x: 180 - quarter_bottom(x), glass, 27)
    patch("Aft cabin shell", 2.79, 3.49, quarter_top, lambda x: 180 - quarter_top(x), opaque, 72)

    rings = 146
    for side in (-1, 1):
        body_points, body_faces = [], []
        for index in range(rings + 1):
            x = x0 + (x1 - x0) * index / rings
            width, sill, _ = interpolate(stations, x)
            radius, bottom, top, _ = interpolate(fuselage, x)
            z = min(sill, (bottom + top) / 2 + .085)
            body_points.extend(((x, side * (radius * .94), z),
                                (x, side * (max(width, radius * .85)), z + (sill - z) * .70),
                                (x, side * width, sill)))
            if index:
                for j in range(2):
                    a = (index - 1) * 3 + j
                    body_faces.append((a, a + 1, a + 4, a + 3))
        mesh(f"Upper cabin side {side}", body_points, body_faces, (opaque,))
        rail = [point(x0 + (x1 - x0) * i / rings, 0 if side > 0 else 180) for i in range(9, rings - 17)]
        tube(f"Canopy rail {side}", rail, .006, trim)


def blade(name, airfoil_mat, tip_mat, sign):
    sections = [
        (.105, .055, .0, .05), (.180, .109, .025, .48), (.315, .124, .035, .48),
        (.540, .105, .025, .35), (.710, .085, .0, .25), (.820, .054, -.02, .20),
        (.865, .014, -.035, .18)
    ]
    x_center, z_center, turn = .236, 1.188, .43
    shape = [(i / 18, 1) for i in range(19)] + [(i / 18, -1) for i in range(18, -1, -1)]
    verts, faces, tags = [], [], []
    n = len(shape)
    for radius, chord, rake, pitch in sections:
        for q, surface in shape:
            mean, thickness = airfoil(q, .09, .018)
            offset = chord * ((q - .38) * cos(pitch) - (mean + surface * thickness) * sin(pitch))
            axial = x_center + chord * ((q - .38) * sin(pitch) + (mean + surface * thickness) * cos(pitch))
            verts.append((axial, sign * ((offset + rake) * cos(turn) - radius * sin(turn)),
                          z_center + sign * ((offset + rake) * sin(turn) + radius * cos(turn))))
    for i in range(len(sections) - 1):
        for j in range(n):
            k = (j + 1) % n
            faces.append((i * n + j, i * n + k, (i + 1) * n + k, (i + 1) * n + j))
            tags.append(i >= len(sections) - 3)
    faces.extend((tuple(reversed(range(n))), tuple(range((len(sections) - 1) * n, len(sections) * n))))
    tags.extend((0, 1))
    return mesh(name, verts, faces, (airfoil_mat, tip_mat), tags)


def build():
    bpy.ops.object.select_all(action="SELECT")
    bpy.ops.object.delete(use_global=False)
    pearl = material("Warm white painted aluminum", (.78, .81, .83), .24, .24, .42)
    navy = material("OpenSky midnight blue", (.018, .075, .19), .28, .38, .48)
    accent = material("Copper metallic coachline", (.52, .23, .085), .28, .46, .22)
    glass = material("Neutral blue-gray acrylic", (.51, .68, .80), .075, 0, .35, .97)
    carbon = material("Propeller graphite finish", (.029, .034, .044), .31, .12, .26)
    tire = material("Tire rubber", (.024, .027, .031), .70)
    dark = material("Recesses and interior trim", (.042, .049, .06), .56)
    textile = material("Charcoal seat upholstery", (.093, .11, .13), .76)
    silver = material("Stainless steel", (.38, .42, .47), .24, .77)
    amber = material("Propeller safety tips", (.93, .69, .078), .36)
    red = material("Red navigation lens", (.59, .021, .034), .24, .11, .27)
    green = material("Green navigation lens", (.018, .38, .16), .24, .11, .27)
    lamps = material("Clear landing lens", (.66, .72, .76), .14, .20, .5)

    fuselage = [
        (.247, .16, 1.015, 1.365, 0), (.300, .277, .883, 1.416, 0),
        (.485, .349, .758, 1.454, 0), (.83, .430, .676, 1.467, 0),
        (1.10, .458, .668, 1.455, 0), (1.58, .516, .625, 1.328, 0),
        (2.12, .552, .615, 1.286, 0), (2.66, .546, .634, 1.290, 0),
        (3.17, .410, .685, 1.321, 0), (3.84, .319, .743, 1.411, 0),
        (4.38, .231, .821, 1.374, 0), (4.96, .164, .900, 1.326, 0),
        (5.54, .118, .950, 1.294, 0), (6.00, .102, .994, 1.273, 0),
        (6.44, .071, 1.047, 1.199, 0), (6.55, .005, 1.110, 1.128, 0),
    ]

    loft("Cowling and aluminum fuselage", fuselage, (painted_fuselage(pearl, navy, accent),),
         rings=220, sides=120, power=.78)

    greenhouse = [
        (1.10, .366, 1.388, 1.401), (1.25, .414, 1.352, 1.529),
        (1.54, .463, 1.302, 1.690), (1.86, .514, 1.258, 1.809),
        (2.16, .533, 1.255, 1.876), (2.48, .523, 1.263, 1.890),
        (2.73, .505, 1.275, 1.856), (2.99, .457, 1.296, 1.765),
        (3.24, .394, 1.314, 1.658), (3.58, .334, 1.347, 1.533),
        (3.89, .289, 1.382, 1.433), (4.03, .277, 1.391, 1.394)
    ]
    for side in (-1, 1):
        oval(f"Upholstered seat pad {side}", (2.46, side * .233, 1.15), (.265, .18, .066), textile)
        oval(f"Upholstered seat back {side}", (2.67, side * .233, 1.402), (.107, .18, .267), textile,
             Quaternion((0, 1, 0), .20))
    oval("Instrument coaming", (1.651, 0, 1.40), (.257, .385, .096), dark)
    canopy(greenhouse, fuselage, glass, pearl, dark)

    stations = [
        (0.0, 1.676, 1.671, 1.068, .135), (.50, 1.692, 1.606, 1.112, .135),
        (.62, 1.704, 1.574, 1.122, .131), (1.20, 1.732, 1.478, 1.173, .128),
        (1.90, 1.765, 1.376, 1.234, .122), (2.61, 1.799, 1.263, 1.296, .117),
        (2.66, 1.802, 1.253, 1.300, .116), (3.35, 1.835, 1.148, 1.361, .111),
        (4.08, 1.869, 1.035, 1.425, .103), (4.20, 1.884, 1.008, 1.436, .095),
        (4.265, 1.927, .931, 1.442, .073), (4.3, 2.027, .747, 1.445, .024)
    ]
    root_wing = [(*row, 1) for row in stations[:2]]
    flap_wing = [(*row, .723) for row in stations[2:6]]
    control_gap = [(2.628, 1.800, 1.260, 1.297, .116, 1), (2.646, 1.801, 1.256, 1.299, .116, 1)]
    aileron_wing = [(*row, .747) for row in stations[6:9]]
    wing_tip = [(4.109, 1.873, 1.029, 1.428, .102, 1)] + [(*row, 1) for row in stations[9:]]
    half_wing = root_wing + flap_wing + control_gap + aileron_wing + wing_tip
    for side, suffix in ((-1, "L"), (1, "R")):
        section_panel(f"Wing_{suffix}", half_wing, 0, 1, pearl, side)
        section_panel(f"Flap_{suffix}", stations[2:6], .731, 1, pearl, side)
        section_panel(f"Aileron_{suffix}", stations[6:9], .754, 1, pearl, side)
        oval(f"Navigation lens {suffix}", (2.076, side * 4.286, 1.449), (.096, .039, .035),
             red if side < 0 else green)
        oval(f"Wing-root fillet {suffix}", (2.32, side * .541, 1.058), (.919, .282, .126), pearl)
    oval("Port wing landing light lens", (1.844, -3.50, 1.384), (.030, .114, .035), lamps)

    horizontal = [(0, 5.89, .70, 1.132, .105), (.60, 5.895, .695, 1.13, .101),
                  (1.24, 5.907, .677, 1.13, .094), (1.41, 5.92, .63, 1.13, .081),
                  (1.45, 5.967, .54, 1.13, .056)]
    for side, suffix in ((-1, "L"), (1, "R")):
        section_panel(f"All-moving stabilator {suffix}", horizontal, 0, .777, pearl, side, camber=0)
        section_panel(f"Anti-servo trim tab {suffix}", horizontal, .784, 1, pearl, side, camber=0)
    fin = [(1.26, 4.89, 1.61, 0, .067), (1.42, 5.13, 1.40, 0, .090),
           (1.71, 5.39, 1.18, 0, .098), (2.10, 5.72, .91, 0, .094),
           (2.35, 5.94, .64, 0, .091), (2.43, 6.02, .53, 0, .052)]
    section_panel("Swept vertical fin", fin, 0, .735, pearl, vertical=True, camber=0)
    section_panel("Rudder", fin, .743, 1, pearl, vertical=True, camber=0)
    oval("Fin dorsal fillet", (5.23, 0, 1.312), (.556, .074, .107), pearl)
    oval("Tail position light", (6.59, 0, 1.118), (.036, .030, .028), lamps)

    gear = (("Nose", .65, 0.0, .175), ("Left", 2.27, -.925, .205), ("Right", 2.27, .925, .205))
    for name, x, y, radius in gear:
        bpy.ops.mesh.primitive_torus_add(major_segments=56, minor_segments=18, location=(x, y, radius),
                                        rotation=(pi / 2, 0, 0), major_radius=radius * .73,
                                        minor_radius=radius * .27)
        rubber = bpy.context.object
        rubber.name = f"{name} rubber wheel"
        rubber.data.materials.append(tire)
        for face in rubber.data.polygons:
            face.use_smooth = True
        oval(f"{name} hub", (x, y, radius), (radius * .61, .052, radius * .61), silver)
        nose = name == "Nose"
        upper = (.955, 0, .683) if nose else (2.28, y * .50, .672)
        lower = (x, y, .28 if nose else .30)
        suspension(f"{name} visible suspension", upper, lower, .062 if nose else .035,
                   .069 if nose else .102, pearl)
        radius_pant = .135 if nose else .157
        pants = [
            (x - .218, .013, radius + .032, radius + .07, y),
            (x - .135, radius_pant * .80, radius - .059, radius + .158, y),
            (x + .024, radius_pant, radius - .082, radius * 2 + .020, y),
            (x + .19, radius_pant * .75, radius - .059, radius + .142, y),
            (x + .365, .019, radius + .012, radius + .040, y)
        ]
        loft(f"{name} wheel fairing", pants, (pearl,), rings=50, sides=44)

    spinner = [(.0, .004, 1.183, 1.192, 0), (.05, .079, 1.108, 1.269, 0),
               (.16, .137, 1.051, 1.325, 0), (.255, .162, 1.026, 1.350, 0),
               (.283, .162, 1.026, 1.350, 0)]
    loft("Polished propeller spinner", spinner, (silver,), rings=48, sides=64, power=1)
    blade("Fixed-pitch propeller blade A", carbon, amber, 1)
    blade("Fixed-pitch propeller blade B", carbon, amber, -1)
    for side in (-1, 1):
        oval(f"Cowling intake recess {side}", (.325, side * .183, 1.246), (.029, .083, .042), dark,
             Quaternion((0, 0, 1), -side * .46))
    oval("Lower intake recess", (.306, 0, 1.062), (.034, .083, .026), dark)
    for side in (-1, 1):
        points = [(.72, side * .36, .778), (.92, side * .40, .667),
                  (1.12, side * .414, .623), (1.19, side * .428, .605)]
        tube(f"Exhaust outlet {side}", points, .018, silver)


def aim(obj, where):
    obj.rotation_euler = (Vector(where) - obj.location).to_track_quat("-Z", "Y").to_euler()


def setup_studio():
    ground = material("Studio floor", (.10, .128, .163), .71)
    bpy.ops.mesh.primitive_plane_add(size=200, location=(0, 0, -.009))
    bpy.context.object.name = "Preview background"
    bpy.context.object.data.materials.append(ground)
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = 32
    scene.cycles.use_denoising = True
    scene.render.resolution_x = 1440
    scene.render.resolution_y = 920
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"
    scene.world.use_nodes = True
    world = scene.world.node_tree.nodes.get("Background")
    world.inputs["Color"].default_value = (.73, .79, .89, 1)
    world.inputs["Strength"].default_value = .24
    for name, position, power, size, color in (
        ("Studio key", (-4.2, -6.0, 8.5), 1850, 6.2, (1.0, .94, .87)),
        ("Studio wing fill", (-1.0, 8.0, 7.2), 1450, 8, (.81, .90, 1)),
        ("Studio tail rim", (7.2, 2.7, 6.3), 1760, 6.4, (.85, .91, 1))
    ):
        data = bpy.data.lights.new(name, "AREA")
        data.energy, data.size, data.color = power, size, color
        light = bpy.data.objects.new(name, data)
        bpy.context.collection.objects.link(light)
        light.location = position
        aim(light, (2.8, 0, 1.14))
    data = bpy.data.cameras.new("Exterior preview")
    data.type = "ORTHO"
    data.ortho_scale = 10.1
    camera = bpy.data.objects.new("Exterior preview", data)
    bpy.context.collection.objects.link(camera)
    camera.location = (-4.3, -11.2, 6.5)
    aim(camera, (3.10, 0, 1.08))
    scene.camera = camera
    return camera


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    build()
    scene = bpy.context.scene
    aircraft = bpy.data.collections.new("OpenSky P2002 Sierra · exterior")
    scene.collection.children.link(aircraft)
    for obj in list(scene.objects):
        for collection in list(obj.users_collection):
            collection.objects.unlink(obj)
        aircraft.objects.link(obj)
    bpy.context.scene.render.image_settings.file_format = "PNG"
    camera = setup_studio()
    for screen in bpy.data.screens:
        for area in screen.areas:
            if area.type == "VIEW_3D":
                space = area.spaces.active
                space.shading.color_type = "MATERIAL"
                space.region_3d.view_rotation = camera.rotation_euler.to_quaternion()
                space.region_3d.view_location = (3.10, 0, 1.08)
                space.region_3d.view_distance = 13
                space.region_3d.view_perspective = "ORTHO"
                space.overlay.show_overlays = False
    bpy.context.preferences.filepaths.save_version = 0
    bpy.ops.wm.save_as_mainfile(filepath=str(output / "opensky-p2002-sierra-exterior.blend"))
    scene.render.filepath = str(output / "opensky-p2002-sierra-exterior.png")
    bpy.ops.render.render(write_still=True)
    camera.location = (3.05, -14.1, 2.23)
    camera.data.ortho_scale = 7.7
    aim(camera, (3.20, 0, 1.12))
    scene.render.resolution_y = 720
    scene.render.filepath = str(output / "opensky-p2002-sierra-lateral.png")
    bpy.ops.render.render(write_still=True)


if __name__ == "__main__":
    main()
