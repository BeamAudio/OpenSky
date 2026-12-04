"""Mix original music and single-location titles into a 50-second OpenSky capture."""

import argparse
import math
import shutil
import struct
import subprocess
import wave
from pathlib import Path


RATE = 48000
SECONDS = 50
FPS = 60
CHORDS = (
    (146.83, 185.00, 220.00, 293.66),
    (110.00, 146.83, 174.61, 220.00),
    (98.00, 123.47, 146.83, 196.00),
    (130.81, 164.81, 196.00, 261.63),
    (146.83, 185.00, 220.00, 293.66),
)


def build_original_music(path):
    """Render a low-key original harmony bed with a slow, repeating pulse."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as target:
        target.setnchannels(2)
        target.setsampwidth(2)
        target.setframerate(RATE)
        block = 4800
        total = RATE * SECONDS
        for base in range(0, total, block):
            output = bytearray()
            for index in range(base, min(base + block, total)):
                t = index / RATE
                chord = CHORDS[min(4, int(t / 12.5))]
                envelope = min(1.0, t / 2.8, (SECONDS - t) / 3.2)
                beat_phase = (t % 2.4) / 2.4
                pulse = max(0.0, 1.0 - beat_phase * 1.8) ** 2
                left = 0.0
                right = 0.0
                for note_index, frequency in enumerate(chord):
                    tone = (
                        .58 * math.sin(math.tau * frequency * t) +
                        .18 * math.sin(math.tau * frequency * 2 * t) +
                        .08 * math.sin(math.tau * frequency * 3 * t)
                    )
                    left += tone * (.26 if note_index < 3 else .20)
                    right += tone * (.20 if note_index < 3 else .26)
                top_note = chord[int(t / .6) % 4] * 2
                pluck = math.sin(math.tau * top_note * t) * math.exp(-((t % .6) / .16))
                bass = math.sin(math.tau * chord[0] * .5 * t) * (.13 + .08 * pulse)
                left = (left * .16 + pluck * .035 + bass * .11) * envelope
                right = (right * .16 + pluck * .025 + bass * .11) * envelope
                output.extend(struct.pack(
                    "<hh",
                    max(-32767, min(32767, round(left * 32767))),
                    max(-32767, min(32767, round(right * 32767))),
                ))
            target.writeframesraw(output)
        target.writeframes(b"")


def filter_path(path):
    return str(path.resolve()).replace("\\", "/").replace(":", "\\:")


def filter_text(value):
    return value.replace("\\", "\\\\").replace("'", "\\'").replace(":", "\\:")


def encode(ffmpeg, capture, output, score, font, captions, crf, recording):
    if recording:
        if not recording.is_file():
            raise FileNotFoundError(recording)
        video_input = ["-i", str(recording)]
    else:
        frames = capture / "frames"
        suffix = "png" if (frames / "frame_00000.png").exists() else "ppm"
        count = sum(1 for _ in frames.glob(f"frame_*.{suffix}"))
        if count != SECONDS * FPS:
            raise RuntimeError(f"{capture} has {count} video frames, expected {SECONDS * FPS}")
        video_input = ["-framerate", str(FPS), "-start_number", "0", "-i", str(frames / f"frame_%05d.{suffix}")]
    audio = capture / "cockpit_audio.wav"
    if not audio.is_file():
        raise FileNotFoundError(f"OpenSky did not write in-game audio to {audio}")

    graph = [
        "[0:v]"
        "fade=t=in:st=0:d=0.40:enable='between(t,0,0.40)',"
        "fade=t=out:st=9.75:d=0.25:enable='between(t,9.75,10.00)',"
        "fade=t=in:st=10.00:d=0.25:enable='between(t,10.00,10.25)',"
        "fade=t=out:st=19.75:d=0.25:enable='between(t,19.75,20.00)',"
        "fade=t=in:st=20.00:d=0.25:enable='between(t,20.00,20.25)',"
        "fade=t=out:st=29.75:d=0.25:enable='between(t,29.75,30.00)',"
        "fade=t=in:st=30.00:d=0.25:enable='between(t,30.00,30.25)',"
        "fade=t=out:st=39.75:d=0.25:enable='between(t,39.75,40.00)',"
        "fade=t=in:st=40.00:d=0.25:enable='between(t,40.00,40.25)',"
        "fade=t=out:st=49.35:d=0.65:enable='between(t,49.35,50.00)'[vfade]"
    ]
    current = "[vfade]"
    for index, (start, end, headline, detail, metadata) in enumerate(captions):
        painted = f"[title_bg_{index}]"
        box_height = 228 if metadata else 190
        graph.append(
            f"{current}drawbox=x=70:y=320:w=940:h={box_height}:color=0x08131dae:t=fill:"
            f"enable='between(t,{start:.3f},{end:.3f})'{painted}"
        )
        head = f"[headline_{index}]"
        graph.append(
            f"{painted}drawtext=fontfile='{filter_path(font)}':text='{filter_text(headline)}':"
            f"fontsize=70:fontcolor=white:borderw=2:bordercolor=0x07111c:"
            f"x=(w-text_w)/2:y=342:enable='between(t,{start:.3f},{end:.3f})'{head}"
        )
        detail_out = f"[caption_{index}]"
        graph.append(
            f"{head}drawtext=fontfile='{filter_path(font)}':text='{filter_text(detail)}':"
            f"fontsize=36:fontcolor=0xa9d9ed:borderw=1:bordercolor=0x07111c:"
            f"x=(w-text_w)/2:y=433:enable='between(t,{start:.3f},{end:.3f})'{detail_out}"
        )
        if metadata:
            metadata_out = f"[metadata_{index}]"
            graph.append(
                f"{detail_out}drawtext=fontfile='{filter_path(font)}':text='{filter_text(metadata)}':"
                f"fontsize=28:fontcolor=white:borderw=1:bordercolor=0x07111c:"
                f"x=(w-text_w)/2:y=479:enable='between(t,{start:.3f},{end:.3f})'{metadata_out}"
            )
            current = metadata_out
        else:
            current = detail_out
    credits_bg = "[credits_bg]"
    credit_text = filter_text(
        "IGN PNOA (CC BY 4.0)  ·  OpenStreetMap (ODbL 1.0)  ·  JSBSim (LGPL)"
    )
    graph.append(
        f"{current}drawbox=x=34:y=1800:w=1012:h=68:color=0x08131dae:t=fill{credits_bg}"
    )
    credits = "[credits]"
    graph.append(
        f"{credits_bg}drawtext=fontfile='{filter_path(font)}':"
        f"text='{credit_text}':"
        f"fontsize=26:fontcolor=white:borderw=1:bordercolor=0x07111c:"
        f"x=(w-text_w)/2:y=1819{credits}"
    )
    graph.append(f"{credits}format=yuv420p[vout]")
    graph.append(
        "[1:a]volume=0.80[sim];[2:a]volume=0.22[music];"
        "[sim][music]amix=inputs=2:duration=first:dropout_transition=2,"
        "aresample=48000,alimiter=limit=0.94[aout]"
    )
    command = [
        ffmpeg, "-y", "-v", "error", *video_input,
        "-i", str(audio), "-i", str(score), "-filter_complex", ";".join(graph),
        "-map", "[vout]", "-map", "[aout]", "-c:v", "libx264",
        "-preset", "medium", "-crf", str(crf), "-r", str(FPS),
        "-c:a", "aac", "-b:a", "256k", "-t", str(SECONDS),
        "-movflags", "+faststart", str(output),
    ]
    output.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(command, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--score", type=Path, required=True)
    parser.add_argument("--font", type=Path, required=True)
    parser.add_argument("--ffmpeg", default=shutil.which("ffmpeg"))
    parser.add_argument("--northern-spain", action="store_true")
    parser.add_argument("--sierra-preview", action="store_true",
                        help="Identify the aircraft as the OpenSky P2002 Sierra preview")
    parser.add_argument("--p2002", action="store_true",
                        help="Identify the aircraft as the OpenSky P2002 Sierra")
    parser.add_argument("--crf", type=int, default=18, choices=range(16, 29), metavar="16–28")
    parser.add_argument("--recording", type=Path, help="Pre-encoded full-resolution video from capture_release_promo.py")
    parser.add_argument("--weather-window", required=True,
                        help="Measured Dynamic-weather simulation interval in UTC")
    args = parser.parse_args()
    if not args.ffmpeg:
        raise RuntimeError("Install ffmpeg to encode the promo.")
    build_original_music(args.score)
    aircraft_line = (
        "OpenSky P2002 Sierra · F3 Ultra · ~500 m AGL"
        if args.p2002
        else ("P2002 Sierra preview · F3 Ultra · ~500 m AGL" if args.sierra_preview else None)
    )
    if args.northern_spain:
        places = (
            ("NORTHERN SPAIN PACK", aircraft_line or "F3 Ultra · ~500 m AGL · Santander, Cantabria", ""),
            ("BASQUE COAST", "San Sebastian & Atlantic cliffs · F3 Ultra", ""),
            ("PICOS DE EUROPA", "Covadonga & Cantabrian peaks · 450 pct LOD", ""),
            ("DYNAMIC WEATHER", "Live regional climate · Rias Baixas, Galicia", args.weather_window),
            ("CASTILLA Y LEON", "Segovia & five northern packs to explore", ""),
        )
    else:
        places = (
            ("OPENSKY 0.3.7", aircraft_line or "F3 Ultra · ~500 m AGL · Zaragoza Historic Center", ""),
            ("HUESCA CITY", "Cathedral & historic streets · 450 pct Terrain LOD", ""),
            ("JACA CITADEL", "Pyrenees gateway city · F3 Ultra architecture", ""),
            ("ACCURATE WEATHER", "Dynamic regional weather · Embalse de Mediano", args.weather_window),
            ("CASTEJON DE SOS", "Pyrenees valley & open world VFR", ""),
        )
    captions = [
        (SECONDS * i / len(places), SECONDS * (i + 1) / len(places), *place)
        for i, place in enumerate(places)
    ]
    encode(args.ffmpeg, args.capture.resolve(), args.output.resolve(), args.score.resolve(),
           args.font.resolve(), captions, args.crf, args.recording)
    print(f"Finished a 50-second, 1080×1920, 60 fps stereo promo at {args.output}")


if __name__ == "__main__":
    main()
