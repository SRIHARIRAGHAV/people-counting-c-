# SafeLensAI Integration Guide

## Boundary

People counting is implemented as a host-neutral C++17 feature core. It accepts
person detections and optional stable tracking IDs and returns structured
counting results and events.

Do not construct a second camera reader or inference call inside this module.
SafeLensAI must continue to own frame acquisition, scheduling, model
execution, tracking ownership, viewer dispatch, event storage, and cloud sync.

## Required host binding

Implement a thin SafeLensAI translation unit that:

1. Converts the host frame and camera identifiers into `process_frame` inputs.
2. Converts host detections into `people_counting::Detection`.
3. Applies person/class filtering before calling the module.
4. Preserves stable host tracking IDs when all detections provide an ID.
5. Uses internal association only when no detection provides an ID.
6. Rejects a mixed frame of tracked and untracked detections.
7. Converts `SafeLensEventPayload` values into the host event record.
8. Submits events using the existing host event synchronization service.

See `SAFELENSAI_INTEGRATION_GAPS.md` for unavailable host interfaces.

## Initialization

Parse and validate the JSON configuration before creating processors. The
configuration must include an enabled camera, a unique camera ID, valid lines
or regions, and no duplicate counting identifiers.

## Processing

Call `process_frame` once for each frame dispatched by the host. Pass the
frame ID and monotonic/frame timestamp as configured. Do not pass raw image
buffers through the counting core unless the host requires a separate viewer
overlay.

## Shutdown

Stop frame dispatch before destroying processors. Flush the persistence
implementation and let the host event sync service finish its existing
graceful shutdown sequence.
