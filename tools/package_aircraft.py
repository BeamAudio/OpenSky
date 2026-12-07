#!/usr/bin/env python3
"""Package a standalone OpenSky aircraft add-on archive.

An aircraft add-on is independent of the simulator release: it is a
self-contained folder installed under the per-user aircraft directory and it
never replaces files in the game installation. This tool validates the
manifest, stages the package with an install/compatibility note, and writes a
versioned zip plus its SHA-256 checksum.

Example:
    python tools/package_aircraft.py --package OpenSky-Aircraft/P2002-Sierra/build/p2002_sierra \
        --version 1.0.0 --min-sim-version 0.3.7
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAX_RELEASE_ASSET_BYTES = 2 * 1024**3

FIXED_KEYS = {
    "format", "version", "id", "name", "manufacturer", "model", "registration", "systems_profile",
    "flight_model_dir", "exterior_model", "cockpit_model", "rain_front", "rain_side",
    "cockpit_eye_height_m", "max_flaps_deg", "left_tank_capacity_gal",
    "right_tank_capacity_gal", "oil_capacity_quarts", "bus_voltage", "min_sim_version",
}
FORMAT_2_KEYS = {
    "max_flap_speed_kt", "parking_height_m", "nose_gear_forward_m", "main_gear_aft_m",
    "main_gear_half_track_m", "has_wipers", "canopy_continuous", "starts_cold_and_dark",
}
ASSET_KEYS = ("exterior_model", "cockpit_model", "rain_front", "rain_side")


def parse_manifest(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line_no, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line[0] in "#;":
            continue
        if "=" not in line:
            raise ValueError(f"{path}:{line_no}: expected key=value")
        key, value = (part.strip() for part in line.split("=", 1))
        if not key or not value:
            raise ValueError(f"{path}:{line_no}: empty key or value")
        if value[:1] == value[-1:] == '"' and len(value) >= 2:
            value = value[1:-1]
        if key in values:
            raise ValueError(f"{path}:{line_no}: duplicate key '{key}'")
        values[key] = value
    return values


def contained_by(root: Path, path: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def validate(package: Path) -> dict[str, str]:
    manifest = package / "aircraft.ini"
    if not manifest.is_file():
        raise ValueError(f"missing {manifest}")
    values = parse_manifest(manifest)

    version_2 = values.get("version") == "2"
    for key in values:
        if key in FIXED_KEYS or key.startswith("node.") or (version_2 and (key in FORMAT_2_KEYS or key.startswith("material."))):
            continue
        raise ValueError(f"unsupported manifest key '{key}'")

    if values.get("format") != "opensky-aircraft" or values.get("version") not in ("1", "2"):
        raise ValueError("manifest must be opensky-aircraft format version 1 or 2")
    aircraft_id = values.get("id", "")
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,48}", aircraft_id):
        raise ValueError("id must be 1-48 characters of letters, digits, '_' or '-'")
    for key in ("name", "flight_model_dir", "exterior_model", "cockpit_model"):
        if not values.get(key):
            raise ValueError(f"missing required manifest key '{key}'")

    root = package.resolve()
    model_dir = root / values["flight_model_dir"]
    if not contained_by(root, model_dir.resolve()) or not model_dir.is_dir():
        raise ValueError("flight_model_dir is missing or escapes the package")
    if not (model_dir / f"{model_dir.name}.xml").is_file():
        raise ValueError(f"flight_model_dir must contain {model_dir.name}.xml")

    for key in ASSET_KEYS:
        value = values.get(key, "")
        if not value or value == "-":
            if key in ("exterior_model", "cockpit_model"):
                raise ValueError(f"missing required asset '{key}'")
            continue
        if value.startswith("@shared/"):
            raise ValueError(
                f"'{key}' uses @shared game assets; a standalone add-on must ship its own files")
        rel = Path(value)
        if rel.is_absolute() or ".." in rel.parts:
            raise ValueError(f"'{key}' must be a relative path inside the package")
        if not (root / rel).is_file():
            raise ValueError(f"'{key}' is missing: {value}")
    return values


def find_license_files(package: Path) -> list[Path]:
    found: list[Path] = []
    for directory in (package, package.parent, package.parent.parent):
        if not directory.is_dir():
            continue
        for path in sorted(directory.iterdir()):
            if path.is_file() and re.match(r"(LICEN[CS]E|COPYING|NOTICE)", path.name, re.IGNORECASE):
                if path not in found:
                    found.append(path)
    return found


def stage(package: Path, values: dict[str, str], stage_dir: Path, version: str,
          min_sim_version: str, attribution: list[str]) -> None:
    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    aircraft_id = values["id"]
    package_dst = stage_dir / aircraft_id
    shutil.copytree(package, package_dst,
                    ignore=shutil.ignore_patterns("__pycache__", "*.pyc", ".jsbsim-qa"))
    # Re-validate the staged copy so the archive is checked, not just the source.
    staged = validate(package_dst)
    if staged["id"] != aircraft_id:
        raise ValueError("staged manifest id changed during packaging")

    readme = next((path for path in (package.parent / "README.md",
                                     package.parent.parent / "README.md")
                   if path.is_file()), None)
    license_files = find_license_files(package)
    for path in license_files:
        shutil.copy2(path, stage_dir / path.name)
    if readme is not None:
        shutil.copy2(readme, stage_dir / "README.md")

    compat = [
        f"OpenSky aircraft add-on: {values.get('name', aircraft_id)}",
        f"Package id:          {aircraft_id}",
        f"Add-on version:      {version}",
        f"Package format:      {values['format']} version {values['version']}",
        f"Systems profile:     {values.get('systems_profile', 'single_piston_v1')}",
        f"Minimum simulator:   {min_sim_version}",
        "",
        "This add-on installs beside the game and does not replace or patch",
        "base-game files. A simulator update keeps the add-on installed.",
    ]
    if attribution:
        compat += ["", "Attribution:"] + [f"  - {line}" for line in attribution]
    (stage_dir / "COMPATIBILITY.txt").write_text("\n".join(compat) + "\n", encoding="utf-8")

    install = [
        f"OpenSky VFR - Aircraft Add-on: {values.get('name', aircraft_id)} {version}",
        "",
        "Requirements:",
        f"  - OpenSky VFR {min_sim_version} or newer",
        f"  - Package format {values['version']} (systems profile: "
        f"{values.get('systems_profile', 'single_piston_v1')})",
        "",
        "Installation (Windows):",
        "  1. Close OpenSky VFR.",
        "  2. Extract the aircraft folder into:",
        "       %APPDATA%\\opensky-vfr\\aircraft\\",
        "     The result must be %APPDATA%\\opensky-vfr\\aircraft\\"
        f"{aircraft_id}\\aircraft.ini",
        "",
        "Installation (Linux):",
        "  1. Close OpenSky VFR.",
        "  2. Extract the aircraft folder into:",
        f"       ~/.config/opensky-vfr/aircraft/",
        "",
        "Selection:",
        "  - Run OpenSky with --list-aircraft to confirm the package is found.",
        f"  - Run OpenSky with --aircraft {aircraft_id} to fly it.",
        "  - The add-on keeps its own save under aircraft-profiles\\"
        f"pack-{aircraft_id}\\.",
        "",
        "This archive never writes into the base game installation.",
    ]
    (stage_dir / "INSTALL.txt").write_text("\r\n".join(install) + "\r\n", encoding="utf-8",
                                          newline="")


def zip_directory(src_dir: Path, zip_path: Path) -> None:
    if zip_path.exists():
        zip_path.unlink()
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED,
                         compresslevel=1, allowZip64=True) as archive:
        for path in sorted(src_dir.rglob("*")):
            if path.is_dir():
                continue
            rel = path.relative_to(src_dir)
            compress = zipfile.ZIP_STORED if path.suffix in (".png", ".glb", ".xml") \
                else zipfile.ZIP_DEFLATED
            archive.write(path, rel.as_posix(), compress_type=compress)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(8 * 1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest().upper()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--package", type=Path, required=True,
                    help="Aircraft package directory containing aircraft.ini")
    ap.add_argument("--version", required=True, help="Add-on release version, for example 1.0.0")
    ap.add_argument("--min-sim-version", default="0.3.7",
                    help="Minimum compatible simulator version (default 0.3.7)")
    ap.add_argument("--output-dir", type=Path, default=ROOT / "dist")
    ap.add_argument("--no-zip", action="store_true", help="Stage the folder without writing a zip")
    ap.add_argument("--attribution", action="append", default=[],
                    help="Attribution line for COMPATIBILITY.txt (repeatable)")
    ap.add_argument("--json", action="store_true", help="Print a machine-readable result summary")
    args = ap.parse_args()

    package = args.package.resolve()
    values = validate(package)
    aircraft_id = values["id"]

    out_dir = args.output_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    stage_dir = out_dir / f"OpenSky-Aircraft-{aircraft_id}-{args.version}"
    stage(package, values, stage_dir, args.version, args.min_sim_version, args.attribution)
    print(f"[PACK-AIRCRAFT] Staged {stage_dir}")

    result = {
        "id": aircraft_id,
        "name": values.get("name", aircraft_id),
        "version": args.version,
        "min_sim_version": args.min_sim_version,
        "package_format": values["version"],
        "systems_profile": values.get("systems_profile", "single_piston_v1"),
    }

    if not args.no_zip:
        zip_path = out_dir / f"OpenSky-Aircraft-{aircraft_id}-{args.version}.zip"
        zip_directory(stage_dir, zip_path)
        size = zip_path.stat().st_size
        if size >= MAX_RELEASE_ASSET_BYTES:
            raise RuntimeError(f"{zip_path.name} exceeds the GitHub 2 GiB release asset cap")
        checksum = sha256(zip_path)
        (out_dir / f"{zip_path.name}.sha256").write_text(
            f"{checksum}  {zip_path.name}\n", encoding="utf-8")
        shutil.rmtree(stage_dir)
        result.update({"archive": str(zip_path), "bytes": size, "sha256": checksum})
        print(f"[PACK-AIRCRAFT] Built {zip_path} ({size / (1024 * 1024):.1f} MiB)")
        print(f"[PACK-AIRCRAFT] SHA-256 {checksum}")
    else:
        result["staged"] = str(stage_dir)

    if args.json:
        print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
