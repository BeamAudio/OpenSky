#!/usr/bin/env python3
"""Build 6 high-detail 3D multi-branch botanical species .glb models for High/Ultra dGPU tier.

Outputs into game/assets/models/vegetation/:
  - catalan_oak_3d.glb        (Holm / Cork Oak -> quadrant 0,0)
  - catalan_stone_pine_3d.glb (Mediterranean Stone Pine -> quadrant 3,0)
  - catalan_conifer_3d.glb    (Pyrenean Silver Fir / Scots / Mountain Pine -> quadrant 2,0)
  - catalan_plane_3d.glb      (Barcelona Street Plane / Beech -> quadrant 0,1)
  - catalan_palm_3d.glb       (Ebro Delta / Coastal Palm -> quadrant 1,1)
  - catalan_willow_3d.glb     (Riparian Willow / Poplar -> quadrant 2,1)

UV & COLOR_0 convention shared with sim_engine/shaders/trees_3d.*:
  - v >= 1.5: bark texture (tiling trunk/branches)
  - v < 1.5:  foliage_cluster[_hq]_albedo.png / _normal.png (4x2 species quadrants)
  - COLOR_0:  (R = baked botanical AO, G = upper sun exposure, B = bough hue var, A = flutter weight)
"""

from __future__ import annotations

import math
import sys
from pathlib import Path
import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from export_glb_models import GLBBuilder, verify_glb  # noqa: E402

OUT_DIR = ROOT / "game" / "assets" / "models" / "vegetation"


class TreeGeo:
    def __init__(self) -> None:
        self.pos: list[tuple[float, float, float]] = []
        self.nrm: list[tuple[float, float, float]] = []
        self.uv: list[tuple[float, float]] = []
        self.col: list[tuple[float, float, float, float]] = []
        self.idx: list[int] = []


def _add_tapered_limb(
    part: TreeGeo,
    p0: tuple[float, float, float],
    p1: tuple[float, float, float],
    r0: float,
    r1: float,
    sides: int = 7,
    v0: float = 2.0,
    v1: float = 5.5,
    ao0: float = 0.58,
    ao1: float = 0.42,
    flare: float = 1.0,
) -> None:
    d = np.array(p1, dtype=np.float64) - np.array(p0, dtype=np.float64)
    L = float(np.linalg.norm(d))
    if L < 1e-5:
        return
    ax = d / L
    ref = np.array([1.0, 0.0, 0.0]) if abs(ax[1]) > 0.92 else np.array([0.0, 1.0, 0.0])
    u_vec = np.cross(ref, ax)
    u_vec /= np.linalg.norm(u_vec)
    v_vec = np.cross(ax, u_vec)

    base = len(part.pos)
    for pt, r, vv, ao in [(np.array(p0), r0 * flare, v0, ao0), (np.array(p1), r1, v1, ao1)]:
        for s in range(sides):
            ang = s * math.tau / sides
            nrm = u_vec * math.cos(ang) + v_vec * math.sin(ang)
            pos = pt + nrm * r
            part.pos.append((float(pos[0]), float(pos[1]), float(pos[2])))
            part.nrm.append((float(nrm[0]), float(nrm[1]), float(nrm[2])))
            part.uv.append((s / float(sides), vv))
            part.col.append((ao, 0.35, 0.50, 0.0))
    for s in range(sides):
        ns = (s + 1) % sides
        a, b = base + s, base + ns
        c, d_i = base + sides + ns, base + sides + s
        part.idx.extend([a, b, c, a, c, d_i])


def _add_curved_foliage_spray(
    part: TreeGeo,
    center: tuple[float, float, float],
    right: np.ndarray,
    up: np.ndarray,
    w: float,
    h: float,
    q_col: int,
    q_row: int,
    flip_uv: bool = False,
    crown_center: tuple[float, float, float] = (0.0, 0.60, 0.0),
    crown_radius: float = 0.48,
    arch_scale: float = 0.18,
    hue_var: float = 0.50,
    flutter_gain: float = 1.0,
) -> None:
    """3x3 curved arched botanical bough pillow (eliminates flat planar card edges)."""
    u0 = q_col * 0.25 + 0.014
    u1 = (q_col + 1) * 0.25 - 0.014
    v0 = q_row * 0.50 + 0.014
    v1 = (q_row + 1) * 0.50 - 0.014
    if flip_uv:
        u0, u1 = u1, u0

    c = np.array(center, dtype=np.float64)
    cc = np.array(crown_center, dtype=np.float64)
    fwd = np.cross(right, up)
    fl = float(np.linalg.norm(fwd))
    fwd = fwd / fl if fl > 1e-5 else np.array([0.0, 1.0, 0.0])
    if float(np.dot(fwd, c - cc)) < 0.0:
        fwd = -fwd

    hw, hh = w * 0.5, h * 0.5
    arch = min(w, h) * arch_scale
    base = len(part.pos)
    grid_vals = (-1.0, 0.0, 1.0)
    for j, sy in enumerate(grid_vals):
        vt = (sy + 1.0) * 0.5
        vv = v1 * (1.0 - vt) + v0 * vt
        for i, sx in enumerate(grid_vals):
            ut = (sx + 1.0) * 0.5
            uu = u0 * (1.0 - ut) + u1 * ut
            r2 = sx * sx + sy * sy
            bulge = (1.0 - 0.58 * r2) * arch
            p = c + right * (sx * hw) + up * (sy * hh) + fwd * bulge
            out_v = p - cc
            ol = float(np.linalg.norm(out_v))
            out_n = out_v / ol if ol > 1e-5 else np.array([0.0, 1.0, 0.0])
            n = out_n * 0.78 + fwd * (0.14 - 0.08 * r2) + np.array([0.0, 0.26, 0.0])
            n /= max(1e-5, float(np.linalg.norm(n)))

            shell_t = min(1.35, ol / max(0.18, crown_radius))
            ao = max(0.28, min(1.06, 0.28 + 0.72 * (shell_t ** 0.85) + 0.10 * max(0.0, out_n[1])))
            sun_exp = max(0.0, min(1.0, 0.35 + 0.55 * out_n[1] + 0.20 * shell_t))
            flutter = min(1.0, (0.28 + 0.36 * r2) * flutter_gain)

            part.pos.append((float(p[0]), float(p[1]), float(p[2])))
            part.nrm.append((float(n[0]), float(n[1]), float(n[2])))
            part.uv.append((float(uu), float(vv)))
            part.col.append((float(ao), float(sun_exp), float(hue_var), float(flutter)))

    for gy in range(2):
        for gx in range(2):
            v00 = base + gy * 3 + gx
            v10 = v00 + 1
            v01 = v00 + 3
            v11 = v01 + 1
            part.idx.extend([v00, v10, v11, v00, v11, v01])


def _add_crossed_bough(
    part: TreeGeo, cx: float, cy: float, cz: float, size: float,
    yaw: float, pitch: float, q_col: int, q_row: int,
    crown_center: tuple[float, float, float], crown_radius: float, hue_var: float,
) -> None:
    cy_v, sy_v = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    r1 = np.array([cy_v, 0.0, -sy_v])
    u1 = np.array([sy_v * sp, cp, cy_v * sp])
    _add_curved_foliage_spray(part, (cx, cy, cz), r1, u1, size, size * 0.88, q_col, q_row, False, crown_center, crown_radius, 0.19, hue_var)

    yaw2 = yaw + 1.98
    r2 = np.array([math.cos(yaw2), 0.14, -math.sin(yaw2)])
    r2 /= np.linalg.norm(r2)
    u2 = np.array([0.22 * math.sin(yaw2), 0.90, 0.22 * math.cos(yaw2)])
    u2 /= np.linalg.norm(u2)
    _add_curved_foliage_spray(part, (cx, cy, cz), r2, u2, size * 0.94, size * 0.84, q_col, q_row, True, crown_center, crown_radius, 0.18, hue_var)

    r3 = np.array([math.cos(yaw + 0.72), -0.10, -math.sin(yaw + 0.72)])
    r3 /= np.linalg.norm(r3)
    u3 = np.array([math.sin(yaw + 0.72) * 0.84, 0.50, math.cos(yaw + 0.72) * 0.84])
    u3 /= np.linalg.norm(u3)
    _add_curved_foliage_spray(part, (cx, cy + size * 0.10, cz), r3, u3, size * 0.92, size * 0.92, q_col, q_row, False, crown_center, crown_radius, 0.20, hue_var)


def build_oak() -> TreeGeo:
    p = TreeGeo()
    cc = (0.0, 0.60, 0.0)
    cr = 0.46
    # Flared root trunk splitting into gnarled forked limbs
    _add_tapered_limb(p, (0.0, -0.02, 0.0), (0.02, 0.22, 0.01), 0.056, 0.042, 7, 2.0, 3.2, 0.46, 0.42, flare=1.35)
    _add_tapered_limb(p, (0.02, 0.22, 0.01), (0.03, 0.44, 0.02), 0.042, 0.028, 7, 3.2, 4.5, 0.42, 0.36)
    rng = np.random.default_rng(101)
    for i in range(7):
        ang = i * math.tau / 7.0 + 0.35
        ex, ey, ez = math.cos(ang) * 0.33, 0.62 + (i % 2) * 0.08, math.sin(ang) * 0.33
        _add_tapered_limb(p, (0.03, 0.40, 0.02), (ex, ey, ez), 0.024, 0.008, 5, 2.0, 3.8, 0.36, 0.55)
        _add_crossed_bough(p, ex * 0.95, ey + 0.02, ez * 0.95, 0.27, ang, 0.42, 0, 0, cc, cr, float(rng.uniform(0.32, 0.68)))
    for i in range(44):
        ang = i * math.tau / 44.0 + float(rng.uniform(-0.22, 0.22))
        rad = float(rng.uniform(0.08, 0.46))
        cy = float(rng.uniform(0.38, 0.90))
        sz = float(rng.uniform(0.20, 0.29))
        _add_crossed_bough(p, math.cos(ang) * rad, cy, math.sin(ang) * rad,
                           sz, ang, float(rng.uniform(0.22, 0.92)), 0, 0, cc, cr, float(rng.uniform(0.28, 0.74)))
    for j in range(7):
        ang = j * math.tau / 7.0 + 0.4
        _add_crossed_bough(p, math.cos(ang) * 0.14, 0.89, math.sin(ang) * 0.14, 0.25, ang, 0.95, 0, 0, cc, cr, float(rng.uniform(0.40, 0.72)))
    return p


def build_stone_pine() -> TreeGeo:
    p = TreeGeo()
    cc = (0.0, 0.78, 0.0)
    cr = 0.45
    _add_tapered_limb(p, (0.0, -0.02, 0.0), (0.03, 0.36, -0.02), 0.044, 0.030, 7, 2.0, 3.8, 0.52, 0.48, flare=1.28)
    _add_tapered_limb(p, (0.03, 0.36, -0.02), (0.01, 0.72, 0.01), 0.030, 0.018, 6, 3.8, 5.8, 0.48, 0.40)
    rng = np.random.default_rng(202)
    for i in range(9):
        ang = i * math.tau / 9.0 + 0.2
        ex, ey, ez = math.cos(ang) * 0.40, 0.79 + (i % 3) * 0.025, math.sin(ang) * 0.40
        _add_tapered_limb(p, (0.01, 0.66, 0.01), (ex, ey, ez), 0.016, 0.006, 5, 2.0, 3.5, 0.38, 0.58)
        _add_crossed_bough(p, ex * 0.94, ey + 0.03, ez * 0.94, 0.28, ang, 1.05, 3, 0, cc, cr, float(rng.uniform(0.35, 0.65)))
    for i in range(32):
        ang = i * math.tau / 32.0 + float(rng.uniform(-0.18, 0.18))
        rad = 0.10 + 0.34 * ((i % 5) / 4.0)
        _add_crossed_bough(p, math.cos(ang) * rad, 0.81 + 0.04 * (i % 4), math.sin(ang) * rad,
                           float(rng.uniform(0.22, 0.29)), ang, 0.96, 3, 0, cc, cr, float(rng.uniform(0.32, 0.68)))
    for j in range(5):
        ang = j * math.tau / 5.0
        _add_crossed_bough(p, math.cos(ang) * 0.09, 0.92, math.sin(ang) * 0.09, 0.28, ang, 1.12, 3, 0, cc, cr, 0.56)
    return p


def build_conifer() -> TreeGeo:
    p = TreeGeo()
    cc = (0.0, 0.52, 0.0)
    cr = 0.42
    _add_tapered_limb(p, (0.0, -0.02, 0.0), (0.01, 0.22, 0.0), 0.044, 0.033, 7, 2.0, 3.2, 0.45, 0.38, flare=1.32)
    _add_tapered_limb(p, (0.01, 0.22, 0.0), (0.0, 0.96, 0.0), 0.033, 0.005, 6, 3.2, 6.2, 0.38, 0.72)
    rng = np.random.default_rng(303)
    golden_ang = 2.399963229728653
    num_boughs = 72
    for i in range(num_boughs):
        t = (i + 0.5) / num_boughs
        ty = min(0.95, max(0.14, 0.15 + 0.79 * t + float(rng.uniform(-0.026, 0.026))))
        rad = 0.42 * (1.0 - (t ** 0.90)) + 0.045
        ang = i * golden_ang + float(rng.uniform(-0.22, 0.22))
        bx, bz = math.cos(ang) * rad * 0.88, math.sin(ang) * rad * 0.88
        droop_y = ty - 0.042 * (1.0 - 0.65 * t) + float(rng.uniform(-0.015, 0.015))
        if i % 3 == 0:
            _add_tapered_limb(p, (0.0, ty + 0.02, 0.0), (bx, droop_y, bz), 0.011, 0.0035, 4, 2.0, 3.2, 0.34, 0.48)
        out_dir = np.array([math.cos(ang), 0.0, math.sin(ang)])
        side_dir = np.array([-math.sin(ang), 0.0, math.cos(ang)])
        pitch_up = -0.34 + 0.46 * t + float(rng.uniform(-0.14, 0.14))
        bough_up = out_dir * 0.88 + np.array([0.0, pitch_up, 0.0])
        bough_up /= np.linalg.norm(bough_up)
        hue = float(rng.uniform(0.30, 0.70))
        sw = max(0.15, rad * 0.76)
        _add_curved_foliage_spray(
            p, (bx * 0.72, (ty + droop_y) * 0.5, bz * 0.72),
            side_dir, bough_up, sw * 1.18, sw * 0.98, 2, 0, (i % 2) == 1, cc, cr, 0.24, hue
        )
        _add_crossed_bough(
            p, bx * 0.54, droop_y + 0.015, bz * 0.54,
            max(0.14, rad * 0.72), ang + float(rng.uniform(-0.35, 0.35)),
            float(rng.uniform(0.42, 0.78)), 2, 0, cc, cr, hue
        )
    _add_crossed_bough(p, 0.0, 0.94, 0.0, 0.17, 0.3, 0.45, 2, 0, cc, cr, 0.58)
    return p


def build_plane() -> TreeGeo:
    p = TreeGeo()
    cc = (0.0, 0.68, 0.0)
    cr = 0.42
    _add_tapered_limb(p, (0.0, -0.02, 0.0), (0.0, 0.40, 0.0), 0.042, 0.024, 7, 2.0, 4.0, 0.50, 0.40, flare=1.25)
    rng = np.random.default_rng(404)
    for i in range(6):
        ang = i * math.tau / 6.0 + 0.5
        ex, ey, ez = math.cos(ang) * 0.28, 0.64 + (i % 2) * 0.05, math.sin(ang) * 0.28
        _add_tapered_limb(p, (0.0, 0.38, 0.0), (ex, ey, ez), 0.019, 0.007, 5, 2.0, 3.2, 0.38, 0.56)
        _add_crossed_bough(p, ex * 0.92, ey + 0.03, ez * 0.92, 0.26, ang, 0.50, 0, 1, cc, cr, float(rng.uniform(0.34, 0.68)))
    for i in range(30):
        ang = i * math.tau / 30.0 + float(rng.uniform(-0.18, 0.18))
        rad = 0.10 + 0.28 * ((i % 4) / 3.0)
        _add_crossed_bough(p, math.cos(ang) * rad, 0.62 + 0.09 * (i % 4), math.sin(ang) * rad,
                           float(rng.uniform(0.22, 0.28)), ang, 0.62, 0, 1, cc, cr, float(rng.uniform(0.32, 0.72)))
    _add_crossed_bough(p, 0.0, 0.89, 0.0, 0.28, 0.2, 0.94, 0, 1, cc, cr, 0.54)
    return p


def build_palm() -> TreeGeo:
    p = TreeGeo()
    cc = (0.01, 0.82, 0.0)
    cr = 0.40
    segs = [(0.0, -0.02, 0.0, 0.034), (0.02, 0.28, 0.01, 0.027), (0.03, 0.56, 0.02, 0.022), (0.01, 0.82, 0.0, 0.018)]
    for idx_s, ((x0, y0, z0, r0), (x1, y1, z1, r1)) in enumerate(zip(segs, segs[1:])):
        _add_tapered_limb(p, (x0, y0, z0), (x1, y1, z1), r0, r1, 7, 2.0, 3.8, 0.55, 0.65, flare=1.22 if idx_s == 0 else 1.0)
    for i in range(16):
        ang = i * math.tau / 16.0 + (i % 2) * 0.16
        ca, sa = math.cos(ang), math.sin(ang)
        dir_xz = np.array([ca, 0.0, sa])
        side = np.array([-sa, 0.0, ca])
        tier = i % 3
        lift = 0.14 if tier == 0 else (0.02 if tier == 1 else -0.10)
        mid = np.array([0.01, 0.84 + lift * 0.45, 0.0]) + dir_xz * 0.24
        up_card = dir_xz * 0.90 + np.array([0.0, 0.42 if tier == 0 else (-0.08 if tier == 1 else -0.34), 0.0])
        up_card /= np.linalg.norm(up_card)
        _add_curved_foliage_spray(p, tuple(mid), side, up_card, 0.25, 0.50, 1, 1, (i % 2) == 1, cc, cr, 0.24, 0.46 + 0.10 * (i % 3))
    return p


def build_willow() -> TreeGeo:
    p = TreeGeo()
    cc = (0.0, 0.62, 0.0)
    cr = 0.46
    _add_tapered_limb(p, (0.0, -0.02, 0.0), (0.02, 0.36, -0.02), 0.044, 0.026, 7, 2.0, 3.8, 0.50, 0.40, flare=1.28)
    rng = np.random.default_rng(606)
    for i in range(5):
        ang = i * math.tau / 5.0 + 0.25
        ex, ey, ez = math.cos(ang) * 0.26, 0.63, math.sin(ang) * 0.26
        _add_tapered_limb(p, (0.02, 0.34, -0.02), (ex, ey, ez), 0.020, 0.008, 5, 2.0, 3.2, 0.38, 0.56)
    for i in range(26):
        ang = i * math.tau / 26.0 + float(rng.uniform(-0.14, 0.14))
        rad = 0.18 + 0.20 * (i % 3) * 0.5
        cy = 0.46 + 0.12 * (i % 4)
        _add_crossed_bough(p, math.cos(ang) * rad, cy, math.sin(ang) * rad,
                           float(rng.uniform(0.32, 0.40)), ang, 0.16, 2, 1, cc, cr, float(rng.uniform(0.34, 0.68)))
    for j in range(4):
        ang = j * math.tau / 4.0 + 0.4
        _add_crossed_bough(p, math.cos(ang) * 0.10, 0.84, math.sin(ang) * 0.10, 0.38, ang, 0.88, 2, 1, cc, cr, 0.56)
    return p


def export_tree(name: str, part: TreeGeo) -> None:
    b = GLBBuilder()
    mat = b.add_material(name + "_mat", (1.0, 1.0, 1.0, 1.0), metallic=0.0, roughness=0.78, double_sided=True)
    m_idx = b.add_mesh(name, [{"pos": part.pos, "nrm": part.nrm, "uv": part.uv, "col": part.col, "idx": part.idx, "mat": mat}])
    b.add_node(name, mesh_idx=m_idx)
    out_path = OUT_DIR / f"{name}.glb"
    b.save(out_path)
    verify_glb(out_path)


def main() -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    specs = [
        ("catalan_oak_3d", build_oak()),
        ("catalan_stone_pine_3d", build_stone_pine()),
        ("catalan_conifer_3d", build_conifer()),
        ("catalan_plane_3d", build_plane()),
        ("catalan_palm_3d", build_palm()),
        ("catalan_willow_3d", build_willow()),
    ]
    for name, part in specs:
        export_tree(name, part)
    print(f"[VEG-3D] Exported {len(specs)} HQ 3D botanical species GLBs to {OUT_DIR}")


if __name__ == "__main__":
    main()
