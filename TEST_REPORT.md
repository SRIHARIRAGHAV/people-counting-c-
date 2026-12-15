# Test Report

## Executed verification

| Check | Status | Result |
|---|---|---|
| Complete Python reference suite | PASS | 114 tests and 14 subtests passed |
| Python parity vector script | PASS | `python parity vectors: PASS` |
| Python video workflow | PASS | 760/760 frames processed; 7.74 FPS; no crossings for saved line |
| Python video-adjacent tests | PASS | 27 tests and 14 subtests passed |
| C++ test executable | NOT TESTED | No CMake or C++ compiler is available |
| C++ build | BLOCKED | No `cmake`, `cl`, `g++`, `clang++`, `ninja`, or `msbuild` on `PATH` |
| End-to-end video inference | NOT TESTED | No C++ build and no host inference adapter |
| SafeLensAI host integration | NOT VERIFIED | Private host source and headers are unavailable |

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

These tests are not reported as passed because they have not been compiled or
executed.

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
| Missing C++ implementations completed | PARTIAL: source complete; compilation not available |
| Python behavioural requirements mapped | PASS |
| Line counting verified | PARTIAL: Python PASS; C++ NOT TESTED |
| Direction detection verified | PARTIAL: Python PASS; C++ NOT TESTED |
| Duplicate prevention verified | PARTIAL: Python PASS; C++ NOT TESTED |
| Polygon occupancy verified | PARTIAL: Python PASS; C++ NOT TESTED |
| Active-person tracking verified | PARTIAL: Python PASS; C++ NOT TESTED |
| Multi-camera isolation verified | PARTIAL: Python PASS; C++ NOT TESTED |
| Persistence verified | PARTIAL: Python PASS; C++ NOT TESTED |
| Configuration validation verified | PARTIAL: Python reference; C++ NOT TESTED |
| CMake configuration completed | PASS |
| C++ compilation attempted | BLOCKED: no compiler/CMake or installed WSL |
| C++ tests executed | BLOCKED |
| Python/C++ parity tests executed | PARTIAL: Python half PASS; C++ half NOT TESTED |
| Video tests executed | PARTIAL: Python PASS; C++ NOT TESTED |
| Documentation completed | PASS |
| SafeLensAI integration gaps documented | PASS |
| Final Git status inspected | BLOCKED: neither project is a Git repository |
