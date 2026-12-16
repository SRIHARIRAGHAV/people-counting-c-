#!/usr/bin/env bash
set -uo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
CPP_ROOT="$(cd "$SCRIPT_DIR/.." && pwd -P)"
CALLER_DIR="$(pwd -P)"
CONFIG_FILE="$CPP_ROOT/configs/parity_config.yaml"
BUILD_DIR="$CPP_ROOT/build"
RUN_ID=""
PYTHON_EXECUTABLE_OVERRIDE=""
OVERRIDE_VIDEO=""
OVERRIDE_WEIGHTS=""
OVERRIDE_PYTHON_CONFIG=""
OVERRIDE_CPP_CONFIG=""
OVERRIDE_PYTHON_ROOT=""
OVERRIDE_DEVICE=""
OVERRIDE_MAX_FRAMES=""
OVERRIDE_FRAME_SAMPLING=""
OVERRIDE_REPORTS_DIR=""

usage() {
    cat <<'EOF'
Usage:
  ./scripts/run_parity_validation.sh [options]

Options override values from configs/parity_config.yaml:
  --config <path>
  --video <path>
  --weights <path>
  --python-config <path>
  --cpp-config <path>
  --python-project <path>
  --device cpu|cuda
  --max-frames <count>
  --frame-sampling <interval>
  --python-executable <path-or-command>
  --build-dir <path>
  --reports-dir <path>
  --run-id <id>
  --help

Without options, all settings are loaded from configs/parity_config.yaml.
EOF
}

while (($#)); do
    if [[ "$1" != "--help" && "$1" != "-h" && $# -lt 2 ]]; then
        echo "ERROR: Missing value for argument: $1" >&2
        usage
        exit 2
    fi
    case "$1" in
        --config) CONFIG_FILE="$2"; shift 2 ;;
        --video) OVERRIDE_VIDEO="$2"; shift 2 ;;
        --weights) OVERRIDE_WEIGHTS="$2"; shift 2 ;;
        --python-config) OVERRIDE_PYTHON_CONFIG="$2"; shift 2 ;;
        --cpp-config) OVERRIDE_CPP_CONFIG="$2"; shift 2 ;;
        --python-project) OVERRIDE_PYTHON_ROOT="$2"; shift 2 ;;
        --device) OVERRIDE_DEVICE="$2"; shift 2 ;;
        --max-frames) OVERRIDE_MAX_FRAMES="$2"; shift 2 ;;
        --frame-sampling) OVERRIDE_FRAME_SAMPLING="$2"; shift 2 ;;
        --python-executable) PYTHON_EXECUTABLE_OVERRIDE="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --reports-dir) OVERRIDE_REPORTS_DIR="$2"; shift 2 ;;
        --run-id) RUN_ID="$2"; shift 2 ;;
        --help|-h) usage; exit 0 ;;
        *) echo "ERROR: Unknown argument: $1" >&2; usage; exit 2 ;;
    esac
done

resolve_from() {
    local path="$1"
    local base="$2"
    if [[ "$path" != /* ]]; then
        path="$base/$path"
    fi
    printf '%s\n' "$path"
}

CONFIG_FILE="$(resolve_from "$CONFIG_FILE" "$CPP_ROOT")"
BUILD_DIR="$(resolve_from "$BUILD_DIR" "$CPP_ROOT")"
CONFIG_LOADER="$CPP_ROOT/tools/load_parity_config.py"
SUMMARY_TOOL="$CPP_ROOT/tools/write_parity_run_summary.py"
[[ -f "$CONFIG_FILE" ]] || {
    echo "ERROR: Parity YAML config does not exist: $CONFIG_FILE" >&2
    exit 2
}
[[ -f "$CONFIG_LOADER" ]] || {
    echo "ERROR: YAML config loader does not exist: $CONFIG_LOADER" >&2
    exit 2
}
[[ -f "$SUMMARY_TOOL" ]] || {
    echo "ERROR: Parity summary writer does not exist: $SUMMARY_TOOL" >&2
    exit 2
}

if [[ -n "$PYTHON_EXECUTABLE_OVERRIDE" ]]; then
    if [[ "$PYTHON_EXECUTABLE_OVERRIDE" == */* ]]; then
        BOOTSTRAP_PYTHON="$(resolve_from "$PYTHON_EXECUTABLE_OVERRIDE" "$CALLER_DIR")"
    else
        BOOTSTRAP_PYTHON="$(command -v "$PYTHON_EXECUTABLE_OVERRIDE" || true)"
    fi
    [[ -x "$BOOTSTRAP_PYTHON" ]] || {
        echo "ERROR: Python executable is unavailable: $PYTHON_EXECUTABLE_OVERRIDE" >&2
        exit 2
    }
else
    PYTHON_CANDIDATES=(
        "$CPP_ROOT/venv/bin/python"
        "$CPP_ROOT/../people-counting/venv/bin/python"
        "$CPP_ROOT/../people-counting/.venv/bin/python"
        "$(command -v python3 || true)"
    )
    BOOTSTRAP_PYTHON=""
    for candidate in "${PYTHON_CANDIDATES[@]}"; do
        if [[ -x "$candidate" ]] &&
            "$candidate" -c 'import yaml' >/dev/null 2>&1; then
            BOOTSTRAP_PYTHON="$candidate"
            break
        fi
    done
    [[ -n "$BOOTSTRAP_PYTHON" ]] || {
        echo "ERROR: PyYAML is required to load $CONFIG_FILE. Install it with" >&2
        echo "       python3 -m pip install PyYAML, or use an environment with PyYAML." >&2
        exit 2
    }
fi

LOADER_ARGS=(
    --config "$CONFIG_FILE"
    --cpp-root "$CPP_ROOT"
    --caller-dir "$CALLER_DIR"
)
[[ -n "$OVERRIDE_VIDEO" ]] && LOADER_ARGS+=(--video "$OVERRIDE_VIDEO")
[[ -n "$OVERRIDE_WEIGHTS" ]] && LOADER_ARGS+=(--weights "$OVERRIDE_WEIGHTS")
[[ -n "$OVERRIDE_PYTHON_CONFIG" ]] &&
    LOADER_ARGS+=(--python-config "$OVERRIDE_PYTHON_CONFIG")
[[ -n "$OVERRIDE_CPP_CONFIG" ]] && LOADER_ARGS+=(--cpp-config "$OVERRIDE_CPP_CONFIG")
[[ -n "$OVERRIDE_PYTHON_ROOT" ]] &&
    LOADER_ARGS+=(--python-root "$OVERRIDE_PYTHON_ROOT")
[[ -n "$OVERRIDE_DEVICE" ]] && LOADER_ARGS+=(--device "$OVERRIDE_DEVICE")
[[ -n "$OVERRIDE_MAX_FRAMES" ]] &&
    LOADER_ARGS+=(--max-frames "$OVERRIDE_MAX_FRAMES")
[[ -n "$OVERRIDE_FRAME_SAMPLING" ]] &&
    LOADER_ARGS+=(--frame-sampling "$OVERRIDE_FRAME_SAMPLING")
[[ -n "$OVERRIDE_REPORTS_DIR" ]] &&
    LOADER_ARGS+=(--reports-directory "$OVERRIDE_REPORTS_DIR")

if ! CONFIG_JSON="$("$BOOTSTRAP_PYTHON" "$CONFIG_LOADER" "${LOADER_ARGS[@]}")"; then
    exit 2
fi
mapfile -d '' -t CONFIG_VALUES < <(
    printf '%s' "$CONFIG_JSON" | "$BOOTSTRAP_PYTHON" -c '
import json
import sys

config = json.load(sys.stdin)
videos = config["input"]["video"]
if isinstance(videos, str):
    videos = [videos]
values = [
    str(len(videos)),
    *videos,
    config["project"]["python_root"],
    config["project"]["cpp_root"],
    config["input"]["weights"],
    config["configuration"]["python_config"],
    config["configuration"]["cpp_config"],
    config["execution"]["device"],
    str(config["execution"]["max_frames"]),
    str(config["execution"]["frame_sampling"]),
    config["output"]["reports_directory"],
    str(config["output"]["preserve_previous_runs"]).lower(),
    str(config["validation"]["run_python_tests"]).lower(),
    str(config["validation"]["run_cpp_tests"]).lower(),
    str(config["validation"]["run_synthetic_parity_tests"]).lower(),
    str(config["validation"]["compare_results"]).lower(),
]
for value in values:
    sys.stdout.buffer.write(str(value).encode("utf-8") + b"\0")
'
)
if [[ "${#CONFIG_VALUES[@]}" -lt 16 ||
      ! "${CONFIG_VALUES[0]}" =~ ^[1-9][0-9]*$ ]]; then
    echo "ERROR: Could not read the validated parity configuration." >&2
    exit 2
fi

VIDEO_COUNT="${CONFIG_VALUES[0]}"
EXPECTED_CONFIG_VALUES=$((1 + VIDEO_COUNT + 14))
if [[ "${#CONFIG_VALUES[@]}" -ne "$EXPECTED_CONFIG_VALUES" ]]; then
    echo "ERROR: Configured video list could not be decoded." >&2
    exit 2
fi
VIDEO_PATHS=("${CONFIG_VALUES[@]:1:VIDEO_COUNT}")
CONFIG_INDEX=$((VIDEO_COUNT + 1))
PYTHON_ROOT="${CONFIG_VALUES[CONFIG_INDEX]}"
CONFIG_CPP_ROOT="${CONFIG_VALUES[CONFIG_INDEX + 1]}"
WEIGHTS="${CONFIG_VALUES[CONFIG_INDEX + 2]}"
PYTHON_CONFIG="${CONFIG_VALUES[CONFIG_INDEX + 3]}"
CPP_CONFIG="${CONFIG_VALUES[CONFIG_INDEX + 4]}"
DEVICE="${CONFIG_VALUES[CONFIG_INDEX + 5]}"
MAX_FRAMES="${CONFIG_VALUES[CONFIG_INDEX + 6]}"
FRAME_SAMPLING="${CONFIG_VALUES[CONFIG_INDEX + 7]}"
REPORTS_DIR="${CONFIG_VALUES[CONFIG_INDEX + 8]}"
PRESERVE_PREVIOUS_RUNS="${CONFIG_VALUES[CONFIG_INDEX + 9]}"
RUN_PYTHON_TESTS="${CONFIG_VALUES[CONFIG_INDEX + 10]}"
RUN_CPP_TESTS="${CONFIG_VALUES[CONFIG_INDEX + 11]}"
RUN_SYNTHETIC_TESTS="${CONFIG_VALUES[CONFIG_INDEX + 12]}"
COMPARE_RESULTS="${CONFIG_VALUES[CONFIG_INDEX + 13]}"
if [[ "${#VIDEO_PATHS[@]}" -eq 1 ]]; then
    VIDEO="${VIDEO_PATHS[0]}"
else
    VIDEO=""
fi
[[ "$CONFIG_CPP_ROOT" == "$CPP_ROOT" ]] || {
    echo "ERROR: Configured C++ project root does not match the launcher location." >&2
    exit 2
}

if [[ -n "$PYTHON_EXECUTABLE_OVERRIDE" ]]; then
    PYTHON_EXECUTABLE="$BOOTSTRAP_PYTHON"
else
    PYTHON_EXECUTABLE=""
    RUNTIME_PYTHON_CANDIDATES=(
        "$PYTHON_ROOT/venv/bin/python"
        "$PYTHON_ROOT/.venv/bin/python"
        "$CPP_ROOT/venv/bin/python"
        "$BOOTSTRAP_PYTHON"
    )
    for candidate in "${RUNTIME_PYTHON_CANDIDATES[@]}"; do
        if [[ -x "$candidate" ]] &&
            "$candidate" -c 'import cv2, yaml, torch, ultralytics' \
                >/dev/null 2>&1; then
            PYTHON_EXECUTABLE="$candidate"
            break
        fi
    done
    if [[ -z "$PYTHON_EXECUTABLE" ]]; then
        PYTHON_EXECUTABLE="$BOOTSTRAP_PYTHON"
    fi
fi

[[ -n "$RUN_ID" ]] || RUN_ID="$(date -u +%Y%m%dT%H%M%SZ)_$$"
[[ "$RUN_ID" != "." && "$RUN_ID" != ".." && "$RUN_ID" != */* ]] || {
    echo "ERROR: --run-id must be a non-empty path-free name." >&2
    exit 2
}
REPORTS_DIR="$(realpath -m -- "$REPORTS_DIR")" || {
    echo "ERROR: Cannot resolve reports directory: $REPORTS_DIR" >&2
    exit 2
}
case "$REPORTS_DIR" in
    "$CPP_ROOT/reports"|"$CPP_ROOT/reports/"*) ;;
    *)
        echo "ERROR: Reports directory must remain inside $CPP_ROOT/reports: $REPORTS_DIR" >&2
        exit 2
        ;;
esac
mkdir -p "$REPORTS_DIR" || {
    echo "ERROR: Cannot create reports directory: $REPORTS_DIR" >&2
    exit 1
}
REPORTS_DIR="$(cd "$REPORTS_DIR" && pwd -P)" || {
    echo "ERROR: Cannot resolve reports directory: $REPORTS_DIR" >&2
    exit 1
}
case "$REPORTS_DIR" in
    "$CPP_ROOT/reports"|"$CPP_ROOT/reports/"*) ;;
    *)
        echo "ERROR: Reports directory must remain inside $CPP_ROOT/reports: $REPORTS_DIR" >&2
        exit 2
        ;;
esac
RUN_DIR="$REPORTS_DIR/$RUN_ID"
if [[ -e "$RUN_DIR" ]]; then
    echo "ERROR: Run directory already exists: $RUN_DIR" >&2
    exit 2
fi
mkdir "$RUN_DIR" || {
    echo "ERROR: Cannot create run directory: $RUN_DIR" >&2
    exit 1
}
LOG="$RUN_DIR/execution.log"
exec > >(tee "$LOG") 2>&1

fail() {
    echo "ERROR: $1" >&2
    if [[ -n "${VIDEO:-}" && -n "${RUN_DIR:-}" && -f "$SUMMARY_TOOL" ]]; then
        "$BOOTSTRAP_PYTHON" "$SUMMARY_TOOL" video \
            --video "$VIDEO" \
            --output-directory "$RUN_DIR" \
            --failure-reason "$1" \
            >/dev/null || true
    fi
    exit 1
}

stage() {
    echo "==> $1"
}

echo "Loaded YAML configuration: $CONFIG_FILE"
printf '%s\n' "$CONFIG_JSON" | "$BOOTSTRAP_PYTHON" -m json.tool
echo "Resolved run directory: $RUN_DIR"

stage "Validating configured input paths"
[[ -d "$PYTHON_ROOT" ]] || fail "Python project does not exist: $PYTHON_ROOT"
if [[ -n "$VIDEO" ]]; then
    [[ -f "$VIDEO" ]] || fail "Video does not exist: $VIDEO"
fi
[[ -f "$WEIGHTS" ]] || fail "Model weights do not exist: $WEIGHTS"
[[ -f "$PYTHON_CONFIG" ]] || fail "Python config does not exist: $PYTHON_CONFIG"
[[ -f "$CPP_CONFIG" ]] || fail "C++ config does not exist: $CPP_CONFIG"
[[ -f "$PYTHON_ROOT/tools/export_tracking_fixture.py" ]] ||
    fail "Python fixture exporter does not exist: $PYTHON_ROOT/tools/export_tracking_fixture.py"
[[ -f "$PYTHON_ROOT/tools/replay_tracking_fixture.py" ]] ||
    fail "Python counting replay does not exist: $PYTHON_ROOT/tools/replay_tracking_fixture.py"
[[ -f "$CPP_ROOT/tools/compare_parity.py" ]] ||
    fail "Parity comparator does not exist: $CPP_ROOT/tools/compare_parity.py"
if [[ "$COMPARE_RESULTS" == "false" ]]; then
    [[ -f "$CPP_ROOT/tools/write_skipped_parity_report.py" ]] ||
        fail "Skipped-report writer does not exist: $CPP_ROOT/tools/write_skipped_parity_report.py"
fi
[[ -f "$CPP_ROOT/tools/people_counting_replay.cpp" ]] ||
    fail "C++ replay source does not exist: $CPP_ROOT/tools/people_counting_replay.cpp"
[[ -f "$SUMMARY_TOOL" ]] || fail "Parity summary writer does not exist: $SUMMARY_TOOL"
[[ -f "$CPP_ROOT/CMakeLists.txt" ]] || fail "CMake project does not exist: $CPP_ROOT/CMakeLists.txt"
[[ -x "$PYTHON_EXECUTABLE" ]] ||
    fail "Python executable is unavailable: $PYTHON_EXECUTABLE"
command -v cmake >/dev/null 2>&1 || fail "CMake is required but was not found."
"$PYTHON_EXECUTABLE" -c 'import cv2, yaml, torch, ultralytics' ||
    fail "Required Python packages are missing. Install the Python project's requirements.txt."

if [[ "${#VIDEO_PATHS[@]}" -gt 1 ]]; then
    stage "Processing ${#VIDEO_PATHS[@]} configured videos independently"
    SUMMARY_RECORDS=()
    VIDEO_EXISTS=()
    for VIDEO_PATH in "${VIDEO_PATHS[@]}"; do
        if [[ -f "$VIDEO_PATH" ]]; then
            VIDEO_EXISTS+=(true)
        else
            VIDEO_EXISTS+=(false)
            echo "ERROR: Video does not exist: $VIDEO_PATH"
        fi
    done
    VIDEO_INDEX=0
    for VIDEO_PATH in "${VIDEO_PATHS[@]}"; do
        VIDEO_INDEX=$((VIDEO_INDEX + 1))
        VIDEO_BASENAME="$(basename -- "$VIDEO_PATH")"
        VIDEO_STEM="${VIDEO_BASENAME%.*}"
        SAFE_VIDEO_STEM="$(printf '%s' "$VIDEO_STEM" | LC_ALL=C tr -c '[:alnum:]_-' '_')"
        SAFE_VIDEO_STEM="${SAFE_VIDEO_STEM%_}"
        [[ -n "$SAFE_VIDEO_STEM" ]] || SAFE_VIDEO_STEM="video"
        CHILD_RUN_ID="video_$(printf '%03d' "$VIDEO_INDEX")_${SAFE_VIDEO_STEM}"
        CHILD_RUN_DIR="$RUN_DIR/$CHILD_RUN_ID"

        if [[ "${VIDEO_EXISTS[$((VIDEO_INDEX - 1))]}" == false ]]; then
            MISSING_REASON="Video does not exist: $VIDEO_PATH"
            mkdir -p "$CHILD_RUN_DIR" || {
                echo "ERROR: Cannot create video report directory: $CHILD_RUN_DIR" >&2
                exit 1
            }
            : > "$CHILD_RUN_DIR/execution.log"
            VIDEO_RECORD="$("$BOOTSTRAP_PYTHON" "$SUMMARY_TOOL" video \
                --video "$VIDEO_PATH" \
                --output-directory "$CHILD_RUN_DIR" \
                --failure-reason "$MISSING_REASON")" || {
                echo "ERROR: Could not write summary for $VIDEO_PATH" >&2
                exit 1
            }
            SUMMARY_RECORDS+=("$VIDEO_RECORD")
            continue
        fi

        CHILD_ARGS=(
            --config "$CONFIG_FILE"
            --video "$VIDEO_PATH"
            --weights "$WEIGHTS"
            --python-config "$PYTHON_CONFIG"
            --cpp-config "$CPP_CONFIG"
            --python-project "$PYTHON_ROOT"
            --device "$DEVICE"
            --max-frames "$MAX_FRAMES"
            --frame-sampling "$FRAME_SAMPLING"
            --python-executable "$PYTHON_EXECUTABLE"
            --build-dir "$BUILD_DIR"
            --reports-dir "$RUN_DIR"
            --run-id "$CHILD_RUN_ID"
        )
        "$SCRIPT_DIR/run_parity_validation.sh" "${CHILD_ARGS[@]}"
        CHILD_EXIT_CODE=$?
        CHILD_FAILURE_REASON=""
        if [[ "$CHILD_EXIT_CODE" -ne 0 ]]; then
            CHILD_FAILURE_REASON="$("$BOOTSTRAP_PYTHON" - \
                "$CHILD_RUN_DIR/execution.log" <<'PY'
import sys
from pathlib import Path

log_path = Path(sys.argv[1])
if log_path.is_file():
    errors = [
        line.strip()
        for line in log_path.read_text(encoding="utf-8", errors="replace").splitlines()
        if "ERROR:" in line
    ]
    if errors:
        print(errors[-1].split("ERROR:", 1)[-1].strip())
PY
)"
            [[ -n "$CHILD_FAILURE_REASON" ]] ||
                CHILD_FAILURE_REASON="Launcher exited with status $CHILD_EXIT_CODE."
        fi
        VIDEO_RECORD="$("$BOOTSTRAP_PYTHON" "$SUMMARY_TOOL" video \
            --video "$VIDEO_PATH" \
            --output-directory "$CHILD_RUN_DIR" \
            --failure-reason "$CHILD_FAILURE_REASON" \
            --child-exit-code "$CHILD_EXIT_CODE")" || {
            echo "ERROR: Could not write summary for $VIDEO_PATH" >&2
            exit 1
        }
        SUMMARY_RECORDS+=("$VIDEO_RECORD")
    done

    SUMMARY_ARGS=(
        batch
        --output-json "$RUN_DIR/summary.json"
        --output-md "$RUN_DIR/summary.md"
    )
    for record in "${SUMMARY_RECORDS[@]}"; do
        SUMMARY_ARGS+=(--record-json "$record")
    done
    SUMMARY_EXIT_CODE=0
    "$BOOTSTRAP_PYTHON" "$SUMMARY_TOOL" "${SUMMARY_ARGS[@]}" ||
        SUMMARY_EXIT_CODE=$?
    if [[ -f "$RUN_DIR/summary.md" ]]; then
        cat "$RUN_DIR/summary.md"
    fi
    echo "Batch parity validation completed: $RUN_DIR"
    exit "$SUMMARY_EXIT_CODE"
fi

PYTHON_TEST_STATUS="SKIPPED"
CPP_TEST_STATUS="SKIPPED"
SYNTHETIC_TEST_STATUS="SKIPPED"

if [[ "$RUN_PYTHON_TESTS" == "true" ]]; then
    stage "Running Python reference and config tests"
    (
        cd "$PYTHON_ROOT" &&
        PYTHONPATH=. "$PYTHON_EXECUTABLE" -m unittest discover \
            -s tests -p 'test_*.py'
    ) || fail "Python reference test suite failed."
    "$PYTHON_EXECUTABLE" "$CPP_ROOT/tests/test_parity_config.py" ||
        fail "Parity config tests failed."
    PYTHON_TEST_STATUS="PASS"
else
    stage "Skipping Python tests (validation.run_python_tests is false)"
fi

stage "Exporting Python tracking fixture"
FIXTURE="$RUN_DIR/tracking_fixture.jsonl"
MANIFEST="$RUN_DIR/tracking_fixture.manifest.json"
"$PYTHON_EXECUTABLE" "$PYTHON_ROOT/tools/export_tracking_fixture.py" \
    --video "$VIDEO" \
    --weights "$WEIGHTS" \
    --python-config "$PYTHON_CONFIG" \
    --output "$FIXTURE" \
    --device "$DEVICE" \
    --max-frames "$MAX_FRAMES" \
    --frame-sampling "$FRAME_SAMPLING" ||
    fail "Tracking fixture export failed."
[[ -f "$FIXTURE" ]] || fail "Tracking fixture was not created: $FIXTURE"
[[ -f "$MANIFEST" ]] || fail "Fixture manifest was not created: $MANIFEST"

stage "Replaying Python counting"
PYTHON_RESULTS="$RUN_DIR/python_results.json"
"$PYTHON_EXECUTABLE" "$PYTHON_ROOT/tools/replay_tracking_fixture.py" \
    --fixture "$FIXTURE" \
    --manifest "$MANIFEST" \
    --python-config "$PYTHON_CONFIG" \
    --output "$PYTHON_RESULTS" ||
    fail "Python counting replay failed."

if [[ "$RUN_CPP_TESTS" == "true" ]]; then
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
    CPP_TEST_STATUS="PASS"
else
    stage "Building C++ replay executable (C++ tests disabled)"
    cmake -S "$CPP_ROOT" -B "$BUILD_DIR" \
        -DPEOPLE_COUNTING_BUILD_TESTS=ON \
        -DPEOPLE_COUNTING_WITH_SQLITE=ON \
        -DCMAKE_BUILD_TYPE=Release ||
        fail "CMake configuration failed."
    cmake --build "$BUILD_DIR" --target people_counting_replay --parallel 4 ||
        fail "C++ replay build failed."
    stage "Skipping C++ tests (validation.run_cpp_tests is false)"
fi

if [[ "$RUN_SYNTHETIC_TESTS" == "true" ]]; then
    stage "Running existing Python/C++ parity fixture"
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
    SYNTHETIC_TEST_STATUS="PASS"
else
    stage "Skipping synthetic parity tests (validation.run_synthetic_parity_tests is false)"
fi

TEST_RESULTS="$RUN_DIR/test_results.json"
"$PYTHON_EXECUTABLE" - "$TEST_RESULTS" "$PYTHON_TEST_STATUS" \
    "$CPP_TEST_STATUS" "$SYNTHETIC_TEST_STATUS" "$COMPARE_RESULTS" <<'PY'
import json
import sys
from pathlib import Path

output_path = Path(sys.argv[1])
comparison_status = "PENDING" if sys.argv[5] == "true" else "SKIPPED"
output_path.write_text(
    json.dumps(
        {
            "python_tests": sys.argv[2],
            "cpp_tests": sys.argv[3],
            "synthetic_tests": sys.argv[4],
            "comparison": comparison_status,
        },
        indent=2,
    )
    + "\n",
    encoding="utf-8",
)
PY

stage "Replaying C++ counting"
CPP_RESULTS="$RUN_DIR/cpp_results.json"
"$BUILD_DIR/people_counting_replay" \
    --fixture "$FIXTURE" \
    --manifest "$MANIFEST" \
    --cpp-config "$CPP_CONFIG" \
    --output "$CPP_RESULTS" ||
    fail "C++ counting replay failed."

CXX_VERSION="$(${CXX:-c++} --version 2>/dev/null | head -n 1)"
if [[ "$COMPARE_RESULTS" == "true" ]]; then
    stage "Comparing results"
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
else
    stage "Skipping result comparison (validation.compare_results is false)"
    "$PYTHON_EXECUTABLE" "$CPP_ROOT/tools/write_skipped_parity_report.py" \
        --manifest "$MANIFEST" \
        --test-results "$TEST_RESULTS" \
        --report-json "$RUN_DIR/parity_report.json" \
        --report-md "$RUN_DIR/parity_report.md" \
        --cxx-version "${CXX_VERSION:-unknown}" \
        --build-config "Release" ||
        fail "Could not write skipped parity reports."
fi

echo "Parity validation completed: $RUN_DIR"
SUMMARY_RECORD="$("$BOOTSTRAP_PYTHON" "$SUMMARY_TOOL" video \
    --video "$VIDEO" \
    --output-directory "$RUN_DIR")" ||
    fail "Could not generate video summary."
SINGLE_SUMMARY_EXIT_CODE=0
"$BOOTSTRAP_PYTHON" "$SUMMARY_TOOL" batch \
    --output-json "$RUN_DIR/summary.json" \
    --output-md "$RUN_DIR/summary.md" \
    --record-json "$SUMMARY_RECORD" ||
    SINGLE_SUMMARY_EXIT_CODE=$?
cat "$RUN_DIR/summary.md"
exit "$SINGLE_SUMMARY_EXIT_CODE"
