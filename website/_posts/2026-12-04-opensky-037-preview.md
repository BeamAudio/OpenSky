---
layout: post
title: "OpenSky 0.3.7 & P2002 Sierra 0.2.0-beta: Volumetric rock PBR, glass AP, and 60 FPS Renoir baseline"
version: "0.3.7"
category: Release highlight
date: 2026-12-07T00:00:00Z
description: "Highlights from OpenSky 0.3.7, Northern Spain Terrain Pack 1.0, and the independently installable P2002 Sierra 0.2.0-beta add-on."
permalink: /releases/0.3.7-preview/
---
OpenSky `0.3.7` pairs the updated simulator runtime with independently packaged regional scenery (`Northern Spain Terrain Pack 1.0`) and OpenSky's first standalone format-2 aircraft add-on (`OpenSky P2002 Sierra 0.2.0-beta`).

## What is new in OpenSky `0.3.7`

- **Volumetric mountain rock & terrain streaming:** Dual-scale triplanar limestone/granite PBR albedo and normal maps with crevice AO give Pyrenean ridges depth, while forward terrain-ahead prefetch keeps `L7–L9` PNOA orthophotos cached down your runway or flight path even when glancing down into the panel.
- **Pre-baked FFT water & 3D-lit World flowmap:** `water_wave_states.png` drives 8 surface sea/rain states sheltered by nearby terrain relief, and the World map flowmap renders 3D cloud-edge gradients and shadows directly from the 8-level `RegionalAtmosphere` solver.
- **Stable ground balance:** Wind-neutral ground spawn velocity, airport runway/apron pad queries, speed-ramped bumpiness suppression, calibrated strut damping, and clean braking behavior keep parked and taxiing aircraft level on ramps and grass strips.
- **Renoir iGPU `Balanced (F1)` release gate:** Sustained **62.4–68.1 FPS mean** across all four profile routes (`1920×1080`, `p95 19.77–20.33 ms`, `69–74 °C`).

## Standalone OpenSky P2002 Sierra (`0.2.0-beta`)

Built on the `rotax_912_uls_v1` profile (`min_sim_version = 0.3.7`), the P2002 Sierra now ships with a cobalt-blue and copper-metallic aluminum livery, bubble-canopy continuous rain glass, and a centered **`AvionicsStack`** (`moving-map GPS`, `COM/NAV`, `KAP-140` 2-axis autopilot, and `Mode C XPDR` on the 14 V bus).

Explore the [P2002 Sierra showcase]({{ '/' | relative_url }}#sierra), browse the [4K Iberia gallery]({{ '/' | relative_url }}#gallery), or check all [GitHub Releases]({{ '/releases/' | relative_url }}).
