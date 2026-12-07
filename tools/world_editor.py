#!/usr/bin/env python3
"""OpenSky WorldEditor — X-Plane WED-style regional scenery & airport studio.

Reuses builder/build_region.py, builder/pack_preview.py, builder/test_pack.py,
and protocol/pack_format.py without duplicating any baking logic.

Usage:
    python3 tools/world_editor.py [--port 8766] [--no-browser] [--packs-dir <path>]
"""

from __future__ import annotations

import argparse
import http.server
import json
import os
import subprocess
import sys
import threading
import urllib.parse
import webbrowser
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from builder.build_region import PRESETS, QUALITY_PROFILES  # noqa: E402
from protocol.pack_format import PackReader  # noqa: E402

try:
    from builder.pack_preview import render_pack_elevation_heatmap  # noqa: E402
except Exception:  # pragma: no cover
    render_pack_elevation_heatmap = None

LOG_LOCK = threading.Lock()
LOG_LINES: list[str] = []
TASK_BUSY = False


def default_projects_dir() -> Path:
    if os.name == "nt":
        base = Path(os.environ.get("APPDATA", Path.home() / "AppData" / "Roaming"))
    else:
        base = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config"))
    return base / "opensky-vfr" / "world_projects"


def _append_log(line: str) -> None:
    with LOG_LOCK:
        for part in line.splitlines():
            LOG_LINES.append(part)
        if len(LOG_LINES) > 2000:
            del LOG_LINES[:-2000]


def _run_bg(cmd: list[str]) -> bool:
    global TASK_BUSY
    with LOG_LOCK:
        if TASK_BUSY:
            return False
        TASK_BUSY = True
    _append_log("$ " + " ".join(cmd))

    def worker() -> None:
        global TASK_BUSY
        try:
            proc = subprocess.Popen(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
            assert proc.stdout is not None
            for line in iter(proc.stdout.readline, ""):
                _append_log(line)
            proc.stdout.close()
            rc = proc.wait()
            _append_log(f"[done] exit code {rc}")
        except Exception as exc:
            _append_log(f"[ERROR] {exc}")
        finally:
            with LOG_LOCK:
                TASK_BUSY = False

    threading.Thread(target=worker, daemon=True).start()
    return True


def scan_packs(packs_dir: Path) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    packs: list[dict[str, Any]] = []
    airports: list[dict[str, Any]] = []
    if not packs_dir.is_dir():
        return packs, airports
    for p in sorted(packs_dir.iterdir()):
        if not p.is_file() or p.suffix.lower() not in (".nspack", ".nscity", ".nsshd", ".nsscn"):
            continue
        info: dict[str, Any] = {
            "name": p.name,
            "kind": p.suffix.lower(),
            "size_mb": round(p.stat().st_size / (1024 * 1024), 2),
        }
        if p.suffix.lower() == ".nspack":
            try:
                with PackReader(p) as r:
                    m = r.manifest
                    info["bbox"] = m.get("bbox")
                    info["airports"] = len(m.get("airports", []))
                    for ap in m.get("airports", []):
                        airports.append({
                            "id": ap.get("id", ""),
                            "name": ap.get("name", ""),
                            "lat": ap.get("lat", 0.0),
                            "lon": ap.get("lon", 0.0),
                            "pack": p.name,
                        })
            except Exception as exc:
                info["error"] = str(exc)
        packs.append(info)
    return packs, airports


HTML_UI = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1.0">
<title>OpenSky WorldEditor — WED Scenery Studio</title>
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
  header h1{font-size:15px;font-weight:700}
  .pill{font-size:10.5px;padding:2px 8px;border-radius:999px;border:1px solid var(--gold);color:var(--gold);text-transform:uppercase;font-weight:700}
  .main{flex:1;display:flex;overflow:hidden}
  .map-pane{flex:1;display:flex;flex-direction:column;background:#070c12;border-right:1px solid var(--border)}
  .toolbar{padding:8px 12px;background:var(--surface);border-bottom:1px solid var(--border);display:flex;gap:8px;align-items:center;flex-wrap:wrap}
  canvas{flex:1;width:100%;height:100%;cursor:crosshair}
  .inspector{width:460px;background:var(--surface);display:flex;flex-direction:column;overflow:hidden}
  .tabs{display:flex;border-bottom:1px solid var(--border);background:#0f1722}
  .tabs button{flex:1;background:none;border:none;color:var(--muted);padding:10px 6px;cursor:pointer;font:inherit;font-size:12px;font-weight:600;border-bottom:2px solid transparent}
  .tabs button.active{color:var(--text);border-bottom-color:var(--blue);background:var(--panel)}
  .tab-body{flex:1;overflow:auto;padding:12px}
  .field{background:var(--panel);border:1px solid var(--border);border-radius:6px;padding:8px;margin-bottom:8px}
  .field label{display:block;font-size:11px;color:var(--muted);margin-bottom:4px}
  .field input,.field select,.field textarea{width:100%;background:#0a1119;border:1px solid #28415a;color:var(--text);padding:6px 8px;border-radius:4px;font:inherit}
  .btn{background:#1b2b3e;border:1px solid var(--border);color:var(--text);padding:6px 12px;border-radius:5px;cursor:pointer;font:inherit;font-weight:600}
  .btn:hover{border-color:var(--blue)}
  .btn.primary{background:var(--gold);color:#0d131b;border-color:var(--gold)}
  .btn.blue{background:var(--blue);color:#06101b;border-color:var(--blue)}
  .row{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px}
  .log{background:#060a10;border:1px solid var(--border);border-radius:6px;padding:8px;font-family:ui-monospace,monospace;font-size:11px;height:190px;overflow:auto;white-space:pre-wrap;color:#b8d0e8}
  table{width:100%;border-collapse:collapse;font-size:11.5px}
  th,td{padding:5px 6px;border-bottom:1px solid #1c2d42;text-align:left}
  th{color:var(--muted);font-size:10.5px;text-transform:uppercase}
</style>
</head>
<body>
<header>
  <div class="title">
    <span class="pill">WorldEditor</span>
    <h1>OpenSky WorldEditor (WED)</h1>
    <span id="projPath" style="font-size:11px;color:var(--muted)"></span>
  </div>
  <div class="row" style="margin:0">
    <button class="btn" onclick="saveProject()">Save Project + Style</button>
    <button class="btn primary" onclick="buildRegion()">Build Region Pack</button>
    <button class="btn blue" onclick="testFly()">Test-Fly Region</button>
  </div>
</header>
<div class="main">
  <section class="map-pane">
    <div class="toolbar">
      <button class="btn" id="toolBbox" onclick="setTool('bbox')">Tool: Draw BBox</button>
      <button class="btn" id="toolApt" onclick="setTool('airport')">Tool: Place Airport</button>
      <button class="btn" onclick="resetView()">Reset Iberia View</button>
      <span id="coordReadout" style="margin-left:auto;font-family:monospace;font-size:11px;color:var(--gold)">lon/lat</span>
    </div>
    <canvas id="mapCanvas"></canvas>
  </section>
  <aside class="inspector">
    <div class="tabs">
      <button class="active" onclick="showTab(0,this)">1. Region</button>
      <button onclick="showTab(1,this)">2. Airports</button>
      <button onclick="showTab(2,this)">3. Style</button>
      <button onclick="showTab(3,this)">4. Packs &amp; Log</button>
    </div>
    <div class="tab-body" id="tab0">
      <div class="field"><label>Region ID</label><input id="r_id" value="custom_pyrenees"></div>
      <div class="field"><label>Preset</label><select id="r_preset" onchange="applyPreset()"></select></div>
      <div class="field"><label>Bounding Box [lon_min, lat_min, lon_max, lat_max]</label>
        <div class="row" style="margin:0">
          <input id="b_w" type="number" step="0.01" style="width:23%" oninput="drawMap()">
          <input id="b_s" type="number" step="0.01" style="width:23%" oninput="drawMap()">
          <input id="b_e" type="number" step="0.01" style="width:23%" oninput="drawMap()">
          <input id="b_n" type="number" step="0.01" style="width:23%" oninput="drawMap()">
        </div>
      </div>
      <div class="field"><label>Quality Profile</label><select id="r_qual"></select></div>
      <div class="field"><label>Build Layers</label>
        <label><input type="checkbox" id="l_cities" checked style="width:auto"> Bake OSM Cities + 10-TOD GI</label>
        <label><input type="checkbox" id="l_veg" checked style="width:auto"> Bake Habitat Vegetation</label>
        <label><input type="checkbox" id="l_relief" checked style="width:auto"> Bake Map Relief Sidecar</label>
      </div>
      <div class="field"><label>Saved Projects</label><select id="savedProj" onchange="loadSavedProject()"></select></div>
    </div>
    <div class="tab-body" id="tab1" style="display:none">
      <div class="row">
        <input id="ap_id" placeholder="ICAO / ID (e.g. ES-MOD1)" style="width:130px;background:#0a1119;border:1px solid #28415a;color:#fff;padding:6px;border-radius:4px">
        <select id="ap_surf" style="width:100px;background:#0a1119;border:1px solid #28415a;color:#fff;padding:6px;border-radius:4px"><option>asphalt</option><option>grass</option><option>gravel</option></select>
        <button class="btn" onclick="addCustomAirport()">+ Add at Pin</button>
      </div>
      <table><thead><tr><th>ID</th><th>Lat/Lon</th><th>Surface</th></tr></thead><tbody id="apTable"></tbody></table>
    </div>
    <div class="tab-body" id="tab2" style="display:none">
      <div class="field"><label>Roof Material Palette</label>
        <select id="s_roof"><option value="terra_slate_mix">Pyrenean Slate &amp; Terra Mix</option><option value="med_terracotta">Mediterranean Terracotta</option><option value="atlantic_slate">Atlantic Dark Slate</option></select>
      </div>
      <div class="field"><label>Road &amp; Street Treatment</label>
        <select id="s_road"><option value="regional_stone_asphalt">Historic Stone Lanes + Rural Asphalt</option><option value="coastal_boulevard">Coastal Promenades + Avenues</option></select>
      </div>
      <div class="field"><label>Heritage Zone Max Height (stories)</label><input id="s_max_stories" type="number" value="3"></div>
      <div class="field"><label>Dominant Habitat Biome</label>
        <select id="s_biome"><option value="pyrenees_montane">Pyrenees Scots Pine / Fir</option><option value="atlantic_oak_beech">Atlantic Oak &amp; Beech</option><option value="med_maritime_cork">Maritime Pine &amp; Cork Oak</option><option value="ebro_delta">Delta Willow &amp; Scrub</option></select>
      </div>
    </div>
    <div class="tab-body" id="tab3" style="display:none">
      <div class="row"><button class="btn" onclick="refreshState()">Refresh Packs</button><button class="btn" onclick="validateSelected()">Validate First .nspack</button></div>
      <table><thead><tr><th>Pack</th><th>Size</th><th>Details</th></tr></thead><tbody id="packTable"></tbody></table>
      <div style="margin-top:8px;font-size:11px;color:var(--muted)">Live Build &amp; Validation Console</div>
      <div id="logBox" class="log"></div>
    </div>
  </aside>
</div>
<script>
let state = {presets:{}, quality_profiles:{}, packs:[], airports:[], projects:[]};
let view = {w:-9.8, s:35.8, e:4.6, n:44.0};
let tool = 'bbox', dragStart = null, customAirports = [], logSeq = 0;

async function api(url, body=null){
  const res = await fetch(url, body ? {method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)} : {});
  return res.json();
}
function showTab(i, btn){
  document.querySelectorAll('.tab-body').forEach((el,idx)=>el.style.display=idx===i?'block':'none');
  document.querySelectorAll('.tabs button').forEach(b=>b.classList.remove('active'));
  btn.classList.add('active');
}
function setTool(t){ tool = t; }
function resetView(){ view = {w:-9.8, s:35.8, e:4.6, n:44.0}; drawMap(); }

function toPx(lon, lat, W, H){
  return [(lon - view.w)/(view.e - view.w)*W, (1 - (lat - view.s)/(view.n - view.s))*H];
}
function toGeo(x, y, W, H){
  return [view.w + (x/W)*(view.e - view.w), view.s + (1 - y/H)*(view.n - view.s)];
}

async function refreshState(){
  state = await api('/api/state');
  document.getElementById('projPath').textContent = 'Projects: ' + state.projects_dir;
  const ps = document.getElementById('r_preset'); ps.innerHTML = '<option value="">(custom bbox)</option>';
  for (const k of Object.keys(state.presets).sort()) ps.innerHTML += `<option value="${k}">${k}</option>`;
  const qs = document.getElementById('r_qual'); qs.innerHTML = '';
  for (const k of Object.keys(state.quality_profiles)) qs.innerHTML += `<option value="${k}">${k}</option>`;
  const sp = document.getElementById('savedProj'); sp.innerHTML = '<option value="">(load saved project...)</option>';
  for (const p of state.projects) sp.innerHTML += `<option value="${p.region_id}">${p.region_id}</option>`;

  if (!document.getElementById('b_w').value) {
    const first = state.presets['zaragoza-pyrenees-quick'] || [-0.8, 41.6, 0.9, 42.85];
    setBbox(first.bbox || first);
  }
  const pt = document.getElementById('packTable'); pt.innerHTML = '';
  for (const pk of state.packs) pt.innerHTML += `<tr><td>${pk.name}</td><td>${pk.size_mb} MB</td><td>${pk.airports?pk.airports+' airports':pk.kind}</td></tr>`;
  renderAirports();
  drawMap();
}
function setBbox(b){
  document.getElementById('b_w').value = Number(b[0]).toFixed(4);
  document.getElementById('b_s').value = Number(b[1]).toFixed(4);
  document.getElementById('b_e').value = Number(b[2]).toFixed(4);
  document.getElementById('b_n').value = Number(b[3]).toFixed(4);
}
function applyPreset(){
  const k = document.getElementById('r_preset').value;
  if (k && state.presets[k]) {
    document.getElementById('r_id').value = k.replace(/-/g,'_');
    setBbox(state.presets[k].bbox || state.presets[k]);
    drawMap();
  }
}
function renderAirports(){
  const tb = document.getElementById('apTable'); tb.innerHTML = '';
  for (const a of customAirports) tb.innerHTML += `<tr><td>${a.id}</td><td>${a.lat.toFixed(3)}, ${a.lon.toFixed(3)}</td><td>${a.surface}</td></tr>`;
  for (const a of state.airports.slice(0, 40)) tb.innerHTML += `<tr style="color:var(--muted)"><td>${a.id}</td><td>${a.lat.toFixed(3)}, ${a.lon.toFixed(3)}</td><td>${a.pack}</td></tr>`;
}
function addCustomAirport(){
  const w=parseFloat(document.getElementById('b_w').value), e=parseFloat(document.getElementById('b_e').value);
  const s=parseFloat(document.getElementById('b_s').value), n=parseFloat(document.getElementById('b_n').value);
  customAirports.push({id:document.getElementById('ap_id').value||'ES-CUSTOM', lat:(s+n)/2, lon:(w+e)/2, surface:document.getElementById('ap_surf').value});
  renderAirports(); drawMap();
}

function drawMap(){
  const c = document.getElementById('mapCanvas');
  const dpr = window.devicePixelRatio || 1;
  c.width = c.clientWidth * dpr; c.height = c.clientHeight * dpr;
  const g = c.getContext('2d'); g.scale(dpr, dpr);
  const W = c.clientWidth, H = c.clientHeight;
  g.fillStyle = '#070c12'; g.fillRect(0,0,W,H);
  g.strokeStyle = '#122031'; g.lineWidth = 1;
  for (let lon=-10; lon<=5; lon++){ const [x]=toPx(lon,40,W,H); g.beginPath(); g.moveTo(x,0); g.lineTo(x,H); g.stroke(); }
  for (let lat=36; lat<=44; lat++){ const [,y]=toPx(0,lat,W,H); g.beginPath(); g.moveTo(0,y); g.lineTo(W,y); g.stroke(); }

  for (const pk of state.packs){
    if (!pk.bbox) continue;
    const [x0,y1]=toPx(pk.bbox[0], pk.bbox[1], W, H), [x1,y0]=toPx(pk.bbox[2], pk.bbox[3], W, H);
    g.strokeStyle = '#3da0ff'; g.fillStyle = 'rgba(61,160,255,0.10)';
    g.fillRect(x0, y0, x1-x0, y1-y0); g.strokeRect(x0, y0, x1-x0, y1-y0);
    g.fillStyle = '#8aa0b8'; g.font = '10px monospace'; g.fillText(pk.name, x0+4, y0+12);
  }
  const bw=parseFloat(document.getElementById('b_w').value), bs=parseFloat(document.getElementById('b_s').value);
  const be=parseFloat(document.getElementById('b_e').value), bn=parseFloat(document.getElementById('b_n').value);
  if (!isNaN(bw)){
    const [x0,y1]=toPx(bw,bs,W,H), [x1,y0]=toPx(be,bn,W,H);
    g.strokeStyle = '#d8a85c'; g.lineWidth = 2; g.fillStyle = 'rgba(216,168,92,0.14)';
    g.fillRect(x0, y0, x1-x0, y1-y0); g.strokeRect(x0, y0, x1-x0, y1-y0);
  }
  for (const ap of state.airports){
    const [x,y]=toPx(ap.lon, ap.lat, W, H);
    g.fillStyle = '#3da0ff'; g.fillRect(x-2, y-2, 4, 4);
  }
  for (const ap of customAirports){
    const [x,y]=toPx(ap.lon, ap.lat, W, H);
    g.fillStyle = '#4ade80'; g.beginPath(); g.arc(x, y, 5, 0, Math.PI*2); g.fill();
    g.fillText(ap.id, x+7, y+3);
  }
}

const mc = document.getElementById('mapCanvas');
mc.addEventListener('mousedown', ev => {
  const r = mc.getBoundingClientRect();
  const [lon, lat] = toGeo(ev.clientX-r.left, ev.clientY-r.top, r.width, r.height);
  if (tool === 'airport') {
    customAirports.push({id:document.getElementById('ap_id').value||('ES-W'+customAirports.length), lat, lon, surface:document.getElementById('ap_surf').value});
    renderAirports(); drawMap();
  } else {
    dragStart = [lon, lat];
  }
});
mc.addEventListener('mousemove', ev => {
  const r = mc.getBoundingClientRect();
  const [lon, lat] = toGeo(ev.clientX-r.left, ev.clientY-r.top, r.width, r.height);
  document.getElementById('coordReadout').textContent = `lon ${lon.toFixed(4)}, lat ${lat.toFixed(4)}`;
  if (dragStart && tool === 'bbox') {
    setBbox([Math.min(dragStart[0],lon), Math.min(dragStart[1],lat), Math.max(dragStart[0],lon), Math.max(dragStart[1],lat)]);
    drawMap();
  }
});
mc.addEventListener('mouseup', () => { dragStart = null; });

async function saveProject(){
  const payload = {
    region_id: document.getElementById('r_id').value.trim(),
    preset: document.getElementById('r_preset').value,
    bbox: [parseFloat(b_w.value), parseFloat(b_s.value), parseFloat(b_e.value), parseFloat(b_n.value)],
    quality: document.getElementById('r_qual').value,
    airports: customAirports,
    style: {
      roof_palette: document.getElementById('s_roof').value,
      road_style: document.getElementById('s_road').value,
      heritage_max_stories: parseInt(document.getElementById('s_max_stories').value||'3',10),
      biome: document.getElementById('s_biome').value,
    }
  };
  const r = await api('/api/project/save', payload);
  await refreshState();
  alert(r.ok ? ('Saved project & style sidecar: ' + r.path) : r.error);
}
async function loadSavedProject(){
  const id = document.getElementById('savedProj').value;
  const p = state.projects.find(x=>x.region_id===id);
  if (!p) return;
  document.getElementById('r_id').value = p.region_id;
  setBbox(p.bbox);
  customAirports = p.airports || [];
  renderAirports(); drawMap();
}
async function buildRegion(){
  await api('/api/build', {
    region_id: document.getElementById('r_id').value.trim(),
    preset: document.getElementById('r_preset').value,
    bbox: [parseFloat(b_w.value), parseFloat(b_s.value), parseFloat(b_e.value), parseFloat(b_n.value)],
    quality: document.getElementById('r_qual').value,
    cities: document.getElementById('l_cities').checked,
    veg: document.getElementById('l_veg').checked,
    relief: document.getElementById('l_relief').checked,
  });
  showTab(3, document.querySelectorAll('.tabs button')[3]);
}
async function validateSelected(){
  const pk = state.packs.find(x=>x.kind==='.nspack');
  if (!pk) { alert('No .nspack found'); return; }
  await api('/api/validate', {pack: pk.name});
}
async function testFly(){
  await api('/api/test-fly', {region_id: document.getElementById('r_id').value.trim()});
}
setInterval(async () => {
  const d = await api('/api/logs?since=' + logSeq);
  if (d.lines && d.lines.length) {
    const box = document.getElementById('logBox');
    box.textContent += (box.textContent ? '\n' : '') + d.lines.join('\n');
    box.scrollTop = box.scrollHeight;
    logSeq = d.seq;
  }
}, 900);

window.addEventListener('resize', drawMap);
refreshState();
</script>
</body>
</html>
"""


def make_handler(packs_dir: Path, projects_dir: Path):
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
            if parsed.path == "/api/state":
                packs, airports = scan_packs(packs_dir)
                projects = []
                if projects_dir.is_dir():
                    for f in sorted(projects_dir.glob("*.json")):
                        if f.name.endswith(".style.json"):
                            continue
                        try:
                            projects.append(json.loads(f.read_text(encoding="utf-8")))
                        except Exception:
                            pass
                presets_json = {k: {"bbox": list(v["bbox"]) if isinstance(v, dict) and "bbox" in v else list(v)} for k, v in PRESETS.items()}
                quals_json = {k: str(k) for k in QUALITY_PROFILES.keys()}
                self._json({
                    "packs_dir": str(packs_dir),
                    "projects_dir": str(projects_dir),
                    "presets": presets_json,
                    "quality_profiles": quals_json,
                    "packs": packs,
                    "airports": airports,
                    "projects": projects,
                })
                return
            if parsed.path == "/api/logs":
                qs = urllib.parse.parse_qs(parsed.query)
                since = int(qs.get("since", ["0"])[0])
                with LOG_LOCK:
                    lines = LOG_LINES[since:]
                    seq = len(LOG_LINES)
                    busy = TASK_BUSY
                self._json({"seq": seq, "busy": busy, "lines": lines})
                return
            self._json({"ok": False, "error": "Not found"}, 404)

        def do_POST(self) -> None:
            parsed = urllib.parse.urlparse(self.path)
            b = self._body()
            if parsed.path == "/api/project/save":
                rid = str(b.get("region_id", "")).strip()
                if not rid or not all(c.isalnum() or c in "_-" for c in rid):
                    self._json({"ok": False, "error": "Invalid region_id"}, 400)
                    return
                projects_dir.mkdir(parents=True, exist_ok=True)
                proj_path = projects_dir / f"{rid}.json"
                proj_path.write_text(json.dumps(b, indent=2), encoding="utf-8")
                style_path = projects_dir / f"{rid}.style.json"
                style_path.write_text(json.dumps(b.get("style") or {}, indent=2), encoding="utf-8")
                self._json({"ok": True, "path": str(proj_path)})
                return
            if parsed.path == "/api/build":
                cmd = [sys.executable, str(ROOT / "builder" / "build_region.py")]
                if b.get("preset"):
                    cmd += ["--preset", str(b["preset"])]
                elif b.get("bbox") and len(b["bbox"]) == 4:
                    cmd += ["--bbox"] + [str(x) for x in b["bbox"]]
                if b.get("quality"):
                    cmd += ["--quality", str(b["quality"])]
                ok = _run_bg(cmd)
                self._json({"ok": ok, "error": "" if ok else "Build task already running"})
                return
            if parsed.path == "/api/validate":
                pk = str(b.get("pack", "")).strip()
                ok = _run_bg([sys.executable, str(ROOT / "builder" / "test_pack.py"), str(packs_dir / pk)])
                self._json({"ok": ok, "error": "" if ok else "Task already running"})
                return
            if parsed.path == "/api/test-fly":
                exe = ROOT / "sim_engine" / "OpenSky"
                if not exe.is_file():
                    self._json({"ok": False, "error": "Build sim_engine/OpenSky first"})
                    return
                cmd = [str(exe)]
                if b.get("region_id"):
                    cmd += ["--region", str(b["region_id"])]
                subprocess.Popen(cmd, cwd=ROOT)
                self._json({"ok": True})
                return
            self._json({"ok": False, "error": "Not found"}, 404)

    return Handler


def main() -> int:
    ap = argparse.ArgumentParser(description="OpenSky WorldEditor (WED)")
    ap.add_argument("--port", type=int, default=8766)
    ap.add_argument("--no-browser", action="store_true")
    ap.add_argument("--packs-dir", type=Path, default=ROOT / "packs")
    ap.add_argument("--projects-dir", type=Path, default=default_projects_dir())
    args = ap.parse_args()
    args.projects_dir.mkdir(parents=True, exist_ok=True)
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(args.packs_dir, args.projects_dir))
    url = f"http://127.0.0.1:{args.port}/"
    print(f"[WorldEditor] {url} (packs: {args.packs_dir}, projects: {args.projects_dir})")
    if not args.no_browser:
        webbrowser.open(url)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
