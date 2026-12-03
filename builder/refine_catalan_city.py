#!/usr/bin/env python3
"""Refine Catalan buildings in an existing v3 NSCT city sidecar.

Features:
  - Hero landmark footprint exclusions (Taull, Peratallada keep, Sagrada Familia, Torre Glories, Calella, Poblenou)
  - Heritage-zone height sanity clamping (prevents out-of-scale modern towers in historic villages)
  - Full-polygon (4..24 vertices) overhanging pitched/hipped/lean-to roofs with solid gables & 3D chimneys
  - Eixample perimeter parapets + terrat catala pavers + inset castilletes
"""

import argparse
from collections import Counter
import math
from pathlib import Path
import shutil
import struct
import sys
import tempfile

import numpy as np
from shapely import constrained_delaunay_triangles, make_valid
from shapely.geometry import Polygon
from shapely.geometry.polygon import orient


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from protocol.pack_format import PackReader  # noqa: E402
try:
    from builder.bake_lighting import SUN_PHASES_10, sun_dir_enu  # noqa: E402
except ImportError:  # pragma: no cover - direct script execution from builder/
    from bake_lighting import SUN_PHASES_10, sun_dir_enu  # noqa: E402

HEADER = struct.Struct('<4sIIIII')
CHUNK = struct.Struct('<IIIiffff')
VERTEX = np.dtype([('pos', '<f4', 3), ('nrm', 'i1', 3), ('flags', 'u1'),
                   ('uv', '<f4', 2), ('bake', '<u4'), ('meta', 'u1', 4)])

COAST = [(42.288, 3.279), (42.126, 3.133), (41.955, 3.225), (41.919, 3.211),
         (41.894, 3.194), (41.888, 3.183), (41.865, 3.151)]
EMPORDA = [(41.945, 3.145), (41.978, 3.090), (41.992, 3.110), (41.999, 3.073), (41.977, 3.004)]
MAX_EAVE_M = {
    'delta': 7.2,
    'emporda': 10.2,
    'coast': 10.8,
    'pyrenees': 11.5,
}

HERO_LANDMARKS = [
    (42.51748, 0.84896, 22.0),   # Sant Climent de Taull
    (42.52002, 0.84847, 18.0),   # Santa Maria de Taull
    (41.97735, 3.09025, 22.0),   # Peratallada Castle Keep
    (41.40363, 2.17436, 68.0),   # Sagrada Familia
    (41.40347, 2.18944, 32.0),   # Torre Glories
    (41.88868, 3.18414, 18.0),   # Sant Pere de Calella
    (40.64498, 0.68695, 16.0),   # Poblenou Church
]


def metres_per_degree(latitude):
    p = math.radians(latitude)
    return 111132.92 - 559.82 * math.cos(2 * p) + 1.175 * math.cos(4 * p), (
        111412.84 * math.cos(p) - 93.5 * math.cos(3 * p))


def zone(lat, lon, elevation):
    if 41.372 <= lat <= 41.421 and 2.136 <= lon <= 2.184:
        return 'eixample'
    if 40.641 <= lat <= 40.650 and 0.681 <= lon <= 0.693 and elevation < 30:
        return 'delta'
    if any((lat - y) ** 2 + (0.75 * (lon - x)) ** 2 < 0.007 ** 2 for y, x in COAST):
        return 'coast'
    if any((lat - y) ** 2 + (0.75 * (lon - x)) ** 2 < 0.0065 ** 2 for y, x in EMPORDA):
        return 'emporda'
    if lat >= 42.24 and 0.44 <= lon <= 2.58 and elevation >= 840:
        return 'pyrenees'
    return None


def _in_hero_exclusion(lat, lon, hero_en):
    for he, hn, rad in hero_en:
        if (lat - he) ** 2 + (lon - hn) ** 2 <= rad ** 2:
            return True
    return False


def _clamp_building_height(walls, previous, area):
    if area not in MAX_EAVE_M:
        return walls, previous, False
    arch = int(walls[0]['meta'][2])
    eave_h = float(walls['uv'][:, 1].max())
    limit = MAX_EAVE_M[area]
    if eave_h <= limit or eave_h < 1.0:
        return walls, previous, False

    walls = walls.copy()
    previous = previous.copy()
    scale = limit / eave_h
    uv_y = np.maximum(0.0, walls['uv'][:, 1])
    ground = walls['pos'][:, 1] - walls['uv'][:, 1]
    new_eave = float(np.max(ground + limit))
    old_eave = float(np.max(walls['pos'][:, 1]))
    drop = old_eave - new_eave

    below = walls['uv'][:, 1] < 0.0
    walls['pos'][~below, 1] = ground[~below] + uv_y[~below] * scale
    walls['uv'][~below, 1] = uv_y[~below] * scale
    walls['meta'][:, 1] = int(round(limit * 255.0 / 64.0))
    if arch in (2, 3):
        walls['meta'][:, 2] = 1
    if len(previous):
        previous['pos'][:, 1] -= drop
    return walls, previous, True


def _chimney_faces(cx, cy, cz, size=0.62, height=1.05):
    hs = size * 0.5
    y0, y1 = cy, cy + height
    x0, x1, z0, z1 = cx - hs, cx + hs, cz - hs, cz + hs
    return [
        ([(x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)], False),
        ([(x1, y0, z0), (x0, y0, z0), (x0, y1, z0), (x1, y1, z0)], False),
        ([(x1, y0, z1), (x1, y0, z0), (x1, y1, z0), (x1, y1, z1)], False),
        ([(x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0)], False),
        ([(x0, y1, z1), (x1, y1, z1), (x1, y1, z0), (x0, y1, z0)], True),
    ]


def roof_faces_rect(outline, eave, shape, rise, overhang=0.38):
    """Return roof faces (with overhanging eaves) and solid gable infill."""
    center = outline.mean(axis=0)
    eave_pts = []
    for p in outline:
        d = p - center
        dl = float(np.linalg.norm(d))
        eave_pts.append(p + (d / dl) * overhang if dl > 1e-4 else p)

    def point(pair, height):
        return np.array([pair[0], height, pair[1]], dtype=np.float64)

    a, b, c, d = eave_pts
    base = [point(p, eave) for p in outline]
    ebase = [point(p, eave) for p in eave_pts]
    if shape == 'lean-to':
        low_a, low_b, high_c, high_d = [point(p, eave + (rise if i >= 2 else 0))
                                        for i, p in enumerate(eave_pts)]
        return [([low_a, low_b, high_c, high_d], True),
                ([base[1], base[2], high_c], False), ([base[2], base[3], high_d, high_c], False),
                ([base[3], base[0], high_d], False)]

    ridge_a = (a + d) * 0.5
    ridge_b = (b + c) * 0.5
    if shape == 'hip':
        ridge_a, ridge_b = 0.76 * ridge_a + 0.24 * ridge_b, 0.76 * ridge_b + 0.24 * ridge_a
    top_a, top_b = point(ridge_a, eave + rise), point(ridge_b, eave + rise)
    v0, v1, v2, v3 = ebase
    return [([v0, v1, top_b, top_a], True), ([v2, v3, top_a, top_b], True),
            ([v1, v2, top_b], shape == 'hip'), ([v3, v0, top_a], shape == 'hip')]


def _extract_wall_footprint(walls):
    """Reconstruct ordered 2D outer ring from consecutive wall quads."""
    pts = walls['pos'][:, [0, 2]].astype(np.float64)
    # Wall quads are emitted 4 vertices per edge: (p0_bot, p1_bot, p1_top, p0_top).
    if len(pts) >= 12 and len(pts) % 4 == 0:
        ring = []
        for k in range(0, len(pts), 4):
            p = pts[k]
            if not ring or np.hypot(p[0] - ring[-1][0], p[1] - ring[-1][1]) > 0.05:
                ring.append((float(p[0]), float(p[1])))
        if len(ring) >= 3:
            poly = Polygon(ring)
            if not poly.is_valid:
                poly = make_valid(poly)
            if poly.geom_type == 'MultiPolygon':
                poly = max(poly.geoms, key=lambda g: g.area)
            if poly.geom_type == 'Polygon' and poly.area > 12.0:
                return orient(poly)
    return None


def _roof_faces_poly(poly, eave, rise):
    """Generate continuous overhanging peaked hipped roof for arbitrary 5..24-vertex polygons."""
    poly = poly.simplify(0.25, preserve_topology=True)
    if poly.geom_type == 'MultiPolygon':
        poly = max(poly.geoms, key=lambda g: g.area)
    if poly.geom_type != 'Polygon' or poly.is_empty:
        return None
    poly = orient(poly)

    eave_poly = poly.buffer(0.30, join_style=2, mitre_limit=1.8)
    if eave_poly.geom_type == 'MultiPolygon':
        eave_poly = max(eave_poly.geoms, key=lambda g: g.area)
    if eave_poly.geom_type != 'Polygon' or eave_poly.is_empty:
        return None
    eave_poly = orient(eave_poly)

    minx, miny, maxx, maxy = poly.bounds
    min_dim = min(maxx - minx, maxy - miny)
    inset = min(4.2, max(1.4, min_dim * 0.34))
    inner = poly.buffer(-inset, join_style=2, mitre_limit=1.8)

    faces = []
    if inner.is_empty or inner.area < 2.0:
        rp = poly.representative_point()
        apex = np.array([rp.x, eave + rise, rp.y], dtype=np.float64)
        coords = list(eave_poly.exterior.coords)[:-1]
        for a, b in zip(coords, coords[1:] + coords[:1]):
            faces.append(([np.array([a[0], eave, a[1]]), np.array([b[0], eave, b[1]]), apex], True))
        return faces

    if inner.geom_type == 'MultiPolygon':
        inner = max(inner.geoms, key=lambda g: g.area)
    if inner.geom_type != 'Polygon':
        return None
    inner = orient(inner)
    outer_coords = np.asarray(eave_poly.exterior.coords[:-1], dtype=np.float64)
    inner_coords = np.asarray(inner.exterior.coords[:-1], dtype=np.float64)
    if len(outer_coords) < 3 or len(inner_coords) < 3:
        return None

    mid_h = eave + rise * 0.78
    nearest_idx = [int(np.argmin(np.sum((inner_coords - p) ** 2, axis=1))) for p in outer_coords]
    for i in range(len(outer_coords)):
        j = (i + 1) % len(outer_coords)
        p0 = np.array([outer_coords[i][0], eave, outer_coords[i][1]])
        p1 = np.array([outer_coords[j][0], eave, outer_coords[j][1]])
        ia, ib = nearest_idx[i], nearest_idx[j]
        q0 = np.array([inner_coords[ia][0], mid_h, inner_coords[ia][1]])
        q1 = np.array([inner_coords[ib][0], mid_h, inner_coords[ib][1]])
        if ia == ib:
            faces.append(([p0, p1, q0], True))
        else:
            faces.append(([p0, p1, q1, q0], True))

    # Connect inner ring up to a true central peak (eliminates flat tabletop caps!)
    rp = inner.representative_point()
    apex = np.array([rp.x, eave + rise, rp.y], dtype=np.float64)
    for i in range(len(inner_coords)):
        j = (i + 1) % len(inner_coords)
        q0 = np.array([inner_coords[i][0], mid_h, inner_coords[i][1]])
        q1 = np.array([inner_coords[j][0], mid_h, inner_coords[j][1]])
        faces.append(([q0, q1, apex], True))
    return faces


def surface_vertices(faces, center, axis, eave, wall_template, roof_template, first):
    out, indices = [], []
    across = np.array([-axis[1], axis[0]])
    for points, roof in faces:
        xyz = np.asarray(points, dtype=np.float64)
        gl = xyz * np.array([1.0, 1.0, -1.0])
        normal = np.cross(gl[1] - gl[0], gl[2] - gl[0])
        magnitude = float(np.linalg.norm(normal))
        if magnitude < 1e-5:
            continue
        normal /= magnitude
        outward = (xyz.mean(axis=0)[[0, 2]] - center) * np.array([1.0, -1.0])
        if normal[1] < 0 if roof else np.dot(normal[[0, 2]], outward) < 0:
            xyz = xyz[::-1]
            normal = -normal
        template = roof_template if roof else wall_template
        block = np.repeat(np.array([template], dtype=VERTEX), len(xyz))
        block['pos'] = xyz
        block['nrm'] = np.rint(normal * 127).clip(-127, 127).astype(np.int8)
        # Re-derive the 10 solar-visibility bits for the new geometry instead of
        # copying stale ones from the old flat roof. Sky AO and the 4-bit
        # ray-traced night light are inherited from the source vertex because
        # rebuilding the DSM/lamp bake here would be prohibitively expensive.
        if int(template['bake']):
            sun_bits = np.uint32(0)
            for k, (az_deg, el_deg) in enumerate(SUN_PHASES_10):
                se, su, sn = sun_dir_enu(az_deg, el_deg)
                ndotl = normal[0] * se + normal[1] * su + (-normal[2]) * sn
                if ndotl > 0.05:
                    sun_bits |= np.uint32(3) << np.uint32(2 * k)
            block['bake'] = (int(template['bake']) & np.uint32(0xFFF00000)) | sun_bits
        en = xyz[:, [0, 2]] - center
        if roof:
            block['uv'] = np.stack((en @ axis, en @ across), axis=1)
        else:
            block['flags'] = (int(template['flags']) & 0x7c) | 2
            block['uv'] = np.stack((en @ axis * 0.26, xyz[:, 1] - eave), axis=1)
        for i in range(1, len(xyz) - 1):
            indices.append((first, first + i, first + i + 1))
        first += len(xyz)
        out.append(block)
    if not out:
        return np.empty(0, dtype=VERTEX), np.empty((0, 3), dtype=np.uint32)
    return np.concatenate(out), np.asarray(indices, dtype=np.uint32)


def remodel(vertices, triangles, area, hero_en):
    flags = vertices['flags'] & 3
    first_roof = np.flatnonzero(flags)
    if not first_roof.size or first_roof[0] < 12:
        return None
    wall_count = int(first_roof[0])
    walls, previous = vertices[:wall_count], vertices[wall_count:]
    if not len(previous) or np.any((previous['flags'] & 3) != 1):
        return None

    center_en = walls['pos'][:, [0, 2]].mean(axis=0)
    if _in_hero_exclusion(float(center_en[0]), float(center_en[1]), hero_en):
        return np.empty(0, dtype=VERTEX), np.empty((0, 3), dtype=np.uint32), 'excluded'

    walls, previous, clamped = _clamp_building_height(walls, previous, area)
    arch, bhash = int(walls[0]['meta'][2]), int(walls[0]['meta'][0])
    if area in ('delta', 'emporda', 'coast', 'pyrenees') and arch == 2:
        if not clamped:
            walls = walls.copy()
            clamped = True
        walls['meta'][:, 2] = 1
        arch = 1
    fallback = (np.concatenate((walls, previous)), triangles, 'clamped') if clamped else None
    eave = float(walls['pos'][:, 1].max())
    eave_h = float(walls['uv'][:, 1].max())

    points = np.unique(walls['pos'][:, [0, 2]], axis=0).astype(np.float64)
    is_rect = len(points) == 4
    if is_rect:
        center = points.mean(axis=0)
        delta = points - center
        outline = points[np.argsort(np.arctan2(delta[:, 1], delta[:, 0]))]
        edges = np.roll(outline, -1, axis=0) - outline
        sizes = np.linalg.norm(edges, axis=1)
        longest = int(sizes.argmax())
        if sizes.min() < 3.0 or sizes.max() > 38.0 or sizes.min() * sizes.max() < 30.0:
            is_rect = False
        else:
            direction = edges / sizes[:, None]
            if abs(np.dot(direction[0], direction[2])) < 0.85 or abs(np.dot(direction[1], direction[3])) < 0.85:
                is_rect = False
            elif max(abs(np.dot(direction[i], direction[(i + 1) % 4])) for i in range(4)) > 0.48:
                is_rect = False
            else:
                outline = np.roll(outline, -longest, axis=0)
                axis = direction[longest]
                width = 0.5 * (sizes[(longest + 1) % 4] + sizes[(longest + 3) % 4])

    if area == 'eixample':
        if not is_rect or arch != 2 or not 11.0 <= eave_h < 30.0 or bhash >= 165 or (previous['nrm'][:, 1] < 126).any():
            return fallback
        side = 0.34 if bhash % 2 else 0.24
        inner = center + (outline - center) * side + axis * (0.9 if bhash % 2 else -0.75)
        base_y = float(previous['pos'][:, 1].min())
        top_y = base_y + (1.35 if bhash % 2 else 2.05)
        under = [np.array([p[0], base_y, p[1]]) for p in inner]
        over = [p + np.array([0, top_y - base_y, 0]) for p in under]
        faces = [(over, True)] + [([under[i], under[(i + 1) % 4], over[(i + 1) % 4], over[i]], False)
                                   for i in range(4)]
        # Perimeter parapet lip
        par_h = 0.85
        for i in range(4):
            j = (i + 1) % 4
            p0 = np.array([outline[i][0], base_y, outline[i][1]])
            p1 = np.array([outline[j][0], base_y, outline[j][1]])
            faces.append(([p0, p1, p1 + np.array([0, par_h, 0]), p0 + np.array([0, par_h, 0])], False))
        add, tri = surface_vertices(faces, center, axis, base_y, walls[0], previous[0], len(vertices))
        if not len(add):
            return fallback
        return np.concatenate((vertices, add)), np.concatenate((triangles, tri)), 'setback'

    if arch not in (0, 1, 5) or eave_h > 13.5 or (area == 'coast' and bhash % 13 == 0):
        return fallback

    mark = previous[0].copy()
    kind = 3 if area == 'pyrenees' else (bhash % 2)
    mark['flags'] = (int(mark['flags']) & 0x1f) | (kind << 5)
    old_walls = triangles[(triangles < wall_count).all(axis=1)]

    if is_rect:
        share = bhash % 10
        if area == 'pyrenees':
            shape = 'gable' if share < 8 else 'hip'
            rise = min(3.1, max(1.4, width * (0.31 + 0.019 * share)))
        elif area in ('emporda', 'delta'):
            shape = 'gable' if share < 6 else ('hip' if share < 9 else 'lean-to')
            rise = min(2.5, max(1.1, width * (0.21 + 0.013 * share)))
        else:
            shape = 'hip' if share < 4 else ('gable' if share < 9 else 'lean-to')
            rise = min(2.25, max(0.95, width * (0.18 + 0.014 * share)))
        if shape == 'lean-to':
            rise *= 0.62
        faces = roof_faces_rect(outline, eave, shape, rise, overhang=0.38)
        if bhash % 100 < 25:
            ch_pos = center + axis * (width * 0.22)
            faces.extend(_chimney_faces(float(ch_pos[0]), eave + rise * 0.55, float(ch_pos[1])))
        add, tri = surface_vertices(faces, center, axis, eave, walls[0], mark, wall_count)
        return np.concatenate((walls, add)), np.concatenate((old_walls, tri)), shape

    poly = _extract_wall_footprint(walls)
    if poly is None or len(poly.exterior.coords) > 25:
        return fallback
    minx, miny, maxx, maxy = poly.bounds
    width = min(maxx - minx, maxy - miny)
    rise = min(2.6, max(1.1, width * 0.22)) if area == 'pyrenees' else min(2.1, max(0.9, width * 0.18))
    faces = _roof_faces_poly(poly, eave, rise)
    if not faces:
        return fallback
    if bhash % 100 < 25:
        cx, cz = poly.centroid.x, poly.centroid.y
        faces.extend(_chimney_faces(float(cx), eave + rise * 0.65, float(cz)))
    p_center = np.array([poly.centroid.x, poly.centroid.y], dtype=np.float64)
    add, tri = surface_vertices(faces, p_center, np.array([1.0, 0.0]), eave, walls[0], mark, wall_count)
    if not len(add):
        return fallback
    return np.concatenate((walls, add)), np.concatenate((old_walls, tri)), 'poly-hip'


def refine_chunk(old_v, old_i, default_loc, counts, hero_en, lat0, lon0, ml, mn):
    walls = (old_v['flags'] & 3) == 0
    starts = np.flatnonzero(walls & np.r_[True, ~walls[:-1]])
    if not len(starts) or starts[0] != 0:
        return old_v, old_i
    triangles = old_i.reshape((-1, 3))
    owners = np.searchsorted(starts, triangles, side='right') - 1
    if (owners != owners[:, :1]).any() or (np.diff(owners[:, 0]) < 0).any():
        return old_v, old_i
    index_starts = np.searchsorted(owners[:, 0], np.arange(len(starts) + 1))
    out_v, out_i = [], []
    offset = 0
    changed = False
    for j, (first, last) in enumerate(zip(starts, np.r_[starts[1:], len(old_v)])):
        vertices = old_v[first:last]
        indices = triangles[index_starts[j]:index_starts[j + 1]] - first
        b_cen = vertices['pos'].mean(axis=0)
        b_loc = zone(lat0 + float(b_cen[2]) / ml, lon0 + float(b_cen[0]) / mn, float(b_cen[1])) or default_loc
        if b_loc:
            result = remodel(vertices, indices, b_loc, hero_en)
            if result is not None:
                vertices, indices, shape = result
                counts[(b_loc, shape)] += 1
                changed = True
        if len(vertices) and len(indices):
            out_v.append(vertices)
            out_i.append(indices + offset)
            offset += len(vertices)
    if not changed:
        return old_v, old_i
    if not out_v:
        return np.empty(0, dtype=VERTEX), np.empty(0, dtype='<u4')
    return np.concatenate(out_v), np.concatenate(out_i).reshape(-1).astype('<u4')


def refine(pack, city, output):
    assert city.resolve() != output.resolve(), 'Create a new sidecar from the original.'
    with PackReader(pack) as reader:
        west, south, east, north = reader.manifest['bbox']
    lat0, lon0 = 0.5 * (south + north), 0.5 * (west + east)
    ml, mn = metres_per_degree(lat0)
    hero_en = [((lon - lon0) * mn, (lat - lat0) * ml, rad) for lat, lon, rad in HERO_LANDMARKS]

    with city.open('rb') as file:
        magic, version, buildings, chunk_count, vertex_count, index_count = HEADER.unpack(file.read(HEADER.size))
        if magic != b'NSCT' or version != 3:
            raise ValueError(f'{city} is not a v3 NSCT sidecar')
        old_chunks = list(CHUNK.iter_unpack(file.read(CHUNK.size * chunk_count)))
    vo = HEADER.size + CHUNK.size * chunk_count
    io = vo + vertex_count * VERTEX.itemsize
    if city.stat().st_size != io + index_count * 4:
        raise ValueError(f'{city} has an unexpected length')
    verts = np.memmap(city, dtype=VERTEX, mode='r', offset=vo, shape=(vertex_count,))
    inds = np.memmap(city, dtype='<u4', mode='r', offset=io, shape=(index_count,))
    output.parent.mkdir(exist_ok=True, parents=True)
    counts = Counter()
    place_totals = Counter()
    new_chunks = []
    v_total = i_total = 0
    with tempfile.TemporaryFile(dir=output.parent) as index_output, output.with_suffix('.partial').open('w+b') as out:
        out.seek(vo)
        for j, (urban, first_i, count, first_v, e, y, n, radius) in enumerate(old_chunks):
            end_v = old_chunks[j + 1][3] if j + 1 < chunk_count else vertex_count
            chunk_v, chunk_i = verts[first_v:end_v], inds[first_i:first_i + count]
            place = zone(lat0 + n / ml, lon0 + e / mn, y)
            # Mixed chunks are common along village edges, so always evaluate
            # each building's own zone (refine_chunk uses zone(...) with a None
            # default) instead of trusting the chunk-center classification.
            previous = sum(counts.values())
            chunk_v, chunk_i = refine_chunk(chunk_v, chunk_i, None, counts, hero_en, lat0, lon0, ml, mn)
            if place:
                place_totals[place] += sum(counts.values()) - previous
            if len(chunk_v) != end_v - first_v or len(chunk_i) != count:
                radius += 3.5
            new_chunks.append((urban, i_total, len(chunk_i), v_total, e, y, n, radius))
            chunk_v.tofile(out)
            chunk_i.tofile(index_output)
            v_total += len(chunk_v)
            i_total += len(chunk_i)
        index_output.seek(0)
        shutil.copyfileobj(index_output, out, length=8 * 1024 * 1024)
        out.seek(0)
        out.write(HEADER.pack(magic, version, buildings, chunk_count, v_total, i_total))
        out.writelines(CHUNK.pack(*chunk) for chunk in new_chunks)
    output.with_suffix('.partial').replace(output)
    print(f'{output} | {sum(counts.values())} buildings refined | {v_total - vertex_count:+} vertices, '
          f'{(i_total - index_count) // 3:+} triangles', flush=True)
    for (place, shape), count in sorted(counts.items()):
        print(f'  {place:<10} {shape:<10} {count}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pack', type=Path)
    parser.add_argument('city', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    refine(args.pack, args.city, args.output)
