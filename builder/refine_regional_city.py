#!/usr/bin/env python3
"""Refine regional buildings in a v3 NSCT city sidecar using <region_id>_style.json.

Generalized from refine_catalan_city.py for independent Northern Spain regional packs:
  - Hero landmark footprint exclusions from style.json landmarks[].excl_radius_m
  - Heritage-zone height clamping from style.json zones[].max_height_m
  - Full-polygon (4..24 vertices) overhanging pitched/hipped/lean-to roofs with solid gables & 3D chimneys
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
import math
from pathlib import Path
import shutil
import struct
import sys
import tempfile

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "builder"))

import refine_catalan_city as rcc  # noqa: E402
from protocol.pack_format import PackReader  # noqa: E402

HEADER = rcc.HEADER
CHUNK = rcc.CHUNK
VERTEX = rcc.VERTEX


def match_zone(zones: list[dict], lat: float, lon: float, elev: float) -> tuple[int | None, float | None]:
    for z in zones:
        if (z["south"] <= lat <= z["north"] and z["west"] <= lon <= z["east"] and
                z.get("min_elev", -500.0) <= elev <= z.get("max_elev", 9000.0)):
            return int(z.get("scenery_style", 7)), z.get("max_height_m")
    return None, None


def _clamp_to_limit(walls, previous, limit: float | None):
    if limit is None:
        return walls, previous, False
    arch = int(walls[0]["meta"][2])
    eave_h = float(walls["uv"][:, 1].max())
    if eave_h <= limit or eave_h < 1.0:
        return walls, previous, False

    walls = walls.copy()
    previous = previous.copy()
    scale = limit / eave_h
    uv_y = np.maximum(0.0, walls["uv"][:, 1])
    ground = walls["pos"][:, 1] - walls["uv"][:, 1]
    new_eave = float(np.max(ground + limit))
    old_eave = float(np.max(walls["pos"][:, 1]))
    drop = old_eave - new_eave

    below = walls["uv"][:, 1] < 0.0
    walls["pos"][~below, 1] = ground[~below] + uv_y[~below] * scale
    walls["uv"][~below, 1] = uv_y[~below] * scale
    walls["meta"][:, 1] = int(round(limit * 255.0 / 64.0))
    if arch in (2, 3):
        walls["meta"][:, 2] = 1
    if len(previous):
        previous["pos"][:, 1] -= drop
    return walls, previous, True


def remodel_regional(vertices, triangles, sc_style: int | None, max_h: float | None, hero_en):
    flags = vertices["flags"] & 3
    first_roof = np.flatnonzero(flags)
    if not first_roof.size or first_roof[0] < 12:
        return None
    wall_count = int(first_roof[0])
    walls, previous = vertices[:wall_count], vertices[wall_count:]
    if not len(previous) or np.any((previous["flags"] & 3) != 1):
        return None

    center_en = walls["pos"][:, [0, 2]].mean(axis=0)
    if rcc._in_hero_exclusion(float(center_en[0]), float(center_en[1]), hero_en):
        return np.empty(0, dtype=VERTEX), np.empty((0, 3), dtype=np.uint32), "excluded"

    walls, previous, clamped = _clamp_to_limit(walls, previous, max_h)
    arch, bhash = int(walls[0]["meta"][2]), int(walls[0]["meta"][0])
    if max_h is not None and max_h <= 12.0 and arch == 2:
        if not clamped:
            walls = walls.copy()
            clamped = True
        walls["meta"][:, 2] = 1
        arch = 1
    fallback = (np.concatenate((walls, previous)), triangles, "clamped") if clamped else None
    eave = float(walls["pos"][:, 1].max())
    eave_h = float(walls["uv"][:, 1].max())

    if arch not in (0, 1, 5) or eave_h > 13.5:
        return fallback

    points = np.unique(walls["pos"][:, [0, 2]], axis=0).astype(np.float64)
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

    mountain = (sc_style == 2)
    mark = previous[0].copy()
    kind = 3 if mountain else (bhash % 2)
    mark["flags"] = (int(mark["flags"]) & 0x1f) | (kind << 5)
    old_walls = triangles[(triangles < wall_count).all(axis=1)]

    if is_rect:
        share = bhash % 10
        if mountain:
            shape = "gable" if share < 8 else "hip"
            rise = min(3.0, max(1.3, width * (0.29 + 0.018 * share)))
        else:
            shape = "hip" if share < 4 else ("gable" if share < 9 else "lean-to")
            rise = min(2.35, max(1.0, width * (0.19 + 0.014 * share)))
        if shape == "lean-to":
            rise *= 0.62
        faces = rcc.roof_faces_rect(outline, eave, shape, rise, overhang=0.38)
        if bhash % 100 < 25:
            ch_pos = center + axis * (width * 0.22)
            faces.extend(rcc._chimney_faces(float(ch_pos[0]), eave + rise * 0.55, float(ch_pos[1])))
        add, tri = rcc.surface_vertices(faces, center, axis, eave, walls[0], mark, wall_count)
        return np.concatenate((walls, add)), np.concatenate((old_walls, tri)), shape

    poly = rcc._extract_wall_footprint(walls)
    if poly is None or len(poly.exterior.coords) > 25:
        return fallback
    minx, miny, maxx, maxy = poly.bounds
    width = min(maxx - minx, maxy - miny)
    rise = min(2.5, max(1.05, width * 0.21)) if mountain else min(2.1, max(0.95, width * 0.18))
    faces = rcc._roof_faces_poly(poly, eave, rise)
    if not faces:
        return fallback
    if bhash % 100 < 25:
        cx, cz = poly.centroid.x, poly.centroid.y
        faces.extend(rcc._chimney_faces(float(cx), eave + rise * 0.65, float(cz)))
    p_center = np.array([poly.centroid.x, poly.centroid.y], dtype=np.float64)
    add, tri = rcc.surface_vertices(faces, p_center, np.array([1.0, 0.0]), eave, walls[0], mark, wall_count)
    if not len(add):
        return fallback
    return np.concatenate((walls, add)), np.concatenate((old_walls, tri)), "poly-hip"


def refine_chunk(old_v, old_i, zones, counts, hero_en, lat0, lon0, ml, mn):
    walls = (old_v["flags"] & 3) == 0
    starts = np.flatnonzero(walls & np.r_[True, ~walls[:-1]])
    if not len(starts) or starts[0] != 0:
        return old_v, old_i
    triangles = old_i.reshape((-1, 3))
    owners = np.searchsorted(starts, triangles, side="right") - 1
    if (owners != owners[:, :1]).any() or (np.diff(owners[:, 0]) < 0).any():
        return old_v, old_i
    index_starts = np.searchsorted(owners[:, 0], np.arange(len(starts) + 1))
    out_v, out_i = [], []
    offset = 0
    changed = False
    for j, (first, last) in enumerate(zip(starts, np.r_[starts[1:], len(old_v)])):
        vertices = old_v[first:last]
        indices = triangles[index_starts[j]:index_starts[j + 1]] - first
        b_cen = vertices["pos"].mean(axis=0)
        sc_style, max_h = match_zone(zones, lat0 + float(b_cen[2]) / ml, lon0 + float(b_cen[0]) / mn, float(b_cen[1]))
        result = remodel_regional(vertices, indices, sc_style, max_h, hero_en)
        if result is not None:
            vertices, indices, shape = result
            counts[(sc_style or 0, shape)] += 1
            changed = True
        if len(vertices) and len(indices):
            out_v.append(vertices)
            out_i.append(indices + offset)
            offset += len(vertices)
    if not changed:
        return old_v, old_i
    if not out_v:
        return np.empty(0, dtype=VERTEX), np.empty(0, dtype="<u4")
    return np.concatenate(out_v), np.concatenate(out_i).reshape(-1).astype("<u4")


def refine_region(pack_path: Path, city_path: Path, style_path: Path, output_path: Path) -> None:
    style = json.loads(style_path.read_text(encoding="utf-8"))
    zones = style.get("zones", [])
    landmarks = style.get("landmarks", [])

    with PackReader(pack_path) as reader:
        west, south, east, north = reader.manifest["bbox"]
    lat0, lon0 = 0.5 * (south + north), 0.5 * (west + east)
    ml, mn = rcc.metres_per_degree(lat0)
    hero_en = [
        ((lm["lon"] - lon0) * mn, (lm["lat"] - lat0) * ml, float(lm.get("excl_radius_m", 24.0)))
        for lm in landmarks
    ]

    with city_path.open("rb") as file:
        magic, version, buildings, chunk_count, vertex_count, index_count = HEADER.unpack(file.read(HEADER.size))
        if magic != b"NSCT" or version != 3:
            raise ValueError(f"{city_path} is not a v3 NSCT sidecar")
        old_chunks = list(CHUNK.iter_unpack(file.read(CHUNK.size * chunk_count)))
    vo = HEADER.size + CHUNK.size * chunk_count
    io = vo + vertex_count * VERTEX.itemsize
    if city_path.stat().st_size != io + index_count * 4:
        raise ValueError(f"{city_path} has an unexpected length")

    verts = np.memmap(city_path, dtype=VERTEX, mode="r", offset=vo, shape=(vertex_count,))
    inds = np.memmap(city_path, dtype="<u4", mode="r", offset=io, shape=(index_count,))
    output_path.parent.mkdir(exist_ok=True, parents=True)
    counts = Counter()
    new_chunks = []
    v_total = i_total = 0

    partial = output_path.with_suffix(".partial")
    with tempfile.TemporaryFile(dir=output_path.parent) as index_output, partial.open("w+b") as out:
        out.seek(vo)
        for j, (urban, first_i, count, first_v, e, y, n, radius) in enumerate(old_chunks):
            end_v = old_chunks[j + 1][3] if j + 1 < chunk_count else vertex_count
            chunk_v, chunk_i = verts[first_v:end_v], inds[first_i:first_i + count]
            chunk_v, chunk_i = refine_chunk(chunk_v, chunk_i, zones, counts, hero_en, lat0, lon0, ml, mn)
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

    # Release memmap handles before atomic replace on Windows
    del verts, inds
    partial.replace(output_path)
    print(f"[REFINE] {output_path.name} | {sum(counts.values())} buildings refined | "
          f"{v_total - vertex_count:+} verts, {(i_total - index_count) // 3:+} tris", flush=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--region", required=True, help="Region ID (e.g. es_navarra_euskadi)")
    ap.add_argument("--packs-dir", type=Path, default=ROOT / "packs")
    args = ap.parse_args()

    pack_path = args.packs_dir / f"{args.region}.nspack"
    city_path = args.packs_dir / f"{args.region}_cities.nscity"
    style_path = args.packs_dir / f"{args.region}_style.json"
    for p in (pack_path, city_path, style_path):
        if not p.is_file():
            raise FileNotFoundError(f"Missing required input: {p}")
    refine_region(pack_path, city_path, style_path, city_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
