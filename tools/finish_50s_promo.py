"""Mix original 124 BPM music, animated OpenSky logo bumpers, and kinetic titles into a 60 fps vertical promo."""

import argparse
import math
import shutil
import subprocess
import tempfile
import wave
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from promo_3d_explainers import render_explainer_clip, save_explainer_preview_frame
from promo_branding import render_bumper_clip, save_bumper_preview_frames

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_LOGO = ROOT / "opensky.jpg"
DEFAULT_FONT = ROOT / "game/assets/ui/LeagueSpartan[wght].ttf"
RATE = 48000
SECONDS = 50
FPS = 60
OPENER_S = 2.6
CLOSER_S = 3.4
BPM = 124.0
# Driving D-minor -> Bb -> F -> C progression
CHORDS = (
    (146.83, 174.61, 220.00, 293.66),
    (116.54, 146.83, 174.61, 233.08),
    (87.31, 130.81, 174.61, 220.00),
    (130.81, 164.81, 196.00, 261.63),
)
ARP_NOTES = (293.66, 349.23, 440.00, 587.33, 440.00, 349.23, 523.25, 440.00)
CREDITS_TEXT = "IGN PNOA (CC BY 4.0)  ·  OpenStreetMap (ODbL 1.0)  ·  JSBSim (LGPL)"


def build_original_music(path: Path, seconds: int = SECONDS) -> None:
    """Synthesize an energetic 124 BPM stereo synth-aviation score."""
    path.parent.mkdir(parents=True, exist_ok=True)
    n = RATE * seconds
    t = np.arange(n, dtype=np.float32) / RATE
    beat_dur = 60.0 / BPM
    beat = t / beat_dur
    beat_phase = beat % 1.0
    step16 = (beat * 4.0).astype(np.int32)
    step16_phase = (beat * 4.0) % 1.0
    bar = (beat / 4.0).astype(np.int32)
    chord_idx = bar % len(CHORDS)

    # Pitch-swept kick + sidechained sub-bass pulse
    kick_env = np.exp(-beat_phase * 14.0)
    kick_freq = 48.0 + 105.0 * np.exp(-beat_phase * 28.0)
    kick = np.sin(2.0 * math.pi * kick_freq * beat_phase * beat_dur) * kick_env * 0.44
    sidechain = 0.25 + 0.75 * np.minimum(1.0, beat_phase * 2.4)

    root_freqs = np.array([c[0] * 0.5 for c in CHORDS], dtype=np.float32)[chord_idx]
    bass = (
        0.72 * np.sin(2.0 * math.pi * root_freqs * t)
        + 0.28 * np.sin(4.0 * math.pi * root_freqs * t)
    ) * sidechain * 0.26

    # Wide stereo chord pad swells
    pad_l = np.zeros(n, dtype=np.float32)
    pad_r = np.zeros(n, dtype=np.float32)
    for k in range(4):
        f_k = np.array([c[k] for c in CHORDS], dtype=np.float32)[chord_idx]
        det = 1.0 + (0.0022 if k % 2 == 0 else -0.0022)
        pad_l += np.sin(2.0 * math.pi * f_k * t) * (0.28 if k < 3 else 0.20)
        pad_r += np.sin(2.0 * math.pi * f_k * det * t) * (0.20 if k < 3 else 0.28)
    pad_l *= sidechain * 0.24
    pad_r *= sidechain * 0.24

    # Crisp 16th-note stereo arpeggiator
    arp_f = np.array(ARP_NOTES, dtype=np.float32)[step16 % len(ARP_NOTES)]
    arp_env = np.exp(-step16_phase * 5.2)
    arp = (np.sin(2.0 * math.pi * arp_f * t) + 0.35 * np.sin(4.0 * math.pi * arp_f * t)) * arp_env
    pan = 0.5 + 0.35 * np.sin(beat * 0.8)
    arp_l = arp * (1.0 - pan) * 0.22
    arp_r = arp * pan * 0.22

    # Crisp off-beat hi-hat groove + transition swoosh risers
    rng = np.random.default_rng(20261206)
    noise = rng.uniform(-1.0, 1.0, size=n).astype(np.float32)
    hat_phase = ((beat + 0.5) % 1.0)
    hat = noise * np.exp(-hat_phase * 24.0) * 0.085

    riser = np.zeros(n, dtype=np.float32)
    cuts = [max(0.5, seconds * i / 5.0) for i in range(1, 5) if seconds * i / 5.0 < seconds - CLOSER_S]
    cuts.extend((1.0, max(1.5, seconds - CLOSER_S)))
    for cut_t in cuts:
        if cut_t < seconds:
            dt = cut_t - t
            dt_pos = np.maximum(0.0, t - cut_t)
            sweep = np.where((dt > 0.0) & (dt < 0.85), (1.0 - dt / 0.85) ** 2, 0.0)
            impact = np.where((t >= cut_t) & (t < cut_t + 0.6), np.exp(-dt_pos * 6.5), 0.0)
            riser += noise * sweep * 0.14 + np.sin(2.0 * math.pi * 55.0 * dt_pos) * impact * 0.22

    env = np.minimum(1.0, np.minimum(t / 0.35, (seconds - t) / 1.4))
    left = np.tanh((kick + bass + pad_l + arp_l + hat + riser) * env * 1.15) * 0.78
    right = np.tanh((kick + bass + pad_r + arp_r + hat + riser) * env * 1.15) * 0.78

    pcm = np.empty((n, 2), dtype=np.int16)
    pcm[:, 0] = np.rint(np.clip(left, -1.0, 1.0) * 32767.0).astype(np.int16)
    pcm[:, 1] = np.rint(np.clip(right, -1.0, 1.0) * 32767.0).astype(np.int16)
    with wave.open(str(path), "wb") as target:
        target.setnchannels(2)
        target.setsampwidth(2)
        target.setframerate(RATE)
        target.writeframes(pcm.tobytes())


def filter_path(path: Path) -> str:
    return str(path.resolve()).replace("\\", "/").replace(":", "\\:")


def filter_text(value: str) -> str:
    return value.replace("\\", "\\\\").replace("'", "\\'").replace(":", "\\:")


def _load_var_font(font_path: Path, size: int, weight: int) -> ImageFont.FreeTypeFont:
    font = ImageFont.truetype(str(font_path), size)
    try:
        font.set_variation_by_axes([weight])
    except Exception:
        pass
    return font


def _draw_shadow_text(draw: ImageDraw.ImageDraw, pos: tuple[float, float], text: str,
                      font: ImageFont.FreeTypeFont, fill: tuple[int, int, int, int]) -> None:
    x, y = pos
    draw.text((x + 2, y + 2), text, font=font, fill=(6, 12, 20, 220))
    draw.text((x, y), text, font=font, fill=fill)


def render_caption_overlays(out_dir: Path, font: Path, captions: list, opener_s: float,
                            closer_start: float, start_stream_idx: int) -> tuple[list[Path], list[tuple[int, int, int, float, float]]]:
    """Render bold Pillow RGBA caption and credit cards so variable fonts never fall back to Thin weight."""
    f_head = _load_var_font(font, 42, 700)
    f_det = _load_var_font(font, 26, 600)
    f_meta = _load_var_font(font, 22, 600)
    f_cred = _load_var_font(font, 25, 600)

    pngs: list[Path] = []
    specs: list[tuple[int, int, int, float, float]] = []
    for idx, (start, end, headline, detail, metadata) in enumerate(captions):
        c_start = max(start, opener_s + 0.15)
        c_end = min(end, closer_start - 0.15)
        if c_end - c_start < 1.1:
            continue
        box_h = 136 if metadata else 102
        img = Image.new("RGBA", (1080, box_h + 16), (0, 0, 0, 0))
        draw = ImageDraw.Draw(img)
        draw.rounded_rectangle([52, 8, 1028, 8 + box_h], radius=10, fill=(10, 17, 25, 186))
        draw.rounded_rectangle([52, 14, 60, box_h + 2], radius=3, fill=(61, 160, 255, 255))
        _draw_shadow_text(draw, (82, 22), headline, f_head, (255, 255, 255, 255))
        _draw_shadow_text(draw, (82, 72), detail, f_det, (205, 228, 250, 255))
        if metadata:
            _draw_shadow_text(draw, (82, 106), metadata, f_meta, (232, 184, 104, 255))
        png = out_dir / f"caption_{idx:02d}.png"
        img.save(png)
        specs.append((start_stream_idx + len(pngs), 0, 104, c_start, c_end))
        pngs.append(png)

    cred_img = Image.new("RGBA", (1080, 68), (0, 0, 0, 0))
    cred_draw = ImageDraw.Draw(cred_img)
    cred_draw.rounded_rectangle([34, 4, 1046, 64], radius=10, fill=(10, 17, 25, 198))
    bbox = cred_draw.textbbox((0, 0), CREDITS_TEXT, font=f_cred)
    tw = bbox[2] - bbox[0]
    _draw_shadow_text(cred_draw, ((1080 - tw) / 2.0, 20), CREDITS_TEXT, f_cred, (248, 251, 255, 255))
    cred_png = out_dir / "credits_bar.png"
    cred_img.save(cred_png)
    specs.append((start_stream_idx + len(pngs), 0, 1802, opener_s, closer_start))
    pngs.append(cred_png)
    return pngs, specs


def _build_filter_graph(overlay_specs: list[tuple[int, int, int, float, float]], seconds: int,
                        explainers: list[tuple[int, float, float]] = (),
                        opener_s: float = OPENER_S, closer_s: float = CLOSER_S,
                        cut_times: tuple[float, ...] | None = None) -> list[str]:
    cuts = cut_times if cut_times is not None else tuple(seconds * i / 5.0 for i in range(1, 5))
    cut_fades = [
        f"fade=t=out:st={c - 0.14:.2f}:d=0.14:enable='between(t,{c - 0.14:.2f},{c:.2f})',"
        f"fade=t=in:st={c:.2f}:d=0.14:enable='between(t,{c:.2f},{c + 0.14:.2f})'"
        for c in cuts if c < seconds - closer_s
    ]
    grade = "eq=contrast=1.05:saturation=1.08:brightness=0.01,vignette=PI/7"
    v_chain = ",".join([grade, *cut_fades]) if cut_fades else grade
    graph = [f"[0:v]{v_chain}[vgraded]"]

    # Overlay animated opener at t=0 and closer at t=(seconds - closer_s)
    closer_start = max(opener_s + 0.2, seconds - closer_s)
    graph.append("[1:v]setpts=PTS-STARTPTS[opener]")
    graph.append(f"[2:v]setpts=PTS-STARTPTS+{closer_start:.3f}/TB[closer]")
    graph.append(f"[vgraded][opener]overlay=0:0:enable='between(t,0,{opener_s:.3f})'[vopen]")
    graph.append(f"[vopen][closer]overlay=0:0:enable='between(t,{closer_start:.3f},{seconds:.3f})'[vbase]")

    current = "[vbase]"
    for idx, (stream_idx, ex_start, ex_end) in enumerate(explainers):
        shifted = f"[ex_pts_{idx}]"
        out_lbl = f"[vex_{idx}]"
        graph.append(f"[{stream_idx}:v]setpts=PTS-STARTPTS+{ex_start:.3f}/TB{shifted}")
        graph.append(f"{current}{shifted}overlay=0:0:enable='between(t,{ex_start:.3f},{ex_end:.3f})'{out_lbl}")
        current = out_lbl
    for idx, (stream_idx, ox, oy, o_start, o_end) in enumerate(overlay_specs):
        out_lbl = f"[ovr_{idx}]"
        graph.append(
            f"{current}[{stream_idx}:v]overlay={ox}:{oy}:"
            f"enable='between(t,{o_start:.3f},{o_end:.3f})'{out_lbl}"
        )
        current = out_lbl
    graph.append(f"{current}format=yuv420p[vout]")
    return graph


def encode(ffmpeg: str, capture: Path, output: Path, score: Path, font: Path, logo: Path,
           captions: list, crf: int, recording: Path | None, opener_title: str, opener_sub: str,
           seconds: int = SECONDS, include_explainers: bool = True,
           cut_times: tuple[float, ...] | None = None) -> None:
    if recording:
        if not recording.is_file():
            raise FileNotFoundError(recording)
        video_input = ["-i", str(recording)]
    else:
        frames = capture / "frames"
        suffix = "png" if (frames / "frame_00000.png").exists() else "ppm"
        count = sum(1 for _ in frames.glob(f"frame_*.{suffix}"))
        if count != seconds * FPS:
            raise RuntimeError(f"{capture} has {count} video frames, expected {seconds * FPS}")
        video_input = ["-framerate", str(FPS), "-start_number", "0", "-i", str(frames / f"frame_%05d.{suffix}")]
    audio = capture / "cockpit_audio.wav"
    if not audio.is_file():
        raise FileNotFoundError(f"OpenSky did not write in-game audio to {audio}")

    opener_s = 2.0 if seconds < 35 else OPENER_S
    closer_s = 2.4 if seconds < 35 else CLOSER_S
    if not include_explainers:
        ex_specs = []
    elif seconds < 35:
        t0 = opener_s + 0.5
        t1 = (seconds - closer_s) * 0.44
        t2 = (seconds - closer_s) * 0.72
        ex_specs = [(3, "flight_forces_3d", t0, t0 + 2.8),
                    (4, "cdlod_quadtree_3d", t1, t1 + 3.0),
                    (5, "weather_mesh_3d", t2, min(seconds - closer_s - 0.3, t2 + 3.2))]
    else:
        ex_specs = [(3, "flight_forces_3d", 4.2, 9.0),
                    (4, "cdlod_quadtree_3d", 21.4, 26.6),
                    (5, "weather_mesh_3d", 31.4, 37.2)]

    with tempfile.TemporaryDirectory(prefix="opensky_bumpers_") as tmp:
        tmp_dir = Path(tmp)
        opener_mov = tmp_dir / "opener.mov"
        closer_mov = tmp_dir / "closer.mov"
        ex_movs = [tmp_dir / f"{kind}.mov" for _, kind, _, _ in ex_specs]
        render_bumper_clip(ffmpeg, logo, font, opener_mov, "opener", opener_s, FPS,
                           opener_title, opener_sub)
        render_bumper_clip(ffmpeg, logo, font, closer_mov, "closer", closer_s, FPS,
                           "OPENSKY", opener_sub, CREDITS_TEXT)
        for (_, kind, s0, s1), mov in zip(ex_specs, ex_movs):
            render_explainer_clip(ffmpeg, font, mov, kind, max(1.5, s1 - s0), FPS)

        explainers = [(idx, s0, s1) for idx, _, s0, s1 in ex_specs]
        closer_start = max(opener_s + 0.2, seconds - closer_s)
        ovr_base = 3 + len(ex_movs)
        overlay_pngs, overlay_specs = render_caption_overlays(
            tmp_dir, font, captions, opener_s, closer_start, ovr_base
        )
        graph = _build_filter_graph(overlay_specs, seconds, explainers, opener_s, closer_s, cut_times)
        aud_base = ovr_base + len(overlay_pngs)
        graph.append(
            f"[{aud_base}:a]volume=0.72[sim];[{aud_base + 1}:a]volume=0.38[music];"
            "[sim][music]amix=inputs=2:duration=first:dropout_transition=2,"
            "aresample=48000,alimiter=limit=0.95[aout]"
        )
        command = [
            ffmpeg, "-y", "-v", "error", *video_input,
            "-i", str(opener_mov), "-i", str(closer_mov),
            *(arg for m in ex_movs for arg in ("-i", str(m))),
            *(arg for p in overlay_pngs for arg in ("-i", str(p))),
            "-i", str(audio), "-i", str(score),
            "-filter_complex", ";".join(graph),
            "-map", "[vout]", "-map", "[aout]", "-c:v", "libx264",
            "-preset", "medium", "-crf", str(crf), "-r", str(FPS),
            "-c:a", "aac", "-b:a", "256k", "-t", str(seconds),
            "-movflags", "+faststart", str(output),
        ]
        output.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(command, check=True)


def run_preview_bumpers(ffmpeg: str, out_dir: Path, logo: Path, font: Path) -> None:
    """Render a 10-second 1080x1920 60 fps synthetic preview + keyframe PNGs for QA."""
    out_dir.mkdir(parents=True, exist_ok=True)
    save_bumper_preview_frames(
        logo, font, out_dir, "opener", OPENER_S, (0.65, 1.35),
        "OPENSKY", "THE OPEN FLIGHT SIMULATOR",
    )
    save_bumper_preview_frames(
        logo, font, out_dir, "closer", CLOSER_S, (0.90, 2.20),
        "OPENSKY", "FLY IBERIA IN REAL-TIME WEATHER", CREDITS_TEXT,
    )
    save_explainer_preview_frame(font, out_dir / "explainer_flight.png", "flight_forces_3d", 1.5)
    save_explainer_preview_frame(font, out_dir / "explainer_cdlod.png", "cdlod_quadtree_3d", 1.5)
    save_explainer_preview_frame(font, out_dir / "explainer_weather.png", "weather_mesh_3d", 1.5)

    dur = 10
    score = out_dir / "preview_score.wav"
    build_original_music(score, seconds=dur)
    opener_mov = out_dir / "opener.mov"
    closer_mov = out_dir / "closer.mov"
    ex_mov = out_dir / "weather_mesh.mov"
    render_bumper_clip(ffmpeg, logo, font, opener_mov, "opener", OPENER_S, FPS,
                       "OPENSKY", "THE OPEN FLIGHT SIMULATOR")
    render_bumper_clip(ffmpeg, logo, font, closer_mov, "closer", CLOSER_S, FPS,
                       "OPENSKY", "FLY IBERIA IN REAL-TIME WEATHER", CREDITS_TEXT)
    render_explainer_clip(ffmpeg, font, ex_mov, "weather_mesh_3d", 3.4, FPS)

    overlay_pngs, overlay_specs = render_caption_overlays(
        out_dir, font,
        [(OPENER_S + 0.2, dur - CLOSER_S - 0.2, "8-LEVEL WEATHER", "Terrain-coupled clouds & emergent rain", "SOLVER · 10–4500m AGL")],
        OPENER_S, dur - CLOSER_S, start_stream_idx=4,
    )
    graph = _build_filter_graph(
        overlay_specs,
        dur,
        explainers=[(3, 2.9, 6.3)],
    )
    aud_idx = 4 + len(overlay_pngs)
    graph.append(f"[{aud_idx}:a]aresample=48000[aout]")
    out_mp4 = out_dir / "bumper_preview_60fps.mp4"
    cmd = [
        ffmpeg, "-y", "-v", "error",
        "-f", "lavfi", "-i", f"color=c=#1e3a58:s=1080x1920:r={FPS}:d={dur}",
        "-i", str(opener_mov), "-i", str(closer_mov), "-i", str(ex_mov),
        *(arg for p in overlay_pngs for arg in ("-i", str(p))),
        "-i", str(score),
        "-filter_complex", ";".join(graph),
        "-map", "[vout]", "-map", "[aout]", "-c:v", "libx264",
        "-preset", "fast", "-crf", "18", "-r", str(FPS),
        "-c:a", "aac", "-b:a", "192k", "-t", str(dur),
        "-movflags", "+faststart", str(out_mp4),
    ]
    subprocess.run(cmd, check=True)
    print(f"[PROMO-QA] Wrote 60 fps preview mp4 and 3D keyframe PNGs in {out_dir}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path, nargs="?")
    parser.add_argument("output", type=Path, nargs="?")
    parser.add_argument("--score", type=Path)
    parser.add_argument("--font", type=Path, default=DEFAULT_FONT)
    parser.add_argument("--logo", type=Path, default=DEFAULT_LOGO)
    parser.add_argument("--ffmpeg", default=shutil.which("ffmpeg"))
    parser.add_argument("--northern-spain", action="store_true")
    parser.add_argument("--release-037", action="store_true",
                        help="Apply OpenSky 0.3.7 60s showcase titles (P2002 Sierra, 3D trees, shafts, timelapse)")
    parser.add_argument("--sierra-preview", action="store_true",
                        help="Identify the aircraft as the OpenSky P2002 Sierra preview")
    parser.add_argument("--p2002", action="store_true",
                        help="Identify the aircraft as the OpenSky P2002 Sierra")
    parser.add_argument("--crf", type=int, default=18, choices=range(16, 29), metavar="16–28")
    parser.add_argument("--no-captions", action="store_true", help="Omit mid-flight caption cards")
    parser.add_argument("--explainers", action="store_true", help="Overlay mid-screen 3D telemetry explainer cards")
    parser.add_argument("--recording", type=Path, help="Pre-encoded full-resolution video from capture_release_promo.py")
    parser.add_argument("--seconds", type=int, default=SECONDS)
    parser.add_argument("--weather-window", help="Measured Dynamic-weather simulation interval in UTC")
    parser.add_argument("--preview-bumpers", type=Path, help="Render a 7s synthetic 1080x1920 60fps bumper preview")
    args = parser.parse_args()
    if not args.ffmpeg:
        raise RuntimeError("Install ffmpeg to encode the promo.")
    if args.preview_bumpers:
        run_preview_bumpers(args.ffmpeg, args.preview_bumpers.resolve(), args.logo.resolve(), args.font.resolve())
        return
    if not args.capture or not args.output or not args.score or not args.weather_window:
        parser.error("capture, output, --score, and --weather-window are required unless using --preview-bumpers")

    seconds = args.seconds
    build_original_music(args.score, seconds=seconds)
    cut_times = None
    if args.release_037:
        opener_title, opener_sub = "OPENSKY 0.3.7", "NEW TREES · VOLUMETRIC SHAFTS · P2002 SIERRA"
        cut_times = (12.0, 23.0, 35.0, 45.0)
        captions = [] if args.no_captions else [
            (2.8, 11.8, "NEW P2002 SIERRA", "Rotax 912 ULS grass takeoff & glass cockpit", "DYNAMIC CLIMATE · ES-0205 · JUL 2026"),
            (12.2, 22.8, "4K REAL-TIME 3D FORESTS", "Six hero tree species & real-time 4K sun shadows", "F3 ULTRA · SIERRA DE LA DEMANDA · DYNAMIC"),
            (23.2, 34.8, "VOLUMETRIC RAIN & SUN SHAFTS", "3D convective rain curtains & crepuscular god rays", "MANUAL QA STORM CELL · MEDIANO VALLEY"),
            (35.2, 44.8, "10s GROUND WEATHER TIMELAPSE", "Dynamic afternoon convection evolving to sunset", args.weather_window),
            (45.2, max(46.2, seconds - CLOSER_S - 0.2), "FLY ALL OF NORTHERN SPAIN", "P2002 Sierra add-on · 450% Ultra Pyrenees vista", "DYNAMIC CLIMATE · BENASQUE VALLEY · F3 ULTRA"),
        ]
    elif args.northern_spain:
        opener_title, opener_sub = "OPENSKY TERRAIN", "NORTHERN SPAIN · 60 FPS F3 ULTRA"
        s = float(seconds) / 5.0
        opener_dur = 2.0 if seconds < 35 else OPENER_S
        captions = [] if args.no_captions else [
            (opener_dur + 0.2, s - 0.3, "CANTABRIAN COASTLINES", "Sandbars, ports & vessels frame VFR harbor arrivals", ""),
            (s + 0.3, 2 * s - 0.3, "BASQUE TOWNS & FORESTS", "Regional slate roofs & oaks guide low coastal hops", ""),
            (2 * s + 0.3, 3 * s - 0.3, "SCULPTED PICOS CRAGS", "Normal-mapped limestone ridges sharpen valley passes", ""),
            (3 * s + 0.3, 4 * s - 0.3, "GALICIAN RIAS & WEATHER", "Atlantic inlets & Dynamic clouds along coastal routes", args.weather_window),
            (4 * s + 0.3, max(4 * s + 1.5, seconds - 2.6), "MESETA STREET GRIDS", "Distinct stone plazas & roads aid highland navigation", ""),
        ]
    elif args.p2002:
        opener_title, opener_sub = "OPENSKY P2002 SIERRA", "ROTAX 912 ULS · GLASS AP · 60 FPS"
        captions = [] if args.no_captions else [
            (2.8, 9.6, "COLD START & ROTAX 912", "Walkaround, 14V bus & dual A/B ignition startup", ""),
            (10.3, 19.6, "GRASS TAKEOFF & CLIMBOUT", "Calibrated gear & 834 fpm climb clear valleys fast", ""),
            (20.3, 29.6, "GLASS GPS, 2-AXIS AP & FUSES", "Hands-free Cerdanya turn while recovering bus faults", ""),
            (30.3, 39.6, "45°/S ROLL & 360° CANOPY", "Mont-rebei gorge agility with unobstructed bubble view", args.weather_window),
            (40.3, max(41.8, seconds - 3.6), "HIGH-SPEED CRUISE & CANOPY FX", "118 kt Rotax endurance & live rain streaks across glass", ""),
        ]
    else:
        opener_title, opener_sub = "OPENSKY 0.3.7", "THE OPEN FLIGHT SIMULATOR"
        captions = [] if args.no_captions else [
            (2.8, 9.6, "REAL 3D FOREST CANOPIES", "Branched trunks & leaf silhouettes sharpen valley passes", ""),
            (10.3, 19.6, "FFT WAVES & COASTAL GUSTS", "Live Costa Brava swells reveal surface winds offshore", ""),
            (20.3, 29.6, "VOLUMETRIC CANYON ROCK", "Normal-mapped Sil gorge cliffs boost VFR terrain clarity", ""),
            (30.3, 39.6, "GLASS GPS, AP & CITY CACHE", "Lookahead city/PNOA prefetch holds turns in dynamic wx", args.weather_window),
            (40.3, max(41.8, seconds - 3.6), "450% ULTRA LOD & 8-LEVEL WX", "Volumetric clouds & skyline relief span Pedraforca", ""),
        ]
    encode(args.ffmpeg, args.capture.resolve(), args.output.resolve(), args.score.resolve(),
           args.font.resolve(), args.logo.resolve(), captions, args.crf, args.recording,
           opener_title, opener_sub, seconds, include_explainers=args.explainers and not args.no_captions,
           cut_times=cut_times)
    print(f"Finished a {seconds}-second, 1080x1920, 60 fps stereo promo at {args.output}")


if __name__ == "__main__":
    main()
