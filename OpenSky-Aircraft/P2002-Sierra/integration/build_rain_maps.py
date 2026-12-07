"""Generate front and side rain look-up textures in OpenSky's 4-layer format."""

import argparse
import importlib.util
from pathlib import Path

import numpy as np
from PIL import Image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("generator", type=Path, help="OpenSky's tools/generate_windscreen_rain.py")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location("rain_generator", args.generator)
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    args.output.mkdir(parents=True, exist_ok=True)
    for pane, seed in (("front", 2002), ("side", 3002)):
        atlas = np.concatenate([
            generator.render_lut_slice(i, pane, seed+i*53)[0]
            for i, _ in enumerate(generator.RAIN_MM_H)
        ])
        path = args.output / f"{pane}.png"
        Image.fromarray(atlas).save(path, optimize=True)
        print(f"{path}: {atlas.shape[1]}×{atlas.shape[0]} RGBA")


if __name__ == "__main__":
    main()
