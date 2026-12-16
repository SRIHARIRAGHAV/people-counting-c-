# Contributing

## Requirements

- C++17
- CMake 3.16 or newer
- A C++ compiler
- Optional SQLite3 development package

## Before changing counting behavior

1. Inspect the Python reference module and its tests.
2. Add or update a deterministic parity fixture.
3. Make the smallest C++ change that addresses the demonstrated difference.
4. Run C++ tests and Python parity tests.
5. Document genuine parity gaps instead of inventing Python behavior.

## Verification

```bash
cmake -S . -B build -DPEOPLE_COUNTING_BUILD_TESTS=ON
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
python3 tests/verify_parity.py
python3 -m pytest -q tests/test_parity_config.py \
  tests/test_recorded_video_parity.py tests/test_parity_run_summary.py
```

Do not commit build output, databases, credentials, runtime logs, or large
model artifacts.
