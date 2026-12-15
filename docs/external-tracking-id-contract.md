# External Tracking ID Contract

## Purpose

This document defines how the C++ People Counting module consumes tracking IDs
from a host that already performs detection and tracking. It does not assume
any specific SafeLensAI API or private implementation.

## Required ID format

- `track_id` is a C++ `int`.
- A valid external ID is non-negative.
- IDs are scoped to one camera.
- An ID must identify the same person across consecutive frames.
- A host may use any non-negative integer namespace; the module does not
  generate or rewrite host IDs.

The host supplies person detections through `Detection`:

- bounding box;
- confidence;
- person class ID;
- external `track_id`;
- optional hit count.

## Stability requirements

The host must preserve identity for the lifetime of a tracked person:

- do not change an ID for the same person;
- do not assign one ID to multiple people in the same frame;
- do not reuse an ID until the previous track lifecycle has expired;
- keep the ID stable through temporary occlusion when the host intends the
  person to remain the same track;
- provide a new ID when the host creates a distinct track lifecycle.

Incorrect ID changes can produce duplicate entry/exit events, incorrect
polygon occupancy, incorrect active-person lists, or incorrect unique-person
counts.

## ID reuse policy

The C++ module does not infer whether an ID is reused intentionally or
incorrectly. The host owns lifecycle semantics:

- after a confirmed track expiry, the host may reuse the numeric ID;
- the module clears counting state for an explicitly released track through
  `release_track`;
- if the host reuses an ID without releasing or expiring the prior lifecycle,
  the module may continue the old line or polygon state.

The host should therefore communicate track expiry before reusing an ID.

## Missing and invalid IDs

When internal tracking is enabled:

- a frame containing only missing IDs (`track_id < 0`) uses the internal
  tracker;
- a frame mixing valid and missing IDs is rejected;
- the rejection is returned as an invalid `CountingResult` with an explicit
  error message.

When `TrackerConfig::enabled` is false:

- every person detection must have a valid non-negative ID;
- missing or otherwise invalid negative IDs are rejected;
- empty frames are valid and do not require IDs.

The module does not silently replace missing IDs with generated IDs in
tracker-disabled mode.

## Duplicate ID policy

The same external ID appearing more than once among person detections in one
frame is rejected with:

```text
Duplicate external tracking ID <id> in one frame.
```

The module does not silently keep the first duplicate and discard the rest.
The host must resolve duplicate detections or tracking output before
submission.

## Per-camera isolation

External IDs are scoped to a camera:

- camera A may use ID `42`;
- camera B may independently use ID `42`;
- the two IDs do not share line, polygon, duplicate-prevention, or occupancy
  state.

The processor creates a separate tracker, line counters, zone engine, unique
counter, and mutex for each camera.

## Tracker-disabled configuration

Set:

```cpp
CameraCountingConfig camera;
camera.tracking.enabled = false;
```

In this mode:

- the internal ByteTrack implementation is not executed;
- valid external IDs reach the counting modules unchanged;
- missing, invalid, mixed, and duplicate IDs are rejected explicitly;
- line, polygon, occupancy, persistence, and daily reporting behavior remain
  unchanged.

## Host integration responsibilities

The host is responsible for:

- person detection;
- object tracking and ID lifecycle;
- confidence and geometric filtering;
- frame dimensions and timestamps;
- ensuring all person detections in a frame use the same ID ownership mode;
- resolving duplicate or conflicting IDs;
- notifying the module when a track is explicitly released;
- preserving camera identity and per-camera ID namespaces.

The C++ module is responsible for:

- validating external-ID consistency;
- preserving valid IDs;
- passing IDs unchanged to line and polygon counting;
- maintaining per-camera counting state;
- rejecting ambiguous frames instead of silently discarding data.

## Validation behavior

The C++ tests cover:

- stable IDs across consecutive frames;
- multiple IDs in one frame;
- same-ID active-person behavior;
- missing and mixed IDs;
- duplicate IDs;
- invalid negative IDs;
- tracker-disabled processing;
- line entry and exit;
- polygon entry and exit;
- temporary disappearance and reappearance;
- new lifecycle IDs after release;
- independent use of the same numeric ID across cameras.

## SafeLensAI integration note

No SafeLensAI-specific API, class, or method is assumed by this contract.
Before integration, the host must verify that its actual tracking output
provides stable, unique, camera-scoped IDs and that track expiry/reuse
semantics match this document.
