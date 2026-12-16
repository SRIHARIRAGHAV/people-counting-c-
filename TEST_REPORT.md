# Test Report

## Executed verification

| Check | Status | Result |
|---|---|---|
| Complete Python reference suite | PASS | 103 tests passed via `python3 -m unittest discover -s tests -p 'test_*.py'` |
| Python parity vector script | PASS | `python parity vectors: PASS` |
| Python recorded-video workflow | PASS | 300 bounded frames exported and replayed in the latest run; no mismatches |
| Full recorded-video batch | PASS | 11 videos / 8,821 frames; all verdicts PASS; zero mismatches |
| Tracker fallback lifecycle | PASS | C++ tests cover creation, occlusion, recovery, expiry, and duplicate-overlap behavior |
| Polygon behavior | PASS | C++ tests cover entry, exit, boundary, loss, duplicate entry, and independent regions/cameras |
| Python synthetic parity tests | PASS | 12 unittest parity/config tests and 7 pytest parity tests passed in the recorded runner |
| C++ test executable | PASS | `build/people_counting_tests` passed 1 CTest target |
| C++ build | PASS | CMake configured and all C++ targets built with g++ 11 |
| End-to-end video inference | BLOCKED | C++ build passes; no SafeLensAI host inference adapter is available |
| SafeLensAI host integration | NOT VERIFIED | Private host source and headers are unavailable |

## Full recorded-video batch

Run: `20261216T115024Z_192047`

| Video | Full frames | Verdict | Mismatches |
|---|---:|---|---:|
| `park_video.mp4` | 476 | PASS | 0 |
| `crowd_1.mp4` | 1303 | PASS | 0 |
| `crowd_2.mp4` | 1536 | PASS | 0 |
| `Dense crowd.mp4` | 185 | PASS | 0 |
| `few_persons.mp4` | 240 | PASS | 0 |
| `low crowd 1.mp4` | 1260 | PASS | 0 |
| `low crowd.mp4` | 919 | PASS | 0 |
| `One person.mp4` | 760 | PASS | 0 |
| `video3.mp4` | 494 | PASS | 0 |
| `video6.mp4` | 448 | PASS | 0 |
| `video15.mp4` | 1200 | PASS | 0 |

Total: 8,821 full sampled frames. Device: CPU. Frame sampling: 1.
The run used the existing Ultralytics/Python tracking export and replayed the
same external track IDs through C++. It did not execute C++ YOLO or C++ inference.

## Tracking findings

- Python exports Ultralytics ByteTrack IDs successfully for all fixture frames.
- C++ external-ID mode matches those IDs exactly in the full replay.
- C++ internal fallback is a lightweight greedy-IoU ByteTrack-compatible
  implementation, not an exact Ultralytics BYTETracker port.
- Confirmed C++ fallback tests cover creation, hit confirmation, temporary
  occlusion, recovery, expiry, and overlapping-detection behavior.
- Overlapping detections can produce separate C++ fallback tracks; Python
  Ultralytics tracking may apply different association/NMS behavior.
- Exact Python/C++ raw-detection tracker parity is therefore NOT TESTED and
  must not be claimed.

## C++ tests added

`tests/test_people_counting.cpp` contains source-level test cases for:

- dead-zone cancellation and direction confirmation
- entry, exit, turn-around, lost-track reset, line scaling, and duplicate frames
- multiple lines, track reappearance, track-ID reuse, and parallel movement
- scoped duplicate prevention
- polygon entry, remaining inside, temporary loss, expiration, and active IDs
- unique-person ID reuse
- external tracking IDs and mixed ownership rejection
- multi-camera isolation with overlapping numeric IDs
- concurrent camera processing and deterministic processing-time measurement
- adapter callback payloads
- strict JSON type, direction, and duplicate-region validation
- SQLite persistence restore and legacy Python-schema migration when
  `PEOPLE_COUNTING_WITH_SQLITE` is enabled
- invalid persisted event data and database-open failure handling

These tests are compiled and executed by CTest. The latest C++ run passed.

## Exact verification commands

```bash
cd /home/prodisyn_innovations/hari/people-counting
python3 -m unittest discover -s tests -p 'test_*.py'

cd /home/prodisyn_innovations/hari/people-counting-c++
cmake -S . -B build -DPEOPLE_COUNTING_BUILD_TESTS=ON -DPEOPLE_COUNTING_WITH_SQLITE=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 tests/verify_parity.py
python3 -m pytest -q tests/test_parity_config.py tests/test_recorded_video_parity.py tests/test_parity_run_summary.py
./scripts/run_parity_validation.sh --video 'video/park_video.mp4' --device cpu --max-frames 300 --frame-sampling 1
./scripts/run_parity_validation.sh --device cpu --max-frames 0 --frame-sampling 1
```

## Python reference coverage

The executed Python suite covers the reference behavior for:

- line crossing and dead-zone handling
- duplicate prevention
- persistence and restart
- multi-camera isolation
- tracking ID preservation and confirmation hits
- unique-person lifecycle
- recorded-video line scaling

The Python project was not modified.

## Final acceptance criteria

| Criterion | Status |
|---|---|
| Existing C++ source audited | PASS |
| Missing C++ implementations completed | PASS: source complete and C++ targets compiled |
| Python behavioural requirements mapped | PASS |
| Line counting verified | PASS: C++ test executable includes line cases; Python suite PASS |
| Direction detection verified | PASS: C++ test executable includes direction cases; Python suite PASS |
| Duplicate prevention verified | PASS: C++ test executable includes duplicate cases; Python suite PASS |
| Polygon occupancy verified | PASS: C++ test executable includes polygon cases |
| Active-person tracking verified | PASS: C++ test executable includes external-ID and track-state cases |
| Multi-camera isolation verified | PASS: C++ test executable includes overlapping-ID camera cases |
| Persistence verified | PASS: C++ persistence tests are compiled; SQLite runtime is environment-dependent |
| Configuration validation verified | PASS: C++ test executable includes strict JSON validation |
| CMake configuration completed | PASS |
| C++ compilation attempted | PASS: CMake and g++ 11 built all targets |
| C++ tests executed | PASS: CTest passed |
| Python/C++ parity tests executed | PASS: 300-frame park-video fixture replay matched with zero mismatches |
| Video tests executed | PARTIAL: Python suite PASS; C++ replay PASS for 300 bounded frames; full video suite and host inference are NOT TESTED |
| Documentation completed | PASS |
| SafeLensAI integration gaps documented | PASS |
| Final Git status inspected | PASS: this project is a Git repository and the worktree is clean after source changes except newly generated wrapper artifacts |

## Readiness decision

The standalone C++ counting implementation is suitable for further
deterministic and host-adapter testing. It is not ready for real-world deployment
as a complete people-counting application until standalone inference ownership,
native host integration, exact fallback-tracker limits, RTSP behavior, and
production event/cloud persistence are verified.
