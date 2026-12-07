#!/usr/bin/env python3
"""Animated OpenSky logo opener/closer rendering and brand mark export."""

from __future__ import annotations

import subprocess
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = 1080, 1920
BG_RGB = np.array([20.0, 27.0, 36.0], dtype=np.float32)  # #141b24 slate matte in opensky.jpg


def _smoothstep(edge0: float, edge1: float, x):
    t = np.clip((x - edge0) / max(1e-6, edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _crop_emblem(logo_path: Path) -> Image.Image:
    im = Image.open(logo_path).convert("RGB")
    arr = np.asarray(im, dtype=np.float32)
    dist = np.linalg.norm(arr - BG_RGB, axis=-1)
    ys, xs = np.where(dist > 28.0)
    if len(xs) == 0:
        return im
    pad = max(24, int(0.10 * max(int(xs.max() - xs.min()), int(ys.max() - ys.min()))))
    cx = (int(xs.min()) + int(xs.max())) // 2
    cy = (int(ys.min()) + int(ys.max())) // 2
    half = max(int(xs.max() - xs.min()), int(ys.max() - ys.min())) // 2 + pad
    x0 = max(0, cx - half)
    y0 = max(0, cy - half)
    x1 = min(im.width, cx + half)
    y1 = min(im.height, cy + half)
    return im.crop((x0, y0, x1, y1))


def load_logo_rgba(logo_path: Path, size: int) -> np.ndarray:
    """Lift the glowing OpenSky mark off its dark slate background with smooth alpha."""
    cropped = _crop_emblem(logo_path).resize((size, size), Image.Resampling.LANCZOS)
    rgb = np.asarray(cropped, dtype=np.float32)
    dist = np.linalg.norm(rgb - BG_RGB, axis=-1)
    alpha = _smoothstep(10.0, 95.0, dist)
    # Un-premultiply foreground color slightly to keep neon blue/gold crisp against any backdrop.
    lifted = np.where(alpha[..., None] > 0.02, np.clip((rgb - BG_RGB * (1.0 - alpha[..., None])) / np.maximum(alpha[..., None], 0.12), 0.0, 255.0), 0.0)
    rgba = np.empty((size, size, 4), dtype=np.uint8)
    rgba[..., :3] = np.rint(lifted).astype(np.uint8)
    rgba[..., 3] = np.rint(alpha * 255.0).astype(np.uint8)
    return rgba


def export_website_mark(logo_path: Path, out_png: Path, size: int = 256) -> None:
    """Export a tight square PNG of opensky.jpg for the website navbar and favicon."""
    out_png.parent.mkdir(parents=True, exist_ok=True)
    _crop_emblem(logo_path).resize((size, size), Image.Resampling.LANCZOS).save(out_png, optimize=True)


def _draw_text_layer(
    font_path: Path,
    kind: str,
    title: str,
    subtitle: str,
    credits: str,
) -> tuple[np.ndarray, np.ndarray]:
    """Render static crisp League Spartan text plates (upper title block + bottom credits)."""
    title_img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    draw = ImageDraw.Draw(title_img)
    f_title = ImageFont.truetype(str(font_path), 88)
    f_sub = ImageFont.truetype(str(font_path), 32)
    f_url = ImageFont.truetype(str(font_path), 28)
    for f, w in ((f_title, 700), (f_sub, 600), (f_url, 600)):
        try:
            f.set_variation_by_axes([w])
        except Exception:
            pass

    y_base = 1150 if kind == "opener" else 1120
    draw.text((W // 2, y_base), title, font=f_title, fill=(238, 244, 246, 255), anchor="mm")
    draw.text((W // 2, y_base + 74), subtitle, font=f_sub, fill=(169, 204, 242, 240), anchor="mm")
    if kind == "closer":
        draw.text((W // 2, y_base + 132), "beamaudio.github.io/OpenSky", font=f_url, fill=(216, 168, 92, 245), anchor="mm")

    cred_img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    if credits:
        cdraw = ImageDraw.Draw(cred_img)
        f_cred = ImageFont.truetype(str(font_path), 25)
        cdraw.text((W // 2, 1826), credits, font=f_cred, fill=(195, 212, 224, 225), anchor="mm")

    return np.asarray(title_img, dtype=np.float32), np.asarray(cred_img, dtype=np.float32)


def _render_frame(
    kind: str,
    t: float,
    duration_s: float,
    logo_base: Image.Image,
    title_plate: np.ndarray,
    cred_plate: np.ndarray,
    vig_mask: np.ndarray,
    diag_uv: np.ndarray,
) -> np.ndarray:
    """Compose one 1080x1920 RGBA frame at time t."""
    if kind == "opener":
        bg_alpha = float(_smoothstep(0.0, 0.14, t) * (1.0 - _smoothstep(duration_s - 0.60, duration_s, t)))
        scale = 0.86 + 0.14 * float(_smoothstep(0.05, 0.95, t)) + 0.05 * float(_smoothstep(duration_s - 0.55, duration_s, t))
        logo_vis = float(_smoothstep(0.04, 0.22, t) * (1.0 - _smoothstep(duration_s - 0.55, duration_s, t)))
        sweep_pos = -0.35 + 1.75 * float(_smoothstep(0.08, 1.05, t))
        glint_pos = -0.40 + 1.85 * float(_smoothstep(0.90, 1.75, t))
        text_vis = float(_smoothstep(0.55, 0.95, t) * (1.0 - _smoothstep(duration_s - 0.65, duration_s - 0.10, t)))
        text_dy = int(round(28.0 * (1.0 - float(_smoothstep(0.55, 1.00, t)))))
        line_w = int(round(380.0 * float(_smoothstep(0.45, 1.05, t))))
    else:
        bg_alpha = float(_smoothstep(0.0, 0.50, t)) * 0.94
        scale = 0.90 + 0.10 * float(_smoothstep(0.20, 0.95, t))
        logo_vis = float(_smoothstep(0.20, 0.70, t))
        sweep_pos = -0.35 + 1.75 * float(_smoothstep(0.22, 1.15, t))
        glint_pos = -0.40 + 1.85 * float(_smoothstep(1.10, 2.25, t))
        text_vis = float(_smoothstep(0.65, 1.15, t))
        text_dy = int(round(24.0 * (1.0 - float(_smoothstep(0.65, 1.15, t)))))
        line_w = int(round(420.0 * float(_smoothstep(0.55, 1.15, t))))

    # Dark slate radial backdrop (#111822 center -> #070b11 edges)
    frame = np.zeros((H, W, 4), dtype=np.float32)
    frame[..., 0] = 17.0 * vig_mask + 7.0 * (1.0 - vig_mask)
    frame[..., 1] = 24.0 * vig_mask + 11.0 * (1.0 - vig_mask)
    frame[..., 2] = 34.0 * vig_mask + 17.0 * (1.0 - vig_mask)
    frame[..., 3] = 255.0 * bg_alpha

    # Scaled logo centered in upper-middle third (y = 720)
    lsize = max(64, int(round(560 * scale)))
    scaled = np.asarray(logo_base.resize((lsize, lsize), Image.Resampling.BILINEAR), dtype=np.float32)
    lx0 = (W - lsize) // 2
    ly0 = 720 - lsize // 2
    diag_sub = diag_uv[ly0:ly0 + lsize, lx0:lx0 + lsize]

    reveal = 1.0 - _smoothstep(sweep_pos - 0.18, sweep_pos + 0.18, diag_sub)
    glint = np.exp(-((diag_sub - glint_pos) / 0.11) ** 2) * 0.85
    la = (scaled[..., 3] / 255.0) * reveal * logo_vis
    lrgb = np.clip(scaled[..., :3] * (1.0 + glint[..., None] * 0.75) + glint[..., None] * np.array([70.0, 140.0, 210.0]), 0.0, 255.0)

    dst = frame[ly0:ly0 + lsize, lx0:lx0 + lsize]
    out_a = la + (dst[..., 3] / 255.0) * (1.0 - la)
    safe_a = np.maximum(out_a, 1e-4)
    dst[..., :3] = (lrgb * la[..., None] + dst[..., :3] * (dst[..., 3:4] / 255.0) * (1.0 - la[..., None])) / safe_a[..., None]
    dst[..., 3] = out_a * 255.0

    # Thin animated #3da0ff -> #d8a85c accent hairline
    if line_w > 4 and text_vis > 0.01:
        y_line = (1068 if kind == "opener" else 1040) + text_dy
        x0 = W // 2 - line_w // 2
        x1 = x0 + line_w
        grad = np.linspace(0.0, 1.0, line_w, dtype=np.float32)[:, None]
        bar_rgb = (1.0 - grad) * np.array([61.0, 160.0, 255.0]) + grad * np.array([216.0, 168.0, 92.0])
        bar_a = text_vis * 0.90
        seg = frame[y_line:y_line + 3, x0:x1]
        seg[..., :3] = bar_rgb[None, :, :] * bar_a + seg[..., :3] * (1.0 - bar_a)
        seg[..., 3] = np.maximum(seg[..., 3], bar_a * 255.0)

    # Composite title plate (with subtle upward slide) and credits
    if text_vis > 0.01:
        y_src0 = max(0, text_dy)
        y_dst0 = max(0, -text_dy)
        h_copy = H - abs(text_dy)
        tp = title_plate[y_src0:y_src0 + h_copy]
        ta = (tp[..., 3:4] / 255.0) * text_vis
        sub = frame[y_dst0:y_dst0 + h_copy]
        sub[..., :3] = tp[..., :3] * ta + sub[..., :3] * (1.0 - ta)
        sub[..., 3] = np.maximum(sub[..., 3], ta[..., 0] * 255.0)

    if kind == "closer" and text_vis > 0.01:
        ca = (cred_plate[..., 3:4] / 255.0) * text_vis
        frame[..., :3] = cred_plate[..., :3] * ca + frame[..., :3] * (1.0 - ca)
        frame[..., 3] = np.maximum(frame[..., 3], ca[..., 0] * 255.0)

    return np.rint(np.clip(frame, 0.0, 255.0)).astype(np.uint8)


def _prepare_context(logo_path: Path, font_path: Path, kind: str, title: str, subtitle: str, credits: str):
    logo_base = Image.fromarray(load_logo_rgba(logo_path, 600), "RGBA")
    title_plate, cred_plate = _draw_text_layer(font_path, kind, title, subtitle, credits)
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    nx = (xx - W * 0.5) / (W * 0.65)
    ny = (yy - H * 0.42) / (H * 0.50)
    vig_mask = np.clip(1.0 - 0.65 * (nx * nx + ny * ny), 0.0, 1.0)
    # 42-degree bottom-left to top-right diagonal normalized 0..1 over the logo zone
    diag_uv = ((xx - (W // 2 - 280)) / 560.0) * 0.68 + ((720 + 280 - yy) / 560.0) * 0.68
    return logo_base, title_plate, cred_plate, vig_mask, diag_uv


def render_bumper_clip(
    ffmpeg: str,
    logo_path: Path,
    font_path: Path,
    out_mov: Path,
    kind: str,
    duration_s: float,
    fps: int,
    title: str,
    subtitle: str,
    credits: str = "",
) -> None:
    """Pipe lossless RGBA frames into a fast PNG-in-MOV overlay clip."""
    ctx = _prepare_context(logo_path, font_path, kind, title, subtitle, credits)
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
            frame = _render_frame(kind, i / fps, duration_s, *ctx)
            proc.stdin.write(frame.tobytes())
        proc.stdin.close()
        if proc.wait() != 0:
            raise RuntimeError(f"ffmpeg failed encoding bumper {out_mov}")
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait()


def save_bumper_preview_frames(
    logo_path: Path,
    font_path: Path,
    out_dir: Path,
    kind: str,
    duration_s: float,
    times: tuple[float, ...],
    title: str,
    subtitle: str,
    credits: str = "",
) -> list[Path]:
    """Save composite RGBA-over-slate PNGs for quick visual QA."""
    ctx = _prepare_context(logo_path, font_path, kind, title, subtitle, credits)
    out_dir.mkdir(parents=True, exist_ok=True)
    paths: list[Path] = []
    for idx, t in enumerate(times):
        fg = _render_frame(kind, t, duration_s, *ctx).astype(np.float32)
        bg = np.array([28.0, 52.0, 78.0], dtype=np.float32)
        a = fg[..., 3:4] / 255.0
        comp = np.rint(np.clip(fg[..., :3] * a + bg * (1.0 - a), 0.0, 255.0)).astype(np.uint8)
        p = out_dir / f"{kind}_{idx}.png"
        Image.fromarray(comp, "RGB").save(p)
        paths.append(p)
    return paths
