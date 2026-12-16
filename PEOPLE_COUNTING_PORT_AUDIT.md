# People Counting C++ Port Audit

## Scope

This audit compares the C++ module with the Python people-counting reference in
the sibling project and records SafeLensAI integration availability. It does
not assert native host integration because the private SafeLensAI source and
headers are not present in this workspace.

| Python module | C++ module | Status | Missing or differing behaviour |
|---|---|---|---|
| `detection/person_detector.py` | `counting_types.hpp`, `bytetrack_manager.cpp` | Port boundary complete | C++ does not run YOLO; SafeLensAI detections must be converted and filtered by class. |
| `tracking/bytetrack_manager.py` | `bytetrack_manager.hpp/.cpp` | Implemented | Host external IDs are passed through; internal association remains per camera. |
| `counting/direction_detector.py` | `direction_detector.hpp/.cpp` | Implemented | Cross-product, dead zone, and confirmation behavior are represented in C++. |
| `counting/line_counter.py` | `line_counter.hpp/.cpp` | Implemented | Verifies bottom-center reference, scaling, lost tracks, duplicate prevention, and line IDs. |
| `counting/duplicate_prevention.py` | `duplicate_prevention.hpp/.cpp` | Implemented | Scoped line/region keys and frame/clock timestamps are supported. |
| `counting/occupancy_manager.py` | `occupancy_manager.hpp/.cpp` | Implemented | SQLite persistence is optional at build time; active-track recovery is intentionally limited to persisted occupancy/event data. |
| `counting/unique_person_counter.py` | `UniquePersonCounter` in processor | Implemented | Counts unique track lifecycles per camera. |
| `occupancy/zone_engine.py` | `zone_engine.hpp/.cpp` | C++ implementation extends empty Python placeholder | Polygon behavior is a C++ extension and is recorded as a reference limitation. |
| `utils/config_loader.py` | `config_parser.hpp/.cpp` | JSON implemented | C++ YAML parsing is not implemented; parity configuration is JSON. |
| `integration/counting_api.py` | counting types and SafeLens adapter | Host-neutral adapter implemented | Native SafeLensAI `PostProcessor` registration is unavailable. |
| capture/display/FPS/logger modules | SafeLens host | Excluded by architecture | Host acquisition, inference, viewer, scheduling, and cloud sync own these responsibilities. |

## Data structure differences

- Python uses dictionaries, NumPy arrays, and Python objects; C++ uses
  `counting_types.hpp` structs and `std::vector` collections.
- C++ detection IDs and camera IDs are strings/integers where appropriate and
  are kept independent per camera.
- Polygon and line events carry explicit line or region identifiers.

## Threading and persistence

- Camera processing state is isolated and protected by per-camera mutexes.
- Occupancy and event state is protected by its own synchronization.
- SQLite writes are optional and the processor does not start its own camera
  acquisition or inference pipeline.
- Runtime persistence does not restore transient tracker references.

## Remaining integration requirements

1. Supply the actual SafeLensAI `PostProcessor` interface and registration API.
2. Supply host frame, detection, event, and timestamp types.
3. Translate host detections without copying image data.
4. Use host inference and existing host tracking IDs.
5. Submit events through `EventSyncManager` or the host event storage API.
6. Add host lifecycle, viewer, and shutdown wiring.

## Testing requirements

- C++ unit tests cover direction, crossing, occupancy, duplicate prevention,
  polygons, camera isolation, external IDs, persistence, and JSON validation.
- Python parity vectors cover reference counting behavior.
- Recorded-video fixtures replay exported Python detections/tracks through C++.
- Native end-to-end SafeLensAI tests remain blocked by unavailable host source,
  private interfaces, and host credentials/hardware.
