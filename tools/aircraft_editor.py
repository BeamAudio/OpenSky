#!/usr/bin/env python3
"""OpenSky AircraftEditor — X-Plane Plane Maker style external aircraft add-on studio.

Creates, edits, inspects GLB nodes/materials, validates, packages, and test-flies
external OpenSky aircraft add-ons without modifying core simulator source or game files.

Usage:
    python3 tools/aircraft_editor.py [--port 8765] [--no-browser] [--aircraft-dir <path>]
"""

from __future__ import annotations

import argparse
import http.server
import json
import os
import shutil
import struct
import subprocess
import sys
import urllib.parse
import webbrowser
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.package_aircraft import parse_manifest, validate as validate_aircraft_pkg  # noqa: E402

BUILTIN_AIRCRAFT_DIR = ROOT / "game" / "aircraft"

TEMPLATES: dict[str, dict[str, Any]] = {
    "high_wing_piston": {
        "label": "High-Wing Piston Trainer (180 HP, 28V)",
        "systems_profile": "single_piston_v1",
        "bus_voltage": 28,
        "has_wipers": True,
        "canopy_continuous": False,
        "starts_cold_and_dark": False,
        "left_tank_capacity_gal": 26.5,
        "right_tank_capacity_gal": 26.5,
        "oil_capacity_quarts": 8.0,
        "max_flaps_deg": 30,
        "max_flap_speed_kt": 110,
        "cockpit_eye_height_m": 0.635,
        "parking_height_m": 1.38,
        "nose_gear_forward_m": 2.0,
        "main_gear_aft_m": 0.60,
        "main_gear_half_track_m": 1.45,
        "wing_area_sqft": 174.0,
        "wing_span_ft": 36.1,
        "wing_chord_ft": 4.9,
        "empty_weight_lbs": 1640.0,
        "cg_x_in": 41.0,
        "engine_hp": 180.0,
        "max_rpm": 2700.0,
    },
    "low_wing_rotax_bubble": {
        "label": "Low-Wing Rotax 912 Bubble Canopy (100 HP, 14V)",
        "systems_profile": "rotax_912_uls_v1",
        "bus_voltage": 14,
        "has_wipers": False,
        "canopy_continuous": True,
        "starts_cold_and_dark": True,
        "left_tank_capacity_gal": 13.2,
        "right_tank_capacity_gal": 13.2,
        "oil_capacity_quarts": 3.2,
        "max_flaps_deg": 38,
        "max_flap_speed_kt": 67,
        "cockpit_eye_height_m": 0.56,
        "parking_height_m": 1.14,
        "nose_gear_forward_m": 1.31,
        "main_gear_aft_m": 0.31,
        "main_gear_half_track_m": 0.925,
        "wing_area_sqft": 124.0,
        "wing_span_ft": 29.5,
        "wing_chord_ft": 4.2,
        "empty_weight_lbs": 815.0,
        "cg_x_in": 32.0,
        "engine_hp": 100.0,
        "max_rpm": 5800.0,
    },
    "stol_bush": {
        "label": "STOL Backcountry High-Wing (210 HP, 28V)",
        "systems_profile": "single_piston_v1",
        "bus_voltage": 28,
        "has_wipers": True,
        "canopy_continuous": False,
        "starts_cold_and_dark": True,
        "left_tank_capacity_gal": 32.0,
        "right_tank_capacity_gal": 32.0,
        "oil_capacity_quarts": 9.0,
        "max_flaps_deg": 45,
        "max_flap_speed_kt": 95,
        "cockpit_eye_height_m": 0.68,
        "parking_height_m": 1.52,
        "nose_gear_forward_m": 2.15,
        "main_gear_aft_m": 0.55,
        "main_gear_half_track_m": 1.60,
        "wing_area_sqft": 185.0,
        "wing_span_ft": 37.5,
        "wing_chord_ft": 5.1,
        "empty_weight_lbs": 1720.0,
        "cg_x_in": 40.5,
        "engine_hp": 210.0,
        "max_rpm": 2700.0,
    },
}

CANONICAL_NODE_ROLES = [
    "prop_blur", "prop_blades", "flap_left", "flap_right",
    "aileron_left", "aileron_right", "elevator", "rudder",
    "nose_gear", "cockpit_windshield", "cockpit_glazing",
]


def default_user_aircraft_dir() -> Path:
    if os.name == "nt":
        base = Path(os.environ.get("APPDATA", Path.home() / "AppData" / "Roaming"))
    else:
        base = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config"))
    return base / "opensky-vfr" / "aircraft"


def inspect_glb(path: Path) -> dict[str, Any]:
    if not path.is_file():
        return {"ok": False, "error": f"File not found: {path}", "nodes": [], "materials": []}
    try:
        raw = path.read_bytes()
        if len(raw) < 20:
            return {"ok": False, "error": "Not a binary GLB (too small)", "nodes": [], "materials": []}
        magic, _ver, _length = struct.unpack_from("<III", raw, 0)
        if magic != 0x46546C67:
            return {"ok": False, "error": "Invalid GLB magic header", "nodes": [], "materials": []}
        clen, ctype = struct.unpack_from("<II", raw, 12)
        if ctype != 0x4E4F534A or 20 + clen > len(raw):
            return {"ok": False, "error": "Missing JSON chunk in GLB", "nodes": [], "materials": []}
        j = json.loads(raw[20:20 + clen].decode("utf-8"))
        nodes = [n.get("name", f"node_{i}") for i, n in enumerate(j.get("nodes", []))]
        materials = [m.get("name", f"mat_{i}") for i, m in enumerate(j.get("materials", []))]
        return {"ok": True, "nodes": nodes, "materials": materials}
    except Exception as exc:
        return {"ok": False, "error": str(exc), "nodes": [], "materials": []}


# Editor fields are imperial; JSBSim files may declare metric units per element.
JSB_FIELDS = (  # (key, xpath, unit-holder xpath, {unit: factor to editor unit})
    ("wing_area_sqft", "./metrics/wingarea", "./metrics/wingarea", {"M2": 10.7639104, "FT2": 1.0}),
    ("wing_span_ft", "./metrics/wingspan", "./metrics/wingspan", {"M": 3.2808399, "FT": 1.0}),
    ("wing_chord_ft", "./metrics/chord", "./metrics/chord", {"M": 3.2808399, "FT": 1.0}),
    ("empty_weight_lbs", "./mass_balance/emptywt", "./mass_balance/emptywt", {"KG": 2.20462262, "LBS": 1.0}),
    ("cg_x_in", "./mass_balance/location[@name='CG']/x", "./mass_balance/location[@name='CG']",
     {"M": 39.3700787, "FT": 12.0, "IN": 1.0}),
)


def _unit_factor(root: ET.Element, holder: str, table: dict[str, float]) -> float:
    el = root.find(holder)
    unit = (el.attrib.get("unit", "") if el is not None else "").upper()
    return table.get(unit, 1.0)


def read_jsbsim_summary(fm_dir: Path) -> dict[str, float]:
    out = {
        "wing_area_sqft": 174.0, "wing_span_ft": 36.1, "wing_chord_ft": 4.9,
        "empty_weight_lbs": 1640.0, "cg_x_in": 41.0,
    }
    xml_path = fm_dir / f"{fm_dir.name}.xml"
    if not xml_path.is_file():
        return out
    try:
        root = ET.parse(xml_path).getroot()
        for key, xpath, holder, table in JSB_FIELDS:
            el = root.find(xpath)
            if el is not None and el.text:
                try:
                    out[key] = round(float(el.text.strip()) * _unit_factor(root, holder, table), 3)
                except ValueError:
                    pass
    except Exception:
        pass
    return out


def update_jsbsim_summary(fm_dir: Path, jsb: dict[str, Any]) -> None:
    xml_path = fm_dir / f"{fm_dir.name}.xml"
    if not xml_path.is_file():
        return
    try:
        tree = ET.parse(xml_path)
        root = tree.getroot()
        changed = False
        for key, xpath, holder, table in JSB_FIELDS:
            el = root.find(xpath)
            if key not in jsb or el is None or not el.text:
                continue
            factor = _unit_factor(root, holder, table)
            new_val = float(jsb[key]) / factor
            # Skip no-op saves so the file's units, precision and formatting stay untouched.
            if abs(new_val - float(el.text.strip())) * factor < 1e-3:
                continue
            el.text = f"{new_val:.5f}".rstrip("0").rstrip(".")
            changed = True
        if changed:
            tree.write(xml_path, encoding="utf-8", xml_declaration=True)
    except Exception:
        pass


def write_addon_from_template(addon_dir: Path, ac_id: str, name: str, tpl_key: str,
                              manufacturer: str, registration: str) -> None:
    tpl = TEMPLATES.get(tpl_key, TEMPLATES["high_wing_piston"])
    addon_dir.mkdir(parents=True, exist_ok=True)
    eng_dir = addon_dir / "engine"
    models_dir = addon_dir / "models"
    eng_dir.mkdir(exist_ok=True)
    models_dir.mkdir(exist_ok=True)

    # Copy starter GLB geometry into the standalone add-on so it never depends on @shared/
    ext_src = ROOT / "game" / "assets" / "models" / "aircraft" / "c172s_exterior.glb"
    ckpt_src = ROOT / "game" / "assets" / "models" / "aircraft" / "c172s_cockpit.glb"
    if ext_src.is_file():
        shutil.copy2(ext_src, models_dir / "exterior.glb")
    if ckpt_src.is_file():
        shutil.copy2(ckpt_src, models_dir / "cockpit.glb")

    ini_lines = [
        "# OpenSky External Aircraft Add-On Manifest (v2)",
        "format = opensky-aircraft",
        "version = 2",
        f"id = {ac_id}",
        f"name = {name}",
        f"manufacturer = {manufacturer or 'Custom'}",
        f"model = {ac_id.upper()}",
        f"registration = {registration or 'EC-MOD'}",
        f"systems_profile = {tpl['systems_profile']}",
        "min_sim_version = 0.3.7",
        "flight_model_dir = .",
        "exterior_model = models/exterior.glb",
        "cockpit_model = models/cockpit.glb",
        f"cockpit_eye_height_m = {tpl['cockpit_eye_height_m']}",
        f"max_flaps_deg = {tpl['max_flaps_deg']}",
        f"max_flap_speed_kt = {tpl['max_flap_speed_kt']}",
        f"left_tank_capacity_gal = {tpl['left_tank_capacity_gal']}",
        f"right_tank_capacity_gal = {tpl['right_tank_capacity_gal']}",
        f"oil_capacity_quarts = {tpl['oil_capacity_quarts']}",
        f"bus_voltage = {tpl['bus_voltage']}",
        f"parking_height_m = {tpl['parking_height_m']}",
        f"nose_gear_forward_m = {tpl['nose_gear_forward_m']}",
        f"main_gear_aft_m = {tpl['main_gear_aft_m']}",
        f"main_gear_half_track_m = {tpl['main_gear_half_track_m']}",
        f"has_wipers = {'true' if tpl['has_wipers'] else 'false'}",
        f"canopy_continuous = {'true' if tpl['canopy_continuous'] else 'false'}",
        f"starts_cold_and_dark = {'true' if tpl['starts_cold_and_dark'] else 'false'}",
        "node.prop_blur = PropBlurDisc",
        "node.prop_blades = PropBlades",
        "node.flap_left = Flap_L",
        "node.flap_right = Flap_R",
        "node.aileron_left = Aileron_L",
        "node.aileron_right = Aileron_R",
        "node.elevator = Elevator",
        "node.rudder = Rudder",
        "node.nose_gear = NoseGear",
    ]
    (addon_dir / "aircraft.ini").write_text("\n".join(ini_lines) + "\n", encoding="utf-8")

    # Copy base JSBSim FDM and adjust key metrics/mass for the selected template
    base_fdm = BUILTIN_AIRCRAFT_DIR / "c172s"
    shutil.copy2(base_fdm / "c172s.xml", addon_dir / f"{ac_id}.xml")
    for xf in (base_fdm / "engine").glob("*.xml"):
        shutil.copy2(xf, eng_dir / xf.name)
    update_jsbsim_summary(addon_dir, tpl)


def write_manifest(path: Path, kv: dict[str, str]) -> None:
    lines = ["# OpenSky External Aircraft Add-On Manifest (v2)"]
    ordered = [
        "format", "version", "id", "name", "manufacturer", "model", "registration",
        "systems_profile", "min_sim_version", "flight_model_dir", "exterior_model",
        "cockpit_model", "rain_front", "rain_side", "cockpit_eye_height_m",
        "max_flaps_deg", "max_flap_speed_kt", "left_tank_capacity_gal",
        "right_tank_capacity_gal", "oil_capacity_quarts", "bus_voltage",
        "parking_height_m", "nose_gear_forward_m", "main_gear_aft_m",
        "main_gear_half_track_m", "has_wipers", "canopy_continuous", "starts_cold_and_dark",
    ]
    emitted = set()
    for k in ordered:
        v = str(kv.get(k, "")).strip()
        if v:
            lines.append(f"{k} = {v}")
            emitted.add(k)
    for k in sorted(kv):
        if k in emitted:
            continue
        v = str(kv[k]).strip()
        if v:
            lines.append(f"{k} = {v}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


HTML_UI = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1.0">
<title>OpenSky AircraftEditor — Plane Maker Studio</title>
<style>
  :root{
    --bg:#0d131b; --surface:#121b26; --panel:#162231; --border:#24384e;
    --blue:#3da0ff; --gold:#d8a85c; --text:#e8edf2; --muted:#8aa0b8;
    --ok:#4ade80; --err:#f87171;
  }
  *{box-sizing:border-box;margin:0;padding:0}
  body{background:var(--bg);color:var(--text);font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;font-size:13px;height:100vh;display:flex;flex-direction:column;overflow:hidden}
  header{background:#090e14;border-bottom:1px solid var(--border);padding:10px 16px;display:flex;align-items:center;justify-content:space-between;gap:12px}
  header .title{display:flex;align-items:center;gap:10px}
  header h1{font-size:15px;font-weight:700;letter-spacing:.4px}
  .pill{font-size:10.5px;padding:2px 8px;border-radius:999px;border:1px solid var(--blue);color:var(--blue);text-transform:uppercase;font-weight:700}
  .main{flex:1;display:flex;overflow:hidden}
  .sidebar{width:250px;background:var(--surface);border-right:1px solid var(--border);display:flex;flex-direction:column;padding:10px;gap:8px;overflow:auto}
  .center{flex:1;display:flex;flex-direction:column;overflow:hidden}
  .blueprint-wrap{background:#091019;border-bottom:1px solid var(--border);padding:10px;height:290px;display:flex;flex-direction:column}
  .blueprint-hdr{display:flex;justify-content:space-between;align-items:center;font-size:11px;color:var(--muted);margin-bottom:6px}
  canvas{flex:1;width:100%;height:100%;background:#070c12;border:1px solid var(--border);border-radius:6px}
  .tabs{display:flex;background:var(--surface);border-bottom:1px solid var(--border)}
  .tabs button{background:none;border:none;color:var(--muted);padding:10px 16px;cursor:pointer;font:inherit;font-weight:600;border-bottom:2px solid transparent}
  .tabs button.active{color:var(--text);border-bottom-color:var(--gold);background:var(--panel)}
  .tab-body{flex:1;overflow:auto;padding:14px}
  .grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(220px,1fr));gap:10px;margin-bottom:12px}
  .field{background:var(--panel);border:1px solid var(--border);border-radius:6px;padding:8px}
  .field label{display:block;font-size:11px;color:var(--muted);margin-bottom:4px}
  .field input,.field select{width:100%;background:#0a1119;border:1px solid #28415a;color:var(--text);padding:6px 8px;border-radius:4px;font:inherit}
  .ac-item{padding:8px 10px;border:1px solid var(--border);border-radius:6px;cursor:pointer;background:var(--panel)}
  .ac-item.active{border-color:var(--gold);background:#1b293b}
  .ac-item .id{font-weight:700;font-size:12.5px}
  .ac-item .meta{font-size:11px;color:var(--muted);margin-top:2px}
  .btn{background:#1b2b3e;border:1px solid var(--border);color:var(--text);padding:7px 12px;border-radius:5px;cursor:pointer;font:inherit;font-weight:600}
  .btn:hover{border-color:var(--blue)}
  .btn.primary{background:var(--gold);color:#0d131b;border-color:var(--gold)}
  .btn.blue{background:var(--blue);color:#06101b;border-color:var(--blue)}
  .row{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:10px}
  .log{background:#070c12;border:1px solid var(--border);border-radius:6px;padding:10px;font-family:ui-monospace,monospace;font-size:11.5px;white-space:pre-wrap;min-height:140px;color:#b8d0e8}
  .modal-bg{position:fixed;inset:0;background:rgba(0,0,0,.65);display:none;align-items:center;justify-content:center}
  .modal{background:var(--surface);border:1px solid var(--border);border-radius:8px;padding:16px;width:440px;max-width:95vw}
  .modal h2{font-size:15px;margin-bottom:10px}
</style>
</head>
<body>
<header>
  <div class="title">
    <span class="pill">Plane Maker</span>
    <h1>OpenSky AircraftEditor</h1>
    <span id="addonRoot" style="font-size:11px;color:var(--muted)"></span>
  </div>
  <div class="row" style="margin:0">
    <button class="btn" onclick="openNewModal()">+ New Add-On</button>
    <button class="btn primary" onclick="saveAircraft()">Save Changes</button>
    <button class="btn blue" onclick="testFly()">Test-Fly</button>
  </div>
</header>
<div class="main">
  <aside class="sidebar">
    <div style="font-size:11px;color:var(--muted);text-transform:uppercase;letter-spacing:.6px">External Add-Ons</div>
    <div id="addonList" style="display:flex;flex-direction:column;gap:6px"></div>
    <div style="font-size:11px;color:var(--muted);text-transform:uppercase;letter-spacing:.6px;margin-top:10px">Built-In (Read-Only)</div>
    <div id="builtinList" style="display:flex;flex-direction:column;gap:6px"></div>
  </aside>
  <section class="center">
    <div class="blueprint-wrap">
      <div class="blueprint-hdr">
        <span>LIVE SCHEMATIC BLUEPRINT — SIDE PROFILE (m) &amp; PLANFORM (CG / GEAR / EYEPOINT)</span>
        <span id="statusTxt" style="color:var(--gold)">Ready</span>
      </div>
      <canvas id="bpCanvas"></canvas>
    </div>
    <div class="tabs">
      <button class="active" onclick="showTab(0,this)">1. Identity &amp; Systems</button>
      <button onclick="showTab(1,this)">2. Geometry &amp; JSBSim</button>
      <button onclick="showTab(2,this)">3. 3D GLB Nodes &amp; PBR Materials</button>
      <button onclick="showTab(3,this)">4. Validate &amp; Package ZIP</button>
    </div>
    <div class="tab-body" id="tab0">
      <div class="grid">
        <div class="field"><label>Aircraft ID (id)</label><input id="f_id" readonly></div>
        <div class="field"><label>Display Name (name)</label><input id="f_name"></div>
        <div class="field"><label>Manufacturer</label><input id="f_manufacturer"></div>
        <div class="field"><label>Model</label><input id="f_model"></div>
        <div class="field"><label>Registration</label><input id="f_registration"></div>
        <div class="field"><label>Systems Profile</label>
          <select id="f_systems_profile">
            <option value="single_piston_v1">single_piston_v1 (28V Lycoming)</option>
            <option value="rotax_912_uls_v1">rotax_912_uls_v1 (14V Rotax)</option>
          </select>
        </div>
        <div class="field"><label>Bus Voltage (14 or 28)</label><input id="f_bus_voltage" type="number" step="1"></div>
        <div class="field"><label>Min Sim Version</label><input id="f_min_sim_version" placeholder="0.3.7"></div>
        <div class="field"><label>Left Fuel Tank (gal)</label><input id="f_left_tank_capacity_gal" type="number" step="0.1"></div>
        <div class="field"><label>Right Fuel Tank (gal)</label><input id="f_right_tank_capacity_gal" type="number" step="0.1"></div>
        <div class="field"><label>Oil Capacity (qt)</label><input id="f_oil_capacity_quarts" type="number" step="0.1"></div>
        <div class="field"><label>Max Flaps (deg)</label><input id="f_max_flaps_deg" type="number" step="1"></div>
        <div class="field"><label>Max Flap Speed (kt)</label><input id="f_max_flap_speed_kt" type="number" step="1"></div>
        <div class="field"><label>Has Windshield Wipers</label>
          <select id="f_has_wipers"><option value="true">true</option><option value="false">false</option></select>
        </div>
        <div class="field"><label>Continuous 360° Bubble Canopy</label>
          <select id="f_canopy_continuous"><option value="false">false</option><option value="true">true</option></select>
        </div>
        <div class="field"><label>Starts Cold &amp; Dark</label>
          <select id="f_starts_cold_and_dark"><option value="false">false</option><option value="true">true</option></select>
        </div>
      </div>
    </div>
    <div class="tab-body" id="tab1" style="display:none">
      <div class="grid">
        <div class="field"><label>Pilot Eye Height (m)</label><input id="f_cockpit_eye_height_m" type="number" step="0.01" oninput="drawBlueprint()"></div>
        <div class="field"><label>Parking Height (m)</label><input id="f_parking_height_m" type="number" step="0.01" oninput="drawBlueprint()"></div>
        <div class="field"><label>Nose Gear Forward (m)</label><input id="f_nose_gear_forward_m" type="number" step="0.01" oninput="drawBlueprint()"></div>
        <div class="field"><label>Main Gear Aft (m)</label><input id="f_main_gear_aft_m" type="number" step="0.01" oninput="drawBlueprint()"></div>
        <div class="field"><label>Main Gear Half-Track (m)</label><input id="f_main_gear_half_track_m" type="number" step="0.01" oninput="drawBlueprint()"></div>
        <div class="field"><label>JSBSim Wing Area (sq ft)</label><input id="j_wing_area_sqft" type="number" step="0.5" oninput="drawBlueprint()"></div>
        <div class="field"><label>JSBSim Wing Span (ft)</label><input id="j_wing_span_ft" type="number" step="0.1" oninput="drawBlueprint()"></div>
        <div class="field"><label>JSBSim Wing Chord (ft)</label><input id="j_wing_chord_ft" type="number" step="0.1" oninput="drawBlueprint()"></div>
        <div class="field"><label>JSBSim Empty Weight (lbs)</label><input id="j_empty_weight_lbs" type="number" step="5"></div>
        <div class="field"><label>JSBSim CG X (in)</label><input id="j_cg_x_in" type="number" step="0.5" oninput="drawBlueprint()"></div>
      </div>
    </div>
    <div class="tab-body" id="tab2" style="display:none">
      <div class="grid">
        <div class="field"><label>Exterior GLB (relative)</label><input id="f_exterior_model"></div>
        <div class="field"><label>Cockpit GLB (relative)</label><input id="f_cockpit_model"></div>
      </div>
      <div class="row">
        <button class="btn" onclick="inspectGlbs()">Inspect GLB Nodes &amp; Materials</button>
      </div>
      <div style="display:grid;grid-template-columns:1fr 1fr;gap:12px">
        <div class="field"><label>Canonical Animation Nodes (node.*)</label><div id="nodeMapBox"></div></div>
        <div class="field"><label>Cockpit PBR Material Classes (material.*)</label><div id="matMapBox"></div></div>
      </div>
    </div>
    <div class="tab-body" id="tab3" style="display:none">
      <div class="row">
        <input id="pkgVersion" value="1.0.0" style="width:120px;background:#0a1119;border:1px solid #28415a;color:#fff;padding:6px;border-radius:4px">
        <button class="btn" onclick="validatePkg()">Validate Package</button>
        <button class="btn primary" onclick="packageZip()">Export Standalone Release ZIP</button>
      </div>
      <div id="valLog" class="log">Select an external add-on and click Validate Package.</div>
    </div>
  </section>
</div>
<div class="modal-bg" id="newModal">
  <div class="modal">
    <h2>Create External Aircraft Add-On</h2>
    <div class="field" style="margin-bottom:8px"><label>Aircraft ID (lowercase, e.g. bush_cub_180)</label><input id="n_id" value="custom_flyer"></div>
    <div class="field" style="margin-bottom:8px"><label>Display Name</label><input id="n_name" value="Custom VFR Flyer"></div>
    <div class="field" style="margin-bottom:8px"><label>Manufacturer</label><input id="n_mfg" value="OpenSky Modder"></div>
    <div class="field" style="margin-bottom:8px"><label>Registration</label><input id="n_reg" value="EC-MOD"></div>
    <div class="field" style="margin-bottom:12px"><label>Starter Template</label>
      <select id="n_tpl">
        <option value="high_wing_piston">High-Wing Piston Trainer (180 HP, 28V)</option>
        <option value="low_wing_rotax_bubble">Low-Wing Rotax 912 Bubble Canopy (100 HP, 14V)</option>
        <option value="stol_bush">STOL Backcountry High-Wing (210 HP, 28V)</option>
      </select>
    </div>
    <div class="row" style="justify-content:flex-end;margin:0">
      <button class="btn" onclick="closeNewModal()">Cancel</button>
      <button class="btn primary" onclick="createAddon()">Create Add-On</button>
    </div>
  </div>
</div>
<script>
const NODE_ROLES = """ + json.dumps(CANONICAL_NODE_ROLES) + r""";
let curId = '', curReadOnly = false, curManifest = {}, curExtNodes = [], curCkptMats = [];

async function api(url, body=null) {
  const res = await fetch(url, body ? {method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)} : {});
  return res.json();
}
function setStatus(s){ document.getElementById('statusTxt').textContent = s; }
function showTab(i, btn){
  document.querySelectorAll('.tab-body').forEach((el,idx)=>el.style.display=idx===i?'block':'none');
  document.querySelectorAll('.tabs button').forEach(b=>b.classList.remove('active'));
  btn.classList.add('active');
}
function openNewModal(){ document.getElementById('newModal').style.display='flex'; }
function closeNewModal(){ document.getElementById('newModal').style.display='none'; }

async function loadCatalog(selectId=null) {
  const data = await api('/api/catalog');
  document.getElementById('addonRoot').textContent = 'Add-On Root: ' + data.user_root;
  const renderList = (elId, items, ro) => {
    const el = document.getElementById(elId); el.innerHTML = '';
    for (const a of items) {
      const d = document.createElement('div');
      d.className = 'ac-item' + (a.id===curId ? ' active' : '');
      d.innerHTML = `<div class="id">${a.name}</div><div class="meta">${a.id} · ${a.systems_profile}</div>`;
      d.onclick = () => loadAircraft(a.id, ro);
      el.appendChild(d);
    }
  };
  renderList('addonList', data.addons, false);
  renderList('builtinList', data.builtins, true);
  if (selectId) await loadAircraft(selectId, false);
  else if (!curId && data.addons.length) await loadAircraft(data.addons[0].id, false);
  else if (!curId && data.builtins.length) await loadAircraft(data.builtins[0].id, true);
}

async function loadAircraft(id, ro) {
  curId = id; curReadOnly = ro;
  const d = await api('/api/aircraft?id=' + encodeURIComponent(id) + '&builtin=' + (ro?1:0));
  curManifest = d.manifest || {};
  const keys = ['id','name','manufacturer','model','registration','systems_profile','bus_voltage','min_sim_version',
    'left_tank_capacity_gal','right_tank_capacity_gal','oil_capacity_quarts','max_flaps_deg','max_flap_speed_kt',
    'has_wipers','canopy_continuous','starts_cold_and_dark','cockpit_eye_height_m','parking_height_m',
    'nose_gear_forward_m','main_gear_aft_m','main_gear_half_track_m','exterior_model','cockpit_model'];
  for (const k of keys) {
    const el = document.getElementById('f_' + k);
    if (el) el.value = curManifest[k] ?? '';
  }
  const j = d.jsbsim || {};
  for (const k of ['wing_area_sqft','wing_span_ft','wing_chord_ft','empty_weight_lbs','cg_x_in']) {
    document.getElementById('j_' + k).value = j[k] ?? '';
  }
  curExtNodes = (d.ext_glb && d.ext_glb.nodes) || [];
  curCkptMats = (d.ckpt_glb && d.ckpt_glb.materials) || [];
  renderMappings();
  drawBlueprint();
  loadCatalog_highlight();
  setStatus(ro ? ('Viewing built-in ' + id + ' (read-only)') : ('Editing ' + id));
}
function loadCatalog_highlight(){
  document.querySelectorAll('.ac-item').forEach(el=>el.classList.toggle('active', el.querySelector('.meta').textContent.startsWith(curId+' ')));
}
function esc(s){ return String(s).replace(/&/g,'&amp;').replace(/"/g,'&quot;').replace(/</g,'&lt;').replace(/>/g,'&gt;'); }
function renderMappings(){
  const nb = document.getElementById('nodeMapBox'); nb.innerHTML = '';
  for (const role of NODE_ROLES) {
    const val = curManifest['node.' + role] || '';
    const opts = ['<option value="">(default)</option>'].concat(curExtNodes.map(n=>`<option value="${esc(n)}" ${n===val?'selected':''}>${esc(n)}</option>`));
    nb.innerHTML += `<div style="display:flex;gap:6px;align-items:center;margin:4px 0"><span style="width:120px;font-size:11px">${role}</span><select data-node="${role}">${opts.join('')}</select></div>`;
  }
  const mb = document.getElementById('matMapBox'); mb.innerHTML = '';
  for (const mat of curCkptMats) {
    const val = curManifest['material.' + mat] || '';
    mb.innerHTML += `<div style="display:flex;gap:6px;align-items:center;margin:4px 0"><span style="width:150px;font-size:11px;overflow:hidden;text-overflow:ellipsis">${esc(mat)}</span><select data-mat="${esc(mat)}"><option value="" ${val===''?'selected':''}>auto</option><option value="leather" ${val==='leather'?'selected':''}>leather</option><option value="panel" ${val==='panel'?'selected':''}>panel</option><option value="fabric" ${val==='fabric'?'selected':''}>fabric</option><option value="metal" ${val==='metal'?'selected':''}>metal</option></select></div>`;
  }
}

async function createAddon(){
  const res = await api('/api/create', {
    id: document.getElementById('n_id').value.trim(),
    name: document.getElementById('n_name').value.trim(),
    manufacturer: document.getElementById('n_mfg').value.trim(),
    registration: document.getElementById('n_reg').value.trim(),
    template: document.getElementById('n_tpl').value
  });
  if (!res.ok) { alert(res.error); return; }
  closeNewModal();
  await loadCatalog(res.id);
}

async function saveAircraft(){
  if (curReadOnly) { alert('Built-in aircraft are read-only. Create a new External Add-On instead.'); return; }
  const m = Object.assign({}, curManifest, {format:'opensky-aircraft', version:'2', flight_model_dir: curManifest.flight_model_dir || '.'});
  const keys = ['id','name','manufacturer','model','registration','systems_profile','bus_voltage','min_sim_version',
    'left_tank_capacity_gal','right_tank_capacity_gal','oil_capacity_quarts','max_flaps_deg','max_flap_speed_kt',
    'has_wipers','canopy_continuous','starts_cold_and_dark','cockpit_eye_height_m','parking_height_m',
    'nose_gear_forward_m','main_gear_aft_m','main_gear_half_track_m','exterior_model','cockpit_model'];
  for (const k of keys) m[k] = document.getElementById('f_' + k).value.trim();
  document.querySelectorAll('[data-node]').forEach(s => { if (s.value) m['node.'+s.dataset.node] = s.value; else delete m['node.'+s.dataset.node]; });
  document.querySelectorAll('[data-mat]').forEach(s => { if (s.value) m['material.'+s.dataset.mat] = s.value; else delete m['material.'+s.dataset.mat]; });
  const jsbsim = {};
  for (const k of ['wing_area_sqft','wing_span_ft','wing_chord_ft','empty_weight_lbs','cg_x_in']) {
    jsbsim[k] = parseFloat(document.getElementById('j_' + k).value || '0');
  }
  const r = await api('/api/save', {id:curId, manifest:m, jsbsim});
  setStatus(r.ok ? 'Saved ' + curId : ('Error: ' + r.error));
}

async function inspectGlbs(){
  const r = await api('/api/glb-inspect', {
    id: curId, builtin: curReadOnly,
    exterior_model: document.getElementById('f_exterior_model').value,
    cockpit_model: document.getElementById('f_cockpit_model').value
  });
  curExtNodes = (r.ext_glb && r.ext_glb.nodes) || [];
  curCkptMats = (r.ckpt_glb && r.ckpt_glb.materials) || [];
  renderMappings();
  setStatus('GLB inspected: ' + curExtNodes.length + ' ext nodes, ' + curCkptMats.length + ' ckpt mats');
}

async function validatePkg(){
  const r = await api('/api/validate', {id:curId});
  document.getElementById('valLog').textContent = r.ok ? ('[PASS] Valid standalone aircraft package: ' + curId) : ('[FAIL] ' + r.error);
}
async function packageZip(){
  const r = await api('/api/package', {id:curId, version:document.getElementById('pkgVersion').value.trim()});
  document.getElementById('valLog').textContent = r.output || r.error;
}
async function testFly(){
  const r = await api('/api/test-fly', {id:curId});
  setStatus(r.ok ? ('Launched OpenSky --aircraft ' + curId) : r.error);
}

function drawBlueprint(){
  const c = document.getElementById('bpCanvas');
  const dpr = window.devicePixelRatio || 1;
  c.width = c.clientWidth * dpr; c.height = c.clientHeight * dpr;
  const g = c.getContext('2d'); g.scale(dpr, dpr);
  const W = c.clientWidth, H = c.clientHeight;
  g.fillStyle = '#070c12'; g.fillRect(0,0,W,H);
  g.strokeStyle = '#132133'; g.lineWidth = 1;
  for (let x=0;x<W;x+=28){ g.beginPath(); g.moveTo(x,0); g.lineTo(x,H); g.stroke(); }
  for (let y=0;y<H;y+=28){ g.beginPath(); g.moveTo(0,y); g.lineTo(W,y); g.stroke(); }

  const eye = parseFloat(document.getElementById('f_cockpit_eye_height_m').value)||0.64;
  const ph  = parseFloat(document.getElementById('f_parking_height_m').value)||1.38;
  const ng  = parseFloat(document.getElementById('f_nose_gear_forward_m').value)||2.0;
  const mg  = parseFloat(document.getElementById('f_main_gear_aft_m').value)||0.6;
  const trk = parseFloat(document.getElementById('f_main_gear_half_track_m').value)||1.4;
  const spanM = (parseFloat(document.getElementById('j_wing_span_ft').value)||36)*0.3048;
  const chordM = (parseFloat(document.getElementById('j_wing_chord_ft').value)||4.9)*0.3048;

  // Side view (left half)
  const sc = 28, gx = W*0.26, gy = H*0.76;
  g.strokeStyle = '#29435f'; g.beginPath(); g.moveTo(20, gy); g.lineTo(W*0.48, gy); g.stroke();
  g.strokeStyle = '#3da0ff'; g.lineWidth = 2;
  g.beginPath();
  g.moveTo(gx - ng*sc - 14, gy - ph*sc*0.55);
  g.lineTo(gx - ng*sc + 10, gy - ph*sc*0.85);
  g.lineTo(gx, gy - ph*sc);
  g.lineTo(gx + mg*sc + 70, gy - ph*sc*0.82);
  g.lineTo(gx + mg*sc + 75, gy - ph*sc*1.35);
  g.lineTo(gx + mg*sc + 60, gy - ph*sc*0.72);
  g.lineTo(gx - ng*sc - 14, gy - ph*sc*0.55);
  g.stroke();
  // Gear & eyepoint
  g.strokeStyle = '#d8a85c';
  g.beginPath(); g.arc(gx - ng*sc, gy - 5, 5, 0, Math.PI*2); g.stroke();
  g.beginPath(); g.arc(gx + mg*sc, gy - 6, 6, 0, Math.PI*2); g.stroke();
  g.fillStyle = '#4ade80'; g.beginPath(); g.arc(gx - 6, gy - (ph + eye*0.5)*sc, 4, 0, Math.PI*2); g.fill();
  g.fillStyle = '#8aa0b8'; g.font = '11px monospace';
  g.fillText('SIDE VIEW (gear + eyepoint)', 16, 18);

  // Top view (right half)
  const tx = W*0.74, ty = H*0.52, tsc = 16;
  g.strokeStyle = '#3da0ff'; g.lineWidth = 2;
  g.strokeRect(tx - chordM*tsc*0.5, ty - spanM*tsc*0.5, chordM*tsc, spanM*tsc);
  g.beginPath(); g.moveTo(tx - ng*tsc - 14, ty); g.lineTo(tx + mg*tsc + 65, ty); g.stroke();
  g.strokeStyle = '#d8a85c';
  g.beginPath(); g.arc(tx + mg*tsc, ty - trk*tsc, 4, 0, Math.PI*2); g.stroke();
  g.beginPath(); g.arc(tx + mg*tsc, ty + trk*tsc, 4, 0, Math.PI*2); g.stroke();
  g.fillStyle = '#8aa0b8';
  g.fillText(`PLANFORM (span ${spanM.toFixed(1)}m · track ${(trk*2).toFixed(2)}m)`, W*0.52, 18);
}

window.addEventListener('resize', drawBlueprint);
loadCatalog();
</script>
</body>
</html>
"""


def make_handler(user_root: Path):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args) -> None:
            pass

        def _json(self, obj: Any, code: int = 200) -> None:
            data = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def _body(self) -> dict[str, Any]:
            n = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(n) if n > 0 else b"{}"
            return json.loads(raw.decode("utf-8"))

        def do_GET(self) -> None:
            parsed = urllib.parse.urlparse(self.path)
            if parsed.path == "/":
                html = HTML_UI.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(html)))
                self.end_headers()
                self.wfile.write(html)
                return
            if parsed.path == "/api/catalog":
                def scan(d: Path) -> list[dict[str, str]]:
                    items = []
                    if d.is_dir():
                        for p in sorted(d.iterdir()):
                            ini = p / "aircraft.ini"
                            if p.is_dir() and ini.is_file():
                                try:
                                    m = parse_manifest(ini)
                                    items.append({"id": m.get("id", p.name), "name": m.get("name", p.name),
                                                  "systems_profile": m.get("systems_profile", "single_piston_v1")})
                                except Exception:
                                    pass
                    return items
                self._json({"user_root": str(user_root), "addons": scan(user_root), "builtins": scan(BUILTIN_AIRCRAFT_DIR)})
                return
            if parsed.path == "/api/aircraft":
                qs = urllib.parse.parse_qs(parsed.query)
                ac_id = qs.get("id", [""])[0]
                builtin = qs.get("builtin", ["0"])[0] == "1"
                base = BUILTIN_AIRCRAFT_DIR if builtin else user_root
                pkg_dir = base / ac_id
                if not (pkg_dir / "aircraft.ini").is_file():
                    self._json({"ok": False, "error": "Aircraft not found"}, 404)
                    return
                m = parse_manifest(pkg_dir / "aircraft.ini")
                fm_dir = pkg_dir / m.get("flight_model_dir", ".")
                def glb_path(v: str) -> Path:
                    return (ROOT / "game" / "assets" / v[8:]) if v.startswith("@shared/") else (pkg_dir / v)
                self._json({
                    "ok": True,
                    "manifest": m,
                    "jsbsim": read_jsbsim_summary(fm_dir),
                    "ext_glb": inspect_glb(glb_path(m.get("exterior_model", ""))),
                    "ckpt_glb": inspect_glb(glb_path(m.get("cockpit_model", ""))),
                })
                return
            self._json({"ok": False, "error": "Not found"}, 404)

        def do_POST(self) -> None:
            parsed = urllib.parse.urlparse(self.path)
            b = self._body()
            if parsed.path == "/api/create":
                ac_id = str(b.get("id", "")).strip()
                if not ac_id or not all(c.isalnum() or c in "_-" for c in ac_id):
                    self._json({"ok": False, "error": "Invalid id (use letters, digits, _ or -)"}, 400)
                    return
                dst = user_root / ac_id
                if dst.exists():
                    self._json({"ok": False, "error": f"Add-on '{ac_id}' already exists"}, 400)
                    return
                write_addon_from_template(dst, ac_id, str(b.get("name", ac_id)),
                                          str(b.get("template", "high_wing_piston")),
                                          str(b.get("manufacturer", "OpenSky Modder")),
                                          str(b.get("registration", "EC-MOD")))
                self._json({"ok": True, "id": ac_id})
                return
            if parsed.path == "/api/save":
                ac_id = str(b.get("id", "")).strip()
                pkg_dir = user_root / ac_id
                if not (pkg_dir / "aircraft.ini").is_file():
                    self._json({"ok": False, "error": "External add-on not found"}, 404)
                    return
                manifest = {k: str(v) for k, v in (b.get("manifest") or {}).items()}
                write_manifest(pkg_dir / "aircraft.ini", manifest)
                update_jsbsim_summary(pkg_dir / manifest.get("flight_model_dir", "."), b.get("jsbsim") or {})
                self._json({"ok": True})
                return
            if parsed.path == "/api/glb-inspect":
                ac_id = str(b.get("id", "")).strip()
                base = BUILTIN_AIRCRAFT_DIR if b.get("builtin") else user_root
                pkg_dir = base / ac_id
                def glb_path(v: str) -> Path:
                    return (ROOT / "game" / "assets" / v[8:]) if v.startswith("@shared/") else (pkg_dir / v)
                self._json({
                    "ok": True,
                    "ext_glb": inspect_glb(glb_path(str(b.get("exterior_model", "")))),
                    "ckpt_glb": inspect_glb(glb_path(str(b.get("cockpit_model", "")))),
                })
                return
            if parsed.path == "/api/validate":
                ac_id = str(b.get("id", "")).strip()
                try:
                    validate_aircraft_pkg(user_root / ac_id)
                    self._json({"ok": True})
                except Exception as exc:
                    self._json({"ok": False, "error": str(exc)})
                return
            if parsed.path == "/api/package":
                ac_id = str(b.get("id", "")).strip()
                ver = str(b.get("version", "1.0.0")).strip() or "1.0.0"
                proc = subprocess.run(
                    [sys.executable, str(ROOT / "tools" / "package_aircraft.py"),
                     "--package", str(user_root / ac_id), "--version", ver, "--min-sim-version", "0.3.7"],
                    cwd=ROOT, capture_output=True, text=True, check=False,
                )
                self._json({"ok": proc.returncode == 0, "output": proc.stdout + proc.stderr})
                return
            if parsed.path == "/api/test-fly":
                ac_id = str(b.get("id", "")).strip()
                exe = ROOT / "sim_engine" / "OpenSky"
                if not exe.is_file():
                    self._json({"ok": False, "error": "Build sim_engine/OpenSky first"})
                    return
                subprocess.Popen([str(exe), "--aircraft", ac_id], cwd=ROOT)
                self._json({"ok": True})
                return
            self._json({"ok": False, "error": "Not found"}, 404)

    return Handler


def main() -> int:
    ap = argparse.ArgumentParser(description="OpenSky AircraftEditor (Plane Maker)")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--no-browser", action="store_true")
    ap.add_argument("--aircraft-dir", type=Path, default=default_user_aircraft_dir())
    args = ap.parse_args()
    args.aircraft_dir.mkdir(parents=True, exist_ok=True)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(args.aircraft_dir))
    url = f"http://127.0.0.1:{args.port}/"
    print(f"[AircraftEditor] {url} (add-on root: {args.aircraft_dir})")
    if not args.no_browser:
        webbrowser.open(url)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
