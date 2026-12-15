# ByteTrack Compatibility Audit

## 1. Executive summary

The Python project uses Ultralytics ByteTrack directly through
`model.track(...)`, while the C++ project uses a custom, simplified
Kalman/IoU association implementation. The C++ tracker is
**ByteTrack-compatible in shape and in several configuration names**, but it
is not equivalent to Ultralytics ByteTrack. It has not been proven to produce
the same track identities on difficult sequences.

The C++ module already has the integration boundary needed for host-supplied
stable IDs:

- It accepts bounding boxes, confidence, class ID, and optional `track_id`
  through `Detection`.
- It preserves valid external IDs when those IDs are present.
- It rejects a frame that mixes external IDs and missing IDs.
- It can disable its internal tracker with `TrackerConfig::enabled = false`,
  causing the processor to consume only detections with valid external IDs.

The best architecture is therefore **C: configurable tracking**, with external
IDs preferred when SafeLensAI can prove that they are stable and available,
and the internal tracker retained as a fallback. This recommendation does not
assume that SafeLensAI provides tracking IDs; that capability must be verified
against the host's actual interfaces.

## 2. Python tracking architecture

### Detection flow

The Python detector produces `Detection` objects containing a bounding box,
confidence, and class ID. It applies the configured detection confidence,
YOLO IoU/NMS threshold, class filter, maximum detections, image size, and
optional geometric filter before returning detections:

- [`person_detector.py`](../../people-counting/detection/person_detector.py)
- [`config.yaml`](../../people-counting/configs/config.yaml)

The normal path calls `model.predict(...)`; tiled inference performs tile
prediction, converts detections back to full-frame coordinates, and merges
overlapping tile detections by IoU.

### ByteTrack invocation

`ByteTrackManager.update(...)` prefers `model.track(...)` when a model exposes
the tracking API. It passes:

- `persist=True`
- the configured `configs/bytetrack.yaml`
- tracking confidence
- tracking IoU
- image size
- device
- person class
- maximum detections
- optional FP16

The tracker parses Ultralytics output IDs and boxes. A fallback path uses
`update_tracks(...)` for externally supplied detection-like objects, and tiled
inference can instantiate Ultralytics `BYTETracker` directly.

See [`bytetrack_manager.py`](../../people-counting/tracking/bytetrack_manager.py).

### Parameters

The Python configuration defines:

| Parameter | Default/configured value | Use |
|---|---:|---|
| `track_buffer` | 30 | ByteTrack lost-track retention |
| `track_high_thresh` | 0.25 | High-confidence track association |
| `track_low_thresh` | 0.10 | Low-confidence second-stage association |
| `match_thresh` | 0.8 | ByteTrack association cost threshold |
| `new_track_thresh` | 0.25 | New-track creation threshold |
| `conf_thresh` | 0.35 | Output-track confidence filter |
| `iou_thresh` | 0.45 | Tracking IoU/NMS input |
| `min_track_hits` | 1 | Required confirmations before output |
| `lost_track_thresh` | 0.25 | Present in YAML but not read by `ByteTrackManager` |

The `lost_track_thresh` setting is currently not consumed by the Python
tracking manager.

### IDs, lost tracks, and removal

Ultralytics ByteTrack assigns and maintains IDs. The Python manager:

- stores the latest successful tracks in `_last_tracks`;
- uses sorted, unique IDs for active-track reporting;
- keeps `_track_hits` for confirmation-hit bookkeeping;
- removes hit bookkeeping for IDs absent from the current Ultralytics output;
- uses the Ultralytics tracker state and `track_buffer` for lost-track
  retention/removal.

The fallback `update_tracks(...)` path does not perform association. It
preserves supplied IDs and applies confirmation-hit filtering.

### Counting integration

The application calls `tracker.update(frame)`, then passes the returned tracks
to both `UniquePersonCounter` and `LineCounter`:

- [`main.py`](../../people-counting/main.py)

The same track IDs therefore drive line crossings, duplicate prevention,
active-track reporting, polygon-like counting if added by a future caller,
and unique-person lifecycle accounting.

## 3. C++ tracking architecture

### Input and output

The C++ module accepts `Detection` objects containing:

- `BoundingBox`
- confidence
- class ID
- optional external `track_id`
- optional hit count

See [`counting_types.hpp`](../include/people_counting/counting_types.hpp).

The processor invokes `ByteTrackManager::update(...)` and converts its output
to `TrackedPerson` objects. Those objects then feed the unique counter, line
counters, and zone engine:

- [`people_counting_processor.hpp`](../include/people_counting/people_counting_processor.hpp)
- [`people_counting_processor.cpp`](../src/people_counting_processor.cpp)

### Association strategy

The custom tracker:

1. filters detections by class, bounding-box validity, geometric filter, and
   `track_low_thresh`;
2. divides detections into high-confidence and low-confidence buckets;
3. predicts existing tracks using a constant-velocity box update with damping;
4. greedily matches the highest IoU candidates first;
5. associates high-confidence detections to all tracks;
6. associates remaining low-confidence detections only to currently tracked,
   not lost, tracks;
7. creates new IDs for unmatched high-confidence detections;
8. emits only tracked objects that meet `conf_thresh` and `min_track_hits`.

See [`bytetrack_manager.cpp`](../src/bytetrack_manager.cpp).

This is a two-stage IoU association design resembling ByteTrack, but it lacks
Ultralytics' complete track lifecycle, Kalman implementation, association
costs, reactivation behavior, and exact state transitions.

### Lost tracks and removal

The C++ tracker stores `Tracked`, `Lost`, and `Removed` states. Every frame:

- predicts all existing tracks;
- marks unmatched tracks as lost;
- removes a track when `frames_since_update > track_buffer`;
- retains lost tracks in the internal vector until removal;
- emits only tracked objects.

The C++ implementation does not use a separate `lost_track_thresh`.

### IDs

Internal IDs start at 1 and monotonically increase. They are reset by
`ByteTrackManager::reset()`. External IDs are preserved without generating
new IDs.

### External IDs

The C++ manager detects whether a person frame contains external IDs or
missing IDs:

- all person detections with valid IDs: use external-ID passthrough;
- all person detections without IDs: use internal tracking;
- mixed valid/missing IDs: reject the frame with `std::invalid_argument`.

When `TrackerConfig::enabled` is false, `PeopleCountingProcessor` bypasses the
tracker and accepts only detections with valid IDs.

### Camera isolation

Each `CameraContext` owns a separate `ByteTrackManager`, line counters, zone
engine, unique counter, and mutex. The C++ tests verify overlapping IDs across
two cameras and concurrent camera processing.

## 4. Detailed comparison

| Area | Python Ultralytics path | C++ implementation | Potential impact |
|---|---|---|---|
| Detection input | YOLO result boxes and confidence from `model.predict` or `model.track` | Host-supplied `Detection` boxes/confidence/class IDs | C++ relies on the host to provide equivalent detections; differences can change every downstream result |
| Tracking entry point | `model.track(frame, ...)` | Custom `run_bytetrack(...)` | Track identity can differ; counts and occupancy may differ |
| Confidence thresholds | Detector confidence plus `conf_thresh` | `track_low_thresh`, `track_high_thresh`, `conf_thresh` | Low-confidence detections can be associated differently; missed tracks affect counts |
| Matching strategy | Ultralytics BYTETracker association | Greedy highest-IoU matching | Crossings and occlusions can produce different IDs |
| IoU threshold | `match_thresh`/Ultralytics config, plus `iou_thresh` for detector/tracker input | `1 - match_thresh`, clamped to `[0.05, 0.95]`; low-confidence minimum is at least 0.25 | Association differences can create false entry/exit or missed re-identification |
| Track buffer | Ultralytics `track_buffer` | `frames_since_update > track_buffer` | Retention duration may differ by one or more frames and affect re-identification |
| Lost-track handling | Ultralytics state machine | Predicted `Lost` tracks retained internally | Different reactivation behavior can change IDs |
| Track prediction | Ultralytics Kalman filter | Simple constant-velocity prediction with damping | Fast movement or occlusion may associate differently |
| Track ID generation | Ultralytics tracker | Monotonic integer starting at 1 per camera | IDs are not proven to match across implementations |
| Track ID persistence | Ultralytics state and track buffer | Internal state and track buffer, or host IDs | External IDs are more stable only if the host guarantees stability |
| Duplicate prevention | Uses the delivered track ID and event cooldown | Same downstream model, but different IDs can trigger or suppress events | Direct impact on duplicate entry/exit events |
| Camera isolation | One manager instance per application camera in the reference flow | One tracker per `CameraContext` | Verified C++ isolation; Python reference tests cover camera state, not tracker identity |
| Counting integration | Tracks go to unique counter and line counter | Tracks go to unique counter, line counters, and zones | Tracking errors propagate to counts, active tracks, and polygon occupancy |
| External IDs | Fallback interface for supplied objects; normal app path uses Ultralytics | Native passthrough mode; mixed ownership rejected | SafeLensAI integration can avoid internal association if IDs are reliable |
| Confirmation hits | `min_track_hits` applied to tracked output | `min_track_hits` applied to internal and external tracks | Different timing can delay or suppress events |
| Geometric filtering | Detector-side optional filter | Tracker-side optional filter | Equivalent intent but different placement/configuration validation |
| External-ID confidence | Python `update_tracks(...)` does not apply `conf_thresh`; it trusts supplied confidence and hit count | C++ passthrough filters below `track_low_thresh`; disabled internal tracking bypasses tracker filtering entirely | A host can produce different track sets even with the same IDs |

### Impact assessment

- **Entry/exit counts:** High risk when association changes at a line crossing,
  when IDs are reused, or when a track is lost and recreated.
- **Polygon occupancy:** High risk because region active occupants are keyed
  by track ID and temporary loss is tolerated for a configured grace period.
- **Duplicate prevention:** Medium-to-high risk because event suppression is
  keyed by track ID and event type.
- **Active-person tracking:** High risk because active IDs are directly taken
  from the latest tracker output.
- **Re-identification after occlusion:** High risk because the C++ tracker uses
  a simplified predictor and does not use Ultralytics' Kalman/ByteTracker
  state machine.

## 5. SafeLensAI integration assessment

### What the C++ module expects

The current adapter does **not** require raw frames for its core processing
entry point. It expects:

- a camera ID;
- a vector of person detections;
- bounding boxes;
- confidence values;
- class IDs;
- frame dimensions;
- timestamp and optional frame ID;
- optional stable external tracking IDs.

An optional OpenCV overload accepts a `cv::Mat`, but it only uses the frame
dimensions and then delegates to the detection-vector entry point. The
module does not perform model inference or camera capture.

The adapter documentation states that host inference and dispatch are
responsibilities of the host. The C++ module does not claim to implement
SafeLensAI private APIs.

### What changes when SafeLensAI supplies stable IDs

If SafeLensAI provides stable IDs, the host should:

1. populate `Detection::track_id` for every person detection in a frame;
2. keep the ID stable for the life of a tracked person;
3. provide the same ID across frames until a confirmed track expiry;
4. ensure IDs are not reused until the host has declared the previous lifecycle
   complete;
5. avoid mixing external and missing IDs in one frame;
6. pass the same frame dimensions and timestamps used by the host;
7. configure `TrackerConfig::enabled = false` or otherwise select external-ID
   mode.

No SafeLensAI-specific class or signature is inferred here. The actual adapter
must be verified against the host's available interfaces.

### Recommendation

**Option C: make tracking configurable, allowing external IDs or internal
tracking.**

The code already supports this architecture:

- `TrackerConfig::enabled` selects internal or external-ID processing;
- external IDs are preserved in passthrough mode;
- mixed ownership is rejected;
- per-camera tracker state is isolated.

The recommended integration policy is:

- prefer external IDs when SafeLensAI confirms stable identity semantics;
- disable internal tracking for that integration;
- retain the internal tracker as a fallback when the host supplies detections
  without IDs;
- keep the existing explicit rejection of mixed ID ownership.

Option A is appropriate only after host-side ID semantics are verified.
Option B should be used only if SafeLensAI cannot provide IDs or if the
external IDs are not stable enough for counting.

## 6. Identified compatibility risks

1. **Not equivalent to Ultralytics ByteTrack.** The C++ implementation is a
   custom approximation and has no proof of identical track IDs.
2. **Association behavior may differ.** Greedy IoU matching and a simplified
   predictor can re-identify people differently.
3. **Track-buffer semantics differ.** The C++ removal condition is
   `frames_since_update > track_buffer`; Ultralytics' exact internal semantics
   are not reproduced.
4. **Configuration mismatch.** Python has `lost_track_thresh` in YAML, but the
   Python manager does not read it. C++ does not expose it.
5. **Confidence behavior can differ.** Python sends detector and tracking
   thresholds to Ultralytics; C++ applies its own filtering and output rules.
6. **External-ID reliability is a host contract.** A reused or unstable host
   ID can produce incorrect counts even if the C++ passthrough code is
   correct.
7. **External-ID confidence semantics differ.** Python's supplied-object
   fallback does not apply `conf_thresh`, while C++ passthrough applies
   `track_low_thresh`; disabled internal tracking bypasses that filter.
8. **Duplicate external IDs are rejected explicitly.** The C++ passthrough
   returns a validation error when the same person ID appears more than once
   in a frame. This prevents a host-side defect from being silently hidden.
9. **The normal Python path is not covered by the C++ test suite.** Existing
   tests do not compare real Ultralytics track identities against C++ output.

## 7. Missing test cases

The following cases are not covered with strong, deterministic parity tests:

- temporary occlusion followed by re-identification;
- track-ID stability over a long sequence;
- two people crossing paths;
- one person leaving and re-entering;
- confidence thresholds at and just below each configured threshold;
- low-confidence association followed by high-confidence recovery;
- track-buffer boundary behavior;
- track-ID reuse after confirmed removal;
- Python/C++ comparison using the same recorded video and detector outputs;
- polygon occupancy under track loss and re-identification;
- duplicate prevention under track-ID changes.

Existing tests cover external-ID passthrough and stability, multiple IDs,
missing/mixed/duplicate/invalid ID rejection, tracker-disabled processing,
line and polygon counting with external IDs, temporary disappearance and
reappearance, new lifecycle IDs, overlapping IDs across cameras, concurrent
camera isolation, temporary occlusion in the Python tracking test, and basic
tracking confirmation hits. They do not establish Ultralytics equivalence.

## 8. Recommended next implementation steps

1. Do not replace the C++ tracker yet.
2. Define and test a host contract for stable external IDs.
3. Add deterministic fixtures with recorded detections and expected track IDs.
4. Compare Python Ultralytics and C++ output for the same fixture.
5. Add the missing occlusion, crossing, re-entry, and confidence cases.
6. Verify track-buffer and ID-reuse boundaries.
7. Verify polygon occupancy and duplicate prevention under the same tracking
   sequences.
8. Only then select external-ID mode for SafeLensAI integration.

## 9. Verdict

- **Is the C++ tracker equivalent to Python Ultralytics ByteTrack?** No. It is
  a ByteTrack-inspired custom implementation, and equivalence has not been
  demonstrated.
- **Can the C++ module consume externally supplied tracking IDs?** Yes. It
  preserves valid IDs and rejects mixed external/internal ownership in a
  frame.
- **Should we retain, modify, or make the internal tracker optional?** Retain
  it as a fallback, keep external-ID mode available, and make the mode
  explicitly configurable.
- **What must be verified before SafeLensAI integration?** Stable host ID
  semantics, duplicate/conflicting ID behavior, track expiry/reuse rules,
  confidence and geometry consistency, per-camera isolation, and
  deterministic parity on representative recorded-video sequences.

## 10. Commands and test results used

The audit inspected the source files listed above and ran:

```text
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
PYTHONPATH=. python3 -m unittest discover -s tests -p 'test_*.py'
```

Results:

```text
C++ build: succeeded
C++ tests: 1/1 passed
Python tests: 103/103 passed
```

These results verify existing behavior only. They do not establish
Ultralytics/C++ tracking equivalence.
