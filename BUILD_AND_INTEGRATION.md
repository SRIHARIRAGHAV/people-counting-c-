# Build and SafeLensAI Integration

## Current verification status

The C++ sources and test target are present, but this machine currently has no
discoverable `cmake`, MSVC `cl`, `g++`, `clang++`, `ninja`, or `msbuild` on
`PATH`. Therefore compilation and C++ test execution are **NOT TESTED** in this
workspace.

SafeLensAI source and host headers are also unavailable. The adapter is a
standalone, host-neutral wrapper around the verified data flow (per-frame
detections in, structured events/snapshots out). It does **not** claim to
inherit from or implement a real `PostProcessor`, because the actual
`PostProcessor`, `EventRecord`, `EventSyncManager`, and configuration headers
were not provided. Actual SafeLensAI binding remains blocked pending those
headers or the host repository.

## Build on a toolchain host

From this directory:

```powershell
cmake -S . -B build -DPEOPLE_COUNTING_BUILD_TESTS=ON -DPEOPLE_COUNTING_WITH_SQLITE=ON
cmake --build build --config Release
ctest --test-dir build --build-config Release --output-on-failure
python tests/verify_parity.py
```

If SQLite3 is unavailable, CMake warns and builds without persistence:

```powershell
cmake -S . -B build -DPEOPLE_COUNTING_WITH_SQLITE=OFF
```

The optional OpenCV overload is disabled by default. Enable it only when the
SafeLensAI/OpenCV development package is available:

```powershell
cmake -S . -B build -DPEOPLE_COUNTING_WITH_OPENCV=ON
```

## Verification commands actually executed

The following Python reference suite was executed and passed:

```powershell
& C:\SA\people_count\People_Counting\.venv\Scripts\python.exe -m pytest -q `
  tests/test_direction.py tests/test_counting.py tests/test_persistence.py `
  tests/test_tracking.py tests/test_unique_person_counter.py
```

Result: 51 passed.

The complete Python suite was also executed:

```powershell
& C:\SA\people_count\People_Counting\.venv\Scripts\python.exe -m pytest -q
```

Result: 114 passed, 14 subtests passed.

The shared Python parity fixture was executed:

```powershell
& C:\SA\people_count\People_Counting\.venv\Scripts\python.exe `
  C:\SA\people_count\People-Counting-C++\tests\verify_parity.py
```

Result: `python parity vectors: PASS`.

The C++ commands above are the required commands but were not executed because
the toolchain is absent.

Ubuntu installation and build:

```bash
sudo apt update
sudo apt install -y cmake build-essential libsqlite3-dev
cmake -S . -B build -DPEOPLE_COUNTING_BUILD_TESTS=ON -DPEOPLE_COUNTING_WITH_SQLITE=ON
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

Windows installation using `winget`:

```powershell
winget install --id Kitware.CMake -e
winget install --id Microsoft.VisualStudio.2022.BuildTools -e --override `
  "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
```

Open a new terminal after installation so the compiler and CMake paths are
available.

## Inputs and behavior

`SafeLensPeopleCountingPostProcessor::process()` accepts already decoded
person detections (`class_id == 0`), confidence, bounding box, optional
`track_id`, frame dimensions, timestamp, and frame ID. It does not run YOLO.
Valid host IDs are passed through; detections without IDs use the built-in
ByteTrack-compatible tracker. State is isolated per camera.

SQLite persistence is optional and is enabled only when CMake finds SQLite3.
Set `PeopleCountingConfig::persistence_path` to a database path. An empty path
is in-memory operation. The persisted schema is compatible with the Python
occupancy tables for camera totals and events.

## Required host binding work

After obtaining SafeLensAI headers, add a thin host-specific translation unit
that derives from the host `PostProcessor`, converts its detection/frame types
to `people_counting::Detection`, invokes `process()`, and maps
`SafeLensEventPayload` to the host `EventRecord`/`EventSyncManager` API. The
current repository cannot verify that translation or its ABI.
