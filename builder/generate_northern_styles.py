#!/usr/bin/env python3
"""Generate <region_id>_style.json files for all 5 Northern Spain Terrain Pack 1.0 regions.

Each <region_id>_style.json bundles:
  - zones: architectural scenery_style (2..8), road_style (1..5), and heritage max_height_m clamps
  - veg_zones: habitat- and elevation-accurate species mixes (visual approximations placed strictly
    on the pack's LiDAR / land-cover canopy mask; zero-canopy pixels always remain clear)
  - landmarks: iconic 3D hero monuments & bridges with footprint exclusion radii

Usage:
  python builder/generate_northern_styles.py [--output-dir packs]
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PACKS = ROOT / "packs"


def _box(cx, y0, cz, sx, sy, sz, rgb, rough=0.80, metal=0.0, emiss=0.35):
    return {
        "kind": "box", "cx": cx, "y0": y0, "cz": cz,
        "p0": sx, "p1": sy, "p2": sz,
        "r": rgb[0], "g": rgb[1], "b": rgb[2],
        "rough": rough, "metal": metal, "emiss": emiss,
    }


def _cyl(cx, y0, cz, r_bot, r_top, h, segs, rgb, rough=0.76, metal=0.0, emiss=0.40):
    return {
        "kind": "cyl", "cx": cx, "y0": y0, "cz": cz,
        "p0": r_bot, "p1": r_top, "p2": h, "segs": segs,
        "r": rgb[0], "g": rgb[1], "b": rgb[2],
        "rough": rough, "metal": metal, "emiss": emiss,
    }


def _dome(cx, y0, cz, rx, ry, rz, rings, segs, rgb, rough=0.72, metal=0.0, emiss=0.40):
    return {
        "kind": "dome", "cx": cx, "y0": y0, "cz": cz,
        "p0": rx, "p1": ry, "p2": rz, "rings": rings, "segs": segs,
        "r": rgb[0], "g": rgb[1], "b": rgb[2],
        "rough": rough, "metal": metal, "emiss": emiss,
    }


def _gable(cx, y0, cz, sx, rise, sz, roof_rgb, wall_rgb, rough=0.76, metal=0.0, emiss=0.20):
    return {
        "kind": "gable_roof", "cx": cx, "y0": y0, "cz": cz,
        "p0": sx, "p1": rise, "p2": sz,
        "r": roof_rgb[0], "g": roof_rgb[1], "b": roof_rgb[2],
        "wr": wall_rgb[0], "wg": wall_rgb[1], "wb": wall_rgb[2],
        "rough": rough, "metal": metal, "emiss": emiss,
    }


def _church_parts(nave_l, nave_w, nave_h, roof_h, tower_h, stone, roof_col, trim):
    parts = [
        _box(0.0, -2.5, 0.0, nave_l, nave_h, nave_w, stone, 0.84, 0.0, 0.35),
        _gable(0.0, nave_h - 2.5, 0.0, nave_l + 0.8, roof_h, nave_w + 0.8, roof_col, stone, 0.78),
        _box(-nave_l * 0.35, -2.5, nave_w * 0.48, 6.2, tower_h, 6.2, stone, 0.82, 0.0, 0.65),
        _box(-nave_l * 0.35, tower_h - 3.0, nave_w * 0.48, 6.8, 0.7, 6.8, trim, 0.78, 0.0, 0.70),
        _cyl(-nave_l * 0.35, tower_h - 2.3, nave_w * 0.48, 4.4, 0.3, 8.5, 4, roof_col, 0.72, 0.0, 0.35),
    ]
    return parts


def _gothic_cathedral_parts(nave_l, nave_w, nave_h, spire_h, stone, roof_col):
    parts = [
        _box(0.0, -3.5, 0.0, nave_l, nave_h, nave_w, stone, 0.82, 0.0, 0.45),
        _box(0.0, -3.5, 0.0, nave_w * 0.95, nave_h + 2.5, nave_l * 0.68, stone, 0.80, 0.0, 0.50),
        _gable(0.0, nave_h - 3.5, 0.0, nave_l + 0.6, 5.2, nave_w * 0.78, roof_col, stone, 0.76),
    ]
    for tz in (-nave_w * 0.36, nave_w * 0.36):
        parts.append(_box(-nave_l * 0.44, -3.5, tz, 7.0, spire_h * 0.68, 7.0, stone, 0.78, 0.0, 0.75))
        parts.append(_cyl(-nave_l * 0.44, spire_h * 0.68 - 3.5, tz, 4.6, 0.3, spire_h * 0.32, 8, stone, 0.72, 0.0, 0.85))
    parts.append(_cyl(0.0, nave_h - 1.5, 0.0, 7.5, 6.2, 12.0, 8, stone, 0.76, 0.0, 0.75))
    parts.append(_cyl(0.0, nave_h + 10.5, 0.0, 6.2, 0.4, 7.5, 8, roof_col, 0.68, 0.0, 0.45))
    return parts


def build_styles() -> dict[str, dict]:
    # 1. Basque Country, Navarra & La Rioja
    euskadi = {
        "region_id": "es_navarra_euskadi",
        "default_zone": 7,
        "default_road_style": 2,
        "zones": [
            # Bilbao & Donostia urban cores
            {"south": 43.245, "west": -2.975, "north": 43.285, "east": -2.900, "scenery_style": 5, "road_style": 4},
            {"south": 43.305, "west": -2.015, "north": 43.332, "east": -1.960, "scenery_style": 5, "road_style": 4},
            # Hondarribia, Getaria, Zarautz, Bermeo, Lekeitio coastal heritage
            {"south": 43.356, "west": -1.805, "north": 43.380, "east": -1.782, "scenery_style": 3, "road_style": 3, "max_height_m": 11.5},
            {"south": 43.298, "west": -2.212, "north": 43.310, "east": -2.196, "scenery_style": 3, "road_style": 3, "max_height_m": 11.0},
            {"south": 43.412, "west": -2.732, "north": 43.428, "east": -2.714, "scenery_style": 3, "road_style": 3, "max_height_m": 11.5},
            {"south": 43.358, "west": -2.512, "north": 43.370, "east": -2.495, "scenery_style": 3, "road_style": 3, "max_height_m": 11.5},
            # Atlantic Basque coast & valleys (baserris)
            {"south": 42.880, "west": -3.500, "north": 43.500, "east": -1.700, "min_elev": 0.0, "max_elev": 520.0, "scenery_style": 2, "road_style": 1, "max_height_m": 11.5},
            # Navarra Pyrenees / Urbasa / Gorbeia highlands
            {"south": 42.650, "west": -3.500, "north": 43.350, "east": -0.700, "min_elev": 520.0, "max_elev": 4000.0, "scenery_style": 2, "road_style": 1, "max_height_m": 11.5},
            # Pamplona, Laguardia, Estella, Olite heritage cores
            {"south": 42.812, "west": -1.652, "north": 42.824, "east": -1.635, "scenery_style": 4, "road_style": 2, "max_height_m": 14.5},
            {"south": 42.550, "west": -2.592, "north": 42.560, "east": -2.578, "scenery_style": 4, "road_style": 2, "max_height_m": 11.0},
            {"south": 42.476, "west": -1.658, "north": 42.486, "east": -1.644, "scenery_style": 4, "road_style": 2, "max_height_m": 11.5},
            # Ebro / Rioja / Southern Navarra lowland towns
            {"south": 41.900, "west": -3.200, "north": 42.750, "east": -0.700, "scenery_style": 7, "road_style": 2},
        ],
        "vegetation_zones": [
            # Atlantic Basque & Cantabrian broadleaf (beech at altitude, Atlantic oak & valley poplar/plane lower)
            {"south": 42.88, "west": -3.50, "north": 43.55, "east": -1.70, "min_elev": 420.0, "max_elev": 4000.0, "sp0": 5, "sp1": 4, "sp2": 1, "w0": 0.62, "w1": 0.26},
            {"south": 42.88, "west": -3.50, "north": 43.55, "east": -1.70, "min_elev": -50.0, "max_elev": 420.0, "sp0": 4, "sp1": 5, "sp2": 8, "w0": 0.56, "w1": 0.26},
            # Navarra Pyrenees conifers
            {"south": 42.65, "west": -1.70, "north": 43.35, "east": -0.70, "min_elev": 850.0, "max_elev": 4000.0, "sp0": 1, "sp1": 7, "sp2": 5, "w0": 0.50, "w1": 0.30},
            # Rioja & Ribera Navarra Mediterranean holm oak + riparian poplar
            {"south": 41.90, "west": -3.20, "north": 42.88, "east": -0.70, "sp0": 0, "sp1": 2, "sp2": 8, "w0": 0.58, "w1": 0.24},
        ],
        "landmarks": [
            {
                "name": "Guggenheim Museum Bilbao",
                "lat": 43.26867, "lon": -2.93401, "yaw_deg": 22.0, "excl_radius_m": 78.0,
                "parts": [
                    _box(0.0, -3.0, 0.0, 128.0, 18.0, 48.0, (0.48, 0.44, 0.36), 0.72, 0.05, 0.45),
                    _cyl(-22.0, -3.0, 4.0, 18.0, 14.5, 36.0, 14, (0.58, 0.60, 0.62), 0.24, 0.85, 0.65),
                    _dome(-22.0, 33.0, 4.0, 14.5, 11.0, 14.5, 6, 14, (0.62, 0.64, 0.66), 0.22, 0.88, 0.70),
                    _cyl(24.0, -3.0, -6.0, 15.0, 11.0, 30.0, 12, (0.56, 0.58, 0.60), 0.25, 0.84, 0.60),
                    _box(48.0, -3.0, 14.0, 38.0, 14.0, 20.0, (0.60, 0.62, 0.64), 0.24, 0.86, 0.55),
                    _box(-48.0, -3.0, -14.0, 16.0, 46.0, 14.0, (0.46, 0.42, 0.34), 0.70, 0.10, 0.55),
                ],
            },
            {
                "name": "Torre Iberdrola Bilbao",
                "lat": 43.26815, "lon": -2.93884, "yaw_deg": 18.0, "excl_radius_m": 42.0,
                "parts": [
                    _box(0.0, -4.0, 0.0, 44.0, 12.0, 36.0, (0.28, 0.30, 0.32), 0.55, 0.20, 0.40),
                    _cyl(0.0, 8.0, 0.0, 23.0, 15.5, 154.0, 6, (0.14, 0.24, 0.32), 0.10, 0.52, 0.85),
                ],
            },
            {
                "name": "Estadio San Mames Bilbao",
                "lat": 43.26417, "lon": -2.94936, "yaw_deg": -25.0, "excl_radius_m": 115.0,
                "parts": [
                    _cyl(0.0, -3.0, 0.0, 108.0, 104.0, 34.0, 24, (0.68, 0.70, 0.72), 0.38, 0.18, 0.80),
                    _cyl(0.0, 31.0, 0.0, 106.0, 82.0, 5.0, 24, (0.76, 0.78, 0.80), 0.30, 0.35, 0.75),
                ],
            },
            {
                "name": "Monte Urgull Sagrado Corazon San Sebastian",
                "lat": 43.32482, "lon": -1.98886, "yaw_deg": 0.0, "excl_radius_m": 22.0,
                "parts": [
                    _box(0.0, -3.0, 0.0, 16.0, 16.0, 16.0, (0.44, 0.41, 0.36), 0.82, 0.0, 0.45),
                    _cyl(0.0, 13.0, 0.0, 3.2, 2.2, 12.0, 10, (0.58, 0.56, 0.52), 0.75, 0.0, 0.65),
                ],
            },
            {
                "name": "Catedral de Santa Maria de Pamplona",
                "lat": 42.81974, "lon": -1.64133, "yaw_deg": -15.0, "excl_radius_m": 46.0,
                "parts": _gothic_cathedral_parts(72.0, 36.0, 24.0, 48.0, (0.44, 0.38, 0.28), (0.28, 0.13, 0.07)),
            },
            {
                "name": "Puente de Vizcaya Portugalete",
                "lat": 43.32316, "lon": -3.01686, "yaw_deg": 35.0, "excl_radius_m": 32.0,
                "parts": [
                    _box(-80.0, -4.0, 0.0, 9.0, 58.0, 10.0, (0.36, 0.14, 0.12), 0.48, 0.72, 0.50),
                    _box( 80.0, -4.0, 0.0, 9.0, 58.0, 10.0, (0.36, 0.14, 0.12), 0.48, 0.72, 0.50),
                    _box(  0.0, 45.0, 0.0, 170.0, 6.5, 8.5, (0.38, 0.15, 0.13), 0.46, 0.75, 0.55),
                ],
            },
        ],
    }

    # 2. Asturias, Cantabria & Picos de Europa
    picos = {
        "region_id": "es_picos_europa",
        "default_zone": 7,
        "default_road_style": 1,
        "zones": [
            # Santander, Oviedo, Gijon urban cores
            {"south": 43.452, "west": -3.835, "north": 43.475, "east": -3.785, "scenery_style": 5, "road_style": 4},
            {"south": 43.352, "west": -5.865, "north": 43.374, "east": -5.825, "scenery_style": 5, "road_style": 4},
            {"south": 43.526, "west": -5.685, "north": 43.550, "east": -5.635, "scenery_style": 5, "road_style": 4},
            # Heritage coastal & medieval towns: Santillana del Mar, Cudillero, Llanes, Ribadesella, Comillas
            {"south": 43.385, "west": -4.115, "north": 43.396, "east": -4.098, "scenery_style": 4, "road_style": 3, "max_height_m": 10.5},
            {"south": 43.558, "west": -6.155, "north": 43.568, "east": -6.140, "scenery_style": 3, "road_style": 3, "max_height_m": 10.5},
            {"south": 43.416, "west": -4.762, "north": 43.426, "east": -4.745, "scenery_style": 3, "road_style": 3, "max_height_m": 11.0},
            {"south": 43.458, "west": -5.068, "north": 43.468, "east": -5.052, "scenery_style": 3, "road_style": 3, "max_height_m": 11.0},
            {"south": 43.382, "west": -4.298, "north": 43.394, "east": -4.280, "scenery_style": 4, "road_style": 3, "max_height_m": 11.5},
            # Picos de Europa & Cantabrian Cordillera highlands
            {"south": 42.780, "west": -7.050, "north": 43.420, "east": -3.150, "min_elev": 480.0, "max_elev": 4000.0, "scenery_style": 2, "road_style": 1, "max_height_m": 10.5},
            # Coastal Cantabrian / Asturian belt
            {"south": 43.340, "west": -7.050, "north": 43.680, "east": -3.150, "min_elev": 0.0, "max_elev": 180.0, "scenery_style": 3, "road_style": 3, "max_height_m": 12.5},
        ],
        "vegetation_zones": [
            # Cantabrian & Picos montane beech / birch / mountain oak
            {"south": 42.78, "west": -7.05, "north": 43.68, "east": -3.15, "min_elev": 500.0, "max_elev": 4000.0, "sp0": 5, "sp1": 4, "sp2": 6, "w0": 0.58, "w1": 0.28},
            # Coastal eucalyptus/maritime pine & Atlantic oak valleys
            {"south": 43.32, "west": -7.05, "north": 43.68, "east": -3.15, "min_elev": -50.0, "max_elev": 500.0, "sp0": 4, "sp1": 8, "sp2": 5, "w0": 0.52, "w1": 0.28},
            # Mid-elevation valleys
            {"south": 42.78, "west": -7.05, "north": 43.32, "east": -3.15, "sp0": 4, "sp1": 5, "sp2": 2, "w0": 0.50, "w1": 0.34},
        ],
        "landmarks": [
            {
                "name": "Palacio de la Magdalena Santander",
                "lat": 43.46917, "lon": -3.76621, "yaw_deg": 10.0, "excl_radius_m": 42.0,
                "parts": [
                    _box(0.0, -3.0, 0.0, 74.0, 15.0, 26.0, (0.58, 0.56, 0.51), 0.78, 0.0, 0.45),
                    _gable(0.0, 12.0, 0.0, 75.5, 4.8, 27.5, (0.18, 0.21, 0.26), (0.58, 0.56, 0.51), 0.65),
                    _box(-26.0, -3.0, 10.0, 12.0, 22.0, 12.0, (0.60, 0.58, 0.53), 0.76, 0.0, 0.55),
                    _cyl(-26.0, 19.0, 10.0, 7.2, 0.4, 8.5, 4, (0.18, 0.21, 0.26), 0.62, 0.0, 0.30),
                ],
            },
            {
                "name": "Basilica de Covadonga",
                "lat": 43.30847, "lon": -5.05378, "yaw_deg": -28.0, "excl_radius_m": 44.0,
                "parts": _gothic_cathedral_parts(64.0, 28.0, 20.0, 44.0, (0.56, 0.42, 0.36), (0.20, 0.22, 0.25)),
            },
            {
                "name": "Catedral de San Salvador de Oviedo",
                "lat": 43.36252, "lon": -5.84312, "yaw_deg": 8.0, "excl_radius_m": 46.0,
                "parts": _gothic_cathedral_parts(68.0, 34.0, 22.0, 76.0, (0.52, 0.47, 0.37), (0.24, 0.24, 0.26)),
            },
            {
                "name": "Centro Niemeyer Aviles",
                "lat": 43.55794, "lon": -5.91752, "yaw_deg": 0.0, "excl_radius_m": 62.0,
                "parts": [
                    _box(0.0, -2.5, 0.0, 96.0, 2.5, 76.0, (0.72, 0.72, 0.70), 0.70, 0.0, 0.30),
                    _dome(-18.0, 0.0, 0.0, 24.0, 18.0, 24.0, 8, 20, (0.82, 0.82, 0.80), 0.42, 0.05, 0.65),
                    _box(22.0, 0.0, -14.0, 48.0, 12.0, 18.0, (0.84, 0.84, 0.82), 0.45, 0.05, 0.60),
                    _cyl(18.0, 0.0, 18.0, 6.5, 8.0, 22.0, 14, (0.82, 0.82, 0.80), 0.42, 0.05, 0.60),
                ],
            },
            {
                "name": "Laboral Ciudad de la Cultura Gijon",
                "lat": 43.52447, "lon": -5.61389, "yaw_deg": 12.0, "excl_radius_m": 88.0,
                "parts": [
                    _box(0.0, -3.0, 0.0, 140.0, 18.0, 95.0, (0.56, 0.49, 0.38), 0.78, 0.0, 0.45),
                    _box(-48.0, -3.0, 0.0, 14.0, 82.0, 14.0, (0.58, 0.51, 0.40), 0.74, 0.0, 0.80),
                    _cyl(-48.0, 79.0, 0.0, 9.5, 0.5, 36.0, 8, (0.58, 0.51, 0.40), 0.70, 0.0, 0.85),
                    _dome(28.0, 15.0, 0.0, 18.0, 24.0, 18.0, 7, 16, (0.28, 0.16, 0.10), 0.68, 0.0, 0.40),
                ],
            },
        ],
    }

    # 3. Galicia & Atlantic Coast
    galicia = {
        "region_id": "es_galicia",
        "default_zone": 7,
        "default_road_style": 1,
        "zones": [
            # A Coruna, Vigo, Santiago urban cores
            {"south": 43.350, "west": -8.430, "north": 43.385, "east": -8.385, "scenery_style": 5, "road_style": 4},
            {"south": 42.215, "west": -8.745, "north": 42.248, "east": -8.695, "scenery_style": 5, "road_style": 4},
            # Santiago de Compostela Casco Vello (granite heritage)
            {"south": 42.874, "west": -8.550, "north": 42.886, "east": -8.538, "scenery_style": 4, "road_style": 3, "max_height_m": 13.5},
            # Lugo Roman wall historic core
            {"south": 43.005, "west": -7.564, "north": 43.015, "east": -7.551, "scenery_style": 4, "road_style": 3, "max_height_m": 13.5},
            # Rias Baixas & Costa da Morte historic fishing villages (Combarro, Muros, Betanzos, Cambados)
            {"south": 42.428, "west": -8.712, "north": 42.438, "east": -8.698, "scenery_style": 3, "road_style": 3, "max_height_m": 10.5},
            {"south": 42.772, "west": -9.065, "north": 42.782, "east": -9.052, "scenery_style": 3, "road_style": 3, "max_height_m": 10.5},
            {"south": 43.276, "west": -8.218, "north": 43.286, "east": -8.204, "scenery_style": 4, "road_style": 3, "max_height_m": 11.5},
            {"south": 42.510, "west": -8.822, "north": 42.522, "east": -8.808, "scenery_style": 3, "road_style": 3, "max_height_m": 11.0},
            # Eastern Galician mountain sierras (Ancares, Courel, Xures) -> dark lousa slate
            {"south": 41.800, "west": -7.500, "north": 43.800, "east": -6.700, "min_elev": 460.0, "max_elev": 4000.0, "scenery_style": 2, "road_style": 1, "max_height_m": 10.5},
            # Atlantic coast & Rias
            {"south": 41.800, "west": -9.300, "north": 43.800, "east": -8.250, "min_elev": 0.0, "max_elev": 140.0, "scenery_style": 3, "road_style": 3, "max_height_m": 12.5},
        ],
        "vegetation_zones": [
            # Coastal Rias & Atlantic forest (maritime pine + Atlantic oak + tall broadleaf stands)
            {"south": 41.80, "west": -9.30, "north": 43.80, "east": -8.15, "min_elev": -50.0, "max_elev": 480.0, "sp0": 8, "sp1": 4, "sp2": 2, "w0": 0.44, "w1": 0.42},
            # Eastern Galician mountains (chestnut/oak + beech/Scots pine)
            {"south": 41.80, "west": -8.15, "north": 43.80, "east": -6.70, "min_elev": 650.0, "max_elev": 4000.0, "sp0": 4, "sp1": 5, "sp2": 1, "w0": 0.46, "w1": 0.30},
            # Interior Galician valleys
            {"south": 41.80, "west": -8.15, "north": 43.80, "east": -6.70, "sp0": 4, "sp1": 8, "sp2": 10, "w0": 0.56, "w1": 0.28},
        ],
        "landmarks": [
            {
                "name": "Catedral de Santiago de Compostela",
                "lat": 42.88059, "lon": -8.54464, "yaw_deg": 14.0, "excl_radius_m": 65.0,
                "parts": _gothic_cathedral_parts(96.0, 48.0, 24.0, 74.0, (0.48, 0.45, 0.38), (0.30, 0.16, 0.09)),
            },
            {
                "name": "Torre de Hercules A Coruna",
                "lat": 43.38593, "lon": -8.40656, "yaw_deg": 0.0, "excl_radius_m": 26.0,
                "parts": [
                    _box(0.0, -3.0, 0.0, 15.0, 5.0, 15.0, (0.46, 0.44, 0.40), 0.84, 0.0, 0.35),
                    _box(0.0, 2.0, 0.0, 11.8, 38.0, 11.8, (0.50, 0.47, 0.42), 0.80, 0.0, 0.65),
                    _cyl(0.0, 40.0, 0.0, 5.6, 5.0, 12.0, 8, (0.48, 0.45, 0.40), 0.78, 0.0, 0.75),
                    _dome(0.0, 52.0, 0.0, 3.6, 4.2, 3.6, 5, 10, (0.85, 0.80, 0.65), 0.25, 0.15, 0.95),
                ],
            },
            {
                "name": "Catedral de Santa Maria de Lugo",
                "lat": 43.00914, "lon": -7.55825, "yaw_deg": -5.0, "excl_radius_m": 44.0,
                "parts": _gothic_cathedral_parts(66.0, 32.0, 21.0, 52.0, (0.49, 0.47, 0.42), (0.20, 0.22, 0.25)),
            },
            {
                "name": "Puente de Rande Ria de Vigo",
                "lat": 42.28816, "lon": -8.66024, "yaw_deg": 78.0, "excl_radius_m": 40.0,
                "parts": [
                    _box(0.0, 44.0, 0.0, 420.0, 3.2, 18.0, (0.36, 0.37, 0.39), 0.68, 0.15, 0.40),
                    _box(-160.0, -5.0, 0.0, 8.0, 122.0, 20.0, (0.62, 0.62, 0.60), 0.70, 0.0, 0.70),
                    _box( 160.0, -5.0, 0.0, 8.0, 122.0, 20.0, (0.62, 0.62, 0.60), 0.70, 0.0, 0.70),
                ],
            },
            {
                "name": "Faro de Finisterre",
                "lat": 42.88234, "lon": -9.27193, "yaw_deg": 0.0, "excl_radius_m": 22.0,
                "parts": [
                    _box(0.0, -2.5, 0.0, 16.0, 6.5, 12.0, (0.52, 0.50, 0.46), 0.80, 0.0, 0.40),
                    _cyl(0.0, 4.0, 0.0, 3.6, 3.0, 13.0, 10, (0.55, 0.53, 0.49), 0.76, 0.0, 0.60),
                    _dome(0.0, 17.0, 0.0, 2.8, 3.0, 2.8, 4, 10, (0.90, 0.86, 0.65), 0.22, 0.20, 0.95),
                ],
            },
        ],
    }

    # 4. Castilla y Leon (Meseta Norte & Duero)
    cyl = {
        "region_id": "es_castilla_y_leon",
        "default_zone": 7,
        "default_road_style": 2,
        "zones": [
            # Valladolid, Burgos, Leon, Salamanca modern urban districts
            {"south": 41.625, "west": -4.755, "north": 41.675, "east": -4.700, "scenery_style": 5, "road_style": 4},
            {"south": 42.330, "west": -3.725, "north": 42.360, "east": -3.665, "scenery_style": 5, "road_style": 4},
            {"south": 42.585, "west": -5.588, "north": 42.615, "east": -5.552, "scenery_style": 5, "road_style": 4},
            # Historic heritage cores: Salamanca, Segovia, Avila, Zamora, Pedraza, Frias, Lerma
            {"south": 40.957, "west": -5.672, "north": 40.968, "east": -5.660, "scenery_style": 4, "road_style": 3, "max_height_m": 15.0},
            {"south": 40.944, "west": -4.136, "north": 40.955, "east": -4.112, "scenery_style": 4, "road_style": 3, "max_height_m": 14.0},
            {"south": 40.652, "west": -4.708, "north": 40.660, "east": -4.692, "scenery_style": 4, "road_style": 3, "max_height_m": 13.0},
            {"south": 41.496, "west": -5.758, "north": 41.506, "east": -5.740, "scenery_style": 4, "road_style": 3, "max_height_m": 13.0},
            {"south": 41.126, "west": -3.816, "north": 41.135, "east": -3.804, "scenery_style": 4, "road_style": 2, "max_height_m": 10.5},
            {"south": 42.758, "west": -3.298, "north": 42.766, "east": -3.288, "scenery_style": 4, "road_style": 2, "max_height_m": 10.5},
            # Mountain rims (Cantabrian Leon/Palencia, Sanabria, Gredos, Guadarrama)
            {"south": 42.650, "west": -7.050, "north": 42.900, "east": -3.800, "min_elev": 1050.0, "max_elev": 4000.0, "scenery_style": 2, "road_style": 1, "max_height_m": 11.0},
            {"south": 40.300, "west": -6.900, "north": 41.100, "east": -3.000, "min_elev": 1100.0, "max_elev": 4000.0, "scenery_style": 2, "road_style": 1, "max_height_m": 11.0},
        ],
        "vegetation_zones": [
            # High sierras (Guadarrama, Gredos, Urbion, Cantabrian rim)
            {"south": 40.30, "west": -7.05, "north": 42.90, "east": -1.80, "min_elev": 1100.0, "max_elev": 4000.0, "sp0": 1, "sp1": 6, "sp2": 4, "w0": 0.62, "w1": 0.22},
            # Duero & Pisuerga riparian poplar / willow belts + pine plains (Tierra de Pinares)
            {"south": 41.15, "west": -5.30, "north": 41.80, "east": -3.40, "min_elev": 650.0, "max_elev": 950.0, "sp0": 8, "sp1": 2, "sp2": 0, "w0": 0.50, "w1": 0.28},
            # Meseta Norte holm oak dehesas & valley poplar
            {"south": 40.30, "west": -7.05, "north": 42.90, "east": -1.80, "sp0": 0, "sp1": 2, "sp2": 4, "w0": 0.62, "w1": 0.22},
        ],
        "landmarks": [
            {
                "name": "Acueducto de Segovia",
                "lat": 40.94808, "lon": -4.11773, "yaw_deg": 42.0, "excl_radius_m": 38.0,
                "parts": [
                    _box(0.0, 21.0, 0.0, 168.0, 7.5, 4.2, (0.50, 0.45, 0.36), 0.84, 0.0, 0.50),
                    _box(0.0, 10.5, 0.0, 152.0, 2.5, 4.4, (0.48, 0.43, 0.34), 0.84, 0.0, 0.45),
                ] + [
                    _box(-72.0 + i * 16.0, -3.0, 0.0, 4.4, 24.5, 4.6, (0.49, 0.44, 0.35), 0.84, 0.0, 0.45)
                    for i in range(10)
                ],
            },
            {
                "name": "Alcazar de Segovia",
                "lat": 40.95257, "lon": -4.13254, "yaw_deg": -35.0, "excl_radius_m": 46.0,
                "parts": [
                    _box(0.0, -5.0, 0.0, 62.0, 22.0, 28.0, (0.54, 0.46, 0.35), 0.82, 0.0, 0.55),
                    _box(-24.0, 17.0, 0.0, 11.0, 26.0, 11.0, (0.56, 0.48, 0.36), 0.80, 0.0, 0.80),
                    _cyl(-24.0, 43.0, 0.0, 7.2, 0.4, 14.0, 4, (0.16, 0.19, 0.24), 0.52, 0.15, 0.50),
                    _cyl( 24.0, 17.0, 0.0, 6.5, 6.2, 16.0, 12, (0.54, 0.46, 0.35), 0.80, 0.0, 0.70),
                    _cyl( 24.0, 33.0, 0.0, 6.8, 0.3, 14.0, 12, (0.16, 0.19, 0.24), 0.50, 0.15, 0.45),
                ],
            },
            {
                "name": "Catedral de Burgos",
                "lat": 42.34083, "lon": -3.70444, "yaw_deg": 18.0, "excl_radius_m": 62.0,
                "parts": _gothic_cathedral_parts(92.0, 46.0, 24.0, 84.0, (0.66, 0.62, 0.53), (0.34, 0.18, 0.10)),
            },
            {
                "name": "Catedral de Leon",
                "lat": 42.59944, "lon": -5.56717, "yaw_deg": 12.0, "excl_radius_m": 54.0,
                "parts": _gothic_cathedral_parts(84.0, 38.0, 25.0, 68.0, (0.64, 0.56, 0.42), (0.32, 0.17, 0.10)),
            },
            {
                "name": "Catedral Nueva de Salamanca",
                "lat": 40.96075, "lon": -5.66656, "yaw_deg": -10.0, "excl_radius_m": 62.0,
                "parts": _gothic_cathedral_parts(94.0, 44.0, 26.0, 92.0, (0.66, 0.53, 0.33), (0.36, 0.20, 0.11)),
            },
            {
                "name": "Murallas de Avila (Puerta del Alcazar)",
                "lat": 40.65656, "lon": -4.70032, "yaw_deg": 0.0, "excl_radius_m": 28.0,
                "parts": [
                    _box(0.0, -3.0, 0.0, 6.0, 13.0, 64.0, (0.48, 0.42, 0.34), 0.86, 0.0, 0.40),
                    _cyl(0.0, -3.0, -14.0, 4.8, 4.5, 22.0, 12, (0.50, 0.44, 0.36), 0.84, 0.0, 0.55),
                    _cyl(0.0, -3.0,  14.0, 4.8, 4.5, 22.0, 12, (0.50, 0.44, 0.36), 0.84, 0.0, 0.55),
                    _box(0.0, 14.0, 0.0, 6.4, 4.5, 28.0, (0.50, 0.44, 0.36), 0.84, 0.0, 0.55),
                ],
            },
        ],
    }

    # 5. Southern Aragon & Teruel
    aragon_south = {
        "region_id": "es_aragon_south",
        "default_zone": 7,
        "default_road_style": 2,
        "zones": [
            # Albarracin medieval pink-rodeno village core
            {"south": 40.402, "west": -1.450, "north": 40.412, "east": -1.436, "scenery_style": 2, "road_style": 3, "max_height_m": 10.5},
            # Teruel historic Mudejar center
            {"south": 40.338, "west": -1.114, "north": 40.348, "east": -1.102, "scenery_style": 4, "road_style": 3, "max_height_m": 14.5},
            # Valderrobres, Cantavieja, Mirambel, Rubielos de Mora stone heritage villages
            {"south": 40.870, "west": 0.148, "north": 40.880, "east": 0.162, "scenery_style": 4, "road_style": 3, "max_height_m": 11.0},
            {"south": 40.520, "west": -0.410, "north": 40.530, "east": -0.398, "scenery_style": 4, "road_style": 3, "max_height_m": 11.0},
            {"south": 40.190, "west": -0.660, "north": 40.200, "east": -0.646, "scenery_style": 4, "road_style": 3, "max_height_m": 11.0},
            # Sierra de Albarracin / Gudar-Javalambre / Maestrazgo highlands (>1050m)
            {"south": 39.850, "west": -2.150, "north": 41.000, "east": 0.550, "min_elev": 1050.0, "max_elev": 4000.0, "scenery_style": 2, "road_style": 1, "max_height_m": 11.0},
        ],
        "vegetation_zones": [
            # Sierra de Albarracin, Gudar & Javalambre mountain pine / Scots pine / juniper
            {"south": 39.85, "west": -2.15, "north": 41.65, "east": 0.55, "min_elev": 1050.0, "max_elev": 4000.0, "sp0": 1, "sp1": 6, "sp2": 0, "w0": 0.56, "w1": 0.28},
            # Bajo Aragon & Ebro valley Mediterranean holm oak + maritime pine + riparian poplar
            {"south": 39.85, "west": -2.15, "north": 41.65, "east": 0.55, "sp0": 0, "sp1": 8, "sp2": 2, "w0": 0.56, "w1": 0.28},
        ],
        "landmarks": [
            {
                "name": "Torre Mudejar de El Salvador Teruel",
                "lat": 40.34224, "lon": -1.10742, "yaw_deg": 0.0, "excl_radius_m": 20.0,
                "parts": [
                    _box(0.0, -3.0, 0.0, 9.2, 34.0, 9.2, (0.48, 0.30, 0.18), 0.76, 0.0, 0.70),
                    _box(0.0, 31.0, 0.0, 7.6, 8.0, 7.6, (0.52, 0.34, 0.20), 0.72, 0.0, 0.80),
                    _cyl(0.0, 39.0, 0.0, 5.2, 0.3, 6.0, 4, (0.28, 0.14, 0.08), 0.68, 0.0, 0.40),
                ],
            },
            {
                "name": "Catedral de Teruel",
                "lat": 40.34340, "lon": -1.10722, "yaw_deg": 5.0, "excl_radius_m": 34.0,
                "parts": _church_parts(48.0, 22.0, 17.0, 4.5, 36.0, (0.46, 0.31, 0.20), (0.30, 0.14, 0.08), (0.58, 0.44, 0.30)),
            },
            {
                "name": "Castillo y Murallas de Albarracin",
                "lat": 40.40678, "lon": -1.44267, "yaw_deg": -20.0, "excl_radius_m": 36.0,
                "parts": [
                    _box(0.0, -5.0, 0.0, 46.0, 14.0, 24.0, (0.52, 0.38, 0.31), 0.86, 0.0, 0.40),
                    _box(-16.0, -5.0, 0.0, 11.0, 24.0, 11.0, (0.54, 0.40, 0.32), 0.84, 0.0, 0.55),
                    _cyl(18.0, -5.0, 4.0, 5.5, 5.0, 20.0, 10, (0.52, 0.38, 0.31), 0.84, 0.0, 0.50),
                ],
            },
            {
                "name": "Castillo de los Calatravos Alcaniz",
                "lat": 41.04930, "lon": -0.13250, "yaw_deg": 15.0, "excl_radius_m": 44.0,
                "parts": [
                    _box(0.0, -5.0, 0.0, 56.0, 16.0, 36.0, (0.54, 0.45, 0.34), 0.82, 0.0, 0.45),
                    _box(-18.0, -5.0, -10.0, 13.0, 28.0, 13.0, (0.56, 0.47, 0.35), 0.80, 0.0, 0.65),
                    _gable(12.0, 11.0, 0.0, 28.0, 4.2, 22.0, (0.32, 0.16, 0.09), (0.54, 0.45, 0.34), 0.78),
                ],
            },
            {
                "name": "Castillo de Peracense",
                "lat": 40.63832, "lon": -1.47378, "yaw_deg": -30.0, "excl_radius_m": 32.0,
                "parts": [
                    _box(0.0, -6.0, 0.0, 44.0, 16.0, 22.0, (0.48, 0.25, 0.18), 0.88, 0.0, 0.40),
                    _box(-12.0, 10.0, 0.0, 10.0, 14.0, 10.0, (0.50, 0.26, 0.19), 0.86, 0.0, 0.55),
                ],
            },
        ],
    }

    return {
        rid: data
        for data in (euskadi, picos, galicia, cyl, aragon_south)
        for rid in (data["region_id"],)
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--output-dir", type=Path, default=PACKS)
    args = ap.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    styles = build_styles()
    for rid, payload in styles.items():
        out = args.output_dir / f"{rid}_style.json"
        out.write_text(json.dumps(payload, indent=2), encoding="utf-8")
        print(f"[STYLE] Wrote {out} ({len(payload['zones'])} zones, {len(payload['vegetation_zones'])} veg zones, {len(payload['landmarks'])} landmarks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
