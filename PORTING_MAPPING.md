# Python-to-C++ Porting Mapping

**Python Reference Folder:** `C:\SA\people_count\People_Counting`  
**C++ Target Folder:** `C:\SA\people_count\People-Counting-C++`  
**Host Architecture Reference:** `SafeLensAI_Design_Document_updated.docx` (SafeLensAI C++17 Edge Engine)

## SafeLensAI Host Availability & Integration Mode

- **SafeLensAI C++ source repository:** Not present in workspace (`C:\SA\people_count`) or on disk.
- **Verified SafeLensAI PostProcessor pattern (from Design Document):**
  - PostProcessors (`IntrusionPostProcessor`, `AbsencePostProcessor`, `FallPostProcessor`, `MaskPostProcessor`) receive **Case B: per-frame detections (bounding boxes + confidence + class, without tracking IDs) and raw frames**, and own per-camera `ByteTrack` state under per-camera `std::mutex`.
  - If an upstream component supplies stable `track_id >= 0` (**Case A**), `ByteTrackManager` passes those IDs through directly without re-tracking.
  - Because host headers (`PostProcessor`, `EventRecord`, `EventSyncManager`, `ConfigManager`) are absent from this workspace, a separated `SafeLensPeopleCountingPostProcessor` adapter (`include/people_counting/safelens_adapter.hpp`) is provided with clear binding points and documented missing host dependencies.

---

## Component Mapping Table

| Python component | Existing functionality | C++ implementation | Integration status |
|---|---|---|---|
| `detection/person_detector.py` (`Detection`, `PersonDetector`) | YOLO11n PyTorch person detection (COCO class 0), confidence/IoU thresholds, optional tiled inference, optional relative geometric filter (`max_aspect_ratio`, `min_height_ratio`, `min_width_ratio`, `min_area_ratio`). | `counting_types.hpp` (`Detection`, `GeometricFilterConfig`) + `bytetrack_manager.cpp` (geometric filter reuse). **YOLO11 inference is NOT duplicated in C++**; SafeLensAI `InferenceWorker` (TensorRT/ONNX Runtime) supplies person detections. | Reuses SafeLensAI `InferenceWorker` (adapter input `std::vector<Detection>`). |
| `tracking/bytetrack_manager.py` (`Track`, `ByteTrackManager`) | Wraps Ultralytics ByteTrack or accepts externally supplied tracks via `update_tracks()`; enforces `conf_thresh`, `min_track_hits`, `track_buffer`, `track_high_thresh`, `track_low_thresh`, `match_thresh`, `new_track_thresh`, and geometric filtering. | `bytetrack_manager.hpp` / `src/bytetrack_manager.cpp` (`ByteTrackManager`). Dual-mode: passes through host-supplied `track_id >= 0` (**Case A**) or runs per-camera C++ ByteTrack association (**Case B**). | Integrated per-camera in `PeopleCountingProcessor`; ready for host ByteTrack swap if desired. |
| `counting/direction_detector.py` (`DirectionDetector`) | Side-of-line via 2D cross product `(bx-ax)*(py-ay) - (by-ay)*(px-ax)`, orthogonal distance `<= dead_zone` returns `0` (cancels pending candidate), confirms crossing across `confirmation_frames`, outputs `"a_to_b"` or `"b_to_a"`. | `direction_detector.hpp` / `src/direction_detector.cpp` (`DirectionDetector`). Preserves exact cross-product sign, dead-zone cancellation, and consecutive frame confirmation. | Ported & integrated into `LineCounter`. |
| `counting/duplicate_prevention.py` (`DuplicatePrevention`) | Cooldown check (`cooldown_seconds`) keyed by `(track_id, event_type)` against `__latest_event__`; `mark_seen`, `mark_missing`, `prune_missing`, `release_track`, `allow_crossing`. | `duplicate_prevention.hpp` / `src/duplicate_prevention.cpp` (`DuplicatePrevention`). Extended to support scoped keys (`line` vs `region_id`) and deterministic frame timestamps or monotonic clock. | Ported & integrated into `LineCounter`, `ZoneEngine`, and `PeopleCountingProcessor`. |
| `counting/occupancy_manager.py` (`OccupancyManager`) | Maintains `initial_occupancy`, `total_entries`, `total_exits`, `current_occupancy = initial + entries - exits` (clamped `>= 0` unless `allow_negative`), `dedup_key` / `event_id` deduplication, thread-safe lock, SQLite persistence. | `occupancy_manager.hpp` / `src/occupancy_manager.cpp` (`OccupancyManager`). Thread-safe camera-level, region-level, and aggregated occupancy; SQLite persistence is compiled only when CMake finds SQLite3 and `PEOPLE_COUNTING_WITH_SQLITE` is enabled. | In-memory behavior is ported; persistence implementation added in this continuation but requires SQLite3 and remains uncompiled here. |
| `counting/line_counter.py` (`LineCounter`) | `scale_line_for_frame()`, bottom-center reference point `((x1+x2)/2, y2)`, direction mapping (`entry_direction`, `exit_direction`), duplicate prevention, `lost_track_frames` pruning, `session_only` mode, `release_track()`, `reset()`. | `line_counter.hpp` / `src/line_counter.cpp` (`LineCounter`). Preserves exact reference point, scaling, `lost_track_frames`, and session/cumulative semantics. The C++ processor additionally supports a validated `lines` array with unique IDs. | Ported & integrated into `PeopleCountingProcessor`. |
| `counting/unique_person_counter.py` (`UniquePersonCounter`) | Counts unique track ID lifecycles per camera session with `track_buffer` release after sustained disappearance. | `occupancy_manager.hpp` (`UniquePersonCounter`) / `src/people_counting_processor.cpp`. | Ported & integrated into `PeopleCountingProcessor`. |
| `occupancy/zone_engine.py` (0 bytes — unimplemented placeholder) | Empty file in Python; intended for polygon/region-based occupancy. | `zone_engine.hpp` / `src/zone_engine.cpp` (`ZoneEngine`). Full polygon region occupancy: point-in-polygon + bbox/polygon overlap ratio, active occupant set, entry/exit confirmation, temporary-loss grace (`lost_grace_frames`), stale track cleanup, duplicate suppression. | Newly implemented in C++ & integrated into `PeopleCountingProcessor`. |
| `utils/config_loader.py` & Python `configs/*.yaml` / camera JSON | Loads YAML/JSON config, line coordinates, directions, thresholds, camera IDs. | `config_parser.hpp` / `src/config_parser.cpp` (JSON only). | JSON parsing is ported; C++ YAML parsing and the previously claimed C++ `configs/` examples are not present. |
| `integration/counting_api.py` (`CountingAPI`) | Read-only snapshot (`total_entries`, `total_exits`, `current_occupancy`, `active_tracks`, FPS) and event feed. | `counting_types.hpp` (`CountingResult`, `OccupancySnapshot`, `CountingEvent`) + `safelens_adapter.hpp` / `src/safelens_adapter.cpp` (`SafeLensPeopleCountingPostProcessor`). | Ported as structured C++ results & SafeLensAI callback adapter (host source pending). |
| `main.py`, `video/video_capture.py`, `video/video_display.py`, `performance/fps_monitor.py`, `utils/terminal_output.py`, `utils/logger.py` | Standalone CLI app, RTSP/USB/file capture, OpenCV window/MP4 writer, terminal dashboard. | **Intentionally NOT ported.** SafeLensAI (`PipelineManager`, `FrameScheduler`, `ModelRouter`, `BatchBuilder`, `InferenceWorker`, Viewer Console) already owns acquisition, scheduling, inference, and lifecycle. | Excluded by SafeLensAI architecture constraints. |
| `tests/test_counting.py`, `tests/test_direction.py`, `tests/test_persistence.py`, `tests/test_tracking.py`, `tests/test_unique_person_counter.py`, `tests/test_zone_engine.py` | Python tests cover line crossing, dead zone, turn-around, cooldown, occlusion, track reuse, occupancy clamping, multi-camera isolation. | `tests/test_people_counting.cpp` covers line/polygon/occupancy/tracking/multi-camera/persistence/configuration/concurrency and deterministic timing. `tests/verify_parity.py` consumes shared `parity_config.json` and `parity_vectors.json`. | C++ compilation and CTest pass; Python/C++ recorded replay passes for 300 frames with zero mismatches. |

## Continuation audit

- Existing `.hpp`/`.cpp` implementations were inspected before edits.
- `CMakeLists.txt`, `tests/test_people_counting.cpp`, `tests/verify_parity.py`, and `BUILD_AND_INTEGRATION.md` did not exist at the start of this continuation and were added.
- `OccupancyManager` previously retained `persistence_path_` but never opened a database; optional SQLite schema, load, event/state writes, and reset cleanup were added.
- No SafeLensAI host source or actual postprocessor headers are present, so native host integration is not verified or claimed complete.
- Strict JSON type/range validation, mixed tracking-owner rejection, asynchronous
  SQLite writes, session-only restore semantics, and expanded C++ tests were
  added in this continuation.
- CMake, g++ 11.4, CTest, Python 103-test suite, and bounded recorded-video replay are executable in this workspace.
- Full CPU batch replay executed 8,821 frames across 11 configured videos.
- The full replay exports Ultralytics tracking once and compares external IDs;
  it does not demonstrate exact C++ Ultralytics or standalone C++ inference parity.
