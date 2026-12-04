#!/usr/bin/env python3
"""Record a full-resolution OpenSky flight with a small temporary frame queue."""

import argparse
import os
import re
import subprocess
import time
from pathlib import Path

from PIL import Image

from finish_50s_promo import FPS, SECONDS


ROOT = Path(__file__).resolve().parents[1]
FRAME_COUNT = FPS * SECONDS
WIDTH, HEIGHT = 1080, 1920
HEADER = f"P6\n{WIDTH} {HEIGHT}\n255\n".encode()
FRAME_BYTES = len(HEADER) + WIDTH * HEIGHT * 3


def wait_for_frame(path, simulator, timeout):
    deadline = time.monotonic() + timeout
    while True:
        try:
            if path.stat().st_size == FRAME_BYTES:
                data = path.read_bytes()
                if data.startswith(HEADER) and len(data) == FRAME_BYTES:
                    return data
        except (FileNotFoundError, PermissionError):
            pass
        if simulator.poll() is not None:
            raise RuntimeError(f"OpenSky exited before writing {path.name}")
        if time.monotonic() > deadline:
            raise RuntimeError(f"OpenSky stopped producing frames at {path.name}")
        time.sleep(0.04)


def record(args):
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    frames = out / "frames"
    intermediate = out / "ungraded.mkv"
    capture_command = [
        str(ROOT / "sim_engine" / "OpenSky.exe"), "--aircraft", args.aircraft,
        "--promo-clip", args.clip, "--promo-seconds", str(SECONDS),
        "--portrait-promo", "--graphics-profile", "ultra", "--autotest", str(out),
    ]
    if args.region:
        capture_command.extend(("--only-region", "--region", args.region))
    encode_command = [
        args.ffmpeg, "-v", "error", "-f", "image2pipe", "-vcodec", "ppm",
        "-framerate", str(FPS), "-i", "pipe:0", "-an", "-c:v", "libx264",
        "-preset", "ultrafast", "-threads", "3", "-crf", "12", "-pix_fmt", "yuv420p",
        str(intermediate),
    ]
    scene_log = out / "capture.log"
    sim_env = os.environ.copy()
    if args.profile_dir:
        sim_env["APPDATA"] = str(args.profile_dir.resolve())
    with scene_log.open("wb") as sim_log, (out / "encode.log").open("wb") as enc_log:
        simulator = subprocess.Popen(capture_command, cwd=ROOT, env=sim_env, stdout=sim_log, stderr=subprocess.STDOUT)
        encoder = None
        try:
            encoder = subprocess.Popen(encode_command, stdin=subprocess.PIPE, stderr=enc_log)
            for n in range(FRAME_COUNT):
                path = frames / f"frame_{n:05d}.ppm"
                data = wait_for_frame(path, simulator, timeout=600 if n == 0 else 90)
                encoder.stdin.write(data)
                if n in (300, 900, 1500, 2100, 2700):
                    Image.frombytes("RGB", (WIDTH, HEIGHT), data[len(HEADER):]).save(out / f"still-{n:04d}.png")
                # This path belongs to the fresh capture directory. The encoder has
                # already accepted the complete frame before we remove the copy.
                for retry in range(20):
                    try:
                        path.unlink()
                        break
                    except PermissionError:
                        if retry == 19:
                            raise
                        time.sleep(0.02)
                if n % 120 == 0:
                    print(f"{args.clip}: {n + 1}/{FRAME_COUNT} frames", flush=True)
                    if sum(1 for _ in frames.glob("frame_*.ppm")) > 250:
                        raise RuntimeError("The encoder fell too far behind the capture")
            encoder.stdin.close()
            if encoder.wait() or simulator.wait():
                raise RuntimeError("Capture or video encoder failed")
        finally:
            if simulator.poll() is None:
                simulator.terminate()
                simulator.wait()
            if encoder is not None and encoder.poll() is None:
                encoder.terminate()
                encoder.wait()
    log = scene_log.read_text(encoding="utf-8", errors="replace")
    wx_frames = sum(int(m.group(1)) for m in re.finditer(r"source=Dynamic climate .* frames=(\d+)", log))
    if wx_frames != 3000:
        raise RuntimeError(f"Expected 3000 Dynamic weather frames in {scene_log}, got {wx_frames}")
    print(f"Recorded {intermediate} with separate native stereo audio", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("clip", choices=("release_037", "northern_spain_10"))
    parser.add_argument("output", type=Path)
    parser.add_argument("--aircraft", default="p2002_sierra")
    parser.add_argument("--region")
    parser.add_argument("--profile-dir", type=Path, help="Override the Windows application data root for the simulator")
    parser.add_argument("--ffmpeg", required=True)
    record(parser.parse_args())


if __name__ == "__main__":
    main()
