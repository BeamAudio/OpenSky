#!/usr/bin/env python3
"""Offline baker for HQ seamless 4x2 (8-species) botanical foliage cluster albedo+alpha & normal atlas.

Generates:
  - game/assets/pbr/foliage_cluster_albedo.png     (2048x1024 RGBA, F1 Balanced baseline)
  - game/assets/pbr/foliage_cluster_normal.png     (2048x1024 RGB tangent-space normals)
  - game/assets/pbr/foliage_cluster_hq_albedo.png  (4096x2048 RGBA, F2/F3 dGPU 1024px-per-species)
  - game/assets/pbr/foliage_cluster_hq_normal.png  (4096x2048 RGB tangent-space normals)

Quadrants (each 1024x1024 HQ / 512x512 std, seamlessly tileable):
  (0,0) Holm / Cork Oak         - dark olive-grey Mediterranean evergreen leaves
  (1,0) Scots / Mountain Pine   - deep blue-green radiating needle fascicles & reddish twigs
  (2,0) Silver Fir              - dark emerald-teal layered flat conifer spray fans
  (3,0) Maritime / Stone Pine   - deep warm-olive dense umbrella needle tufts
  (0,1) Broadleaf / Plane Tree  - structured broad leaves with sunlit tips
  (1,1) Palm Fronds             - feathered radiating palm leaflets along rachis stems
  (2,1) Riparian Willow/Poplar  - slender silvery-green drooping leaf sprays
  (3,1) Maquis / Delta Scrub    - fine tight aromatic olive-sage scrub
"""

from __future__ import annotations

import math
from pathlib import Path
import numpy as np
from PIL import Image
from scipy.ndimage import distance_transform_edt, gaussian_filter

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "game" / "assets" / "pbr"
TILE = 1024


def _load_leaf_micro() -> tuple[np.ndarray, np.ndarray]:
    """Load real CC0 Poly Haven leaf detail as normalized linear luminance modulation + tangent xy."""
    alb_p = OUT_DIR / "leaf_src_albedo.jpg"
    nrm_p = OUT_DIR / "leaf_src_normal.jpg"
    if alb_p.exists():
        alb = np.asarray(Image.open(alb_p).convert("RGB").resize((TILE, TILE), Image.LANCZOS), dtype=np.float32) / 255.0
        lin = np.power(np.clip(alb, 0.0, 1.0), 2.2)
        luma = lin[:, :, 0] * 0.2126 + lin[:, :, 1] * 0.7152 + lin[:, :, 2] * 0.0722
        mean_l = float(np.mean(luma))
        micro_l = np.clip(luma / max(1e-4, mean_l), 0.65, 1.38)
    else:
        micro_l = np.ones((TILE, TILE), dtype=np.float32)
    if nrm_p.exists():
        nrm = np.asarray(Image.open(nrm_p).convert("RGB").resize((TILE, TILE), Image.LANCZOS), dtype=np.float32) / 255.0
        micro_n = nrm[:, :, :2] * 2.0 - 1.0
    else:
        micro_n = np.zeros((TILE, TILE, 2), dtype=np.float32)
    return micro_l.astype(np.float32), micro_n.astype(np.float32)


def _stamp_wrapped(
    buf_rgb: np.ndarray, buf_a: np.ndarray, buf_h: np.ndarray,
    buf_nx: np.ndarray, buf_ny: np.ndarray,
    micro_l: np.ndarray, micro_n: np.ndarray,
    cx: float, cy: float, angle: float,
    rx: float, ry: float, col: np.ndarray,
    depth: float, pointed: float = 0.35, serration: float = 0.0
) -> None:
    """Stamp one shaded botanical leaf with midrib vein, micro-detail, and height-ordered occlusion."""
    rad = int(math.ceil(max(rx, ry))) + 3
    ys = np.arange(-rad, rad + 1, dtype=np.float32)
    xs = np.arange(-rad, rad + 1, dtype=np.float32)
    gx, gy = np.meshgrid(xs, ys)
    ca, sa = math.cos(angle), math.sin(angle)
    lx = (gx * ca + gy * sa) / max(rx, 1.0)
    ly = (-gx * sa + gy * ca) / max(ry, 1.0)

    taper = np.clip(1.0 - pointed * (lx * lx) - 0.18 * np.maximum(0.0, lx), 0.16, 1.16)
    if serration > 0.0:
        taper = taper * (1.0 - serration * (0.5 + 0.5 * np.sin(lx * 22.0)) * (1.0 - lx * lx))
    r2 = lx * lx + (ly / np.maximum(0.12, taper)) ** 2
    mask = r2 <= 1.0
    if not np.any(mask):
        return

    edge_a = np.clip((1.0 - r2) * 5.2, 0.0, 1.0)
    vein = 0.11 * np.exp(-((ly * 5.8) ** 2)) + 0.04 * np.exp(-(((ly - 0.35 * lx) * 9.0) ** 2))
    dome = np.sqrt(np.clip(1.0 - r2, 0.0, 1.0))
    h_val = depth + 0.14 * dome + vein

    ix = (int(round(cx)) + np.arange(-rad, rad + 1)) % TILE
    iy = (int(round(cy)) + np.arange(-rad, rad + 1)) % TILE
    sub_h = buf_h[np.ix_(iy, ix)]
    sub_a = buf_a[np.ix_(iy, ix)]

    front = mask & (h_val >= sub_h - 0.025)
    if not np.any(front):
        return

    m_l = micro_l[np.ix_(iy, ix)]
    m_n = micro_n[np.ix_(iy, ix)]

    lnx = -0.36 * lx + 0.14 * np.sign(lx) * (1.0 - dome) + m_n[:, :, 0] * 0.28
    lny = -0.58 * ly / np.maximum(0.18, taper) + (0.30 * np.sign(ly) * np.exp(-((ly * 6.0) ** 2))) + m_n[:, :, 1] * 0.28
    tnx = lnx * ca - lny * sa
    tny = lnx * sa + lny * ca

    shade = (0.82 + 0.26 * dome + 0.11 * lx + 0.10 * vein) * (0.76 + 0.24 * m_l)
    shade = shade.astype(np.float32)

    src_a = np.where(front, edge_a, 0.0)
    w = src_a / np.maximum(src_a + sub_a * (1.0 - src_a), 1e-4)
    out_a = np.clip(src_a + sub_a * (1.0 - src_a), 0.0, 1.0)

    sub_rgb = buf_rgb[np.ix_(iy, ix)]
    leaf_rgb = np.clip(col[None, None, :] * shade[:, :, None], 0.0, 1.0)
    sub_rgb = sub_rgb * (1.0 - w[:, :, None]) + leaf_rgb * w[:, :, None]

    sub_nx = buf_nx[np.ix_(iy, ix)]
    sub_ny = buf_ny[np.ix_(iy, ix)]
    sub_nx = sub_nx * (1.0 - w) + tnx * w
    sub_ny = sub_ny * (1.0 - w) + tny * w
    sub_h = np.where(front & (edge_a > 0.35), np.maximum(sub_h, h_val), sub_h)

    buf_rgb[np.ix_(iy, ix)] = sub_rgb
    buf_a[np.ix_(iy, ix)] = out_a
    buf_h[np.ix_(iy, ix)] = sub_h
    buf_nx[np.ix_(iy, ix)] = sub_nx
    buf_ny[np.ix_(iy, ix)] = sub_ny


def _draw_twig(
    buf_rgb: np.ndarray, buf_a: np.ndarray, buf_h: np.ndarray,
    buf_nx: np.ndarray, buf_ny: np.ndarray,
    micro_l: np.ndarray, micro_n: np.ndarray,
    x0: float, y0: float, angle: float, length: float, width: float,
    col: np.ndarray, depth: float
) -> None:
    steps = max(10, int(length * 0.95))
    for s in range(steps):
        t = s / float(steps - 1)
        px = x0 + math.cos(angle) * length * t
        py = y0 + math.sin(angle) * length * t
        w_here = width * (1.0 - 0.58 * t)
        _stamp_wrapped(
            buf_rgb, buf_a, buf_h, buf_nx, buf_ny, micro_l, micro_n,
            px, py, angle, max(3.0, w_here * 1.6), max(1.6, w_here),
            col, depth, pointed=0.1
        )


def _dilate_rgb_into_transparent(rgb: np.ndarray, alpha: np.ndarray, thresh: float = 0.20) -> np.ndarray:
    """Fill transparent pixels with nearest opaque leaf color to prevent dark mip fringes."""
    solid = alpha > thresh
    if np.all(solid) or not np.any(solid):
        return rgb
    _, idx = distance_transform_edt(~solid, return_indices=True)
    filled = rgb[idx[0], idx[1]]
    return np.where(solid[:, :, None], rgb, filled)


def _bake_species(kind: int, seed: int, micro_l: np.ndarray, micro_n: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    rng = np.random.default_rng(seed)
    rgb = np.zeros((TILE, TILE, 3), dtype=np.float32)
    alpha = np.zeros((TILE, TILE), dtype=np.float32)
    height = np.zeros((TILE, TILE), dtype=np.float32)
    nx = np.zeros((TILE, TILE), dtype=np.float32)
    ny = np.zeros((TILE, TILE), dtype=np.float32)

    S = TILE / 512.0
    serration = 0.0
    if kind == 0:  # Holm Oak (Encina): dense dark olive-grey Mediterranean leaves
        twig_col = np.array([0.085, 0.068, 0.050], dtype=np.float32)
        base_cols = [
            np.array([0.052, 0.086, 0.036], dtype=np.float32),
            np.array([0.072, 0.112, 0.048], dtype=np.float32),
            np.array([0.036, 0.062, 0.028], dtype=np.float32),
            np.array([0.094, 0.132, 0.058], dtype=np.float32),
        ]
        grid_n = 11
        leaves_per_cluster = 20
        rx_range = (9.2 * S, 15.5 * S)
        ry_range = (4.5 * S, 7.6 * S)
        spread = 32.0 * S
        pointed = 0.30
        serration = 0.14
    elif kind == 1:  # Scots Pine (Pino silvestre): dark blue-green needle tufts & reddish twigs
        twig_col = np.array([0.14, 0.078, 0.045], dtype=np.float32)
        base_cols = [
            np.array([0.034, 0.076, 0.042], dtype=np.float32),
            np.array([0.052, 0.102, 0.054], dtype=np.float32),
            np.array([0.024, 0.054, 0.032], dtype=np.float32),
            np.array([0.072, 0.122, 0.064], dtype=np.float32),
        ]
        grid_n = 10
        leaves_per_cluster = 22
        rx_range = (11.5 * S, 19.5 * S)
        ry_range = (1.45 * S, 2.4 * S)
        spread = 29.0 * S
        pointed = 0.62
    elif kind == 2:  # Valley Poplar / Street Plane: natural muted mid-olive riverine leaves
        twig_col = np.array([0.10, 0.085, 0.06], dtype=np.float32)
        base_cols = [
            np.array([0.075, 0.124, 0.044], dtype=np.float32),
            np.array([0.102, 0.156, 0.056], dtype=np.float32),
            np.array([0.054, 0.094, 0.034], dtype=np.float32),
            np.array([0.124, 0.175, 0.068], dtype=np.float32),
        ]
        grid_n = 9
        leaves_per_cluster = 20
        rx_range = (11.5 * S, 18.8 * S)
        ry_range = (7.2 * S, 12.2 * S)
        spread = 35.0 * S
        pointed = 0.44
        serration = 0.18
    elif kind == 4:  # Silver Fir: dark emerald-teal layered conifer spray fans
        twig_col = np.array([0.11, 0.08, 0.05], dtype=np.float32)
        base_cols = [
            np.array([0.030, 0.074, 0.048], dtype=np.float32),
            np.array([0.046, 0.100, 0.064], dtype=np.float32),
            np.array([0.022, 0.054, 0.036], dtype=np.float32),
            np.array([0.066, 0.124, 0.078], dtype=np.float32),
        ]
        grid_n = 10
        leaves_per_cluster = 22
        rx_range = (10.5 * S, 16.5 * S)
        ry_range = (1.5 * S, 2.5 * S)
        spread = 27.0 * S
        pointed = 0.62
    elif kind == 5:  # Mediterranean Stone / Maritime Pine: dense warm-olive umbrella needle tufts
        twig_col = np.array([0.16, 0.088, 0.05], dtype=np.float32)
        base_cols = [
            np.array([0.058, 0.110, 0.046], dtype=np.float32),
            np.array([0.082, 0.142, 0.060], dtype=np.float32),
            np.array([0.040, 0.082, 0.034], dtype=np.float32),
            np.array([0.104, 0.164, 0.070], dtype=np.float32),
        ]
        grid_n = 10
        leaves_per_cluster = 22
        rx_range = (12.5 * S, 20.5 * S)
        ry_range = (1.35 * S, 2.2 * S)
        spread = 30.0 * S
        pointed = 0.64
    elif kind == 6:  # Palm Fronds: feathered radiating palm leaflets
        twig_col = np.array([0.16, 0.14, 0.07], dtype=np.float32)
        base_cols = [
            np.array([0.085, 0.168, 0.060], dtype=np.float32),
            np.array([0.115, 0.200, 0.076], dtype=np.float32),
            np.array([0.068, 0.135, 0.048], dtype=np.float32),
            np.array([0.146, 0.224, 0.088], dtype=np.float32),
        ]
        grid_n = 7
        leaves_per_cluster = 26
        rx_range = (24.0 * S, 38.0 * S)
        ry_range = (2.0 * S, 3.1 * S)
        spread = 42.0 * S
        pointed = 0.74
    elif kind == 7:  # Riparian Willow / Poplar: slender silvery-green drooping sprays
        twig_col = np.array([0.13, 0.11, 0.07], dtype=np.float32)
        base_cols = [
            np.array([0.095, 0.168, 0.078], dtype=np.float32),
            np.array([0.128, 0.204, 0.098], dtype=np.float32),
            np.array([0.074, 0.134, 0.062], dtype=np.float32),
            np.array([0.158, 0.226, 0.114], dtype=np.float32),
        ]
        grid_n = 9
        leaves_per_cluster = 20
        rx_range = (13.0 * S, 21.0 * S)
        ry_range = (2.5 * S, 4.0 * S)
        spread = 34.0 * S
        pointed = 0.68
    else:  # Maquis Shrub (Matorral): dusty Mediterranean sage/olive scrub sprigs
        twig_col = np.array([0.12, 0.095, 0.068], dtype=np.float32)
        base_cols = [
            np.array([0.095, 0.132, 0.064], dtype=np.float32),
            np.array([0.128, 0.162, 0.080], dtype=np.float32),
            np.array([0.072, 0.100, 0.050], dtype=np.float32),
            np.array([0.152, 0.175, 0.090], dtype=np.float32),
        ]
        grid_n = 11
        leaves_per_cluster = 18
        rx_range = (6.8 * S, 11.4 * S)
        ry_range = (2.7 * S, 4.6 * S)
        spread = 26.0 * S
        pointed = 0.36

    centers = []
    cell = TILE / float(grid_n)
    for gy in range(grid_n):
        for gx in range(grid_n):
            centers.append((
                (gx + float(rng.uniform(0.10, 0.90))) * cell,
                (gy + float(rng.uniform(0.10, 0.90))) * cell,
            ))
    rng.shuffle(centers)
    n_clusters = len(centers)

    for ci, (cx, cy) in enumerate(centers):
        layer_t = ci / float(max(1, n_clusters - 1))
        base_ang = float(rng.uniform(0.0, math.tau))
        depth_c = 0.14 + 0.78 * layer_t

        if rng.random() < 0.78:
            _draw_twig(
                rgb, alpha, height, nx, ny, micro_l, micro_n,
                cx, cy, base_ang,
                float(rng.uniform(18.0 * S, 44.0 * S)), float(rng.uniform(1.8 * S, 3.0 * S)),
                twig_col * (0.68 + 0.42 * layer_t), depth_c - 0.04
            )

        for li in range(leaves_per_cluster):
            ang = base_ang + (li / float(leaves_per_cluster)) * math.tau + float(rng.normal(0.0, 0.26))
            dist = float(rng.uniform(2.0 * S, spread)) * (0.55 + 0.45 * rng.random())
            lx = cx + math.cos(ang) * dist
            ly = cy + math.sin(ang) * dist
            rx = float(rng.uniform(*rx_range))
            ry = float(rng.uniform(*ry_range))
            col = base_cols[int(rng.integers(0, len(base_cols)))].copy()
            # Natural depth AO: inner rosettes shaded deeper, outer tips crisp & sunlit
            col *= (0.56 + 0.58 * layer_t) * float(rng.uniform(0.86, 1.14))
            if kind in (1, 4, 5):
                for fan in (-0.34, 0.0, 0.34):
                    _stamp_wrapped(
                        rgb, alpha, height, nx, ny, micro_l, micro_n,
                        lx + math.cos(ang + fan) * rx * 0.45,
                        ly + math.sin(ang + fan) * rx * 0.45,
                        ang + fan, rx, ry, col, depth_c + float(rng.uniform(-0.04, 0.05)), pointed
                    )
            elif kind == 6:
                p_ang = base_ang + (0.45 if (li % 2 == 0) else -0.45)
                _stamp_wrapped(
                    rgb, alpha, height, nx, ny, micro_l, micro_n,
                    lx, ly, p_ang, rx, ry, col, depth_c + float(rng.uniform(-0.03, 0.05)), pointed
                )
            else:
                _stamp_wrapped(
                    rgb, alpha, height, nx, ny, micro_l, micro_n,
                    lx, ly, ang, rx, ry, col, depth_c + float(rng.uniform(-0.04, 0.06)), pointed, serration
                )

    h_smooth = gaussian_filter(height, sigma=2.2 * S, mode="wrap")
    gx = (np.roll(h_smooth, -1, axis=1) - np.roll(h_smooth, 1, axis=1)) * (2.3 / S)
    gy = (np.roll(h_smooth, -1, axis=0) - np.roll(h_smooth, 1, axis=0)) * (2.3 / S)
    nx_tot = np.clip(nx * 0.72 - gx, -0.92, 0.92)
    ny_tot = np.clip(ny * 0.72 - gy, -0.92, 0.92)
    nz_tot = np.sqrt(np.clip(1.0 - nx_tot * nx_tot - ny_tot * ny_tot, 0.08, 1.0))

    rgb_dilated = _dilate_rgb_into_transparent(rgb, alpha)
    rgba_u8 = np.zeros((TILE, TILE, 4), dtype=np.uint8)
    rgba_u8[:, :, :3] = np.clip(np.power(np.clip(rgb_dilated, 0.0, 1.0), 1.0 / 2.2) * 255.0, 0, 255).astype(np.uint8)
    rgba_u8[:, :, 3] = np.clip(alpha * 255.0, 0, 255).astype(np.uint8)

    nrm_u8 = np.zeros((TILE, TILE, 3), dtype=np.uint8)
    nrm_u8[:, :, 0] = np.clip((nx_tot * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    nrm_u8[:, :, 1] = np.clip((ny_tot * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    nrm_u8[:, :, 2] = np.clip((nz_tot * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)

    cov = float(np.mean(alpha > 0.45)) * 100.0
    print(f"[FOLIAGE] Species {kind}: opaque coverage={cov:.1f}% ({TILE}x{TILE})")
    return rgba_u8, nrm_u8


def _downsample_tile_512(alb_hq: np.ndarray, nrm_hq: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Coverage-preserving 1024 -> 512 downsample with re-dilated RGB so mip fringes stay clean."""
    a_im = Image.fromarray(alb_hq, mode="RGBA").resize((512, 512), Image.LANCZOS)
    n_im = Image.fromarray(nrm_hq, mode="RGB").resize((512, 512), Image.LANCZOS)
    a_arr = np.asarray(a_im, dtype=np.uint8).copy()
    rgb_f = np.power(a_arr[:, :, :3].astype(np.float32) / 255.0, 2.2)
    alp_f = a_arr[:, :, 3].astype(np.float32) / 255.0
    rgb_dil = _dilate_rgb_into_transparent(rgb_f, alp_f, thresh=0.25)
    a_arr[:, :, :3] = np.clip(np.power(np.clip(rgb_dil, 0.0, 1.0), 1.0 / 2.2) * 255.0, 0, 255).astype(np.uint8)
    return a_arr, np.asarray(n_im, dtype=np.uint8)


def main() -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    micro_l, micro_n = _load_leaf_micro()

    hq_alb = np.zeros((TILE * 2, TILE * 4, 4), dtype=np.uint8)
    hq_nrm = np.zeros((TILE * 2, TILE * 4, 3), dtype=np.uint8)
    std_alb = np.zeros((512 * 2, 512 * 4, 4), dtype=np.uint8)
    std_nrm = np.zeros((512 * 2, 512 * 4, 3), dtype=np.uint8)

    coords = [
        (0, (0, 0)),  # Holm / Cork Oak
        (1, (1, 0)),  # Scots / Mountain Pine
        (4, (2, 0)),  # Silver Fir
        (5, (3, 0)),  # Mediterranean Stone / Maritime Pine
        (2, (0, 1)),  # Broadleaf / Plane Tree / Beech
        (6, (1, 1)),  # Palm Fronds
        (7, (2, 1)),  # Riparian Willow / Poplar
        (3, (3, 1)),  # Maquis / Delta Scrub
    ]
    for kind, (qx, qy) in coords:
        alb, nrm = _bake_species(kind, seed=4201 + kind * 97, micro_l=micro_l, micro_n=micro_n)
        hq_alb[qy * TILE:(qy + 1) * TILE, qx * TILE:(qx + 1) * TILE] = alb
        hq_nrm[qy * TILE:(qy + 1) * TILE, qx * TILE:(qx + 1) * TILE] = nrm
        s_alb, s_nrm = _downsample_tile_512(alb, nrm)
        std_alb[qy * 512:(qy + 1) * 512, qx * 512:(qx + 1) * 512] = s_alb
        std_nrm[qy * 512:(qy + 1) * 512, qx * 512:(qx + 1) * 512] = s_nrm

    for suffix, alb_arr, nrm_arr in [
        ("", std_alb, std_nrm),
        ("_hq", hq_alb, hq_nrm),
    ]:
        alb_p = OUT_DIR / f"foliage_cluster{suffix}_albedo.png"
        nrm_p = OUT_DIR / f"foliage_cluster{suffix}_normal.png"
        Image.fromarray(alb_arr, mode="RGBA").save(alb_p, optimize=True)
        Image.fromarray(nrm_arr, mode="RGB").save(nrm_p, optimize=True)
        print(f"[FOLIAGE] Wrote {alb_p} & {nrm_p}")


if __name__ == "__main__":
    main()
