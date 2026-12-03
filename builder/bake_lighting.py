#!/usr/bin/env python3
"""Shared 10-time-of-day lighting bit packing for baked city sidecars.

Kept dependency-free so the Catalan city refiner can recompute solar
visibility for newly generated eaves/gables without importing the full
OSM-dependent ``bake_static_cities`` pipeline.
"""

from __future__ import annotations

import math

import numpy as np

# Fixed Iberian 10-Time-of-Day solar trajectory: (azimuth from north, cw; elevation).
SUN_PHASES_10 = [
    (78.0, 7.0),    # 0: Dawn
    (96.0, 13.0),   # 1: Early Morning
    (114.0, 19.0),  # 2: Morning Fair VFR
    (134.0, 30.0),  # 3: Late Morning
    (156.0, 42.0),  # 4: Pre-Noon
    (180.0, 48.0),  # 5: Solar Noon
    (204.0, 42.0),  # 6: Early Afternoon
    (226.0, 30.0),  # 7: Mid Afternoon
    (248.0, 20.0),  # 8: Golden Afternoon
    (274.0, 8.0),   # 9: Sunset
]


def sun_dir_enu(az_deg: float, el_deg: float) -> tuple[float, float, float]:
    az, el = math.radians(az_deg), math.radians(el_deg)
    ce, se = math.cos(el), math.sin(el)
    return math.sin(az) * ce, se, math.cos(az) * ce


def pack_tod10_u32(
    vis_list: list[np.ndarray], sky_ao: np.ndarray, night_light: np.ndarray | None = None
) -> np.ndarray:
    """Pack 10x2-bit visibility (0..19), 8-bit Sky AO (20..27), 4-bit night light (28..31)."""
    out = np.clip(np.rint(sky_ao * 255.0), 0.0, 255.0).astype(np.uint32) << np.uint32(20)
    for k, v in enumerate(vis_list):
        q = np.clip(np.rint(v * 3.0), 0.0, 3.0).astype(np.uint32)
        out |= q << np.uint32(k * 2)
    if night_light is not None:
        nl = np.clip(np.rint(night_light * 15.0), 0.0, 15.0).astype(np.uint32)
        out |= nl << np.uint32(28)
    return out
