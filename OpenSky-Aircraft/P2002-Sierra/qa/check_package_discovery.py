"""Verify the aircraft discovery contract against the published Windows build."""

import argparse
from pathlib import Path, PurePosixPath
import os
import shutil
import subprocess
import tempfile
from zipfile import ZipFile

FIXTURE_ID = "p2002_loader_fixture"


def extract_release(archive, destination):
    with ZipFile(archive) as release:
        roots = {PurePosixPath(name).parts[0] for name in release.namelist()}
        if len(roots) != 1:
            raise RuntimeError("Expected one top-level directory in the Windows release")
        root = roots.pop() + "/"
        aircraft_prefix = root + "game/aircraft/c172s/"
        selected = [
            name for name in release.namelist()
            if not name.endswith("/") and (
                name.startswith(aircraft_prefix)
                or (name.startswith(root + "sim_engine/") and name.endswith((".dll", "/OpenSky.exe")))
                or name in (
                    root + "game/assets/models/aircraft/c172s_exterior.glb",
                    root + "game/assets/models/aircraft/c172s_cockpit.glb",
                )
            )
        ]
        for name in selected:
            parts = PurePosixPath(name[len(root):]).parts
            if not parts or ".." in parts or any(":" in part or chr(92) in part for part in parts):
                raise RuntimeError(f"Unexpected release path {name}")
            target = destination.joinpath(*parts)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(release.read(name))


def write_fixture(root, profile):
    stock = root / "game/aircraft/c172s"
    fixture = root / "game/aircraft" / FIXTURE_ID
    fixture.mkdir(exist_ok=True)
    (fixture / f"{FIXTURE_ID}.xml").write_bytes((stock / "c172s.xml").read_bytes())
    for file in ("c172s_exterior.glb", "c172s_cockpit.glb"):
        model = root / "game/assets/models/aircraft" / file
        if not (fixture / file).exists():
            (fixture / file).write_bytes(model.read_bytes())
    (fixture / "aircraft.ini").write_text(
        f"""format = opensky-aircraft
version = 1
id = {FIXTURE_ID}
name = P2002 package loader fixture
systems_profile = {profile}
flight_model_dir = .
exterior_model = c172s_exterior.glb
cockpit_model = c172s_cockpit.glb
max_flaps_deg = 38
left_tank_capacity_gal = 13.2
right_tank_capacity_gal = 13.2
oil_capacity_quarts = 3.2
bus_voltage = 14
""", encoding="ascii",
    )


def list_aircraft(root):
    env = os.environ.copy()
    env["LOCALAPPDATA"] = str(root / "test-profile")
    env["APPDATA"] = str(root / "test-profile")
    run = subprocess.run(
        [str(root / "sim_engine/OpenSky.exe"), "--list-aircraft"],
        cwd=root, env=env, capture_output=True, text=True, timeout=60, check=False,
    )
    if run.returncode:
        raise RuntimeError(f"OpenSky catalog returned {run.returncode}: {run.stdout}\n{run.stderr}")
    packages = {line.split("\t")[0] for line in run.stdout.splitlines() if "\t" in line}
    return packages, run.stderr


def confirm(archive, scenery):
    with tempfile.TemporaryDirectory(prefix="opensky-p2002-loader-") as directory:
        root = Path(directory)
        extract_release(archive, root)
        pack = root / "packs" / scenery.name
        pack.parent.mkdir()
        try:
            os.link(scenery, pack)
        except OSError:
            shutil.copyfile(scenery, pack)
        stock, _ = list_aircraft(root)
        if stock != {"c172s"}:
            raise RuntimeError(f"Unexpected stock catalog: {stock}")
        write_fixture(root, "single_piston_v1")
        installed, errors = list_aircraft(root)
        if installed != stock | {FIXTURE_ID}:
            raise RuntimeError(f"Package discovery failed: {installed}; {errors}")
        write_fixture(root, "p2002_custom_systems")
        rejected, errors = list_aircraft(root)
        if rejected != stock or "unsupported systems_profile" not in errors:
            raise RuntimeError(f"Unexpected custom-profile result: {rejected}; {errors}")
    print("Published Windows loader: package-relative add-on discovered alongside the 172S.")
    print("Published Windows loader: unknown systems profile rejected, stock catalog intact.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("windows_release_zip", type=Path)
    parser.add_argument("scenery_pack", type=Path)
    args = parser.parse_args()
    confirm(args.windows_release_zip, args.scenery_pack.resolve())


if __name__ == "__main__":
    main()
