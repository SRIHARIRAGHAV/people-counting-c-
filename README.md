# People Counting C++ Module

This repository contains the C++17 counting core for the existing Python people
counting application. It consumes person detections and optional host-supplied
tracking IDs, performs line and polygon counting, maintains per-camera occupancy,
and exposes a host-neutral adapter boundary for later SafeLensAI integration.

## Status

- Core single/multi-line counting, direction confirmation, duplicate prevention, polygon
  occupancy, active-track state, multi-camera isolation, and optional SQLite
  persistence are implemented.
- Detection, camera capture, scheduling, inference, and event synchronization
  remain host responsibilities.
- The module does not claim to implement a real SafeLensAI `PostProcessor` or
  to use private SafeLensAI interfaces.
- C++ compilation and tests are **NOT TESTED** in this environment because no
  CMake or C++ compiler is installed.

## Build

```powershell
cmake -S . -B build -DPEOPLE_COUNTING_BUILD_TESTS=ON -DPEOPLE_COUNTING_WITH_SQLITE=ON
cmake --build build --config Release
ctest --test-dir build --build-config Release --output-on-failure
```

Ubuntu:

```bash
sudo apt update
sudo apt install -y cmake build-essential libsqlite3-dev
cmake -S . -B build -DPEOPLE_COUNTING_BUILD_TESTS=ON -DPEOPLE_COUNTING_WITH_SQLITE=ON
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

If SQLite3 is unavailable:

```powershell
cmake -S . -B build -DPEOPLE_COUNTING_BUILD_TESTS=ON -DPEOPLE_COUNTING_WITH_SQLITE=OFF
cmake --build build --config Release
ctest --test-dir build --build-config Release --output-on-failure
```

## Run the Python reference parity check

```powershell
& C:\SA\people_count\People_Counting\.venv\Scripts\python.exe tests\verify_parity.py
```

The parity fixture is shared by Python and C++:

- `tests/parity_config.json`
- `tests/parity_vectors.json`

## Integration contract

`SafeLensPeopleCountingPostProcessor` accepts:

- camera ID
- frame ID and timestamp
- frame dimensions
- person detections with bounding boxes, confidence, and class ID
- optional stable tracking IDs

If every person detection has a valid `track_id`, the adapter preserves those
IDs and does not run its internal tracker. If no person detection has a track
ID, it runs the built-in ByteTrack-compatible association. A frame that mixes
the two forms is rejected because ownership would otherwise be ambiguous.

Each camera may configure one legacy `line` object or a `lines` array. Every
line requires a unique `line_id`; emitted line events include that ID.

The host must provide the actual SafeLensAI conversion and event submission
code. See `SAFELENSAI_INTEGRATION_GAPS.md`.

## Documentation

- `PORTING_MAPPING.md`: Python-to-C++ behavior mapping
- `ARCHITECTURE.md`: data flow, ownership, threading, and persistence
- `BUILD_AND_INTEGRATION.md`: build and integration instructions
- `TEST_REPORT.md`: exact verification status
- `SAFELENSAI_INTEGRATION_GAPS.md`: unavailable host interfaces and required
  follow-up
