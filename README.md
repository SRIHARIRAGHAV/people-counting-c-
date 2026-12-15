# People Counting C++ Module

This repository contains the C++17 counting core for the existing Python people
counting application. It consumes person detections and optional host-supplied
tracking IDs, performs line and polygon counting, maintains per-camera occupancy,
and exposes a host-neutral adapter boundary for later SafeLensAI integration.

## Status

- Core single/multi-line counting, direction confirmation, duplicate prevention, polygon
  occupancy, active-track state, multi-camera isolation, and optional SQLite
  persistence, and timezone-aware daily reporting are implemented.
- Detection, camera capture, scheduling, inference, and event synchronization
  remain host responsibilities.
- The module does not claim to implement a real SafeLensAI `PostProcessor` or
  to use private SafeLensAI interfaces.
- C++ compilation and tests are verified with CMake and CTest.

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

## Recorded-video Python/C++ parity validation

The complete pipeline exports Python YOLO11/Ultralytics tracking output once,
replays that exact fixture through Python and C++, and generates a run-specific
report.

Ubuntu:

```bash
./scripts/run_parity_validation.sh \
  --video "/path/to/test_video.mp4" \
  --weights "/path/to/best.pt" \
  --python-config "/path/to/config.yaml" \
  --cpp-config "configs/config.json" \
  --device cpu
```

Windows:

```powershell
.\scripts\run_parity_validation.ps1 `
  -Video "D:\Videos\test_video.mp4" `
  -Weights "D:\Models\best.pt" `
  -PythonConfig "D:\people-counting\configs\config.yaml" `
  -CppConfig "configs\config.json" `
  -Device cpu
```

Reports are written to `reports/parity_runs/<run_id>/`. See
`docs/recorded-video-parity-validation.md` for the fixture schema, comparison
rules, and troubleshooting.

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

### Daily reporting

Each camera can configure timezone-aware reporting:

```json
{
  "camera_id": "camera-01",
  "daily_reset": {
    "enabled": true,
    "timezone": "America/New_York",
    "reset_time": "00:00"
  }
}
```

`timezone` uses the system TZif database, with a fixed-offset fallback for
`Asia/Kolkata` when the database is unavailable. `reset_time` uses `HH:MM`
format. Reporting dates are calculated from precise UTC event timestamps and
include daylight-saving transitions.

`OccupancyManager`, `PeopleCountingProcessor`, and
`SafeLensPeopleCountingPostProcessor` expose:

- `get_daily_summary(camera_id, reporting_date)` for a camera; omit the date
  for the current reporting date.
- `get_reporting_date(camera_id, timestamp_ms)` for explicit conversion.
- `get_aggregated_daily_summary(reporting_date)` across cameras. When a date
  is omitted, each camera contributes to its own current reporting date.

Daily summaries contain entry count, exit count, and net occupancy change.
Historical summaries are calculated from existing persisted events, so no
separate reporting database or schema migration is required. C++ polygon
entry/exit events are included in daily totals because the C++ implementation
supports polygon counting; the Python reference currently has no polygon
implementation.

The host must provide the actual SafeLensAI conversion and event submission
code. See `SAFELENSAI_INTEGRATION_GAPS.md`.

## Documentation

- `PORTING_MAPPING.md`: Python-to-C++ behavior mapping
- `ARCHITECTURE.md`: data flow, ownership, threading, and persistence
- `BUILD_AND_INTEGRATION.md`: build and integration instructions
- `TEST_REPORT.md`: exact verification status
- `SAFELENSAI_INTEGRATION_GAPS.md`: unavailable host interfaces and required
  follow-up
