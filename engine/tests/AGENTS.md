# engine/tests/ Guidelines

`engine/tests/` holds standalone C++ unit tests compiled by root `CMakeLists.txt`.

## Test Inventory

- `test_flight_and_systems.cpp` — Exercises `flight_model_jsb.*` and `c172_systems.*` (120 Hz stepping, trim/surfaces, electrical/fuel/icing/wear systems).
- `test_geo_and_pack.cpp` — Exercises `geo_math.hpp` geodesy and `protocol/pack_format.h` binary struct/key/encoding invariants.

## Strict Rules

1. **Keep assertions active in Release builds:** `CMakeLists.txt` compiles both test targets with `-UNDEBUG` (GCC/Clang) or `/UNDEBUG` (MSVC). Never replace `assert` checks with no-ops or skip test cases.
2. **Mandatory regression gate:** Whenever modifying `engine/src/`, `protocol/pack_format.h`, or `game/aircraft/c172s/`, build and run both `test_flight_and_systems` and `test_geo_and_pack` and verify all assertions pass.
