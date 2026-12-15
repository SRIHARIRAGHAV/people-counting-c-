# Architecture

## Design goals

- Preserve the Python counting behavior without duplicating host inference or
  camera infrastructure.
- Keep counting state isolated per camera.
- Accept host-supplied tracking IDs or run a local tracker only when IDs are
  absent.
- Keep host conversion and event submission behind a standalone adapter.
- Keep persistence separate from incident/event storage.

## Data flow

```text
SafeLensAI inference/tracking output
                |
                v
Host-neutral Detection values
                |
                v
SafeLensPeopleCountingPostProcessor
                |
                v
PeopleCountingProcessor
        |       |       |
        v       v       v
   ByteTrack  Line    ZoneEngine
        |       |       |
        +-------+-------+
                |
                v
OccupancyManager
                |
        +-------+----------------+
        v                        v
Structured CountingResult   Optional SQLite state
        |
        v
Host event callback / host event store
```

## Components

- `counting_types.hpp`: public data types and configuration.
- `bytetrack_manager.cpp`: external-ID passthrough or local two-stage
  ByteTrack-compatible association.
- `direction_detector.cpp`: side-of-line state and confirmation.
- `line_counter.cpp`: bottom-center line evaluation, lost-track cleanup, and
  line event creation. The processor supports multiple independently
  configured lines per camera.
- `zone_engine.cpp`: point-in-polygon and bounding-box overlap evaluation with
  per-region active occupant state.
- `occupancy_manager.cpp`: camera and region occupancy, deduplication, event
  history, and optional SQLite persistence.
- `people_counting_processor.cpp`: per-camera orchestration and workflow
  arbitration.
- `safelens_adapter.cpp`: host-neutral callback and JSON payload boundary.

## Tracking ownership

The input contract is intentionally all-or-nothing per frame:

- Every person detection contains a valid `track_id`: preserve host IDs.
- No person detection contains a valid `track_id`: run local association.
- A mix is rejected with a structured invalid result.

This prevents two trackers from operating on the same frame and prevents
ambiguous numeric ID ownership.

## Camera state

Each camera has its own mutex, tracker, line counter, zone engine, unique-person
counter, frame deduplication state, and arbitration state. Camera IDs are
validated and unique. Tracking IDs are only meaningful inside a camera context.

The processor holds a camera mutex only while processing that camera. The
occupancy manager uses a separate mutex. Persistence I/O is performed by a
dedicated worker, not in the frame-processing callback.

## Persistence

When SQLite is enabled and a path is supplied:

- Camera totals and events are restored on registration.
- Session-only cameras are explicitly reset to session-local state.
- Event and state writes are queued and committed atomically by the persistence
  worker.
- Event IDs and dedup keys are checked in memory before enqueueing.
- Normal processor shutdown flushes queued writes; it does not erase persisted
  state.
- `last_persistence_error()` exposes an asynchronous SQLite failure.
- `flush_persistence()` is available for shutdown tests and explicit
  synchronization; frame callbacks do not call it.
- Persisted event history is restored newest-first.
- Invalid event types and missing required fields are rejected explicitly.

The C++ persistence schema is compatible with the Python
`occupancy_state`/`occupancy_events` tables and migrates missing
`dedup_key`, `reporting_date`, region/source/direction/timestamp, and line ID
columns.

## Not owned by this module

- RTSP/USB/video capture
- frame scheduling and queues
- YOLO/TensorRT/ONNX Runtime inference
- SafeLensAI model routing
- cloud event synchronization
- incident videos or alerts
- host-specific configuration schema
