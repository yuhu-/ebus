# eBUS Library Development Guide

This repository contains the eBUS communication library. Use
[README.md](README.md) for the library overview and build features, and
[CONTRIBUTING.md](CONTRIBUTING.md) for coding standards, architecture, and
development practices.

## Build and Test

Build the library and run its Catch2 test suite from the repository root:

```bash
cmake -S . -B build -DEBUS_SIMULATION=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Tests only build with `EBUS_SIMULATION=ON`; CI (`.github/workflows/build.yml`)
runs the same sequence. Requires CMake ≥3.16. Embedding consumers set
`EBUS_BUILD_TOOLS=OFF` to skip host utilities.

## Vendored lessjson

JSON support comes from the vendored [lessjson](https://github.com/yuhu-/lessjson)
snapshot: `include/lessjson/` (public headers) and `src/lessjson/` (sources,
wired into the build via `LESSJSON_SOURCES` in `src/ebus/CMakeLists.txt`).

- **Never edit the snapshot in this repository.** Changes go to the lessjson
  repository first and are then re-copied byte-for-byte (procedure in
  [CONTRIBUTING.md](CONTRIBUTING.md)).
- `include/ebus/detail/json_reader.hpp` and `json_writer.hpp` are deprecated
  re-export shims kept for consumers that have not migrated yet; new code
  includes `<lessjson/json_reader.hpp>` / `<lessjson/json_writer.hpp>` and
  uses the `lessjson::` namespace directly. The shims and the re-export
  aliases (`ebus::detail::JsonWriter`, `ebus::formatFloat`, …) are removed
  once all consumers have migrated.

## Implementation Constraints

- Use C++17.
- Avoid heap allocation in the protocol-processing hot path; prefer fixed
  capacity storage and existing small-buffer types.
- Preserve the public API and protocol behavior unless the task explicitly
  requires changing them.
- Keep library changes within this repository and run the relevant tests after
  modifying code.


---
*This project is licensed under the GPL-3.0-or-later.*