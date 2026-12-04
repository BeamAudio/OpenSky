#!/usr/bin/env python3
"""Bake periodic water slopes and whitecap coverage for OpenSky Ultra."""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image


SIZE = 128
FRAMES = 48
PERIOD_S = 12.0
SPAN_M = 160.0
COLUMNS = 8
SLOPE_RANGE = 0.65
STATES = (
    # Wind speed, representative peak wavelength, slope RMS, foam coverage.
    (1.0, 3.0, 0.024, 0.0),
    (5.0, 11.0, 0.058, 0.0),
    (10.0, 26.0, 0.102, 0.07),
    (17.0, 47.0, 0.145, 0.24),
)


def bake():
    rng = np.random.default_rng(20261204)
    axis = 2.0 * np.pi * np.fft.fftfreq(SIZE, d=SPAN_M / SIZE)
    kx, ky = np.meshgrid(axis, axis)
    k = np.hypot(kx, ky)
    safe_k = np.where(k > 0.0, k, 1.0)
    alignment = kx / safe_k
    # Quantized frequencies close the animation loop without crossfading a seam.
    gravity = np.sqrt(9.81 * k)
    omega = np.round(gravity * PERIOD_S / (2.0 * np.pi)) * (2.0 * np.pi / PERIOD_S)
    seed = rng.normal(size=k.shape) + 1j * rng.normal(size=k.shape)
    conjugate_index = (-np.arange(SIZE)) % SIZE
    output = np.empty(((len(STATES) + 1) * FRAMES // COLUMNS * SIZE, COLUMNS * SIZE, 4), dtype=np.uint8)

    def store(tile, dx, dy, foam, height):
        rgba = np.stack((0.5 + dx / (2.0 * SLOPE_RANGE),
                         0.5 + dy / (2.0 * SLOPE_RANGE),
                        np.broadcast_to(foam, dx.shape),
                        np.broadcast_to(0.5 + height / 6.0, dx.shape)), axis=-1)
        y, x = divmod(tile, COLUMNS)
        output[y * SIZE:(y + 1) * SIZE, x * SIZE:(x + 1) * SIZE] = np.rint(
            np.clip(rgba, 0.0, 1.0) * 255.0
        ).astype(np.uint8)

    for state, (wind, peak_m, slope_rms, foam_gain) in enumerate(STATES):
        kp = 2.0 * np.pi / peak_m
        directional = 0.24 + 0.76 * np.maximum(alignment, 0.0) ** (1.3 + wind * 0.07)
        spectrum = np.exp(-1.25 * (kp / safe_k) ** 2) / safe_k ** 4
        spectrum *= directional * np.exp(-(k / 2.05) ** 4)
        spectrum[k == 0.0] = 0.0
        h0 = seed * np.sqrt(spectrum)
        reflected = np.conj(h0[np.ix_(conjugate_index, conjugate_index)])
        expected_energy = 2.0 * np.sum(k * k * (np.abs(h0) ** 2)) / SIZE ** 4
        slope_scale = slope_rms / np.sqrt(expected_energy)
        for frame in range(FRAMES):
            phase = np.exp(-1j * omega * (frame * PERIOD_S / FRAMES))
            wave = (h0 * phase + reflected * phase.conj()) * slope_scale
            dx = np.fft.ifft2(1j * kx * wave).real
            dy = np.fft.ifft2(1j * ky * wave).real
            # Compression of the wave field marks steep crests, independently of
            # the light direction. Sparse whitecaps are present only in windier states.
            steepness = np.fft.ifft2(k * wave).real / slope_rms
            foam = np.clip((steepness - 0.95) / 1.8, 0.0, 1.0) ** 2 * foam_gain
            store(state * FRAMES + frame, dx, dy, foam, np.fft.ifft2(wave).real)

    # A separate, tileable bank of damped radial waves from raindrop impacts.
    # Periodic positions and impact ages loop across both tile and time boundaries.
    span = 3.2
    x, y = np.meshgrid(np.arange(SIZE) * span / SIZE, np.arange(SIZE) * span / SIZE)
    impacts = rng.uniform((0.0, 0.0, 0.0), (span, span, PERIOD_S), size=(620, 3))
    for frame in range(FRAMES):
        t = frame * PERIOD_S / FRAMES
        grad_x = np.zeros_like(x)
        grad_y = np.zeros_like(y)
        for px, py, when in impacts:
            age = (t - when) % PERIOD_S
            if age >= 0.85:
                continue
            dx = (x - px + span * 0.5) % span - span * 0.5
            dy = (y - py + span * 0.5) % span - span * 0.5
            radius = np.hypot(dx, dy)
            ring = (radius - (0.035 + 0.42 * age)) / 0.043
            envelope = min(1.0, age / 0.15) * (1.0 - age / 0.85) ** 2
            radial = np.sin(ring * 2.8) * np.exp(-0.75 * ring * ring) * envelope * 0.45
            radial /= np.maximum(radius, 0.007)
            grad_x += dx * radial
            grad_y += dy * radial
        store(len(STATES) * FRAMES + frame, grad_x, grad_y, 0.0, 0.0)
    return Image.fromarray(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    bake().save(args.output, optimize=True)
    print(f"Baked {len(STATES)} sea states and a rain bank, {FRAMES} frames each, into {args.output}")


if __name__ == "__main__":
    main()
