"""Mix original 124 BPM music, animated OpenSky logo bumpers, and kinetic titles into a 60 fps vertical promo."""

import argparse
import math
import shutil
import subprocess
import tempfile
import wave
from pathlib import Path

import numpy as np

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
    for cut_t in (1.0, 10.0, 20.0, 30.0, 40.0, max(1.5, seconds - CLOSER_S)):
        if cut_t < seconds:
            dt = cut_t - t
            sweep = np.where((dt > 0.0) & (dt < 0.85), (1.0 - dt / 0.85) ** 2, 0.0)
            impact = np.where((t >= cut_t) & (t < cut_t + 0.6), np.exp(-(t - cut_t) * 6.5), 0.0)
            riser += noise * sweep * 0.14 + np.sin(2.0 * math.pi * 55.0 * np.maximum(0.0, t - cut_t)) * impact * 0.22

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


def _build_filter_graph(font: Path, captions: list, seconds: int,
                        explainers: list[tuple[int, float, float]] = (),
                        opener_s: float = OPENER_S, closer_s: float = CLOSER_S) -> list[str]:
    cut_fades = [
        f"fade=t=out:st={c - 0.14:.2f}:d=0.14:enable='between(t,{c - 0.14:.2f},{c:.2f})',"
        f"fade=t=in:st={c:.2f}:d=0.14:enable='between(t,{c:.2f},{c + 0.14:.2f})'"
        for c in (seconds * i / 5.0 for i in range(1, 5)) if c < seconds - closer_s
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
    for idx, (start, end, headline, detail, metadata) in enumerate(captions):
        c_start = max(start, opener_s + 0.20)
        c_end = min(end, closer_start - 0.20)
        if c_end - c_start < 1.1:
            continue
        box_h = 152 if metadata else 120
        pill = f"[pill_{idx}]"
        bar = f"[bar_{idx}]"
        head = f"[head_{idx}]"
        det = f"[det_{idx}]"
        graph.append(
            f"{current}drawbox=x=56:y=148:w=968:h={box_h}:color=0x0a111998:t=fill:"
            f"enable='between(t,{c_start:.3f},{c_end:.3f})'{pill}"
        )
        graph.append(
            f"{pill}drawbox=x=56:y=148:w=6:h={box_h}:color=0x3da0ffff:t=fill:"
            f"enable='between(t,{c_start:.3f},{c_end:.3f})'{bar}"
        )
        y_slide = f"168+16*max(0,1-(t-{c_start:.3f})/0.20)"
        graph.append(
            f"{bar}drawtext=fontfile='{filter_path(font)}':text='{filter_text(headline)}':"
            f"fontsize=50:fontcolor=white:borderw=2:bordercolor=0x07111c:"
            f"x=84:y='{y_slide}':enable='between(t,{c_start:.3f},{c_end:.3f})'{head}"
        )
        graph.append(
            f"{head}drawtext=fontfile='{filter_path(font)}':text='{filter_text(detail)}':"
            f"fontsize=28:fontcolor=0xa9ccf2:borderw=1:bordercolor=0x07111c:"
            f"x=84:y=226:enable='between(t,{c_start:.3f},{c_end:.3f})'{det}"
        )
        if metadata:
            meta = f"[meta_{idx}]"
            graph.append(
                f"{det}drawtext=fontfile='{filter_path(font)}':text='{filter_text(metadata)}':"
                f"fontsize=22:fontcolor=0xd8a85c:borderw=1:bordercolor=0x07111c:"
                f"x=84:y=262:enable='between(t,{c_start:.3f},{c_end:.3f})'{meta}"
            )
            current = meta
        else:
            current = det

    # Persistent bottom credits during flight (closer carries its own styled credits)
    cred_bg = "[cred_bg]"
    cred_txt = "[cred_txt]"
    graph.append(
        f"{current}drawbox=x=34:y=1806:w=1012:h=60:color=0x0a1119b8:t=fill:"
        f"enable='between(t,{opener_s:.3f},{closer_start:.3f})'{cred_bg}"
    )
    graph.append(
        f"{cred_bg}drawtext=fontfile='{filter_path(font)}':text='{filter_text(CREDITS_TEXT)}':"
        f"fontsize=25:fontcolor=white:borderw=1:bordercolor=0x07111c:"
        f"x=(w-text_w)/2:y=1823:enable='between(t,{opener_s:.3f},{closer_start:.3f})'{cred_txt}"
    )
    graph.append(f"{cred_txt}format=yuv420p[vout]")
    return graph


def encode(ffmpeg: str, capture: Path, output: Path, score: Path, font: Path, logo: Path,
           captions: list, crf: int, recording: Path | None, opener_title: str, opener_sub: str,
           seconds: int = SECONDS, include_explainers: bool = True) -> None:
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
        graph = _build_filter_graph(font, captions, seconds, explainers, opener_s, closer_s)
        aud_base = 3 + len(ex_movs)
        graph.append(
            f"[{aud_base}:a]volume=0.72[sim];[{aud_base + 1}:a]volume=0.38[music];"
            "[sim][music]amix=inputs=2:duration=first:dropout_transition=2,"
            "aresample=48000,alimiter=limit=0.95[aout]"
        )
        command = [
            ffmpeg, "-y", "-v", "error", *video_input,
            "-i", str(opener_mov), "-i", str(closer_mov),
            *(arg for m in ex_movs for arg in ("-i", str(m))),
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

    graph = _build_filter_graph(
        font,
        [(OPENER_S + 0.2, dur - CLOSER_S - 0.2, "8-LEVEL WEATHER", "Terrain-coupled clouds & emergent rain", "SOLVER · 10–4500m AGL")],
        dur,
        explainers=[(3, 2.9, 6.3)],
    )
    graph.append("[4:a]aresample=48000[aout]")
    out_mp4 = out_dir / "bumper_preview_60fps.mp4"
    cmd = [
        ffmpeg, "-y", "-v", "error",
        "-f", "lavfi", "-i", f"color=c=#1e3a58:s=1080x1920:r={FPS}:d={dur}",
        "-i", str(opener_mov), "-i", str(closer_mov), "-i", str(ex_mov), "-i", str(score),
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
    aircraft_line = (
        "OpenSky P2002 Sierra · F3 Ultra · ~500 m AGL"
        if args.p2002
        else ("P2002 Sierra preview · F3 Ultra · ~500 m AGL" if args.sierra_preview else None)
    )
    if args.northern_spain:
        opener_title, opener_sub = "OPENSKY TERRAIN", "NORTHERN SPAIN · 60 FPS F3 ULTRA"
        captions = [] if args.no_captions else [
            (2.5, 5.9, "NORTHERN SPAIN PACK 1.0", aircraft_line or "Cantabria · Asturias · Basque · Galicia · Castilla", ""),
            (min(seconds - 2.8, 12.2), min(seconds - 2.4, 15.8), "DYNAMIC WEATHER · F3 ULTRA", "Rias Baixas regional climate · 60 fps", args.weather_window),
        ]
    else:
        opener_title, opener_sub = "OPENSKY", "THE OPEN FLIGHT SIMULATOR"
        captions = [] if args.no_captions else [
            (3.2, 7.0, "OPENSKY 0.3.7", aircraft_line or "Volumetric Rock · FFT Water · 8-Level Weather", ""),
            (min(seconds - 4.0, 22.0), min(seconds - 3.6, 26.2), "DYNAMIC WEATHER & 2-AXIS AP", "Mediano & Zaragoza · Dynamic Climate", args.weather_window),
        ]
    encode(args.ffmpeg, args.capture.resolve(), args.output.resolve(), args.score.resolve(),
           args.font.resolve(), args.logo.resolve(), captions, args.crf, args.recording,
           opener_title, opener_sub, seconds, include_explainers=args.explainers and not args.no_captions)
    print(f"Finished a {seconds}-second, 1080x1920, 60 fps stereo promo at {args.output}")


if __name__ == "__main__":
    main()
