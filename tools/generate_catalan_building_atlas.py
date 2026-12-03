#!/usr/bin/env python3
"""Generate curated 2048x2048 (4x4, 512x512 per tile) Catalan architectural PBR atlases
composited from real CC0 Poly Haven photo-scanned materials in game/assets/pbr/arch/.

Outputs into game/assets/pbr/:
  - catalan_atlas_albedo.jpg  (sRGB)
  - catalan_atlas_normal.jpg  (tangent-space normal map)
  - catalan_atlas_orm.png     (R=AO, G=Roughness, B=Glass mask > 0.55 ONLY on recessed glass)

Tile layout (col, row):
  Row 0 (Roofs):
    (0,0) Costa Brava / Mediterranean variegated teula arab clay barrel tiles (photo-scanned)
    (1,0) Emporda / Delta sun-bleached aged clay barrel tiles (photo-scanned)
    (2,0) Barcelona Eixample Catalan flat terrace (terrat catala: warm ceramic rajola pavers)
    (3,0) Catalan Pyrenees hand-split charcoal-grey slate shingles (pissarra, photo-scanned)
  Row 1 (Ground Floors):
    (0,1) Costa Brava limewash + low stone skirt + coastal arched boat portal
    (1,1) Emporda honey-gold fieldstone + stone arch + heavy oak door
    (2,1) Barcelona Eixample pale sandstone rusticated plinth + classical portals
    (3,1) Catalan Pyrenees alpine grey-brown stone + oak lintel + timber portal
  Row 2 (Vernacular Upper Facades - sparse human-scale openings):
    (0,2) Costa Brava whitewashed limewash + blue/green louvered shutters
    (1,2) Emporda medieval honey-gold stone + 2 small recessed shuttered windows
    (2,2) Catalan Pyrenees weathered grey-taupe alpine stone + oak lintels + timber rail
    (3,2) Ebro Delta / Poblenou crisp cream lime plaster + bottle-green shutters
  Row 3 (Urban, Inland & Industrial Upper Facades):
    (0,3) Barcelona Eixample sunlit cream limestone + wrought-iron balconies + shutters
    (1,3) Barcelona Eixample warm apricot/ochre stucco + wrought-iron balconies + shutters
    (2,3) Catalan inland warm plaster & stone quoins + modest shuttered windows
    (3,3) Modern Catalan light-grey industrial cladding (reserved strictly for arch == 4)
"""

from __future__ import annotations

from functools import lru_cache
from pathlib import Path
import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
PBR = ROOT / "game" / "assets" / "pbr"
ARCH = PBR / "arch"
T = 512


@lru_cache(maxsize=8)
def load_arch(name: str, scale: tuple[int, int] = (T, T)) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Load CC0 photo-scanned (albedo, normal_xyz[-1..1], rough[0..1]) resized cleanly."""
    alb = Image.open(ARCH / f"{name}_albedo.jpg").convert("RGB").resize(scale, Image.Resampling.LANCZOS)
    nrm = Image.open(ARCH / f"{name}_normal.jpg").convert("RGB").resize(scale, Image.Resampling.LANCZOS)
    rgh = Image.open(ARCH / f"{name}_rough.jpg").convert("L").resize(scale, Image.Resampling.LANCZOS)
    alb_f = np.asarray(alb, dtype=np.float32) / 255.0
    nrm_f = (np.asarray(nrm, dtype=np.float32) / 255.0) * 2.0 - 1.0
    rgh_f = np.asarray(rgh, dtype=np.float32) / 255.0
    return alb_f, nrm_f, rgh_f


def tile_sample(name: str, repeat_x: float = 1.0, repeat_y: float = 1.0,
                shift_x: float = 0.0, shift_y: float = 0.0) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    alb, nrm, rgh = load_arch(name)
    yy, xx = np.mgrid[0:T, 0:T].astype(np.float32) / T
    ux = np.mod((xx * repeat_x + shift_x) * T, T).astype(np.int32)
    vy = np.mod((yy * repeat_y + shift_y) * T, T).astype(np.int32)
    return alb[vy, ux].copy(), nrm[vy, ux].copy(), rgh[vy, ux].copy()


def height_to_normal(h: np.ndarray, strength: float) -> np.ndarray:
    gx = (np.roll(h, -1, axis=1) - np.roll(h, 1, axis=1)) * (0.5 * strength)
    gy = (np.roll(h, -1, axis=0) - np.roll(h, 1, axis=0)) * (0.5 * strength)
    nz = np.ones_like(h, dtype=np.float32)
    inv = 1.0 / np.sqrt(gx * gx + gy * gy + nz * nz)
    return np.stack([-gx * inv, -gy * inv, nz * inv], axis=-1)


def blend_normals(base_nrm: np.ndarray, det_h: np.ndarray, det_mask: np.ndarray, strength: float = 9.0) -> np.ndarray:
    det_n = height_to_normal(det_h, strength)
    out = base_nrm.copy()
    m = det_mask > 0.01
    if np.any(m):
        w = det_mask[m, None]
        # Replace normal inside openings/frames, blend softly on edges
        out[m] = out[m] * (1.0 - w) + det_n[m] * w
    inv = 1.0 / np.maximum(1e-5, np.linalg.norm(out, axis=-1, keepdims=True))
    return np.clip((out * inv) * 0.5 + 0.5, 0.0, 1.0)


def _grid_xy() -> tuple[np.ndarray, np.ndarray]:
    yy, xx = np.mgrid[0:T, 0:T].astype(np.float32) / T
    return xx, yy


def _paint_rect(alb, h, det_m, ao, rough, glass, xx, yy, x0, y0, x1, y1,
                col, h_val, r_val, ao_val=0.9, g_val=0.0):
    m = (xx >= x0) & (xx <= x1) & (yy >= y0) & (yy <= y1)
    if not np.any(m):
        return
    alb[m] = col
    h[m] = h_val
    det_m[m] = 1.0
    rough[m] = r_val
    ao[m] = ao_val
    glass[m] = g_val


def _add_shuttered_window(
    alb, h, det_m, ao, rough, glass, xx, yy,
    cx: float, cy: float, w: float, ht: float,
    shutter_col: np.ndarray, frame_col: np.ndarray,
    lintel_col: np.ndarray | None = None, sill_col: np.ndarray | None = None,
    juliet: bool = False,
) -> None:
    x0, x1 = cx - w * 0.5, cx + w * 0.5
    y0, y1 = cy - ht * 0.5, cy + ht * 0.5
    sh = (xx >= x0 - 0.012) & (xx <= x1 + 0.012) & (yy >= y0 - 0.012) & (yy <= y1 + 0.012)
    ao[sh] *= 0.74
    if lintel_col is not None:
        _paint_rect(alb, h, det_m, ao, rough, glass, xx, yy, x0 - 0.018, y0 - 0.024, x1 + 0.018, y0, lintel_col, 0.72, 0.84, 0.88)
    if sill_col is not None:
        _paint_rect(alb, h, det_m, ao, rough, glass, xx, yy, x0 - 0.014, y1, x1 + 0.014, y1 + 0.018, sill_col, 0.74, 0.80, 0.84)
    _paint_rect(alb, h, det_m, ao, rough, glass, xx, yy, x0, y0, x1, y1, frame_col, 0.42, 0.68, 0.68)

    gx0, gx1 = x0 + 0.010, x1 - 0.010
    gy0, gy1 = y0 + 0.012, y1 - 0.012
    gm = (xx >= gx0) & (xx <= gx1) & (yy >= gy0) & (yy <= gy1)
    if np.any(gm):
        grad = np.clip((yy - gy0) / max(1e-4, gy1 - gy0), 0.0, 1.0)
        alb[gm, 0] = 0.09 + 0.07 * (1.0 - grad[gm])
        alb[gm, 1] = 0.12 + 0.08 * (1.0 - grad[gm])
        alb[gm, 2] = 0.16 + 0.10 * (1.0 - grad[gm])
        h[gm] = 0.16
        det_m[gm] = 1.0
        rough[gm] = 0.12
        ao[gm] = 0.48
        glass[gm] = 0.85
        mull = ((np.abs(xx - cx) < 0.004) | (np.abs(yy - cy) < 0.004)) & gm
        alb[mull] = frame_col * 0.92
        h[mull] = 0.34
        rough[mull] = 0.65
        glass[mull] = 0.0

    sw = w * 0.44
    for sx0, sx1 in [(x0 - sw - 0.004, x0 - 0.002), (x1 + 0.002, x1 + sw + 0.004)]:
        sm = (xx >= sx0) & (xx <= sx1) & (yy >= y0 + 0.004) & (yy <= y1 - 0.004)
        if np.any(sm):
            louver = 0.86 + 0.14 * np.sin(yy * 260.0)
            alb[sm] = np.clip(shutter_col[None, :] * louver[sm, None], 0.0, 1.0)
            h[sm] = 0.64 + 0.04 * louver[sm]
            det_m[sm] = 1.0
            rough[sm] = 0.64
            ao[sm] = 0.86
            glass[sm] = 0.0

    if juliet:
        rm = (xx >= x0 - 0.010) & (xx <= x1 + 0.010) & (yy >= y1 - ht * 0.28) & (yy <= y1 + 0.008)
        bars = rm & ((np.sin(xx * 240.0) > 0.55) | (yy < y1 - ht * 0.25) | (yy > y1 - 0.002))
        alb[bars] = np.array([0.10, 0.10, 0.11], dtype=np.float32)
        h[bars] = 0.78
        det_m[bars] = 1.0
        rough[bars] = 0.42
        glass[bars] = 0.0


def _tint_material(alb: np.ndarray, target_rgb: tuple[float, float, float], sat_keep: float = 0.45) -> np.ndarray:
    luma = 0.299 * alb[..., 0] + 0.587 * alb[..., 1] + 0.114 * alb[..., 2]
    mean_l = float(np.mean(luma))
    rel = luma / max(0.08, mean_l)
    tinted = np.stack([rel * target_rgb[0], rel * target_rgb[1], rel * target_rgb[2]], axis=-1)
    # Blend original photo hue variation with calibrated target reflectance
    scaled_orig = alb * (np.array(target_rgb, dtype=np.float32) / np.maximum(0.08, alb.mean(axis=(0, 1))))
    return np.clip(tinted * (1.0 - sat_keep) + scaled_orig * sat_keep, 0.0, 1.0)


def _wall_base(mat_name: str, target_rgb: tuple[float, float, float],
               rep_x: float = 1.25, rep_y: float = 1.25, sat_keep: float = 0.50,
               skirt_rgb: tuple[float, float, float] | None = None):
    alb, nrm, rgh = tile_sample(mat_name, rep_x, rep_y)
    alb = _tint_material(alb, target_rgb, sat_keep=sat_keep)
    ao = np.clip(0.84 + 0.20 * (0.299 * alb[..., 0] + 0.587 * alb[..., 1] + 0.114 * alb[..., 2]), 0.65, 1.0)
    if skirt_rgb is not None:
        _, yy = _grid_xy()
        sk = np.clip((yy - 0.83) / 0.04, 0.0, 1.0)
        s_alb, s_nrm, s_rgh = tile_sample("wall_stone", 1.5, 0.6)
        s_alb = _tint_material(s_alb, skirt_rgb, sat_keep=0.55)
        alb = alb * (1.0 - sk[..., None]) + s_alb * sk[..., None]
        nrm = nrm * (1.0 - sk[..., None]) + s_nrm * sk[..., None]
        rgh = rgh * (1.0 - sk) + s_rgh * sk
    h = np.full((T, T), 0.50, dtype=np.float32)
    det_m = np.zeros((T, T), dtype=np.float32)
    glass = np.zeros((T, T), dtype=np.float32)
    return alb, nrm, rgh, ao, h, det_m, glass


def tile_clay_roof(bleached: bool = False) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    alb, nrm, rgh = tile_sample("roof_terra", 1.5, 1.5, shift_x=0.25 if bleached else 0.0)
    if bleached:
        alb = _tint_material(alb, (0.58, 0.39, 0.26), sat_keep=0.62)
    else:
        alb = _tint_material(alb, (0.60, 0.31, 0.19), sat_keep=0.72)
    luma = 0.299 * alb[..., 0] + 0.587 * alb[..., 1] + 0.114 * alb[..., 2]
    ao = np.clip(0.62 + 0.55 * luma, 0.40, 1.0)
    orm = np.stack([ao, np.clip(rgh, 0.45, 0.94), np.zeros((T, T), np.float32)], axis=-1)
    return alb, np.clip(nrm * 0.5 + 0.5, 0.0, 1.0), orm


def tile_catalan_terrace() -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    xx, yy = _grid_xy()
    alb, nrm, rgh = tile_sample("wall_stucco", 2.0, 2.0)
    alb = _tint_material(alb, (0.54, 0.41, 0.33), sat_keep=0.35)
    seam = (((xx * 10.0) % 1.0 < 0.04) | ((yy * 10.0) % 1.0 < 0.04)).astype(np.float32)
    alb *= (1.0 - seam[..., None] * 0.18)
    ao = np.clip(0.92 - seam * 0.20, 0.55, 1.0)
    h = 0.50 - seam * 0.15
    det_m = seam * 0.6
    glass = np.zeros((T, T), dtype=np.float32)
    # Subtle roof skylight & hatch
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.14, 0.16, 0.34, 0.34, np.array([0.46, 0.43, 0.39]), 0.66, 0.78, 0.86)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.17, 0.19, 0.31, 0.31, np.array([0.24, 0.28, 0.32]), 0.30, 0.25, 0.70, 0.45)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.64, 0.20, 0.84, 0.35, np.array([0.50, 0.46, 0.41]), 0.68, 0.80, 0.86)
    return alb, blend_normals(nrm, h, det_m, 7.0), np.stack([ao, np.clip(rgh, 0.50, 0.95), glass], axis=-1)


def tile_pyrenean_slate() -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    alb, nrm, rgh = tile_sample("roof_slate", 1.5, 1.5)
    # Authentic neutral charcoal-grey Pyrenean slate (zero neon blue!)
    alb = _tint_material(alb, (0.29, 0.30, 0.32), sat_keep=0.75)
    luma = 0.299 * alb[..., 0] + 0.587 * alb[..., 1] + 0.114 * alb[..., 2]
    ao = np.clip(0.65 + 0.60 * luma, 0.42, 1.0)
    orm = np.stack([ao, np.clip(rgh, 0.45, 0.90), np.zeros((T, T), np.float32)], axis=-1)
    return alb, np.clip(nrm * 0.5 + 0.5, 0.0, 1.0), orm


def tile_costa_brava_gf():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stucco", (0.86, 0.83, 0.77), 1.4, 1.4, 0.40, skirt_rgb=(0.54, 0.50, 0.44))
    door = np.array([0.18, 0.33, 0.40], dtype=np.float32)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.16, 0.30, 0.36, 0.96, door, 0.42, 0.64, 0.74)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.14, 0.26, 0.38, 0.31, np.array([0.62, 0.58, 0.52]), 0.68, 0.82, 0.86)
    _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, 0.60, 0.49, 0.10, 0.30, door, np.array([0.82, 0.80, 0.75]))
    _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, 0.84, 0.49, 0.10, 0.30, np.array([0.20, 0.34, 0.24]), np.array([0.82, 0.80, 0.75]))
    return alb, blend_normals(nrm, h, det_m, 9.0), np.stack([ao, rgh, glass], axis=-1)


def tile_emporda_gf():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stone", (0.58, 0.49, 0.36), 1.5, 1.5, 0.68)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.20, 0.26, 0.40, 0.96, np.array([0.24, 0.17, 0.11]), 0.38, 0.74, 0.72)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.18, 0.22, 0.42, 0.28, np.array([0.56, 0.47, 0.35]), 0.70, 0.84, 0.88)
    _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, 0.74, 0.48, 0.09, 0.25, np.array([0.26, 0.19, 0.12]), np.array([0.34, 0.27, 0.19]),
                          lintel_col=np.array([0.55, 0.46, 0.34]), sill_col=np.array([0.55, 0.46, 0.34]))
    return alb, blend_normals(nrm, h, det_m, 10.0), np.stack([ao, rgh, glass], axis=-1)


def tile_eixample_gf():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stone", (0.68, 0.62, 0.53), 1.4, 1.2, 0.48)
    for cx in (0.18, 0.50, 0.82):
        _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, cx - 0.10, 0.18, cx + 0.10, 0.96, np.array([0.16, 0.15, 0.14]), 0.28, 0.55, 0.68)
        if cx != 0.50:
            _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, cx - 0.08, 0.24, cx + 0.08, 0.92, np.array([0.10, 0.13, 0.16]), 0.18, 0.14, 0.48, 0.82)
        else:
            _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, cx - 0.08, 0.24, cx + 0.08, 0.94, np.array([0.26, 0.18, 0.11]), 0.36, 0.68, 0.68)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.0, 0.0, 1.0, 0.08, np.array([0.70, 0.64, 0.55]), 0.72, 0.78, 0.90)
    return alb, blend_normals(nrm, h, det_m, 9.0), np.stack([ao, rgh, glass], axis=-1)


def tile_pyrenees_gf():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stone", (0.45, 0.41, 0.37), 1.6, 1.6, 0.72)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.18, 0.28, 0.40, 0.96, np.array([0.21, 0.15, 0.10]), 0.36, 0.78, 0.68)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.15, 0.22, 0.43, 0.28, np.array([0.26, 0.18, 0.11]), 0.74, 0.80, 0.85)
    _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, 0.74, 0.48, 0.085, 0.23, np.array([0.22, 0.16, 0.10]), np.array([0.20, 0.14, 0.09]),
                          lintel_col=np.array([0.26, 0.18, 0.11]), sill_col=np.array([0.46, 0.43, 0.39]))
    return alb, blend_normals(nrm, h, det_m, 10.5), np.stack([ao, rgh, glass], axis=-1)


def tile_costa_brava_upper():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stucco", (0.87, 0.84, 0.78), 1.4, 1.4, 0.38)
    shutter = np.array([0.19, 0.34, 0.42], dtype=np.float32)
    frame = np.array([0.84, 0.82, 0.77], dtype=np.float32)
    sill = np.array([0.56, 0.42, 0.32], dtype=np.float32)
    for row_y in (0.26, 0.74):
        for cx in (0.24, 0.76):
            _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, cx, row_y, 0.095, 0.25, shutter, frame, sill_col=sill, juliet=True)
    return alb, blend_normals(nrm, h, det_m, 8.5), np.stack([ao, rgh, glass], axis=-1)


def tile_emporda_upper():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stone", (0.62, 0.52, 0.38), 1.6, 1.6, 0.68)
    shutter = np.array([0.26, 0.19, 0.13], dtype=np.float32)
    frame = np.array([0.32, 0.24, 0.17], dtype=np.float32)
    lintel = np.array([0.58, 0.49, 0.36], dtype=np.float32)
    for row_y in (0.27, 0.74):
        for cx in (0.27, 0.73):
            _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, cx, row_y, 0.082, 0.21, shutter, frame, lintel_col=lintel, sill_col=lintel)
    return alb, blend_normals(nrm, h, det_m, 10.5), np.stack([ao, rgh, glass], axis=-1)


def tile_pyrenees_upper():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stone", (0.48, 0.44, 0.39), 1.7, 1.7, 0.72)
    shutter = np.array([0.22, 0.16, 0.10], dtype=np.float32)
    frame = np.array([0.24, 0.17, 0.11], dtype=np.float32)
    oak = np.array([0.27, 0.19, 0.12], dtype=np.float32)
    slate_sill = np.array([0.34, 0.36, 0.38], dtype=np.float32)
    for row_y in (0.27, 0.74):
        for cx in (0.27, 0.73):
            _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, cx, row_y, 0.078, 0.20, shutter, frame, lintel_col=oak, sill_col=slate_sill)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.15, 0.35, 0.39, 0.39, oak, 0.76, 0.76, 0.84)
    return alb, blend_normals(nrm, h, det_m, 11.0), np.stack([ao, rgh, glass], axis=-1)


def tile_delta_upper():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stucco", (0.88, 0.86, 0.80), 1.4, 1.4, 0.38)
    shutter = np.array([0.20, 0.35, 0.24], dtype=np.float32)
    frame = np.array([0.84, 0.82, 0.78], dtype=np.float32)
    sill = np.array([0.58, 0.39, 0.28], dtype=np.float32)
    for row_y in (0.27, 0.74):
        for cx in (0.26, 0.74):
            _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, cx, row_y, 0.092, 0.22, shutter, frame, sill_col=sill)
    return alb, blend_normals(nrm, h, det_m, 8.5), np.stack([ao, rgh, glass], axis=-1)


def tile_eixample_upper(variant: int):
    xx, yy = _grid_xy()
    if variant == 0:
        alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stucco", (0.78, 0.70, 0.58), 1.5, 1.5, 0.45)
        cornice = np.array([0.68, 0.61, 0.51], dtype=np.float32)
        shutter = np.array([0.36, 0.27, 0.19], dtype=np.float32)
    else:
        alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stucco", (0.72, 0.58, 0.46), 1.5, 1.5, 0.45)
        cornice = np.array([0.64, 0.57, 0.48], dtype=np.float32)
        shutter = np.array([0.31, 0.28, 0.24], dtype=np.float32)
    frame = np.array([0.50, 0.46, 0.40], dtype=np.float32)
    for row_y in (0.24, 0.74):
        _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.0, row_y + 0.17, 1.0, row_y + 0.21, cornice, 0.76, 0.78, 0.86)
        for cx in (0.18, 0.50, 0.82):
            _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, cx, row_y, 0.105, 0.30, shutter, frame, lintel_col=cornice, juliet=True)
    return alb, blend_normals(nrm, h, det_m, 9.0), np.stack([ao, rgh, glass], axis=-1)


def tile_inland_upper():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_stucco", (0.73, 0.65, 0.54), 1.5, 1.5, 0.45)
    shutter = np.array([0.28, 0.23, 0.17], dtype=np.float32)
    frame = np.array([0.46, 0.40, 0.32], dtype=np.float32)
    quoin = np.array([0.58, 0.51, 0.42], dtype=np.float32)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.0, 0.0, 0.05, 1.0, quoin, 0.66, 0.84, 0.90)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.95, 0.0, 1.0, 1.0, quoin, 0.66, 0.84, 0.90)
    for row_y in (0.26, 0.74):
        for cx in (0.24, 0.76):
            _add_shuttered_window(alb, h, det_m, ao, rgh, glass, xx, yy, cx, row_y, 0.088, 0.23, shutter, frame, lintel_col=quoin, juliet=True)
    return alb, blend_normals(nrm, h, det_m, 9.0), np.stack([ao, rgh, glass], axis=-1)


def tile_industrial():
    xx, yy = _grid_xy()
    alb, nrm, rgh, ao, h, det_m, glass = _wall_base("wall_metal", (0.58, 0.59, 0.60), 1.0, 1.0, 0.55)
    _paint_rect(alb, h, det_m, ao, rgh, glass, xx, yy, 0.0, 0.14, 1.0, 0.24, np.array([0.22, 0.25, 0.29]), 0.38, 0.28, 0.72, 0.65)
    return alb, blend_normals(nrm, h, det_m, 7.5), np.stack([ao, rgh, glass], axis=-1)


def main() -> None:
    tiles = {
        (0, 0): tile_clay_roof(bleached=False),
        (1, 0): tile_clay_roof(bleached=True),
        (2, 0): tile_catalan_terrace(),
        (3, 0): tile_pyrenean_slate(),
        (0, 1): tile_costa_brava_gf(),
        (1, 1): tile_emporda_gf(),
        (2, 1): tile_eixample_gf(),
        (3, 1): tile_pyrenees_gf(),
        (0, 2): tile_costa_brava_upper(),
        (1, 2): tile_emporda_upper(),
        (2, 2): tile_pyrenees_upper(),
        (3, 2): tile_delta_upper(),
        (0, 3): tile_eixample_upper(0),
        (1, 3): tile_eixample_upper(1),
        (2, 3): tile_inland_upper(),
        (3, 3): tile_industrial(),
    }

    full_alb = np.zeros((T * 4, T * 4, 3), dtype=np.float32)
    full_nrm = np.zeros((T * 4, T * 4, 3), dtype=np.float32)
    full_orm = np.zeros((T * 4, T * 4, 3), dtype=np.float32)
    for (col, row), (alb, nrm, orm) in tiles.items():
        y0, y1 = row * T, (row + 1) * T
        x0, x1 = col * T, (col + 1) * T
        full_alb[y0:y1, x0:x1] = alb
        full_nrm[y0:y1, x0:x1] = nrm
        full_orm[y0:y1, x0:x1] = orm

    PBR.mkdir(parents=True, exist_ok=True)
    Image.fromarray(np.rint(np.clip(full_alb, 0, 1) * 255).astype(np.uint8)).save(
        PBR / "catalan_atlas_albedo.jpg", quality=92, optimize=True
    )
    Image.fromarray(np.rint(np.clip(full_nrm, 0, 1) * 255).astype(np.uint8)).save(
        PBR / "catalan_atlas_normal.jpg", quality=92, optimize=True
    )
    Image.fromarray(np.rint(np.clip(full_orm, 0, 1) * 255).astype(np.uint8)).save(
        PBR / "catalan_atlas_orm.png", optimize=True
    )
    print("Baked 2048x2048 photo-scanned Catalan architectural PBR atlases to", PBR)


if __name__ == "__main__":
    main()
