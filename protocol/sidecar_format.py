#!/usr/bin/env python3
"""Shared layouts and integrity checks for builder sidecars.

The `.nspack` container is defined in ``pack_format.py`` (mirrored by
``pack_format.h``).  The baked companion files are produced only by
``builder/`` but are read by the C++ runtime, so their binary layouts must be
just as stable.  Historically every baker duplicated its own ``struct.Struct``
definitions; this module is the single Python source of truth for them.
"""

from __future__ import annotations

import struct
from pathlib import Path

import numpy as np

# 32-byte CityVert: 10x2-bit solar visibility, 8-bit Sky AO, 4-bit night light.
CITY_HEADER = struct.Struct("<4sIIIII")
CITY_CHUNK = struct.Struct("<IIIiffff")
CITY_VERTEX = np.dtype([
    ("pos", "<f4", 3), ("nrm", "i1", 3), ("flags", "u1"),
    ("uv", "<f4", 2), ("bake", "<u4"), ("meta", "u1", 4),
])
assert CITY_VERTEX.itemsize == 32

# 128x128 (or quality-selected 64/96/160) shadow tiles.
SHADOW_HEADER = struct.Struct("<4sIIfI")
SHADOW_TILE = struct.Struct("<iiII")

# 36-byte baked building + 12-byte road point + 8-byte road header.
SCENERY_HEADER = struct.Struct("<4sIIII4f")
SCENERY_BUILDING = struct.Struct("<iifffffBBBBBBH")
SCENERY_ROAD = struct.Struct("<IHBB")
SCENERY_POINT = struct.Struct("<iif")
assert SCENERY_BUILDING.size == 36 and SCENERY_POINT.size == 12


def _check(path: Path, magic: bytes, version: int) -> tuple[Path, int]:
    if not path.exists():
        return path, 0
    data = path.read_bytes()
    if len(data) < 16:
        raise AssertionError(f"{path.name}: truncated header")
    got_magic, got_version = struct.unpack_from("<4sI", data, 0)
    if got_magic != magic or got_version != version:
        raise AssertionError(
            f"{path.name}: expected {magic.decode()!r} v{version}, "
            f"got {got_magic.decode(errors='replace')!r} v{got_version}"
        )
    return path, len(data)


def validate_city(path: Path) -> dict[str, int]:
    """Validate a v3 ``_cities.nscity`` (or ``_rtt_cities.nscity``) sidecar."""
    path, size = _check(path, b"NSCT", 3)
    if not size:
        return {}
    with path.open("rb") as file:
        magic, version, buildings, chunks, vertices, indices = CITY_HEADER.unpack(file.read(CITY_HEADER.size))
        chunk_bytes = file.read(CITY_CHUNK.size * chunks)
    if len(chunk_bytes) != CITY_CHUNK.size * chunks:
        raise AssertionError(f"{path.name}: truncated chunk table")
    expected = CITY_HEADER.size + CITY_CHUNK.size * chunks + vertices * 32 + indices * 4
    if size != expected:
        raise AssertionError(f"{path.name}: length {size} != expected {expected}")
    return {
        "buildings": buildings, "chunks": chunks,
        "vertices": vertices, "indices": indices,
    }


def validate_shadows(path: Path) -> dict[str, int]:
    """Validate a v2 ``_city_sh.nsshd`` sidecar."""
    path, size = _check(path, b"NSSH", 2)
    if not size:
        return {}
    with path.open("rb") as file:
        magic, version, resolution, chunk_m, tiles = SHADOW_HEADER.unpack(file.read(SHADOW_HEADER.size))
        table = file.read(SHADOW_TILE.size * tiles)
    if len(table) != SHADOW_TILE.size * tiles:
        raise AssertionError(f"{path.name}: truncated tile table")
    if size < SHADOW_HEADER.size + SHADOW_TILE.size * tiles:
        raise AssertionError(f"{path.name}: truncated tile payload")
    if resolution not in (64, 96, 128, 160):
        raise AssertionError(f"{path.name}: unsupported shadow resolution {resolution}")
    return {"resolution": resolution, "tiles": tiles, "chunk_m": chunk_m}


def validate_scenery(path: Path) -> dict[str, int]:
    """Validate a v2 ``_scenery.nsscn`` (or ``_rtt_footprints.nsscn``) sidecar."""
    path, size = _check(path, b"NSCN", 2)
    if not size:
        return {}
    with path.open("rb") as file:
        magic, version, buildings, roads, points, *bbox = SCENERY_HEADER.unpack(file.read(SCENERY_HEADER.size))
        entries = file.read(SCENERY_ROAD.size * roads)
    if len(entries) != SCENERY_ROAD.size * roads:
        raise AssertionError(f"{path.name}: truncated road table")
    expected = (SCENERY_HEADER.size + SCENERY_BUILDING.size * buildings
                + SCENERY_ROAD.size * roads + SCENERY_POINT.size * points)
    if size != expected:
        raise AssertionError(f"{path.name}: length {size} != expected {expected}")
    if not (bbox[0] < bbox[2] and bbox[1] < bbox[3]):
        raise AssertionError(f"{path.name}: invalid bbox {bbox}")
    return {"buildings": buildings, "roads": roads, "points": points}
