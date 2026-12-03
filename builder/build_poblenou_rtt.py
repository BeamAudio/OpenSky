#!/usr/bin/env python3
"""Bake the surveyed Poblenou buildings missing from the base Catalan coast pack."""

import argparse
from collections import defaultdict
from functools import lru_cache
import json
import math
from pathlib import Path
import struct

import numpy as np
from shapely import constrained_delaunay_triangles, make_valid
from shapely.geometry import MultiPoint, box, shape
from shapely.geometry.polygon import orient
from shapely.ops import transform, unary_union

try:  # Works both as a CLI script and when imported as builder.build_poblenou_rtt
    from builder.refine_catalan_city import (
        CHUNK, HEADER, VERTEX, PackReader, metres_per_degree,
        _roof_faces_poly, _chimney_faces, surface_vertices,
    )
except ImportError:  # pragma: no cover - direct script execution from builder/
    from refine_catalan_city import (
        CHUNK, HEADER, VERTEX, PackReader, metres_per_degree,
        _roof_faces_poly, _chimney_faces, surface_vertices,
    )
from protocol.pack_format import LAYER_ELEVATION


SURVEY_BOUNDS = (0.6830, 40.6420, 0.6909, 40.6482)
SCENERY_HEADER = struct.Struct('<4sIIII4f')
BUILDING = struct.Struct('<iifffffBBBBBBH')
ROOF_COLORS = [(147, 106, 87), (158, 111, 89), (147, 130, 113),
               (144, 136, 120), (164, 125, 102)]


def existing_footprints(city, bounds):
    with city.open('rb') as file:
        magic, version, _, chunk_count, vertex_count, index_count = HEADER.unpack(file.read(HEADER.size))
        if (magic, version) != (b'NSCT', 3):
            raise ValueError(f'{city} is not a v3 NSCT file')
        chunks = list(CHUNK.iter_unpack(file.read(CHUNK.size * chunk_count)))
    offset = HEADER.size + CHUNK.size * chunk_count
    if city.stat().st_size != offset + vertex_count * VERTEX.itemsize + index_count * 4:
        raise ValueError(f'{city} has an unexpected length')
    vertices = np.memmap(city, dtype=VERTEX, mode='r', offset=offset, shape=(vertex_count,))
    footprints = []
    for i, (_, _, _, start, east, _, north, radius) in enumerate(chunks):
        if not bounds.intersects(box(east - radius, north - radius, east + radius, north + radius)):
            continue
        end = chunks[i + 1][3] if i + 1 < chunk_count else vertex_count
        local = vertices[start:end]
        walls = (local['flags'] & 3) == 0
        starts = np.flatnonzero(walls & np.r_[True, ~walls[:-1]])
        for first, last in zip(starts, np.r_[starts[1:], len(local)]):
            section = local[first:last]
            points = section['pos'][(section['flags'] & 3) == 0][:, [0, 2]]
            if len(points) < 3 or not bounds.intersects(box(*points.min(axis=0), *points.max(axis=0))):
                continue
            hull = MultiPoint(points).convex_hull
            if hull.area > 1:
                footprints.append(hull)
    return unary_union(footprints)


def base_bake_samples(city):
    """Sample baked 10-TOD/Sky-AO/night words from the base city mesh.

    The supplement must not invent lighting: it inherits the night-light nibble
    that the base bake ray-traced for the nearest real settlement chunk.
    """
    with city.open('rb') as file:
        header = HEADER.unpack(file.read(HEADER.size))
        chunks = list(CHUNK.iter_unpack(file.read(CHUNK.size * header[3])))
    offset = HEADER.size + CHUNK.size * len(chunks)
    verts = np.memmap(city, dtype=VERTEX, mode='r', offset=offset, shape=(header[4],))
    samples = []
    for j, chunk in enumerate(chunks):
        end = chunks[j + 1][3] if j + 1 < len(chunks) else header[4]
        local = verts[chunk[3]:end]
        if not len(local):
            continue
        roof = local[(local['flags'] & 3) == 1]
        source = roof if len(roof) else local
        samples.append((float(chunk[4]), float(chunk[6]), int(np.median(source['bake']))))
    return samples


def sample_ground(zooms, tile, lat, lon):
    merc_y = (1 - math.asinh(math.tan(math.radians(lat))) / math.pi) * 0.5
    for z in zooms:
        x = (lon + 180.0) / 360.0 * (1 << z)
        y = merc_y * (1 << z)
        grid = tile(z, int(x), int(y))
        if grid is None:
            continue
        h, w = grid.shape
        x, y = (x % 1) * (w - 1), (y % 1) * (h - 1)
        i, j = int(x), int(y)
        u, v = x - i, y - j
        right, below = min(i + 1, w - 1), min(j + 1, h - 1)
        return float((1 - v) * ((1 - u) * grid[j, i] + u * grid[j, right])
                     + v * ((1 - u) * grid[below, i] + u * grid[below, right]))
    raise ValueError(f'No elevation under surveyed building at {lat:.6f}, {lon:.6f}')


def make_mesh(poly, ground, height, color, seed, bake_word):
    blocks, indices = [], []
    first = 0
    poly = orient(poly)
    top = ground + height

    def face(points, normal, uv, roof):
        nonlocal first
        block = np.zeros(len(points), dtype=VERTEX)
        block['pos'] = points
        block['nrm'] = np.rint(np.asarray(normal) * 127).astype(np.int8)
        block['flags'] = 1 if roof else seed % 8 * 4
        block['uv'] = uv
        block['bake'] = bake_word
        block['meta'] = (*color, seed) if roof else (seed, round(height * 255 / 64), 1, 0)
        indices.extend((first, first + i, first + i + 1) for i in range(1, len(points) - 1))
        blocks.append(block)
        first += len(points)

    for ring in [poly.exterior, *poly.interiors]:
        for a, b in zip(ring.coords, list(ring.coords)[1:]):
            e, n = a
            e1, n1 = b
            length = math.hypot(e1 - e, n1 - n)
            if length < 1e-4:
                continue
            bays = length * 0.27
            face([(e, ground - 0.25, n), (e1, ground - 0.25, n1), (e1, top, n1), (e, top, n)],
                 ((n1 - n) / length, 0, (e1 - e) / length),
                 [(0, -0.25), (bays, -0.25), (bays, height), (0, height)], False)

    wall_v = np.concatenate(blocks)
    wall_i = np.asarray(indices, dtype='<u4').reshape(-1)
    minx, miny, maxx, maxy = poly.bounds
    rise = min(1.75, max(0.75, min(maxx - minx, maxy - miny) * 0.14))
    faces = _roof_faces_poly(poly, top, rise)
    if faces:
        if seed % 4 == 0:
            faces.extend(_chimney_faces(float(poly.centroid.x), top + rise * 0.65, float(poly.centroid.y)))
        wall_tpl = wall_v[0]
        roof_tpl = wall_v[0].copy()
        roof_tpl['flags'] = 1 | ((seed % 2) << 5)
        roof_tpl['meta'] = (*color, seed)
        p_center = np.array([poly.centroid.x, poly.centroid.y], dtype=np.float64)
        add_v, add_i = surface_vertices(faces, p_center, np.array([1.0, 0.0]), top, wall_tpl, roof_tpl, len(wall_v))
        if len(add_v):
            return np.concatenate((wall_v, add_v)), np.concatenate((wall_i, add_i.reshape(-1).astype('<u4')))

    for triangle in constrained_delaunay_triangles(poly).geoms:
        uv = list(orient(triangle).exterior.coords)[:3]
        face([(e, top, n) for e, n in uv], (0, 1, 0), uv, True)
    return np.concatenate(blocks), np.asarray(indices, dtype='<u4').reshape(-1)


def write_supplement(pack, city, source, output):
    with PackReader(pack) as reader:
        if reader.region_id != 'es_catalonia_coast':
            raise ValueError('The survey belongs to the Catalan coast pack')
        bbox = reader.manifest['bbox']
        west, south, east, north = bbox
        lat0, lon0 = (south + north) / 2, (west + east) / 2
        scale_lat, scale_lon = metres_per_degree(lat0)

        def local(lon, lat, z=None):
            return (np.asarray(lon) - lon0) * scale_lon, (np.asarray(lat) - lat0) * scale_lat

        @lru_cache(maxsize=32)
        def height_tile(z, x, y):
            return reader.read_tile(LAYER_ELEVATION, z, x, y)

        limits = box(*SURVEY_BOUNDS)
        existing = existing_footprints(city, transform(local, limits).buffer(40))
        bake_samples = base_bake_samples(city)

        def inherited_bake(e, n):
            if not bake_samples:
                return 0x0EAFFFFF
            nearest = min(bake_samples, key=lambda s: (float(e) - s[0]) ** 2 + (float(n) - s[1]) ** 2)
            return nearest[2]

        zooms = sorted(reader.manifest['elevation_zooms'], reverse=True)
        cells = defaultdict(list)
        footprints = []
        overlapping = 0
        features = json.loads(source.read_text(encoding='utf-8-sig'))['features']
        for feature in sorted(features, key=lambda row: row['properties']['OBJECTID']):
            meta = feature['properties']
            if meta['tipus'] != 'edi' or meta['estat'] != 'gen' or not meta['altura']:
                continue
            geometry = make_valid(shape(feature['geometry'])).intersection(limits)
            poly = transform(local, geometry)
            height = min(float(meta['altura']), 7.2)
            if poly.geom_type != 'Polygon' or poly.area < 12.0 or not 1.8 <= height <= 16.0:
                continue
            if poly.intersection(existing).area > 0.02 * poly.area:
                overlapping += 1
                continue
            center = poly.centroid
            lat, lon = lat0 + center.y / scale_lat, lon0 + center.x / scale_lon
            if math.hypot((lon - 0.68695) * scale_lon, (lat - 40.64498) * scale_lat) < 18.0:
                continue
            ground = sample_ground(zooms, height_tile, lat, lon)
            seed = (int(meta['OBJECTID']) * 37) & 255
            color = ROOF_COLORS[seed % len(ROOF_COLORS)]
            cells[math.floor(center.x / 500), math.floor(center.y / 500)].append(
                make_mesh(poly, ground, height, color, seed, inherited_bake(center.x, center.y)))

            bounds = np.asarray(poly.minimum_rotated_rectangle.exterior.coords)[:4]
            edge = np.roll(bounds, -1, axis=0) - bounds
            sizes = np.linalg.norm(edge, axis=1)
            main = int(sizes.argmax())
            yaw = math.atan2(edge[main, 1], edge[main, 0])
            e, n = bounds.mean(axis=0)
            footprints.append(BUILDING.pack(round((lat0 + n / scale_lat) * 1e6),
                                            round((lon0 + e / scale_lon) * 1e6),
                                            sizes[main], sizes[(main + 1) % 4], height, yaw, ground,
                                            1, seed, *color, 210, 0))

    if not footprints:
        raise ValueError('No new surveyed buildings to bake')
    verts, indices, chunks = [], [], []
    vertex_count = index_count = 0
    for _, buildings in sorted(cells.items()):
        first_vertex, first_index = vertex_count, index_count
        points = np.concatenate([v['pos'] for v, _ in buildings])
        center = 0.5 * (points.min(axis=0) + points.max(axis=0))
        radius = float(np.linalg.norm(points - center, axis=1).max())
        for v, i in buildings:
            verts.append(v)
            indices.append(i + (vertex_count - first_vertex))
            vertex_count += len(v)
            index_count += len(i)
        chunks.append((0, first_index, index_count - first_index, first_vertex, *center, radius))

    output.mkdir(parents=True, exist_ok=True)
    city_file = output / f'{pack.stem}_rtt_cities.nscity'
    footprint_file = output / f'{pack.stem}_rtt_footprints.nsscn'
    with city_file.with_suffix('.partial').open('wb') as file:
        file.write(HEADER.pack(b'NSCT', 3, len(footprints), len(chunks), vertex_count, index_count))
        file.writelines(CHUNK.pack(*chunk) for chunk in chunks)
        for v in verts:
            v.tofile(file)
        for i in indices:
            i.tofile(file)
    with footprint_file.with_suffix('.partial').open('wb') as file:
        file.write(SCENERY_HEADER.pack(b'NSCN', 2, len(footprints), 0, 0, *bbox))
        file.writelines(footprints)
    city_file.with_suffix('.partial').replace(city_file)
    footprint_file.with_suffix('.partial').replace(footprint_file)
    print(f'{len(footprints)} surveyed buildings added, {overlapping} overlaps skipped, '
          f'{len(chunks)} chunks, {index_count // 3} triangles')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pack', type=Path)
    parser.add_argument('city', type=Path)
    parser.add_argument('survey', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    write_supplement(args.pack, args.city, args.survey, args.output)
