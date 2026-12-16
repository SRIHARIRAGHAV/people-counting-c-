# Recorded-Video Parity Validation

## Architecture

The validation pipeline uses one Python-generated tracking fixture for both
counting implementations:

```text
recorded video
  -> Python YOLO11 detector
  -> Python Ultralytics ByteTrack
  -> versioned JSONL tracking fixture
  -> Python counting replay
  -> C++ counting replay with external IDs and internal tracking disabled
  -> deterministic parity comparison
  -> run-specific report
```

The C++ replay does not run YOLO, Ultralytics, or the C++ internal tracker.
It consumes the exact detections, confidence values, bounding boxes, timestamps,
and track IDs exported by Python.

## Fixture schema

The exporter writes one JSON object per frame to `tracking_fixture.jsonl`.
Schema version 1 has this shape:

```json
{
  "schema_version": 1,
  "frame_index": 0,
  "timestamp_ms": 0,
  "frame_width": 1920,
  "frame_height": 1080,
  "camera_id": "camera_01",
  "detections": [
    {
      "track_id": 15,
      "class_id": 0,
      "confidence": 0.91,
      "hit_count": 3,
      "bbox": {
        "x1": 120.5,
        "y1": 80.0,
        "x2": 180.5,
        "y2": 240.0
      }
    }
  ]
}
```

The exporter omits `camera_id` from each frame. For this single-camera
workflow, replay obtains it from `counting_config.camera_id` in the manifest.
Multi-camera fixtures must declare `camera_ids` in the manifest or include a
`camera_id` on every frame. Every selected ID must have a matching C++ camera
configuration. Empty frames remain present with an empty `detections` array.
Frame indices and timestamps must be ordered. Duplicate or negative external
IDs are rejected.

The exporter writes `tracking_fixture.manifest.json` beside the fixture with:

- video path, dimensions, FPS, frame count, sampling, and processed count;
- model path and SHA-256;
- Python, PyTorch, Ultralytics, and OpenCV versions;
- device;
- tracking configuration;
- counting configuration;
- exporter version and schema version.

## Python exporter

Run from either project root:

```bash
python3 /path/to/people-counting/tools/export_tracking_fixture.py \
  --video /path/to/video.mp4 \
  --weights /path/to/model.pt \
  --python-config /path/to/config.yaml \
  --output /path/to/tracking_fixture.jsonl \
  --device cpu \
  --max-frames 0 \
  --frame-sampling 1
```

The exporter validates paths and uses the existing `PersonDetector` and
`ByteTrackManager`. CUDA is not silently substituted for CPU. The model and
tracker configuration comes from the supplied Python configuration, with the
CLI model path and device overriding only the corresponding values.

## Python replay

The Python replay reads the fixture and invokes existing `LineCounter`,
`UniquePersonCounter`, and occupancy components. It does not run detection or
ByteTrack. The fixture timestamp is supplied as the occupancy clock for every
frame.

```bash
python3 /path/to/people-counting/tools/replay_tracking_fixture.py \
  --fixture /path/to/tracking_fixture.jsonl \
  --manifest /path/to/tracking_fixture.manifest.json \
  --python-config /path/to/config.yaml \
  --output /path/to/python_results.json
```

Python persistence is isolated with `:memory:` during replay.

## C++ replay

The C++ replay loads the existing JSON counting configuration, forces
`tracking.enabled=false`, validates the fixture, and invokes
`PeopleCountingProcessor` with external IDs.

```bash
./build/people_counting_replay \
  --fixture /path/to/tracking_fixture.jsonl \
  --manifest /path/to/tracking_fixture.manifest.json \
  --cpp-config /path/to/config.json \
  --output /path/to/cpp_results.json
```

An optional `--database` path may be supplied. The replay refuses to overwrite
an existing database. If omitted, it creates and removes a temporary SQLite
database.

## Configuration

The Python configuration is a YAML file compatible with the existing
`ConfigLoader`. The C++ configuration is JSON compatible with
`ConfigParser`. The two configurations must describe the same camera IDs,
line geometry, directions, confirmation frames, duplicate prevention,
daily-reset timezone/reset time, and polygon settings.

The C++ replay always overrides tracking to external-ID mode. The Python
replay does not run tracking.

The full launcher configuration is `configs/parity_config.yaml`. It contains:

- Python and C++ project roots;
- recorded video and YOLO model weights;
- Python YAML and C++ JSON counting configurations;
- device, maximum frames, and frame sampling;
- report directory and previous-run preservation;
- Python, C++, synthetic parity, and comparison switches.

Set `input.video` to either one path:

```yaml
input:
  video: "video/recording.mp4"
```

or a list:

```yaml
input:
  video:
    - "video/recording one.mp4"
    - "video/recording two.mp4"
```

Each entry must be a string and is resolved and validated separately. Relative
video and weights paths resolve from the C++ project root; relative Python
config paths resolve from `project.python_root`; the C++ JSON config and
reports directory resolve from `project.cpp_root`. Absolute paths are retained.
Choose `execution.device` as `cpu` or `cuda`. The configured C++ config defaults
to the existing `tests/parity_config.json`, not `configs/config.json`. It
contains the synthetic parity cameras and the `camera_01` configuration used
by the recorded-video reference config. Replay outputs only the camera IDs
selected by the fixture manifest and rejects IDs that have no matching C++
camera configuration.

## Ubuntu single-command execution

```bash
cd /home/prodisyn_innovations/hari/people-counting-c++
./scripts/run_parity_validation.sh
```

The runner reads the YAML relative to its own location and can also be started
from another working directory. It validates all paths and settings before
model inference, creates a unique run directory and `execution.log`, and
retains previous runs. A single video uses the run directory directly. A list
gets a numbered child directory per video so outputs cannot overwrite one
another; a missing or failed video does not prevent later entries from being
processed. Batch runs create `summary.json` and `summary.md` at the run root,
with each video's frame count, PASS/FAIL/PARTIAL/ERROR verdict, mismatch count,
and failure reason. Reports are placed under
`reports/parity_runs/<run_id>/`.

CLI values remain available as one-run overrides, for example:

```bash
./scripts/run_parity_validation.sh --device cpu --max-frames 300
```

Use `--help` for the complete override list. A configured test switch set to
false is logged as `SKIPPED` and is not reported as passing. Disabling result
comparison still writes JSON and Markdown reports whose verdict is `SKIPPED`.

## Windows execution

The PowerShell runner reads the same `configs/parity_config.yaml`. Edit the
project, input, and configuration paths in the YAML for the Windows machine,
then run:

```powershell
.\scripts\run_parity_validation.ps1
```

## Troubleshooting

- A video entry or `input.weights` does not exist: correct the corresponding
  paths in `configs/parity_config.yaml`. In a batch run, each missing video is
  recorded as ERROR with its exact path while other entries continue.
- `Manifest declares camera_id ... but the C++ configuration has no matching
  camera`: add a matching camera configuration with the intended line and
  reporting settings, or correct the fixture/configuration pair.
- Fixture schema errors include the fixture path, JSONL line, frame index when
  available, required field, expected type, and actual value/structure.
- `PyYAML is required`: install PyYAML in the selected Python environment with
  `python3 -m pip install PyYAML`; the Python reference project's
  `requirements.txt` already includes it.
- Other Python imports are missing: install the Python reference project's
  `requirements.txt` in the environment selected by the runner.
- The configured `project.cpp_root` must identify the project containing the
  launcher. Relative C++ and report paths are constrained to that project.

## Output files

Each run creates `reports/parity_runs/<run_id>/` containing:

- `tracking_fixture.manifest.json`
- `tracking_fixture.jsonl`
- `python_results.json`
- `cpp_results.json`
- `parity_report.json`
- `parity_report.md`
- `execution.log`
- `test_results.json`

For multi-video runs, the per-video files are under numbered child directories.
The batch root additionally contains `summary.json` and `summary.md`.

## Comparison methodology

The comparator checks:

- frame count, order, timestamp, dimensions, active IDs, and active count;
- event count, order, type, timestamp, direction, track ID, occupancy, and
  reporting date;
- total entries, exits, unique people, and final occupancy;
- current and historical daily summaries;
- camera set.

Event IDs are not compared because Python UUIDs and C++ deterministic IDs are
implementation-specific and are not required for counting parity.
The Markdown report also shows per-camera entry/exit totals, occupancy, unique
people, event counts, and daily summary values; the JSON report includes those
snapshots and historical summaries. A skipped or unrun validation stage makes
the overall verdict `PARTIAL`, not `PASS`.

## Numeric tolerances

- bounding-box values: absolute tolerance `1e-6`;
- confidence values: absolute tolerance `1e-6`;
- tracking IDs, frame numbers, timestamps, directions, and counts: exact.

The replay result currently does not expose bounding boxes or confidence
values; the fixture itself remains the authoritative shared input.

## Unsupported comparisons

Python `occupancy/zone_engine.py` is empty. Polygon parity is therefore
`NOT_COMPARABLE` when polygon counting is requested and is never reported as
passed.

The C++ custom tracker is not compared in the primary parity run. Its internal
tracking behavior is intentionally bypassed because the purpose is counting
parity from Python-generated Ultralytics IDs.

## Troubleshooting

- Missing video or weights: verify the supplied path and permissions.
- CUDA requested but unavailable: the exporter exits instead of falling back.
- Missing Python packages: install the existing project requirements and
  PyTorch build; the runner does not install dependencies.
- Missing C++ compiler/CMake: install the normal C++ build tools.
- Invalid mixed or duplicate IDs: fix the host tracking output; the replay
  rejects the frame.
- Existing database: choose a new `--database` path or omit it.
- Polygon status: a `PARTIAL` verdict is expected until Python polygon parity
  exists.

## Verdicts

- `PASS`: all required comparisons match and no required comparison is
  unsupported.
- `FAIL`: a required test or comparison failed.
- `PARTIAL`: execution completed but a required comparison is
  `NOT_COMPARABLE`.
- `ERROR`: the pipeline could not complete.

A recorded-video run is not considered passed unless the actual video and
model were supplied and the exporter, both replay tools, and comparator all
completed successfully.
