# SafeLensAI Integration Gaps

## Current boundary

The module provides a host-neutral
`SafeLensPeopleCountingPostProcessor` with explicit input, result, event, and
callback types. It does not inherit from or emulate any private SafeLensAI
base class.

## Information unavailable

The private SafeLensAI repository and headers were not available. The following
actual interfaces cannot be verified:

- `PostProcessor` base class and registration API
- host detection and track result types
- frame type and ownership semantics
- host configuration schema and lifecycle callbacks
- `EventRecord` / `EventSyncManager` / `SQLiteStore` APIs
- host thread-pool and queue ownership
- model-router and inference-worker dispatch contracts
- host build flags, include paths, and dependency versions

## Required host adapter work

After source access, the company must provide a thin host-specific translation
unit that:

1. Converts host detections to `people_counting::Detection`.
2. Preserves host `track_id` values when present.
3. Calls `process()` with the host frame ID, timestamp, and dimensions.
4. Maps `SafeLensEventPayload` to the host event record.
5. Submits events through the host event synchronization infrastructure.
6. Registers the adapter using the real host postprocessor API.
7. Uses host lifecycle callbacks for initialize/start/stop/shutdown.

## Integration mapping

| People Counting component | SafeLensAI component to reuse | Required host interface |
|---|---|---|
| Detection input | `InferenceWorker` / `ModelRouter` | Detection class, confidence, box, optional track ID |
| Tracking | existing `ByteTrack` / host tracker | Stable track ID ownership and track lifecycle |
| Frame processing | host `PostProcessor` dispatch | Frame ID, timestamp, dimensions, callback/lifecycle |
| Configuration | `ConfigManager` | Schema, validation, per-camera keys |
| Counting results | host result/event boundary | Result conversion and callback ownership |
| Events | `EventSyncManager` / `SQLiteStore` | Event record and async submission API |
| Threading | host thread pool/queues | Dispatch ownership and shutdown ordering |

## Not verified

- Actual SafeLensAI ABI or link compatibility
- Native registration
- Event persistence and cloud synchronization
- CUDA/TensorRT/ONNX Runtime integration
- Multi-camera host concurrency
- Production performance and memory measurements
- Actual RTSP capture/reconnect behavior
- Full C++ internal ByteTrack replacement against Ultralytics in every sequence
- Full 476-frame park video and all configured recorded videos
- Native CUDA/TensorRT/ONNX model parity
- Raw Python Ultralytics versus C++ fallback tracker parity
- Live RTSP disconnect/reconnect behavior

## Full recorded-video evidence

The complete CPU batch completed 11 videos and 8,821 sampled frames with zero
Python/C++ external-track counting mismatches. This demonstrates replay parity
for the exported Ultralytics tracks and counting configuration only. It does
not demonstrate standalone C++ model inference or native SafeLensAI operation.
