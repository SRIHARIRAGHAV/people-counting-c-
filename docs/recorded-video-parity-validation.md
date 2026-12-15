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

`camera_id` is optional when the configuration has one camera. Empty frames
remain present with an empty `detections` array. Frame indices and timestamps
must be ordered. Duplicate or negative external IDs are rejected.

The exporter writes `manifest.json` separately with:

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
  --manifest /path/to/manifest.json \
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
  --manifest /path/to/manifest.json \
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

## Ubuntu execution

```bash
./scripts/run_parity_validation.sh \
  --video "/path/to/test_video.mp4" \
  --weights "/path/to/best.pt" \
  --python-config "/path/to/config.yaml" \
  --cpp-config "configs/config.json" \
  --device cuda
```

For a quick run:

```bash
./scripts/run_parity_validation.sh \
  --video "/path/to/test_video.mp4" \
  --weights "/path/to/best.pt" \
  --python-config "/path/to/config.yaml" \
  --cpp-config "configs/config.json" \
  --device cpu \
  --max-frames 300 \
  --frame-sampling 1
```

## Windows execution

```powershell
.\scripts\run_parity_validation.ps1 `
  -Video "D:\Videos\test_video.mp4" `
  -Weights "D:\Models\best.pt" `
  -PythonConfig "D:\people-counting\configs\config.yaml" `
  -CppConfig "configs\config.json" `
  -Device cpu
```

## Output files

Each run creates `reports/parity_runs/<run_id>/` containing:

- `manifest.json`
- `tracking_fixture.jsonl`
- `python_results.json`
- `cpp_results.json`
- `parity_report.json`
- `parity_report.md`
- `execution.log`
- `test_results.json`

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
