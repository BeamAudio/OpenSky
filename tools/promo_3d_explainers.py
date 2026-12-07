#!/usr/bin/env python3
"""Render animated 3D technical explainer overlays for vertical 60 fps OpenSky promos."""

from __future__ import annotations

import math
import subprocess
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = 1080, 1920
CARD_X0, CARD_Y0, CARD_W, CARD_H = 64, 1140, 952, 550
BLUE = (61, 160, 255)
SKY = (169, 204, 242)
GOLD = (216, 168, 92)
WHITE = (238, 244, 246)


def _smoothstep(e0: float, e1: float, x: float) -> float:
    t = max(0.0, min(1.0, (x - e0) / max(1e-6, e1 - e0)))
    return t * t * (3.0 - 2.0 * t)


def _project(pts: np.ndarray, yaw: float, pitch: float, cx: float, cy: float, scale: float) -> np.ndarray:
    """Project (N, 3) 3D points (X right, Y up, Z forward) into 2D screen coordinates."""
    cyw, syw = math.cos(yaw), math.sin(yaw)
    cpt, spt = math.cos(pitch), math.sin(pitch)
    x1 = pts[:, 0] * cyw - pts[:, 2] * syw
    z1 = pts[:, 0] * syw + pts[:, 2] * cyw
    y2 = pts[:, 1] * cpt - z1 * spt
    z2 = pts[:, 1] * spt + z1 * cpt
    persp = scale / np.maximum(1.5, 4.2 - z2)
    return np.stack([cx + x1 * persp, cy - y2 * persp], axis=-1)


def _draw_segments(draw: ImageDraw.ImageDraw, pts2d: np.ndarray, pairs: list[tuple[int, int]],
                   color: tuple[int, int, int], alpha: int, width: int = 3) -> None:
    rgba = (*color, alpha)
    for a, b in pairs:
        draw.line((float(pts2d[a, 0]), float(pts2d[a, 1]), float(pts2d[b, 0]), float(pts2d[b, 1])),
                  fill=rgba, width=width)


def _draw_arrow(draw: ImageDraw.ImageDraw, p0: np.ndarray, p1: np.ndarray,
                color: tuple[int, int, int], alpha: int, width: int = 4) -> None:
    x0, y0 = float(p0[0]), float(p0[1])
    x1, y1 = float(p1[0]), float(p1[1])
    draw.line((x0, y0, x1, y1), fill=(*color, alpha), width=width)
    dx, dy = x1 - x0, y1 - y0
    d = math.hypot(dx, dy)
    if d < 4.0:
        return
    ux, uy = dx / d, dy / d
    px, py = -uy, ux
    h = 13.0
    tip = [(x1, y1), (x1 - ux * h + px * 6.0, y1 - uy * h + py * 6.0), (x1 - ux * h - px * 6.0, y1 - uy * h - py * 6.0)]
    draw.polygon(tip, fill=(*color, alpha))


def _draw_card_chrome(draw: ImageDraw.ImageDraw, tag: str, title: str, spec: str,
                      font_tag, font_title, font_spec, slide_y: int) -> None:
    y0 = CARD_Y0 + slide_y
    draw.rectangle((CARD_X0, y0, CARD_X0 + CARD_W, y0 + CARD_H), fill=(13, 19, 27, 218), outline=(*BLUE, 155), width=2)
    draw.rectangle((CARD_X0, y0, CARD_X0 + 8, y0 + CARD_H), fill=(*GOLD, 235))
    # Corner reticles
    for cx, cy, sx, sy in ((CARD_X0, y0, 1, 1), (CARD_X0 + CARD_W, y0, -1, 1),
                           (CARD_X0, y0 + CARD_H, 1, -1), (CARD_X0 + CARD_W, y0 + CARD_H, -1, -1)):
        draw.line((cx, cy, cx + sx * 18, cy), fill=(*SKY, 220), width=3)
        draw.line((cx, cy, cx, cy + sy * 18), fill=(*SKY, 220), width=3)
    draw.text((CARD_X0 + 28, y0 + 24), tag, font=font_tag, fill=(*GOLD, 245))
    draw.text((CARD_X0 + 28, y0 + 54), title, font=font_title, fill=(*WHITE, 255))
    draw.text((CARD_X0 + 28, y0 + CARD_H - 42), spec, font=font_spec, fill=(*SKY, 230))


def _render_flight_forces(draw: ImageDraw.ImageDraw, t: float, cy: float, font_spec) -> None:
    yaw = 0.55 + 0.45 * math.sin(t * 1.1)
    pitch = 0.28 + 0.08 * math.sin(t * 1.6)
    cx = CARD_X0 + CARD_W * 0.52

    # High-wing aircraft wireframe (fuselage, wings, h-tail, v-tail, gear)
    pts = np.array([
        [0.0, 0.0, 1.35], [0.0, 0.12, -1.55], [-0.22, 0.18, 0.35], [0.22, 0.18, 0.35],  # 0..3 nose, tail, cabin
        [-1.65, 0.26, 0.20], [1.65, 0.26, 0.20], [-1.65, 0.24, -0.20], [1.65, 0.24, -0.20],  # 4..7 wings
        [-0.58, 0.14, -1.45], [0.58, 0.14, -1.45], [0.0, 0.68, -1.48],  # 8..10 tailplane + fin
        [0.0, -0.18, 0.55], [0.0, 0.18, 0.55],  # 11..12 CG
    ], dtype=np.float32)
    p2 = _project(pts, yaw, pitch, cx, cy, 560.0)
    edges = [(0, 2), (0, 3), (2, 1), (3, 1), (2, 3), (4, 5), (6, 7), (4, 6), (5, 7), (8, 9), (1, 10), (3, 10)]
    _draw_segments(draw, p2, edges, SKY, 230, 3)

    # Animated aerodynamic force vectors (Lift, Thrust, Drag, Weight)
    pulse = 0.85 + 0.15 * math.sin(t * 5.0)
    vecs = np.array([
        [0.0, 0.20, 0.10], [0.0, 1.05 * pulse, 0.10],   # Lift
        [0.0, 0.00, 0.70], [0.0, 0.00, 1.75 * pulse],   # Thrust
        [0.0, 0.10, -0.35], [0.0, 0.10, -1.15 * pulse], # Drag
        [0.0, 0.05, 0.10], [0.0, -0.75 * pulse, 0.10],  # Weight
    ], dtype=np.float32)
    v2 = _project(vecs, yaw, pitch, cx, cy, 560.0)
    _draw_arrow(draw, v2[0], v2[1], BLUE, 250, 5)
    _draw_arrow(draw, v2[2], v2[3], GOLD, 250, 5)
    _draw_arrow(draw, v2[4], v2[5], (235, 110, 100), 220, 4)
    _draw_arrow(draw, v2[6], v2[7], SKY, 200, 4)
    draw.text((float(v2[1][0]) + 10, float(v2[1][1]) - 10), "LIFT", font=font_spec, fill=(*BLUE, 255))
    draw.text((float(v2[3][0]) + 10, float(v2[3][1]) - 10), "THRUST", font=font_spec, fill=(*GOLD, 255))
    draw.text((float(v2[5][0]) + 10, float(v2[5][1])), "DRAG", font=font_spec, fill=(235, 130, 120, 235))


def _render_cdlod_quadtree(draw: ImageDraw.ImageDraw, t: float, cy: float, font_spec) -> None:
    yaw = 0.65 + 0.22 * math.sin(t * 0.7)
    pitch = 0.56
    cx = CARD_X0 + CARD_W * 0.50

    # Nested 3D quadtree grid + forward velocity lookahead wedge
    lines_3d = []
    for i in range(-4, 5):
        v = i * 0.36
        lines_3d.append(([-1.44, -0.15, v], [1.44, -0.15, v]))
        lines_3d.append(([v, -0.15, -1.44], [v, -0.15, 1.44]))
    flat = np.array([p for seg in lines_3d for p in seg], dtype=np.float32)
    p2 = _project(flat, yaw, pitch, cx, cy, 430.0)
    for idx in range(0, len(p2), 2):
        _draw_segments(draw, p2[idx:idx + 2], [(0, 1)], BLUE, 130, 2)

    # Fine L7-L9 active tiles clustered ahead of moving aircraft
    fwd = -0.3 + 0.5 * math.sin(t * 1.1)
    fine = []
    for ix in range(-2, 3):
        for iz in range(-2, 3):
            x0, z0 = ix * 0.18, fwd + iz * 0.18
            fine.extend([[x0, -0.13, z0], [x0 + 0.18, -0.13, z0], [x0 + 0.18, -0.13, z0 + 0.18], [x0, -0.13, z0 + 0.18]])
    fp2 = _project(np.array(fine, dtype=np.float32), yaw, pitch, cx, cy, 430.0)
    for k in range(0, len(fp2), 4):
        pts_poly = [(float(fp2[k + j, 0]), float(fp2[k + j, 1])) for j in range(4)]
        draw.polygon(pts_poly, outline=(*BLUE, 215), fill=(61, 160, 255, 36))

    # 25s Forward PNOA lookahead wedge
    wedge = np.array([[0.0, 0.05, fwd - 0.1], [-0.48, -0.12, fwd + 0.85], [0.48, -0.12, fwd + 0.85]], dtype=np.float32)
    wp2 = _project(wedge, yaw, pitch, cx, cy, 430.0)
    draw.polygon([(float(wp2[0, 0]), float(wp2[0, 1])), (float(wp2[1, 0]), float(wp2[1, 1])),
                  (float(wp2[2, 0]), float(wp2[2, 1]))], outline=(*GOLD, 240), fill=(216, 168, 92, 52))
    draw.text((float(wp2[2, 0]) + 14, float(wp2[2, 1]) - 16), "25s PNOA LOOKAHEAD", font=font_spec, fill=(*GOLD, 250))


def _render_weather_mesh(draw: ImageDraw.ImageDraw, t: float, cy: float, font_spec) -> None:
    yaw = 0.62 + 0.25 * math.sin(t * 0.8)
    pitch = 0.44
    cx = CARD_X0 + CARD_W * 0.50

    # 3D mountain ridge profile
    xs = np.linspace(-1.4, 1.4, 15, dtype=np.float32)
    zs = np.linspace(-1.0, 1.0, 9, dtype=np.float32)
    grid = []
    for z in zs:
        row = []
        for x in xs:
            ridge = 0.48 * math.exp(-((x - 0.15) ** 2) / 0.28) * math.exp(-(z ** 2) / 0.85) - 0.35
            row.append([x, ridge, z])
        grid.append(row)
    g_arr = np.array(grid, dtype=np.float32).reshape(-1, 3)
    gp2 = _project(g_arr, yaw, pitch, cx, cy + 12.0, 440.0).reshape(len(zs), len(xs), 2)
    for zi in range(len(zs)):
        for xi in range(len(xs) - 1):
            p0, p1 = gp2[zi, xi], gp2[zi, xi + 1]
            draw.line((float(p0[0]), float(p0[1]), float(p1[0]), float(p1[1])), fill=(*SKY, 115), width=2)

    # 8 Logarithmic atmospheric levels (10m -> 4500m AGL)
    for lv in range(8):
        h_lv = -0.22 + (lv / 7.0) * 0.82
        box = np.array([[-1.3, h_lv, -0.9], [1.3, h_lv, -0.9], [1.3, h_lv, 0.9], [-1.3, h_lv, 0.9]], dtype=np.float32)
        bp2 = _project(box, yaw, pitch, cx, cy + 12.0, 440.0)
        al = 55 + lv * 14
        draw.polygon([(float(bp2[j, 0]), float(bp2[j, 1])) for j in range(4)], outline=(*BLUE, al))

    # Animated gold orographic streamlines + volumetric rain shaft
    for lane, z_off in enumerate((-0.45, 0.0, 0.45)):
        sx = np.linspace(-1.35, 1.35, 18, dtype=np.float32)
        sy = 0.12 + 0.34 * np.exp(-((sx - 0.15) ** 2) / 0.32) + 0.03 * np.sin(sx * 4.0 - t * 4.5 + lane)
        sz = np.full_like(sx, z_off)
        sp2 = _project(np.stack([sx, sy, sz], axis=-1), yaw, pitch, cx, cy + 12.0, 440.0)
        for j in range(len(sp2) - 1):
            draw.line((float(sp2[j, 0]), float(sp2[j, 1]), float(sp2[j + 1, 0]), float(sp2[j + 1, 1])),
                      fill=(*GOLD, 210), width=3)

    # Rain shaft under cloud core
    rain_pts = []
    for k in range(6):
        rx = -0.05 + k * 0.09
        phase = (t * 1.6 + k * 0.21) % 1.0
        rain_pts.extend([[rx, 0.42 - phase * 0.45, 0.0], [rx, 0.30 - phase * 0.45, 0.0]])
    rp2 = _project(np.array(rain_pts, dtype=np.float32), yaw, pitch, cx, cy + 12.0, 440.0)
    for k in range(0, len(rp2), 2):
        draw.line((float(rp2[k, 0]), float(rp2[k, 1]), float(rp2[k + 1, 0]), float(rp2[k + 1, 1])),
                  fill=(*BLUE, 235), width=3)
    draw.text((CARD_X0 + CARD_W - 245, CARD_Y0 + 115), "8 LOG LEVELS · 4500m", font=font_spec, fill=(*BLUE, 245))


SPECS = {
    "flight_forces_3d": (
        "3D TELEMETRY · JSBSIM",
        "120 Hz Flight Dynamics",
        "LIVE AERO FORCES  ·  PISTON / ROTAX SYSTEMS  ·  PERSISTENT WEAR",
        _render_flight_forces,
    ),
    "cdlod_quadtree_3d": (
        "3D TELEMETRY · TERRAIN ENGINE",
        "Forward CDLOD + PNOA Streaming",
        "L0–L9 QUADTREE  ·  25s VELOCITY LOOKAHEAD  ·  1024-PAGE CACHE",
        _render_cdlod_quadtree,
    ),
    "weather_mesh_3d": (
        "3D TELEMETRY · WEATHER SOLVER",
        "Terrain-Coupled Atmosphere",
        "8 LOG LEVELS (10–4500m)  ·  OROGRAPHIC LIFT  ·  EMERGENT RAIN",
        _render_weather_mesh,
    ),
}


def _render_explainer_frame(kind: str, t: float, duration_s: float, fonts: tuple) -> np.ndarray:
    tag, title, spec, fn = SPECS[kind]
    vis = _smoothstep(0.0, 0.35, t) * (1.0 - _smoothstep(duration_s - 0.35, duration_s, t))
    slide_y = int(round(36.0 * (1.0 - _smoothstep(0.0, 0.38, t))))
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    if vis > 0.01:
        draw = ImageDraw.Draw(img)
        _draw_card_chrome(draw, tag, title, spec, *fonts, slide_y)
        fn(draw, t, CARD_Y0 + slide_y + CARD_H * 0.56, fonts[2])
        if vis < 0.995:
            arr = np.asarray(img, dtype=np.float32)
            arr[..., 3] *= vis
            return np.rint(arr).astype(np.uint8)
    return np.asarray(img, dtype=np.uint8)


def _load_fonts(font_path: Path) -> tuple:
    f_tag = ImageFont.truetype(str(font_path), 22)
    f_title = ImageFont.truetype(str(font_path), 40)
    f_spec = ImageFont.truetype(str(font_path), 21)
    for f, w in ((f_tag, 600), (f_title, 700), (f_spec, 600)):
        try:
            f.set_variation_by_axes([w])
        except Exception:
            pass
    return (f_tag, f_title, f_spec)


def render_explainer_clip(ffmpeg: str, font_path: Path, out_mov: Path, kind: str,
                          duration_s: float, fps: int) -> None:
    fonts = _load_fonts(font_path)
    out_mov.parent.mkdir(parents=True, exist_ok=True)
    total = int(round(duration_s * fps))
    cmd = [
        ffmpeg, "-y", "-v", "error",
        "-f", "rawvideo", "-pix_fmt", "rgba", "-s", f"{W}x{H}", "-r", str(fps), "-i", "pipe:0",
        "-c:v", "png", "-pix_fmt", "rgba", str(out_mov),
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    try:
        for i in range(total):
            proc.stdin.write(_render_explainer_frame(kind, i / fps, duration_s, fonts).tobytes())
        proc.stdin.close()
        if proc.wait() != 0:
            raise RuntimeError(f"ffmpeg failed encoding 3D explainer {kind}")
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait()


def save_explainer_preview_frame(font_path: Path, out_png: Path, kind: str, t: float = 1.6) -> None:
    fonts = _load_fonts(font_path)
    fg = _render_explainer_frame(kind, t, 4.0, fonts).astype(np.float32)
    bg = np.array([28.0, 52.0, 78.0], dtype=np.float32)
    a = fg[..., 3:4] / 255.0
    comp = np.rint(np.clip(fg[..., :3] * a + bg * (1.0 - a), 0.0, 255.0)).astype(np.uint8)
    out_png.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(comp, "RGB").save(out_png)
