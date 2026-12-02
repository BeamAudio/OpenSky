#!/usr/bin/env python3
"""Render the published OpenSky World weather map with NumPy and Pillow."""

import argparse
import csv
import math
import os
import shutil
import subprocess
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageOps


ROOT = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT = 1080, 1920
MAP_X, MAP_Y, MAP_W, MAP_H = 42, 442, 996, 776
PROTOTYPE_MAP_W, PROTOTYPE_MAP_H = 684, 533
FONT = ROOT / "game/assets/ui/LeagueSpartan[wght].ttf"
OUTPUT_FPS = 60
INITIAL_HOLD_SECONDS = 8
PROTOTYPE_SOURCE = "Python prototype"


def read_table(path, delimiter=","):
    with path.open(newline="", encoding="utf-8") as file:
        return list(csv.DictReader(file, delimiter=delimiter))


def texture_coordinates(u, v, width, height):
    """Translate normalized GL texture coordinates into a clamped bilinear lookup."""
    x = np.clip(u * width - 0.5, 0, width - 1)
    y = np.clip(v * height - 0.5, 0, height - 1)
    x0, y0 = x.astype(np.intp), y.astype(np.intp)
    return (x0, y0, np.minimum(x0 + 1, width - 1), np.minimum(y0 + 1, height - 1),
            (x - x0).astype(np.float32)[..., None], (y - y0).astype(np.float32)[..., None])


def sample_texture(pixels, coords):
    x0, y0, x1, y1, fx, fy = coords
    low = pixels[y0, x0] * (1 - fx) + pixels[y0, x1] * fx
    high = pixels[y1, x0] * (1 - fx) + pixels[y1, x1] * fx
    return low * (1 - fy) + high * fy


def smoothstep(low, high, value):
    x = np.clip((value - low) / (high - low), 0, 1)
    return x * x * (3 - 2 * x)


def mix(base, overlay, alpha):
    return base + (np.asarray(overlay, dtype=np.float32) - base) * alpha[..., None]


def map_projection(latitude, longitude, zoom, width=MAP_W, height=MAP_H):
    # The World backdrop uses an orthographic globe and a normalized radius of .46.
    x = ((np.arange(width) + 0.5) / width - 0.5) * (width / height) / (0.46 * zoom)
    y = (0.5 - (np.arange(height) + 0.5) / height) / (0.46 * zoom)
    x, y = np.meshgrid(x, y)
    radius = x * x + y * y
    z = np.sqrt(np.maximum(0, 1 - radius))
    angle = math.radians(latitude)
    lat = np.arcsin(np.clip(y * math.cos(angle) + z * math.sin(angle), -1, 1))
    lon = math.radians(longitude) + np.arctan2(x, z * math.cos(angle) - y * math.sin(angle))
    return (np.degrees(lat).astype(np.float32), ((np.degrees(lon) + 180) % 360 - 180).astype(np.float32),
            radius <= 1)


def bounds_uv(lat, lon, row):
    west, south, east, north = (float(row[key]) for key in ("west", "south", "east", "north"))
    return (lon - west) / (east - west), (lat - south) / (north - south)


def terrain_backdrop(lat, lon, globe, regions, seamless_ocean=False):
    land_mask = np.asarray(Image.open(ROOT / "game/assets/ui/globe_land.png").convert("L"),
                           dtype=np.float32)[..., None] / 255
    land = sample_texture(land_mask, texture_coordinates((lon + 180) / 360, (90 - lat) / 180,
                                                        land_mask.shape[1], land_mask.shape[0]))[..., 0]
    coast = 1 - smoothstep(.02, .28, np.abs(land - .5))
    background = mix(np.array([.116, .137, .159], dtype=np.float32), (.37, .41, .45), land)
    background += .052 * coast[..., None]
    covered = np.zeros_like(globe)
    painted = np.zeros_like(globe)
    relief_base = mix(np.array([.072, .29, .34], dtype=np.float32), (.20, .49, .38), land)
    if seamless_ocean:
        background = mix(np.array([.072, .29, .34], dtype=np.float32), (.24, .33, .29), land)
    # Installed-pack order selects the first available relief in an overlap.
    for region in regions:
        u, v = bounds_uv(lat, lon, region)
        coverage = globe & (u >= 0) & (u <= 1) & (v >= 0) & (v <= 1)
        covered |= coverage
        mask = coverage & ~painted
        path = Path(region["relief"])
        if not np.any(mask) or not path.is_file():
            continue
        with Image.open(path) as file:
            relief = np.asarray(file.convert("RGBA"), dtype=np.float32) / 255
        rgba = sample_texture(relief, texture_coordinates(u[mask], 1 - v[mask], relief.shape[1], relief.shape[0]))
        relief_base[mask] = mix(relief_base[mask], rgba[:, :3], rgba[:, 3] * land[mask])
        painted |= mask
    background[covered] = relief_base[covered]
    background[~globe] = (.023, .042, .061)
    return background


def weather_layer(base, grid, coords, coverage, rain_levels, trace_opacity_limit):
    # Channels 0 and 1 retain ENU wind. The native palette matches frontend.frag.
    wx = sample_texture(grid[..., 2:].astype(np.float32), coords)
    cloud, rain = wx[..., 0], wx[..., 1]
    rgb = mix(base, (.89, .93, .97), .65 * np.clip(cloud, 0, 1) * coverage)
    return rain_layer(rgb, rain, coverage, rain_levels, trace_opacity_limit)


def rain_layer(base, rain, coverage, rain_levels, trace_opacity_limit):
    light, moderate, heavy = rain_levels
    rain_color = mix(np.array([.17, .71, .56], dtype=np.float32), (.98, .76, .20), smoothstep(light, moderate, rain))
    rain_color = mix(rain_color, (.94, .24, .28), smoothstep(moderate, heavy, rain))
    rain_alpha = (.30 * smoothstep(.05, trace_opacity_limit, rain) +
                  .38 * smoothstep(trace_opacity_limit, moderate * .8125, rain) +
                  .17 * smoothstep(moderate, heavy, rain))
    rgb = mix(base, rain_color, rain_alpha * coverage)
    return Image.fromarray(np.rint(np.clip(rgb, 0, 1) * 255).astype(np.uint8))


def cloud_layer(base, cloud, coverage):
    # Shade the resolved condensate field along its gradients to bring out cloud
    # edges. No rain values enter the cloud opacity or edge shading.
    dy, dx = np.gradient(cloud)
    light = 0.05 * np.tanh(25 * (dx - dy))
    white = np.clip(np.array([.88, .93, .98], dtype=np.float32) + light[..., None], 0, 1)
    alpha = -np.expm1(-2.8 * cloud) * coverage
    rgb = mix(base * .65, white, alpha)
    return Image.fromarray(np.rint(np.clip(rgb, 0, 1) * 255).astype(np.uint8))


def airfield_markers(markers, center_lat, center_lon, zoom):
    lat0 = math.radians(center_lat)
    scale = MAP_H * .46 * zoom
    for marker in markers:
        lat = math.radians(float(marker["latitude"]))
        dlon = math.radians(float(marker["longitude"]) - center_lon)
        if math.sin(lat0) * math.sin(lat) + math.cos(lat0) * math.cos(lat) * math.cos(dlon) <= 0:
            continue
        x = MAP_X + MAP_W / 2 + scale * math.cos(lat) * math.sin(dlon)
        y = MAP_Y + MAP_H / 2 - scale * (math.cos(lat0) * math.sin(lat) -
                                        math.sin(lat0) * math.cos(lat) * math.cos(dlon))
        if MAP_X + 4 < x < MAP_X + MAP_W - 4 and MAP_Y + 4 < y < MAP_Y + MAP_H - 4:
            yield int(x), int(y), marker["id"]


def font(size, weight=400):
    face = ImageFont.truetype(str(FONT), size)
    face.set_variation_by_axes([weight])
    return face


def elapsed(seconds):
    hours, seconds = divmod(int(seconds), 3600)
    minutes, seconds = divmod(seconds, 60)
    return f"{hours:02}:{minutes:02}:{seconds:02}"


def draw_initial_conditions(sample, grid, fonts):
    frame = Image.new("RGB", (WIDTH, HEIGHT), "#09131c")
    draw = ImageDraw.Draw(frame)
    small, body, title, big = fonts
    bright, muted, accent = "#ebf5f4", "#9ab0bb", "#a9eec1"
    prototype = sample["source"] == PROTOTYPE_SOURCE

    def stat(x, y, value, label):
        draw.text((x, y), value, font=title, fill=bright)
        draw.text((x, y + 65), label, font=small, fill=muted)

    draw.text((42, 160), "OPENSKY VFR 0.3.5", font=body, fill=accent)
    draw.text((42, 218), "Initial conditions", font=big, fill=bright)
    draw.text((44, 315), sample["utc"], font=body, fill=bright)
    draw.text((44, 372), f"{sample['source']}  •  Synthetic Iberian setup", font=body, fill=muted)
    for y in (470, 994, 1252):
        draw.line((42, y, 1038, y), fill="#355565", width=2)
    draw.text((42, 516), "Sea-level background air", font=body, fill=accent)
    stat(42, 603, f"{float(sample['background_oat_sl_c']):.1f} °C", "Temperature")
    stat(376, 603, f"{float(sample['background_dewpoint_sl_c']):.1f} °C", "Dew point")
    if "background_qnh_hpa" in sample:
        stat(714, 603, f"{float(sample['background_qnh_hpa']):.1f}", "QNH (hPa)")
    wind = float(sample["background_wind_from_deg"])
    speed = float(sample["background_wind_mps"])
    stat(42, 785, f"{speed:.1f} m/s from {wind:.0f}°", "10 m background wind")
    if prototype:
        draw.text((42, 1038), "Starting land moisture", font=body, fill=accent)
        stat(42, 1112, f"{float(grid['initial_soil_mm']):g} mm", "Water stored in the soil")
    else:
        draw.text((42, 1038), "Starting air-mass weights", font=body, fill=accent)
        stat(42, 1112, f"{float(sample['atlantic_influence']):.1%}", "Atlantic")
        stat(376, 1112, f"{float(sample['north_african_influence']):.1%}", "North African")
        stat(714, 1112, f"{float(sample['mediterranean_influence']):.1%}", "Mediterranean")
    draw.text((42, 1298), "First published map", font=body, fill=accent)
    stat(42, 1374, f"{float(sample['cloud_percent']):.1f}%", "Regional cloud cover")
    stat(505, 1374, f"{float(sample['mean_rain_mm_h']):.2f}", "Mean surface rain (mm/h)")
    seed = int(grid.get("solver_seed", 0x1725))
    mesh = f"{grid['width']} × {grid['height']} × {grid.get('levels', 8)} layers"
    draw.text((42, 1594), f"Seed 0x{seed:04X}  •  {mesh}", font=body, fill=bright)
    substep = float(grid.get("substep_seconds", 30 if float(grid["step"]) > .25 else .25))
    draw.text((42, 1662), f"{substep:g} s solver step  •  Bundled terrain and coastline",
              font=small, fill=muted)
    return frame


def draw_split_fields(cloud_map, rain_map, sample, grid, fonts, duration, rain_levels, interval, playback_rate):
    frame = Image.new("RGB", (WIDTH, HEIGHT), "#09131c")
    draw = ImageDraw.Draw(frame)
    small, body, title, big = fonts
    bright, muted, accent = "#ebf5f4", "#9ab0bb", "#a9eec1"
    solved = float(sample["solved_seconds"])
    prototype = sample["source"] == PROTOTYPE_SOURCE
    seconds_per_day = float(grid.get("seconds_per_day", 18000))
    day_count = math.ceil(duration / seconds_per_day)
    day = min(int(solved // seconds_per_day) + 1, day_count)

    draw.text((42, 105), "OPENSKY VFR 0.3.5", font=body, fill=accent)
    draw.text((42, 161), "Weather over Iberia", font=big, fill=bright)
    subtitle = "Standalone Python prototype" if prototype else "Dynamic climate  •  Published OpenSky fields"
    draw.text((42, 253), subtitle, font=body, fill=muted)
    draw.text((42, 320), f"Day {day} of {day_count}", font=body, fill=accent)
    draw.text((1038, 320), sample["utc"], font=body, fill=bright, anchor="ra")

    def panel(label, image, y):
        draw.text((42, y), label, font=title, fill=bright)
        map_y = y + 71
        frame.paste(image, (42, map_y))
        draw.rectangle((41, map_y - 1, 42 + PROTOTYPE_MAP_W, map_y + PROTOTYPE_MAP_H), outline="#355565")

    def stat(y, value, label, unit='%'):
        draw.text((770, y), f"{float(sample[value]):.1f}{unit}", font=title, fill=bright)
        draw.text((770, y + 68), label, font=small, fill=muted)

    panel("Cloud cover", cloud_map, 395)
    stat(514, "cloud_percent", "Mean cloud cover")
    stat(673, "cloud_without_rain_percent", "Cloud without rain")
    draw.text((770, 799), "Cover ≥ 35%", font=small, fill=muted)
    draw.text((770, 837), "Rain < 0.2 mm/h", font=small, fill=muted)

    panel("Surface rain", rain_map, 1024)
    land_field = "land_rain_02mmh_percent" if prototype else "land_rain_1mmh_percent"
    stat(1125, land_field, "Land ≥ 0.2 mm/h" if prototype else "Land ≥ 1 mm/h")
    stat(1284, "peak_rain_mm_h", "Peak rain (mm/h)", unit="")
    draw.text((770, 1441), "Rain rate (mm/h)", font=small, fill=muted)
    for y, color, value in zip((1486, 1532, 1578), ("#2bb58f", "#fac233", "#f03d47"), rain_levels):
        draw.rectangle((770, y + 4, 795, y + 29), fill=color)
        draw.text((812, y), f"{value:g}" + ("+" if value == rain_levels[-1] else ""), font=small, fill=bright)

    draw.text((42, 1671), "T+" + elapsed(solved), font=body, fill=accent)
    cadence = f"{interval / 60:g} solver min/sample  •  {1 / playback_rate:g} s playback"
    draw.text((1038, 1678), cadence, font=small, fill=muted, anchor="ra")
    y = 1732
    draw.line((42, y, 1038, y), fill="#355565", width=5)
    draw.line((42, y, 42 + (1038 - 42) * solved / duration, y), fill=accent, width=5)
    for day_index in range(1, day_count):
        x = 42 + (1038 - 42) * day_index * seconds_per_day / duration
        draw.line((x, y - 10, x, y + 10), fill=muted, width=2)
    credits = "Terrain and coastline from NOAA NCEI ETOPO 2022" if prototype else "Map relief © IGN España  •  Flight dynamics by JSBSim"
    draw.text((42, 1774), credits, font=small, fill=muted)
    return frame


def draw_frame(map_image, markers, sample, grid, fonts, duration, interval, engine_view, playback_rate, rain_levels):
    frame = Image.new("RGB", (WIDTH, HEIGHT), "#09131c")
    frame.paste(map_image, (MAP_X, MAP_Y))
    draw = ImageDraw.Draw(frame)
    small, body, title, big = fonts
    bright, muted, accent = "#ebf5f4", "#9ab0bb", "#a9eec1"
    draw.text((42, 160), "OPENSKY VFR 0.3.5", font=body, fill=accent)
    draw.text((42, 218), "Weather over Iberia", font=big, fill=bright)
    view = "In-game World map" if engine_view else "Solver snapshots rendered in Python"
    draw.text((44, 315), f"Dynamic climate  •  {view}", font=body, fill=muted)
    solved = float(sample["solved_seconds"])
    seconds_per_day = float(grid.get("seconds_per_day", 18000))
    day_count = math.ceil(duration / seconds_per_day)
    if day_count > 1:
        day = min(int(solved // seconds_per_day) + 1, day_count)
        draw.text((44, 377), f"Day {day} of {day_count}", font=body, fill=accent)
    draw.rectangle((MAP_X - 1, MAP_Y - 1, MAP_X + MAP_W, MAP_Y + MAP_H), outline="#355565")
    for x, y, identifier in markers:
        if identifier == grid["airport"]:
            draw.rectangle((x + 8, y - 20, x + 132, y + 20), fill="#09131c")
            draw.text((x + 14, y - 12), identifier, font=small, fill=bright)
            draw.rectangle((x - 5, y - 5, x + 5, y + 5), fill="#ffc28e")
        else:
            draw.ellipse((x - 2, y - 2, x + 2, y + 2), fill=accent, outline="#1c473d")
    draw.text((42, 1244), "White cloud  •  Surface rain (mm/h)", font=small, fill=bright)
    rain_labels = (f"{rain_levels[0]:g}", f"{rain_levels[1]:g}", f"{rain_levels[2]:g}+")
    for x, color, value in zip((548, 688, 790), ("#2bb58f", "#fac233", "#f03d47"), rain_labels):
        draw.rectangle((x, 1248, x + 26, 1273), fill=color)
        draw.text((x + 36, 1244), value, font=small, fill=bright)

    draw.text((42, 1330), "T+" + elapsed(solved), font=title, fill=accent)
    draw.text((1038, 1341), sample["utc"], font=body, fill=muted, anchor="ra")
    draw.line((42, 1408, 1038, 1408), fill="#355565", width=5)
    draw.line((42, 1408, 42 + (1038 - 42) * solved / duration, 1408), fill=accent, width=5)
    for day in range(1, day_count):
        x = 42 + (1038 - 42) * day * seconds_per_day / duration
        draw.line((x, 1398, x, 1418), fill="#9ab0bb", width=2)
    draw.text((42, 1455), f"{float(sample['cloud_percent']):.1f}%", font=title, fill=bright)
    draw.text((44, 1517), "Regional cloud cover", font=small, fill=muted)
    draw.text((505, 1455), f"{float(sample['land_rain_1mmh_percent']):.1f}%", font=title, fill=bright)
    draw.text((507, 1517), "Land with rain ≥ 1 mm/h", font=small, fill=muted)
    step = float(grid["step"])
    method = f"{float(grid.get('substep_seconds', 30 if step > .25 else .25)):g} s solver steps"
    draw.text((42, 1604), f"{elapsed(interval)} between samples  •  {method}", font=small, fill=muted)
    draw.text((42, 1651), f"Playback holds each sample for {1/playback_rate:g} s", font=small, fill=muted)
    draw.text((42, 1698), "Map relief © IGN España  •  Flight dynamics by JSBSim", font=small, fill=muted)
    return frame


def synthesize_weather_audio(samples, playback_rate, out_wav, intro_seconds=0):
    import wave
    sr = 48000
    hold_s = 2.0
    total_s = intro_seconds + len(samples) / float(playback_rate) + hold_s
    n_audio = int(round(total_s * sr))
    sample_t = np.maximum(0, (np.arange(n_audio, dtype=np.float64) / sr - intro_seconds) * playback_rate)
    winds = np.array([float(r.get("background_wind_mps", 4.0)) for r in samples], dtype=np.float64)
    rains = np.array([float(r.get("mean_rain_mm_h", 0.0)) for r in samples], dtype=np.float64)
    idx = np.arange(len(samples), dtype=np.float64)
    wind_env = np.clip(np.interp(sample_t, idx, winds) / 14.0, 0.12, 1.0)
    rain_env = np.clip(np.interp(sample_t, idx, rains) / 2.2, 0.0, 1.0)

    rng = np.random.default_rng(0x1725)
    raw_l = rng.normal(0.0, 1.0, n_audio)
    raw_r = rng.normal(0.0, 1.0, n_audio)
    wind_k = np.hanning(65)
    wind_k /= wind_k.sum()
    rain_k = np.hanning(9)
    rain_k /= rain_k.sum()

    wl = np.convolve(raw_l, wind_k, mode="same")
    wr = np.convolve(raw_r, wind_k, mode="same")
    rl = np.convolve(raw_l, rain_k, mode="same") - wl
    rr = np.convolve(raw_r, rain_k, mode="same") - wr

    # Soft harmonic C major / minor ambient drone subtly anchored to wind strength
    t = np.arange(n_audio, dtype=np.float64) / sr
    drone = (0.55 * np.sin(2.0 * math.pi * 110.0 * t) +
             0.30 * np.sin(2.0 * math.pi * 164.81 * t) +
             0.15 * np.sin(2.0 * math.pi * 220.0 * t)) * (0.018 + 0.012 * wind_env)

    left = wl * (0.14 * wind_env) + rl * (0.08 * rain_env) + drone
    right = wr * (0.14 * wind_env) + rr * (0.08 * rain_env) + drone
    fade_n = min(n_audio // 4, int(0.35 * sr))
    fade_in = np.linspace(0.0, 1.0, fade_n)
    fade_out = np.linspace(1.0, 0.0, fade_n)
    left[:fade_n] *= fade_in
    right[:fade_n] *= fade_in
    left[-fade_n:] *= fade_out
    right[-fade_n:] *= fade_out

    stereo = np.stack([left, right], axis=1)
    stereo = np.clip(stereo * 32767.0, -32767.0, 32767.0).astype("<i2")
    with wave.open(str(out_wav), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(stereo.tobytes())


def render_video(output, ffmpeg, zoom, engine_view, playback_rate=4, prototype=False, separate_fields=False):
    source_dir = output / ("python" if prototype else "native")
    grid, = read_table(source_dir / "grid.tsv", "\t")
    samples = read_table(source_dir / "samples.csv")
    if len(samples) < 2:
        raise ValueError("The capture needs at least two published samples.")
    times = np.array([float(sample["simulation_seconds"]) for sample in samples])
    interval = times[1] - times[0]
    source = PROTOTYPE_SOURCE if prototype else "Dynamic climate"
    if (times[0] != 0 or interval <= 0 or np.any(np.diff(times) != interval) or
            any(float(row["solved_seconds"]) != time or row["source"] != source
                for row, time in zip(samples, times))):
        raise ValueError(f"The capture must contain evenly spaced {source} solver samples.")
    width, height = int(grid["width"]), int(grid["height"])
    raw = source_dir / "map.f16"
    if raw.stat().st_size != len(samples) * height * width * 4 * 2:
        raise ValueError("The weather field data and the sample table differ in length.")
    split = prototype or separate_fields
    if engine_view:
        markers = ()
    else:
        data = np.memmap(raw, mode="r", dtype="<f2", shape=(len(samples), height, width, 4))
        if zoom is None:
            center_lat = 0.5 * (float(grid["south"]) + float(grid["north"]))
            center_lon = 0.5 * (float(grid["west"]) + float(grid["east"]))
            zoom = 12.0
        else:
            center_lat, center_lon = float(grid["latitude"]), float(grid["longitude"])
        map_size = (PROTOTYPE_MAP_W, PROTOTYPE_MAP_H) if split else (MAP_W, MAP_H)
        lat, lon, globe = map_projection(center_lat, center_lon, zoom, *map_size)
        base = terrain_backdrop(lat, lon, globe, read_table(source_dir / "regions.tsv", "\t"), seamless_ocean=prototype)
        u, v = bounds_uv(lat, lon, grid)
        coverage = globe & (u >= 0) & (u <= 1) & (v >= 0) & (v <= 1)
        if prototype:
            edge_distance = np.minimum(np.minimum(u, 1 - u), np.minimum(v, 1 - v))
            coverage = coverage * smoothstep(0, .04, edge_distance)
        coords = texture_coordinates(u, v, width, height)
        markers = () if split else tuple(
            airfield_markers(read_table(source_dir / "airports.tsv", "\t"), center_lat, center_lon, zoom))
    fonts = (font(31), font(40, 500), font(62, 650), font(88, 650))
    rain_levels = (0.2, 1, 4) if prototype else (0.2, 8, 28)
    trace_opacity_limit = 0.2 if prototype else 0.65
    name = "OpenSky_World_Weather_Engine.mp4" if engine_view else "OpenSky_World_Weather_Python.mp4"
    if prototype:
        name = "opensky-weather-iberia-week-python.mp4"
    elif separate_fields:
        name = "OpenSky_World_Weather_Fields.mp4"
    target = output / name
    staging = target.with_suffix(".encoding.mp4")
    audio_wav = target.with_suffix(".audio.wav")
    synthesize_weather_audio(samples, playback_rate, audio_wav, INITIAL_HOLD_SECONDS if split else 0)
    command = [ffmpeg, "-y", "-hide_banner", "-loglevel", "error", "-f", "rawvideo", "-pixel_format", "rgb24",
               "-video_size", f"{WIDTH}x{HEIGHT}", "-framerate", str(playback_rate), "-i", "-",
               "-i", str(audio_wav),
               "-vf", f"fps={OUTPUT_FPS},tpad=stop_mode=clone:stop_duration=2,format=yuv420p",
               "-c:v", "libx264", "-preset", "superfast" if prototype else "veryfast", "-crf", "17",
               "-c:a", "aac", "-b:a", "192k", "-ar", "48000", "-ac", "2", "-shortest",
               "-movflags", "+faststart", str(staging)]
    try:
        with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
            if split:
                card = draw_initial_conditions(samples[0], grid, fonts).tobytes()
                for _ in range(INITIAL_HOLD_SECONDS * playback_rate):
                    encoder.stdin.write(card)
            for i, sample in enumerate(samples):
                if engine_view:
                    with Image.open(output / f"weather_{i:04d}.png") as file:
                        if file.size != (1920, 1080):
                            raise ValueError("The engine view needs 1920×1080 World map captures.")
                        image = ImageOps.fit(file.convert("RGB").crop((212, 307, 1028, 914)),
                                             (MAP_W, MAP_H), Image.Resampling.LANCZOS)
                else:
                    field = data[i]
                    if not np.isfinite(field).all():
                        raise ValueError(f"Nonfinite weather values in sample {i}.")
                    if split:
                        model = field[..., 2:].astype(np.float32)
                        if prototype:
                            opacity = Image.fromarray(np.rint(model[..., 0] * 255).astype(np.uint8))
                            model[..., 0] = np.asarray(opacity.filter(ImageFilter.GaussianBlur(1.15))) / 255
                        else:
                            sample = {**sample,
                                      "cloud_without_rain_percent": 100 * np.mean((model[..., 0] >= .35) & (model[..., 1] < .2)),
                                      "peak_rain_mm_h": float(model[..., 1].max())}
                        cloud, rain = np.moveaxis(sample_texture(model, coords), -1, 0)
                        clouds = cloud_layer(base, cloud, coverage)
                        rain_map = rain_layer(base, rain, coverage, rain_levels, trace_opacity_limit)
                        frame = draw_split_fields(clouds, rain_map, sample, grid, fonts, times[-1], rain_levels,
                                                  interval, playback_rate)
                        encoder.stdin.write(frame.tobytes())
                        continue
                    image = weather_layer(base, field, coords, coverage, rain_levels, trace_opacity_limit)
                frame = draw_frame(image, markers, sample, grid, fonts, times[-1], interval, engine_view, playback_rate,
                                   rain_levels)
                encoder.stdin.write(frame.tobytes())
            encoder.stdin.close()
            if encoder.wait() != 0:
                raise RuntimeError("FFmpeg could not encode the map.")
        staging.replace(target)
    finally:
        audio_wav.unlink(missing_ok=True)
    print(target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--hours", type=float, default=4, help="Weather solver hours to capture (default: 4).")
    parser.add_argument("--sample-seconds", type=int, default=900,
                        help="Solver seconds between map samples (multiple of 900 in preview mode).")
    parser.add_argument("--playback-rate", type=int, default=4,
                        help="Rendered map samples per second of video (default: 4).")
    parser.add_argument("--airport", default="ES-0205", help="Mark this installed airfield.")
    parser.add_argument("--zoom", type=float, help="Center on the selected airfield at this zoom (0.7 to 64).")
    parser.add_argument("--engine", type=Path, default=ROOT / "sim_engine" /
                        ("OpenSky.exe" if os.name == "nt" else "OpenSky"))
    parser.add_argument("--packs-dir", type=Path)
    parser.add_argument("--exact", action="store_true", help="Use the normal 0.25 s R0 solver step.")
    parser.add_argument("--render-only", action="store_true", help="Render the saved native samples in --output.")
    parser.add_argument("--engine-view", action="store_true",
                        help="Use the captured World map PNGs alongside the native samples in --output.")
    parser.add_argument("--separate-fields", action="store_true",
                        help="Show the initial conditions and separate cloud and rain views from published fields.")
    args = parser.parse_args()
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg or (args.zoom is not None and not 0.7 <= args.zoom <= 64) or args.playback_rate <= 0:
        parser.error("FFmpeg must be on PATH, --playback-rate > 0, and --zoom must be between 0.7 and 64.")
    if args.engine_view and (not args.render_only or args.zoom is not None or args.separate_fields):
        parser.error("--engine-view uses the World map capture as recorded, with --render-only.")
    output = args.output.resolve()
    if not args.render_only:
        if not args.engine.is_file() or not 0 < args.hours <= 72:
            parser.error("Use a built OpenSky executable and a duration between 0 and 72 hours.")
        duration = round(args.hours * 3600)
        if (args.sample_seconds <= 0 or duration < args.sample_seconds or duration % args.sample_seconds or
                (not args.exact and args.sample_seconds % 900)):
            parser.error("Use a positive sample interval that divides the duration; preview mode uses 900 s steps.")
        output.mkdir(parents=True, exist_ok=True)
        if (output / "native").exists():
            parser.error("Use a fresh output directory or --render-only.")
        command = [str(args.engine.resolve()), "--weather-map-export", str(output / "native"),
                   str(duration), str(args.sample_seconds), "exact" if args.exact else "preview",
                   "--airport", args.airport]
        if args.packs_dir:
            command.extend(["--packs-dir", str(args.packs_dir.resolve())])
        with (output / "solver.log").open("w", encoding="utf-8") as log:
            with subprocess.Popen(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, errors="replace") as process:
                for line in process.stdout:
                    log.write(line)
                    log.flush()
                    print(line.rstrip(), flush=True)
                if process.wait():
                    raise RuntimeError(f"The headless export failed. See {log.name}.")
    render_video(output, ffmpeg, args.zoom, args.engine_view, playback_rate=args.playback_rate,
                 separate_fields=args.separate_fields)


if __name__ == "__main__":
    main()
