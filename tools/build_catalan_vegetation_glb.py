#!/usr/bin/env python3
"""Build 6 real 3D multi-branch, multi-card botanical species .glb models for High/Ultra dGPU tier.

Outputs into game/assets/models/vegetation/:
  - catalan_oak_3d.glb        (Holm / Cork Oak -> quadrant 0,0)
  - catalan_stone_pine_3d.glb (Mediterranean Stone Pine -> quadrant 3,0)
  - catalan_conifer_3d.glb    (Pyrenean Silver Fir / Mountain Pine -> quadrant 2,0)
  - catalan_plane_3d.glb      (Barcelona Street Plane / Beech -> quadrant 0,1)
  - catalan_palm_3d.glb       (Ebro Delta / Coastal Palm -> quadrant 1,1)
  - catalan_willow_3d.glb     (Riparian Willow / Poplar -> quadrant 2,1)

UV convention shared with sim_engine/shaders/trees_3d.frag:
  - v >= 1.5: bark texture (tiling trunk/branches)
  - v < 1.5:  foliage_cluster_albedo.png / _normal.png (4x2 species quadrants)
"""

from __future__ import annotations

import math
import sys
from pathlib import Path
import numpy as np

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from export_glb_models import GLBBuilder, GeoPart, verify_glb  # noqa: E402

OUT_DIR = ROOT / "game" / "assets" / "models" / "vegetation"


def _add_tapered_limb(
    part: GeoPart,
    p0: tuple[float, float, float],
    p1: tuple[float, float, float],
    r0: float,
    r1: float,
    sides: int = 6,
    v0: float = 2.0,
    v1: float = 5.5,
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
    for ring_i, (pt, r, vv) in enumerate([(np.array(p0), r0, v0), (np.array(p1), r1, v1)]):
        for s in range(sides):
            ang = s * math.tau / sides
            nrm = u_vec * math.cos(ang) + v_vec * math.sin(ang)
            pos = pt + nrm * r
            part.pos.append((float(pos[0]), float(pos[1]), float(pos[2])))
            part.nrm.append((float(nrm[0]), float(nrm[1]), float(nrm[2])))
            part.uv.append((s / float(sides), vv))
    for s in range(sides):
        ns = (s + 1) % sides
        a, b = base + s, base + ns
        c, d_i = base + sides + ns, base + sides + s
        part.idx.extend([a, b, c, a, c, d_i])


def _add_foliage_card(
    part: GeoPart,
    center: tuple[float, float, float],
    right: np.ndarray,
    up: np.ndarray,
    w: float,
    h: float,
    q_col: int,
    q_row: int,
    flip_uv: bool = False,
    crown_center: tuple[float, float, float] = (0.0, 0.60, 0.0),
) -> None:
    u0 = q_col * 0.25 + 0.014
    u1 = (q_col + 1) * 0.25 - 0.014
    v0 = q_row * 0.50 + 0.014
    v1 = (q_row + 1) * 0.50 - 0.014
    if flip_uv:
        u0, u1 = u1, u0

    c = np.array(center, dtype=np.float64)
    cc = np.array(crown_center, dtype=np.float64)
    hw, hh = w * 0.5, h * 0.5
    pts = [
        c - right * hw - up * hh,
        c + right * hw - up * hh,
        c + right * hw + up * hh,
        c - right * hw + up * hh,
    ]
    uvs = [(u0, v1), (u1, v1), (u1, v0), (u0, v0)]
    base = len(part.pos)
    for p, uv in zip(pts, uvs):
        out_v = p - cc
        ol = float(np.linalg.norm(out_v))
        out_n = out_v / ol if ol > 1e-5 else np.array([0.0, 1.0, 0.0])
        n = out_n * 0.75 + np.array([0.0, 0.25, 0.0])
        n /= np.linalg.norm(n)
        part.pos.append((float(p[0]), float(p[1]), float(p[2])))
        part.nrm.append((float(n[0]), float(n[1]), float(n[2])))
        part.uv.append(uv)
    part.idx.extend([base, base + 1, base + 2, base, base + 2, base + 3])


def _add_crossed_cluster(
    part: GeoPart, cx: float, cy: float, cz: float, size: float,
    yaw: float, pitch: float, q_col: int, q_row: int,
    crown_center: tuple[float, float, float] = (0.0, 0.60, 0.0),
) -> None:
    cy_v, sy_v = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    r1 = np.array([cy_v, 0.0, -sy_v])
    u1 = np.array([sy_v * sp, cp, cy_v * sp])
    _add_foliage_card(part, (cx, cy, cz), r1, u1, size, size * 0.88, q_col, q_row, False, crown_center)

    yaw2 = yaw + 1.05
    r2 = np.array([math.cos(yaw2), 0.14, -math.sin(yaw2)])
    r2 /= np.linalg.norm(r2)
    u2 = np.array([0.12 * math.sin(yaw2), 0.94, 0.12 * math.cos(yaw2)])
    u2 /= np.linalg.norm(u2)
    _add_foliage_card(part, (cx, cy, cz), r2, u2, size * 0.94, size * 0.84, q_col, q_row, True, crown_center)


def build_oak() -> GeoPart:
    p = GeoPart()
    cc = (0.0, 0.60, 0.0)
    _add_tapered_limb(p, (0.0, 0.0, 0.0), (0.02, 0.42, 0.01), 0.048, 0.028, 6, 2.0, 4.2)
    rng = np.random.default_rng(101)
    for i in range(5):
        ang = i * math.tau / 5.0 + 0.35
        ex, ey, ez = math.cos(ang) * 0.28, 0.64 + (i % 2) * 0.06, math.sin(ang) * 0.28
        _add_tapered_limb(p, (0.02, 0.38, 0.01), (ex, ey, ez), 0.024, 0.010, 5, 2.0, 3.6)
        _add_crossed_cluster(p, ex, ey + 0.04, ez, 0.38, ang, 0.35, 0, 0, cc)
    for i in range(18):
        ang = i * math.tau / 18.0 + float(rng.uniform(-0.22, 0.22))
        rad = float(rng.uniform(0.14, 0.42))
        cy = float(rng.uniform(0.42, 0.88))
        _add_crossed_cluster(p, math.cos(ang) * rad, cy, math.sin(ang) * rad,
                             float(rng.uniform(0.30, 0.42)), ang, float(rng.uniform(0.20, 0.72)), 0, 0, cc)
    for j in range(4):
        ang = j * math.tau / 4.0 + 0.5
        _add_crossed_cluster(p, math.cos(ang) * 0.14, 0.86, math.sin(ang) * 0.14, 0.38, ang, 0.85, 0, 0, cc)
    return p


def build_stone_pine() -> GeoPart:
    p = GeoPart()
    cc = (0.0, 0.78, 0.0)
    _add_tapered_limb(p, (0.0, 0.0, 0.0), (0.03, 0.40, -0.02), 0.038, 0.026, 6, 2.0, 4.0)
    _add_tapered_limb(p, (0.03, 0.40, -0.02), (0.01, 0.72, 0.01), 0.026, 0.016, 6, 4.0, 5.8)
    for i in range(6):
        ang = i * math.tau / 6.0 + 0.2
        ex, ey, ez = math.cos(ang) * 0.36, 0.80, math.sin(ang) * 0.36
        _add_tapered_limb(p, (0.01, 0.68, 0.01), (ex, ey, ez), 0.015, 0.007, 5, 2.0, 3.5)
        _add_crossed_cluster(p, ex, ey + 0.04, ez, 0.42, ang, 0.92, 3, 0, cc)
    for i in range(14):
        ang = i * math.tau / 14.0 + 0.35
        rad = 0.18 + 0.22 * ((i % 3) * 0.5)
        _add_crossed_cluster(p, math.cos(ang) * rad, 0.83 + 0.05 * (i % 2), math.sin(ang) * rad,
                             0.38, ang, 0.88, 3, 0, cc)
    _add_crossed_cluster(p, 0.0, 0.92, 0.0, 0.48, 0.0, 1.05, 3, 0, cc)
    return p


def build_conifer() -> GeoPart:
    p = GeoPart()
    cc = (0.0, 0.54, 0.0)
    _add_tapered_limb(p, (0.0, 0.0, 0.0), (0.0, 0.95, 0.0), 0.036, 0.006, 6, 2.0, 6.0)
    tiers = [(0.22, 0.36, 8), (0.34, 0.32, 8), (0.46, 0.28, 7), (0.58, 0.23, 6), (0.70, 0.18, 5), (0.82, 0.12, 4)]
    for ti, (ty, rad, cnt) in enumerate(tiers):
        for i in range(cnt):
            ang = i * math.tau / cnt + ti * 0.52
            cx, cz = math.cos(ang) * rad * 0.65, math.sin(ang) * rad * 0.65
            _add_crossed_cluster(p, cx, ty, cz, rad * 1.18, ang, 0.52, 2, 0, cc)
    _add_crossed_cluster(p, 0.0, 0.92, 0.0, 0.22, 0.3, 0.3, 2, 0, cc)
    return p


def build_plane() -> GeoPart:
    p = GeoPart()
    cc = (0.0, 0.68, 0.0)
    _add_tapered_limb(p, (0.0, 0.0, 0.0), (0.0, 0.40, 0.0), 0.036, 0.022, 6, 2.0, 4.0)
    for i in range(4):
        ang = i * math.tau / 4.0 + 0.5
        ex, ey, ez = math.cos(ang) * 0.26, 0.64, math.sin(ang) * 0.26
        _add_tapered_limb(p, (0.0, 0.38, 0.0), (ex, ey, ez), 0.018, 0.008, 5, 2.0, 3.2)
        _add_crossed_cluster(p, ex, ey + 0.04, ez, 0.36, ang, 0.45, 0, 1, cc)
    for i in range(14):
        ang = i * math.tau / 14.0
        rad = 0.20 + 0.14 * (i % 2)
        _add_crossed_cluster(p, math.cos(ang) * rad, 0.68 + 0.10 * (i % 3), math.sin(ang) * rad,
                             0.35, ang, 0.55, 0, 1, cc)
    _add_crossed_cluster(p, 0.0, 0.86, 0.0, 0.40, 0.2, 0.9, 0, 1, cc)
    return p


def build_palm() -> GeoPart:
    p = GeoPart()
    cc = (0.01, 0.82, 0.0)
    segs = [(0.0, 0.0, 0.0, 0.030), (0.02, 0.28, 0.01, 0.025), (0.03, 0.56, 0.02, 0.021), (0.01, 0.82, 0.0, 0.018)]
    for (x0, y0, z0, r0), (x1, y1, z1, r1) in zip(segs, segs[1:]):
        _add_tapered_limb(p, (x0, y0, z0), (x1, y1, z1), r0, r1, 6, 2.0, 3.8)
    for i in range(12):
        ang = i * math.tau / 12.0 + (i % 2) * 0.18
        ca, sa = math.cos(ang), math.sin(ang)
        dir_xz = np.array([ca, 0.0, sa])
        side = np.array([-sa, 0.0, ca])
        lift = 0.08 if (i % 2 == 0) else -0.04
        mid = np.array([0.01, 0.84 + lift * 0.5, 0.0]) + dir_xz * 0.25
        up_card = dir_xz * 0.92 + np.array([0.0, 0.38 if (i % 2 == 0) else -0.22, 0.0])
        up_card /= np.linalg.norm(up_card)
        _add_foliage_card(p, tuple(mid), side, up_card, 0.26, 0.50, 1, 1, (i % 2) == 1, cc)
    return p


def build_willow() -> GeoPart:
    p = GeoPart()
    cc = (0.0, 0.62, 0.0)
    _add_tapered_limb(p, (0.0, 0.0, 0.0), (0.02, 0.36, -0.02), 0.040, 0.024, 6, 2.0, 3.8)
    for i in range(4):
        ang = i * math.tau / 4.0 + 0.25
        ex, ey, ez = math.cos(ang) * 0.24, 0.62, math.sin(ang) * 0.24
        _add_tapered_limb(p, (0.02, 0.34, -0.02), (ex, ey, ez), 0.020, 0.008, 5, 2.0, 3.2)
    for i in range(16):
        ang = i * math.tau / 16.0
        rad = 0.22 + 0.12 * (i % 2)
        cy = 0.52 + 0.14 * (i % 3)
        _add_crossed_cluster(p, math.cos(ang) * rad, cy, math.sin(ang) * rad, 0.38, ang, 0.14, 2, 1, cc)
    _add_crossed_cluster(p, 0.0, 0.84, 0.0, 0.42, 0.7, 0.85, 2, 1, cc)
    return p


def export_tree(name: str, part: GeoPart) -> None:
    b = GLBBuilder()
    mat = b.add_material(name + "_mat", (1.0, 1.0, 1.0, 1.0), metallic=0.0, roughness=0.78, double_sided=True)
    m_idx = b.add_mesh(name, [{"pos": part.pos, "nrm": part.nrm, "uv": part.uv, "idx": part.idx, "mat": mat}])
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
    print(f"[VEG-3D] Exported {len(specs)} 3D botanical species GLBs to {OUT_DIR}")


if __name__ == "__main__":
    main()
