# protocol/ Guidelines

`protocol/` defines the shared binary `.nspack` container format consumed by the C++ runtime and produced by the Python builders.

## File Inventory

- `pack_format.h` — C++ struct definitions, layer/encoding enums, and `make_tile_key()` helper.
- `pack_format.py` — Matching Python struct formats, height quantization/decompression, and atomic `write_pack()`.

## Strict Protocol Invariants

1. **Lockstep C++ and Python updates:** Every change to `pack_format.h` MUST be mirrored identically in `pack_format.py` (and vice versa).
2. **Binary layout invariants:**
   - Magic: `NSPK`, `PACK_VERSION = 1`.
   - `PackHeader` == 128 bytes, `PackTileEntry` == 32 bytes, `HeightTileHeader` == 8 bytes (`static_assert` enforced in C++ and `assert` in Python).
   - Tile index entries MUST be sorted by 64-bit `make_tile_key(layer, z, x, y)` for C++ binary search, with valid CRC32 checksums.
   - Layers: `1` Elevation (`257x257` u16), `2` Imagery (`256x256` ortho), `3` Surface (`128x128` RGB), `4` Vegetation (`PNG` R=height, G=valid).
3. **Backward compatibility:** Preserve runtime readers for already-installed packs and earlier sidecar versions (`.nscity`, `.nsshd`, `.nsscn`). If a change requires a rebake, document which sidecars are affected.
4. **Test gate:** Run `test_geo_and_pack` and `builder/test_pack.py` after any protocol change.
