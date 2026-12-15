#!/usr/bin/env bash
set -uo pipefail

CPP_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PYTHON_ROOT="$(cd "$CPP_ROOT/../people-counting" && pwd)"
BUILD_DIR="$CPP_ROOT/build"
REPORTS_DIR="$CPP_ROOT/reports/parity_runs"
RUN_ID="$(date -u +%Y%m%dT%H%M%SZ)"
PYTHON_EXECUTABLE=""
VIDEO=""
WEIGHTS=""
PYTHON_CONFIG=""
CPP_CONFIG=""
DEVICE="cpu"
MAX_FRAMES=0
FRAME_SAMPLING=1

usage() {
    cat <<'EOF'
Usage:
  run_parity_validation.sh --video <path> --weights <path> \
    --python-config <path> --cpp-config <path> [options]

Options:
  --device cpu|cuda
  --max-frames <count>
  --frame-sampling <interval>
  --python-project <path>
  --python-executable <path>
  --build-dir <path>
  --reports-dir <path>
  --run-id <id>
EOF
}

while (($#)); do
    case "$1" in
        --video) VIDEO="$2"; shift 2 ;;
        --weights) WEIGHTS="$2"; shift 2 ;;
        --python-config) PYTHON_CONFIG="$2"; shift 2 ;;
        --cpp-config) CPP_CONFIG="$2"; shift 2 ;;
        --device) DEVICE="$2"; shift 2 ;;
        --max-frames) MAX_FRAMES="$2"; shift 2 ;;
        --frame-sampling) FRAME_SAMPLING="$2"; shift 2 ;;
        --python-project) PYTHON_ROOT="$2"; shift 2 ;;
        --python-executable) PYTHON_EXECUTABLE="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --reports-dir) REPORTS_DIR="$2"; shift 2 ;;
        --run-id) RUN_ID="$2"; shift 2 ;;
        --help) usage; exit 0 ;;
        *) echo "ERROR: Unknown argument: $1" >&2; usage; exit 2 ;;
    esac
done

if [[ -z "$VIDEO" || -z "$WEIGHTS" || -z "$PYTHON_CONFIG" || -z "$CPP_CONFIG" ]]; then
    echo "ERROR: --video, --weights, --python-config, and --cpp-config are required." >&2
    usage
    exit 2
fi
if [[ "$DEVICE" != "cpu" && "$DEVICE" != "cuda" ]]; then
    echo "ERROR: --device must be cpu or cuda." >&2
    exit 2
fi

CPP_ROOT="$(cd "$CPP_ROOT" && pwd)"
PYTHON_ROOT="$(cd "$PYTHON_ROOT" && pwd)"
BUILD_DIR="$(cd "$(dirname "$BUILD_DIR")" && pwd)/$(basename "$BUILD_DIR")"
REPORTS_DIR="$(cd "$(dirname "$REPORTS_DIR")" 2>/dev/null && pwd)/$(basename "$REPORTS_DIR")" || {
    mkdir -p "$(dirname "$REPORTS_DIR")"
    REPORTS_DIR="$(cd "$(dirname "$REPORTS_DIR")" && pwd)/$(basename "$REPORTS_DIR")"
}
RUN_DIR="$REPORTS_DIR/$RUN_ID"
if [[ -e "$RUN_DIR" ]]; then
    echo "ERROR: Run directory already exists: $RUN_DIR" >&2
    exit 2
fi
mkdir -p "$RUN_DIR"
LOG="$RUN_DIR/execution.log"
exec > >(tee "$LOG") 2>&1

fail() {
    echo "ERROR: $1" >&2
    exit 1
}

stage() {
    echo "==> $1"
}

stage "Validating paths"
[[ -f "$VIDEO" ]] || fail "Video does not exist: $VIDEO"
[[ -f "$WEIGHTS" ]] || fail "Model weights do not exist: $WEIGHTS"
[[ -f "$PYTHON_CONFIG" ]] || fail "Python config does not exist: $PYTHON_CONFIG"
[[ -f "$CPP_CONFIG" ]] || fail "C++ config does not exist: $CPP_CONFIG"

if [[ -z "$PYTHON_EXECUTABLE" ]]; then
    if [[ -x "$CPP_ROOT/venv/bin/python" ]]; then
        PYTHON_EXECUTABLE="$CPP_ROOT/venv/bin/python"
    elif [[ -x "$PYTHON_ROOT/venv/bin/python" ]]; then
        PYTHON_EXECUTABLE="$PYTHON_ROOT/venv/bin/python"
    else
        PYTHON_EXECUTABLE="$(command -v python3 || true)"
    fi
fi
[[ -x "$PYTHON_EXECUTABLE" ]] || fail "Python executable is unavailable: $PYTHON_EXECUTABLE"
"$PYTHON_EXECUTABLE" -c 'import cv2, yaml, torch, ultralytics' ||
    fail "Python environment lacks cv2, yaml, torch, or ultralytics."

stage "Configuring and building C++"
cmake -S "$CPP_ROOT" -B "$BUILD_DIR" \
    -DPEOPLE_COUNTING_BUILD_TESTS=ON \
    -DPEOPLE_COUNTING_WITH_SQLITE=ON \
    -DCMAKE_BUILD_TYPE=Release ||
    fail "CMake configuration failed."
cmake --build "$BUILD_DIR" --parallel 4 ||
    fail "C++ build failed."

stage "Running C++ tests"
ctest --test-dir "$BUILD_DIR" --output-on-failure ||
    fail "CTest failed."
"$BUILD_DIR/people_counting_tests" ||
    fail "Full C++ test executable failed."

stage "Running Python tests"
(
    cd "$PYTHON_ROOT" &&
    PYTHONPATH=. "$PYTHON_EXECUTABLE" -m unittest discover -s tests -p 'test_*.py'
) || fail "Python test suite failed."

stage "Running existing parity fixture"
(
    cd "$CPP_ROOT" &&
    PEOPLE_COUNTING_REFERENCE="$PYTHON_ROOT" \
        "$PYTHON_EXECUTABLE" tests/verify_parity.py
) || fail "Existing parity fixture failed."

stage "Running synthetic parity tests"
(
    cd "$CPP_ROOT" &&
    PEOPLE_COUNTING_REPLAY="$BUILD_DIR/people_counting_replay" \
        "$PYTHON_EXECUTABLE" tests/test_recorded_video_parity.py
) || fail "Synthetic parity tests failed."

TEST_RESULTS="$RUN_DIR/test_results.json"
"$PYTHON_EXECUTABLE" - "$TEST_RESULTS" <<'PY'
import json
import sys
from pathlib import Path
Path(sys.argv[1]).write_text(json.dumps({
    "python_tests": "PASS",
    "cpp_tests": "PASS",
    "synthetic_tests": "PASS",
}), encoding="utf-8")
PY

stage "Exporting Python tracking fixture"
FIXTURE="$RUN_DIR/tracking_fixture.jsonl"
MANIFEST="$RUN_DIR/manifest.json"
"$PYTHON_EXECUTABLE" "$PYTHON_ROOT/tools/export_tracking_fixture.py" \
    --video "$VIDEO" \
    --weights "$WEIGHTS" \
    --python-config "$PYTHON_CONFIG" \
    --output "$FIXTURE" \
    --device "$DEVICE" \
    --max-frames "$MAX_FRAMES" \
    --frame-sampling "$FRAME_SAMPLING" ||
    fail "Tracking fixture export failed."
cp "$FIXTURE.manifest.json" "$MANIFEST" ||
    fail "Could not copy fixture manifest."

stage "Replaying Python counting"
PYTHON_RESULTS="$RUN_DIR/python_results.json"
"$PYTHON_EXECUTABLE" "$PYTHON_ROOT/tools/replay_tracking_fixture.py" \
    --fixture "$FIXTURE" \
    --manifest "$MANIFEST" \
    --python-config "$PYTHON_CONFIG" \
    --output "$PYTHON_RESULTS" ||
    fail "Python counting replay failed."

stage "Replaying C++ counting"
CPP_RESULTS="$RUN_DIR/cpp_results.json"
"$BUILD_DIR/people_counting_replay" \
    --fixture "$FIXTURE" \
    --manifest "$MANIFEST" \
    --cpp-config "$CPP_CONFIG" \
    --output "$CPP_RESULTS" ||
    fail "C++ counting replay failed."

stage "Comparing results"
CXX_VERSION="$(${CXX:-c++} --version 2>/dev/null | head -n 1)"
"$PYTHON_EXECUTABLE" "$CPP_ROOT/tools/compare_parity.py" \
    --python-results "$PYTHON_RESULTS" \
    --cpp-results "$CPP_RESULTS" \
    --manifest "$MANIFEST" \
    --report-json "$RUN_DIR/parity_report.json" \
    --report-md "$RUN_DIR/parity_report.md" \
    --cxx-version "${CXX_VERSION:-unknown}" \
    --build-config "Release" \
    --test-results "$TEST_RESULTS" ||
    fail "Parity comparison failed."

echo "Parity validation completed: $RUN_DIR"
