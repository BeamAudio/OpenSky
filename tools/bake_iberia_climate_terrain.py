#!/usr/bin/env python3
"""Crop the NOAA ETOPO 2022 60-arc-second surface GeoTIFF for OpenSky R0."""

import argparse
import math
from pathlib import Path

import numpy as np
import tifffile
from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
WEST, SOUTH, EAST, NORTH = -11.25, 34.75, 5.25, 44.50


def crop_iberia(source: Path) -> np.ndarray:
    with tifffile.TiffFile(source) as tiff:
        page = tiff.pages[0]
        if (page.shape != (10800, 21600) or not page.is_tiled or
                tuple(page.tags[33922].value[3:5]) != (-180, 90)):
            raise ValueError("Expected the tiled global NOAA ETOPO 2022 60-second surface GeoTIFF.")
        x0, x1 = [round((lon + 180) * 60) for lon in (WEST, EAST)]
        y0, y1 = [round((90 - lat) * 60) for lat in (NORTH, SOUTH)]
        result = np.empty((y1 - y0, x1 - x0), dtype=np.float32)
        width, height = page.tilewidth, page.tilelength
        columns = math.ceil(page.imagewidth / width)
        for top in range(y0 // height * height, y1, height):
            for left in range(x0 // width * width, x1, width):
                index = top // height * columns + left // width
                tiff.filehandle.seek(page.dataoffsets[index])
                raw = tiff.filehandle.read(page.databytecounts[index])
                tile, _, _ = page.decode(raw, index)
                west, east = max(x0, left), min(x1, left + width)
                north, south = max(y0, top), min(y1, top + height)
                result[north - y0:south - y0, west - x0:east - x0] = (
                    tile[0, north - top:south - top, west - left:east - left, 0]
                )
    if not np.isfinite(result).all():
        raise ValueError("The Iberian crop contains invalid elevation samples.")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("etopo_geotiff", type=Path)
    parser.add_argument("--output", type=Path, default=ROOT / "game/assets/weather/iberia_etopo60.png")
    args = parser.parse_args()
    elevation = crop_iberia(args.etopo_geotiff)
    # Zero encodes sea. Land retains metre heights, including zero metres.
    encoded = np.where(elevation < 0, 0, np.rint(elevation) + 1).astype(np.uint16)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(encoded).save(args.output, compress_level=9)


if __name__ == "__main__":
    main()
