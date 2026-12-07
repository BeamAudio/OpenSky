#!/usr/bin/env python3
"""Generate pack-bundled 2048x2048 (4x4, 512x512 per tile) regional PBR building atlases
for the Northern Spain Terrain Pack 1.0, composited from CC0 Poly Haven photo-scanned
materials in game/assets/pbr/arch/.

Outputs into packs/ (by default):
  - <region_id>_atlas_albedo.jpg  (sRGB)
  - <region_id>_atlas_normal.jpg  (tangent-space normal map)
  - <region_id>_atlas_orm.png     (R=AO, G=Roughness, B=Glass mask > 0.55 ONLY on recessed glass)
"""

from __future__ import annotations

import argparse
from pathlib import Path
import sys
import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import generate_catalan_building_atlas as cat  # noqa: E402

T = cat.T
PACKS = ROOT / "packs"


def _make_roof_clay(rgb: tuple[float, float, float], sat_keep: float = 0.70, shift_x: float = 0.0):
    alb, nrm, rgh = cat.tile_sample("roof_terra", 1.5, 1.5, shift_x=shift_x)
    alb = cat._tint_material(alb, rgb, sat_keep=sat_keep)
    luma = 0.299 * alb[..., 0] + 0.587 * alb[..., 1] + 0.114 * alb[..., 2]
    ao = np.clip(0.62 + 0.55 * luma, 0.40, 1.0)
    orm = np.stack([ao, np.clip(rgh, 0.45, 0.94), np.zeros((T, T), np.float32)], axis=-1)
    return alb, np.clip(nrm * 0.5 + 0.5, 0.0, 1.0), orm


def _make_roof_slate(rgb: tuple[float, float, float], sat_keep: float = 0.74, rep: float = 1.6):
    alb, nrm, rgh = cat.tile_sample("roof_slate", rep, rep)
    alb = cat._tint_material(alb, rgb, sat_keep=sat_keep)
    luma = 0.299 * alb[..., 0] + 0.587 * alb[..., 1] + 0.114 * alb[..., 2]
    ao = np.clip(0.64 + 0.60 * luma, 0.42, 1.0)
    orm = np.stack([ao, np.clip(rgh, 0.44, 0.90), np.zeros((T, T), np.float32)], axis=-1)
    return alb, np.clip(nrm * 0.5 + 0.5, 0.0, 1.0), orm


def _make_gf(
    mat: str,
    wall_rgb: tuple[float, float, float],
    portal_rgb: tuple[float, float, float],
    trim_rgb: tuple[float, float, float],
    shutter_rgb: tuple[float, float, float],
    skirt_rgb: tuple[float, float, float] | None = None,
    sat_keep: float = 0.55,
    two_windows: bool = True,
):
    xx, yy = cat._grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = cat._wall_base(mat, wall_rgb, 1.45, 1.45, sat_keep, skirt_rgb=skirt_rgb)
    cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.16, 0.28, 0.38, 0.96, np.array(portal_rgb, np.float32), 0.38, 0.72, 0.70)
    cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.14, 0.23, 0.40, 0.29, np.array(trim_rgb, np.float32), 0.72, 0.82, 0.86)
    if two_windows:
        cat._add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, 0.62, 0.49, 0.095, 0.28,
                                  np.array(shutter_rgb, np.float32), np.array(trim_rgb, np.float32),
                                  lintel_col=np.array(trim_rgb, np.float32))
        cat._add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, 0.85, 0.49, 0.095, 0.28,
                                  np.array(shutter_rgb, np.float32), np.array(trim_rgb, np.float32),
                                  lintel_col=np.array(trim_rgb, np.float32))
    else:
        cat._add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, 0.74, 0.48, 0.09, 0.24,
                                  np.array(shutter_rgb, np.float32), np.array(trim_rgb, np.float32),
                                  lintel_col=np.array(trim_rgb, np.float32), sill_col=np.array(trim_rgb, np.float32))
    return alb, cat.blend_normals(nrm, h, det_m, 9.5), np.stack([ao, rgh, glass], axis=-1)


def _make_upper(
    mat: str,
    wall_rgb: tuple[float, float, float],
    shutter_rgb: tuple[float, float, float],
    frame_rgb: tuple[float, float, float],
    trim_rgb: tuple[float, float, float],
    sat_keep: float = 0.52,
    half_timber_rgb: tuple[float, float, float] | None = None,
    galeria: bool = False,
    quoins: bool = False,
    cols: tuple[float, ...] = (0.25, 0.75),
    juliet: bool = True,
):
    xx, yy = cat._grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = cat._wall_base(mat, wall_rgb, 1.55, 1.55, sat_keep)
    if half_timber_rgb is not None:
        ht = np.array(half_timber_rgb, np.float32)
        for bx0, bx1 in ((0.0, 0.045), (0.48, 0.52), (0.955, 1.0)):
            cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, bx0, 0.0, bx1, 1.0, ht, 0.64, 0.76, 0.86)
        for by0, by1 in ((0.02, 0.06), (0.47, 0.51), (0.94, 0.98)):
            cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.0, by0, 1.0, by1, ht, 0.64, 0.76, 0.86)
    if quoins:
        qc = np.array(trim_rgb, np.float32)
        cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.0, 0.0, 0.05, 1.0, qc, 0.66, 0.84, 0.90)
        cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.95, 0.0, 1.0, 1.0, qc, 0.66, 0.84, 0.90)
    sc = np.array(shutter_rgb, np.float32)
    fc = np.array(frame_rgb, np.float32)
    tc = np.array(trim_rgb, np.float32)
    for row_y in (0.26, 0.74):
        if galeria:
            # Traditional Cantabrian/Galician white-framed glazed mirador bay
            cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.14, row_y - 0.15, 0.86, row_y + 0.15, fc, 0.72, 0.55, 0.88)
            for gx in (0.21, 0.39, 0.61, 0.79):
                cat._paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, gx - 0.065, row_y - 0.12, gx + 0.065, row_y + 0.12,
                                np.array([0.11, 0.15, 0.19], np.float32), 0.18, 0.12, 0.52, 0.86)
        else:
            for cx in cols:
                cat._add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, cx, row_y, 0.09, 0.24,
                                          sc, fc, lintel_col=tc, sill_col=tc, juliet=juliet)
    return alb, cat.blend_normals(nrm, h, det_m, 9.5), np.stack([ao, rgh, glass], axis=-1)


def build_basque_navarra_tiles():
    return {
        (0, 0): _make_roof_clay((0.58, 0.27, 0.16), 0.74),
        (1, 0): _make_roof_clay((0.52, 0.34, 0.22), 0.66, shift_x=0.28),
        (2, 0): _make_roof_slate((0.30, 0.31, 0.34), 0.70, 1.3),
        (3, 0): _make_roof_slate((0.23, 0.25, 0.28), 0.78, 1.7),
        (0, 1): _make_gf("wall_stucco", (0.86, 0.83, 0.78), (0.34, 0.12, 0.10), (0.56, 0.51, 0.44), (0.14, 0.32, 0.24), (0.48, 0.45, 0.41)),
        (1, 1): _make_gf("wall_stone", (0.54, 0.46, 0.37), (0.24, 0.17, 0.11), (0.48, 0.41, 0.33), (0.24, 0.17, 0.11), sat_keep=0.68, two_windows=False),
        (2, 1): _make_gf("wall_stone", (0.64, 0.58, 0.49), (0.20, 0.17, 0.14), (0.58, 0.53, 0.45), (0.22, 0.22, 0.21)),
        (3, 1): _make_gf("wall_stone", (0.46, 0.42, 0.38), (0.28, 0.12, 0.10), (0.28, 0.19, 0.12), (0.18, 0.28, 0.19), sat_keep=0.70, two_windows=False),
        (0, 2): _make_upper("wall_stucco", (0.87, 0.84, 0.79), (0.14, 0.32, 0.24), (0.85, 0.83, 0.78), (0.56, 0.50, 0.44), 0.38),
        (1, 2): _make_upper("wall_stone", (0.58, 0.49, 0.38), (0.24, 0.17, 0.11), (0.30, 0.22, 0.15), (0.52, 0.44, 0.34), 0.68),
        (2, 2): _make_upper("wall_stucco", (0.84, 0.80, 0.74), (0.42, 0.14, 0.12), (0.34, 0.14, 0.11), (0.36, 0.15, 0.12), 0.40, half_timber_rgb=(0.40, 0.13, 0.10)),
        (3, 2): _make_upper("wall_stucco", (0.80, 0.73, 0.62), (0.20, 0.32, 0.22), (0.54, 0.48, 0.40), (0.60, 0.53, 0.44), 0.44),
        (0, 3): _make_upper("wall_stucco", (0.74, 0.67, 0.57), (0.28, 0.26, 0.24), (0.78, 0.75, 0.70), (0.66, 0.60, 0.52), 0.44, galeria=True),
        (1, 3): _make_upper("wall_stucco", (0.68, 0.49, 0.36), (0.24, 0.22, 0.20), (0.56, 0.50, 0.43), (0.62, 0.55, 0.46), 0.48, cols=(0.18, 0.50, 0.82)),
        (2, 3): _make_upper("wall_stucco", (0.72, 0.61, 0.47), (0.28, 0.22, 0.16), (0.44, 0.36, 0.28), (0.56, 0.47, 0.37), 0.46, quoins=True),
        (3, 3): cat.tile_industrial(),
    }


def build_picos_europa_tiles():
    return {
        (0, 0): _make_roof_clay((0.57, 0.28, 0.17), 0.72),
        (1, 0): _make_roof_clay((0.49, 0.32, 0.22), 0.66, shift_x=0.30),
        (2, 0): _make_roof_slate((0.32, 0.33, 0.36), 0.70, 1.3),
        (3, 0): _make_roof_slate((0.21, 0.24, 0.29), 0.80, 1.7),
        (0, 1): _make_gf("wall_stucco", (0.85, 0.82, 0.76), (0.16, 0.29, 0.40), (0.54, 0.51, 0.47), (0.16, 0.29, 0.40), (0.46, 0.46, 0.44)),
        (1, 1): _make_gf("wall_stone", (0.57, 0.50, 0.39), (0.24, 0.17, 0.11), (0.52, 0.46, 0.36), (0.24, 0.17, 0.11), sat_keep=0.68, two_windows=False),
        (2, 1): _make_gf("wall_stone", (0.62, 0.59, 0.54), (0.18, 0.17, 0.16), (0.58, 0.55, 0.49), (0.22, 0.24, 0.26)),
        (3, 1): _make_gf("wall_stone", (0.44, 0.43, 0.40), (0.22, 0.15, 0.10), (0.28, 0.20, 0.13), (0.22, 0.16, 0.10), sat_keep=0.72, two_windows=False),
        (0, 2): _make_upper("wall_stucco", (0.86, 0.83, 0.77), (0.16, 0.29, 0.40), (0.88, 0.87, 0.83), (0.54, 0.51, 0.47), 0.38, galeria=True),
        (1, 2): _make_upper("wall_stone", (0.60, 0.53, 0.41), (0.24, 0.17, 0.11), (0.28, 0.21, 0.14), (0.54, 0.47, 0.37), 0.68),
        (2, 2): _make_upper("wall_stone", (0.47, 0.45, 0.42), (0.22, 0.16, 0.10), (0.28, 0.20, 0.13), (0.30, 0.22, 0.14), 0.72, half_timber_rgb=(0.27, 0.19, 0.12)),
        (3, 2): _make_upper("wall_stucco", (0.82, 0.69, 0.44), (0.18, 0.31, 0.24), (0.86, 0.84, 0.80), (0.66, 0.58, 0.46), 0.45),
        (0, 3): _make_upper("wall_stucco", (0.76, 0.73, 0.68), (0.24, 0.26, 0.28), (0.86, 0.85, 0.81), (0.64, 0.61, 0.56), 0.42, galeria=True),
        (1, 3): _make_upper("wall_stucco", (0.74, 0.57, 0.44), (0.22, 0.25, 0.27), (0.66, 0.62, 0.56), (0.64, 0.58, 0.50), 0.46, cols=(0.18, 0.50, 0.82)),
        (2, 3): _make_upper("wall_stucco", (0.76, 0.71, 0.62), (0.25, 0.20, 0.14), (0.48, 0.42, 0.35), (0.56, 0.50, 0.42), 0.45, quoins=True),
        (3, 3): cat.tile_industrial(),
    }


def build_galicia_tiles():
    return {
        (0, 0): _make_roof_clay((0.55, 0.29, 0.18), 0.70),
        (1, 0): _make_roof_clay((0.46, 0.33, 0.22), 0.64, shift_x=0.35),
        (2, 0): _make_roof_slate((0.28, 0.30, 0.33), 0.72, 1.4),
        (3, 0): _make_roof_slate((0.18, 0.20, 0.24), 0.82, 1.8),
        (0, 1): _make_gf("wall_stone", (0.58, 0.56, 0.52), (0.18, 0.28, 0.38), (0.54, 0.52, 0.48), (0.18, 0.28, 0.38), sat_keep=0.65),
        (1, 1): _make_gf("wall_stone", (0.54, 0.51, 0.44), (0.22, 0.17, 0.12), (0.50, 0.47, 0.40), (0.24, 0.19, 0.14), sat_keep=0.70, two_windows=False),
        (2, 1): _make_gf("wall_stone", (0.56, 0.54, 0.50), (0.20, 0.19, 0.18), (0.52, 0.50, 0.46), (0.26, 0.26, 0.26), sat_keep=0.65),
        (3, 1): _make_gf("wall_stone", (0.42, 0.41, 0.38), (0.20, 0.15, 0.10), (0.46, 0.44, 0.40), (0.22, 0.17, 0.12), sat_keep=0.74, two_windows=False),
        (0, 2): _make_upper("wall_stucco", (0.85, 0.84, 0.80), (0.18, 0.29, 0.38), (0.90, 0.90, 0.87), (0.54, 0.52, 0.48), 0.38, galeria=True),
        (1, 2): _make_upper("wall_stone", (0.55, 0.52, 0.46), (0.22, 0.18, 0.14), (0.34, 0.30, 0.24), (0.50, 0.47, 0.41), 0.70),
        (2, 2): _make_upper("wall_stone", (0.44, 0.43, 0.40), (0.22, 0.17, 0.12), (0.28, 0.22, 0.16), (0.48, 0.46, 0.42), 0.75),
        (3, 2): _make_upper("wall_stucco", (0.82, 0.80, 0.76), (0.17, 0.30, 0.25), (0.84, 0.83, 0.79), (0.52, 0.50, 0.46), 0.40, quoins=True),
        (0, 3): _make_upper("wall_stone", (0.60, 0.58, 0.54), (0.22, 0.24, 0.26), (0.90, 0.90, 0.87), (0.56, 0.54, 0.50), 0.52, galeria=True),
        (1, 3): _make_upper("wall_stucco", (0.74, 0.71, 0.65), (0.24, 0.25, 0.26), (0.82, 0.80, 0.76), (0.58, 0.56, 0.52), 0.44, cols=(0.18, 0.50, 0.82)),
        (2, 3): _make_upper("wall_stucco", (0.76, 0.74, 0.69), (0.22, 0.26, 0.22), (0.48, 0.45, 0.40), (0.54, 0.51, 0.46), 0.45, quoins=True),
        (3, 3): cat.tile_industrial(),
    }


def build_castilla_leon_tiles():
    return {
        (0, 0): _make_roof_clay((0.59, 0.34, 0.20), 0.70),
        (1, 0): _make_roof_clay((0.55, 0.40, 0.27), 0.62, shift_x=0.25),
        (2, 0): _make_roof_clay((0.52, 0.36, 0.24), 0.58, shift_x=0.50),
        (3, 0): _make_roof_slate((0.24, 0.25, 0.27), 0.76, 1.6),
        (0, 1): _make_gf("wall_stone", (0.64, 0.56, 0.44), (0.24, 0.17, 0.11), (0.60, 0.52, 0.40), (0.26, 0.19, 0.13), sat_keep=0.60),
        (1, 1): _make_gf("wall_stone", (0.66, 0.54, 0.36), (0.24, 0.17, 0.11), (0.62, 0.50, 0.33), (0.25, 0.18, 0.12), sat_keep=0.65, two_windows=False),
        (2, 1): _make_gf("wall_stone", (0.66, 0.61, 0.53), (0.20, 0.16, 0.12), (0.62, 0.57, 0.49), (0.26, 0.22, 0.18), sat_keep=0.55),
        (3, 1): _make_gf("wall_stone", (0.49, 0.47, 0.43), (0.22, 0.16, 0.11), (0.45, 0.42, 0.38), (0.22, 0.16, 0.10), sat_keep=0.72, two_windows=False),
        (0, 2): _make_upper("wall_stucco", (0.72, 0.61, 0.46), (0.26, 0.19, 0.13), (0.58, 0.50, 0.39), (0.60, 0.52, 0.41), 0.48),
        (1, 2): _make_upper("wall_stone", (0.68, 0.56, 0.38), (0.24, 0.18, 0.12), (0.40, 0.31, 0.21), (0.64, 0.52, 0.35), 0.64),
        (2, 2): _make_upper("wall_stone", (0.52, 0.49, 0.44), (0.22, 0.16, 0.11), (0.28, 0.20, 0.13), (0.30, 0.21, 0.14), 0.70, half_timber_rgb=(0.28, 0.20, 0.13)),
        (3, 2): _make_upper("wall_stucco", (0.68, 0.56, 0.43), (0.28, 0.21, 0.14), (0.46, 0.37, 0.27), (0.56, 0.46, 0.35), 0.50),
        (0, 3): _make_upper("wall_stucco", (0.76, 0.69, 0.58), (0.28, 0.24, 0.20), (0.60, 0.55, 0.48), (0.66, 0.60, 0.51), 0.45, cols=(0.18, 0.50, 0.82)),
        (1, 3): _make_upper("wall_stucco", (0.66, 0.46, 0.34), (0.26, 0.22, 0.18), (0.64, 0.58, 0.50), (0.62, 0.55, 0.47), 0.48, cols=(0.18, 0.50, 0.82)),
        (2, 3): _make_upper("wall_stucco", (0.66, 0.55, 0.41), (0.28, 0.20, 0.13), (0.46, 0.38, 0.28), (0.58, 0.48, 0.36), 0.48, quoins=True),
        (3, 3): cat.tile_industrial(),
    }


def build_aragon_south_tiles():
    return {
        (0, 0): _make_roof_clay((0.60, 0.32, 0.20), 0.72),
        (1, 0): _make_roof_clay((0.55, 0.37, 0.25), 0.64, shift_x=0.22),
        (2, 0): _make_roof_clay((0.52, 0.35, 0.24), 0.60, shift_x=0.45),
        (3, 0): _make_roof_slate((0.28, 0.27, 0.28), 0.72, 1.5),
        (0, 1): _make_gf("wall_stucco", (0.76, 0.58, 0.48), (0.24, 0.16, 0.10), (0.56, 0.44, 0.34), (0.24, 0.17, 0.11), (0.52, 0.44, 0.36)),
        (1, 1): _make_gf("wall_stone", (0.58, 0.49, 0.38), (0.23, 0.16, 0.10), (0.54, 0.45, 0.35), (0.24, 0.17, 0.11), sat_keep=0.66, two_windows=False),
        (2, 1): _make_gf("wall_stone", (0.64, 0.53, 0.40), (0.22, 0.16, 0.11), (0.58, 0.48, 0.36), (0.26, 0.20, 0.14), sat_keep=0.58),
        (3, 1): _make_gf("wall_stone", (0.54, 0.42, 0.34), (0.22, 0.15, 0.10), (0.28, 0.20, 0.13), (0.24, 0.17, 0.11), sat_keep=0.68, two_windows=False),
        (0, 2): _make_upper("wall_stucco", (0.76, 0.56, 0.46), (0.24, 0.17, 0.11), (0.34, 0.24, 0.17), (0.56, 0.44, 0.34), 0.48),
        (1, 2): _make_upper("wall_stone", (0.60, 0.51, 0.39), (0.24, 0.17, 0.11), (0.34, 0.26, 0.18), (0.54, 0.46, 0.35), 0.66),
        (2, 2): _make_upper("wall_stucco", (0.74, 0.53, 0.44), (0.22, 0.15, 0.10), (0.26, 0.18, 0.12), (0.28, 0.19, 0.13), 0.50, half_timber_rgb=(0.27, 0.19, 0.13)),
        (3, 2): _make_upper("wall_stucco", (0.75, 0.63, 0.47), (0.26, 0.19, 0.13), (0.48, 0.39, 0.29), (0.58, 0.49, 0.38), 0.46),
        (0, 3): _make_upper("wall_stucco", (0.74, 0.61, 0.46), (0.26, 0.20, 0.14), (0.56, 0.46, 0.36), (0.60, 0.50, 0.40), 0.46, cols=(0.18, 0.50, 0.82)),
        (1, 3): _make_upper("wall_stucco", (0.67, 0.46, 0.33), (0.24, 0.19, 0.15), (0.54, 0.44, 0.34), (0.58, 0.48, 0.38), 0.48, cols=(0.18, 0.50, 0.82)),
        (2, 3): _make_upper("wall_stucco", (0.72, 0.60, 0.45), (0.25, 0.18, 0.12), (0.46, 0.38, 0.28), (0.58, 0.49, 0.38), 0.46, quoins=True),
        (3, 3): cat.tile_industrial(),
    }


REGIONS = {
    "es_navarra_euskadi": build_basque_navarra_tiles,
    "es_picos_europa": build_picos_europa_tiles,
    "es_galicia": build_galicia_tiles,
    "es_castilla_y_leon": build_castilla_leon_tiles,
    "es_aragon_south": build_aragon_south_tiles,
}


def bake_region(region_id: str, out_dir: Path) -> None:
    tiles = REGIONS[region_id]()
    full_alb = np.zeros((T * 4, T * 4, 3), dtype=np.float32)
    full_nrm = np.zeros((T * 4, T * 4, 3), dtype=np.float32)
    full_orm = np.zeros((T * 4, T * 4, 3), dtype=np.float32)
    for (col, row), (alb, nrm, orm) in tiles.items():
        y0, y1 = row * T, (row + 1) * T
        x0, x1 = col * T, (col + 1) * T
        full_alb[y0:y1, x0:x1] = alb
        full_nrm[y0:y1, x0:x1] = nrm
        full_orm[y0:y1, x0:x1] = orm

    out_dir.mkdir(parents=True, exist_ok=True)
    Image.fromarray(np.rint(np.clip(full_alb, 0, 1) * 255).astype(np.uint8)).save(
        out_dir / f"{region_id}_atlas_albedo.jpg", quality=92, optimize=True
    )
    Image.fromarray(np.rint(np.clip(full_nrm, 0, 1) * 255).astype(np.uint8)).save(
        out_dir / f"{region_id}_atlas_normal.jpg", quality=92, optimize=True
    )
    Image.fromarray(np.rint(np.clip(full_orm, 0, 1) * 255).astype(np.uint8)).save(
        out_dir / f"{region_id}_atlas_orm.png", optimize=True
    )
    print(f"[ATLAS] Baked 2048x2048 CC0 PBR atlas -> {out_dir / region_id}_atlas_*")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--region", choices=sorted(REGIONS.keys()), help="Single region ID to bake")
    ap.add_argument("--all", action="store_true", help="Bake all 5 Northern Spain regional atlases")
    ap.add_argument("--output-dir", type=Path, default=PACKS)
    args = ap.parse_args()
    if not args.all and not args.region:
        ap.error("Specify --region <id> or --all")
    targets = sorted(REGIONS.keys()) if args.all else [args.region]
    for rid in targets:
        bake_region(rid, args.output_dir)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
