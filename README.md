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

Edit `configs/parity_config.yaml` first. Set `input.video` and `input.weights`
to existing files. `input.video` may be one path or a YAML list of paths;
each listed video is validated and processed independently, including paths
with spaces. Choose `execution.device` as `cpu` or `cuda`. The YAML also
contains Python/C++ project and counting configuration paths, report location,
and validation switches.

The exporter stores the single-camera ID in the fixture manifest rather than
repeating it on each frame. The C++ config must contain a matching camera ID
and equivalent counting settings; the configured `tests/parity_config.json`
includes the reference `camera_01` settings as well as the synthetic test
cameras.

Ubuntu single-command execution:

```bash
./scripts/run_parity_validation.sh
```

The launcher loads the YAML relative to its own location, so it works from any
current directory. It validates configured paths and dependencies before
inference. Reports are written to `reports/parity_runs/<run_id>/`; previous
runs are retained. For a video list, each video's fixture, results, log, and
parity report are isolated in a numbered subdirectory, with `summary.json` and
`summary.md` at the batch run root. The summary records each video as PASS,
FAIL, PARTIAL, or ERROR and includes its frame and mismatch counts. The actual
C++ counting config is `tests/parity_config.json`.

Optional CLI flags can override YAML settings for one run, for example:

```bash
./scripts/run_parity_validation.sh --device cpu --max-frames 300
```

Use `./scripts/run_parity_validation.sh --help` for all supported overrides.
If YAML loading reports missing PyYAML, install it in the selected Python
environment with `python3 -m pip install PyYAML` or install the Python
reference project's `requirements.txt`.

The Windows PowerShell runner reads the same YAML file. Update the project and
input paths in that file for the Windows machine, then run:

```powershell
.\scripts\run_parity_validation.ps1
```

See [docs/recorded-video-parity-validation.md](docs/recorded-video-parity-validation.md)
for configuration fields, validation switches, report contents, and
troubleshooting.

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
- `PYTHON_CPP_PARITY_MATRIX.md`: feature-by-feature parity status and evidence

## Recorded-video verification

The complete configured CPU batch is:

```bash
./scripts/run_parity_validation.sh --device cpu --max-frames 0 --frame-sampling 1
```

The latest complete run covered 11 videos and 8,821 frames with zero mismatches.
This verifies replay of the Python-exported Ultralytics tracks through C++.
It does not verify standalone C++ YOLO inference or native SafeLensAI lifecycle,
capture, RTSP reconnect, or event synchronization.

## Operational wrapper

This repository's Linux wrapper builds the module and runs C++ tests:

```bash
chmod +x build.sh stop.sh
./build.sh
./build.sh --build-only
./build.sh --no-build
./build.sh --status
./stop.sh
```

`build.sh` intentionally does not launch a SafeLensAI executable. Native host
startup remains unavailable until the private host repository and executable
entry point are available. See `INTEGRATION_GUIDE.md`,
`SAFELENSAI_INTEGRATION_GAPS.md`, and `PEOPLE_COUNTING_PORT_AUDIT.md`.
