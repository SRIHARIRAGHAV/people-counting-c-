#!/usr/bin/env bash

set -Eeuo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${ROOT}/build"
BUILD_ONLY=0
NO_BUILD=0
STATUS_ONLY=0
JOBS="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
[[ "${JOBS}" =~ ^[0-9]+$ ]] && (( JOBS > 8 )) && JOBS=8
(( JOBS < 1 )) && JOBS=1
PID_FILE="${ROOT}/runtime/people-counting.pid"

usage() {
  cat <<'EOF'
Usage: ./build.sh [--build-only|--no-build|--status|--help]

  --build-only  Configure and build; do not start an application
  --no-build    Validate an existing build and report it
  --status      Report build and process status
  --help        Show this help

Without options, this wrapper builds the module and test targets. It does not
invent or launch a SafeLensAI executable; native host startup is unavailable
until the private SafeLensAI repository and process entry point are supplied.
EOF
}

while (( $# )); do
  case "$1" in
    --build-only) BUILD_ONLY=1 ;;
    --no-build) NO_BUILD=1 ;;
    --status) STATUS_ONLY=1 ;;
    --help|-h) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

is_running_pid() {
  local pid="$1"
  [[ "$pid" =~ ^[0-9]+$ ]] || return 1
  kill -0 "$pid" 2>/dev/null
}

status() {
  if [[ -f "${PID_FILE}" ]]; then
    local pid
    pid="$(cat "${PID_FILE}")"
    if is_running_pid "$pid"; then
      echo "People Counting host process: running (PID ${pid})"
    else
      echo "People Counting host process: not running (stale PID file)"
    fi
  else
    echo "People Counting host process: not running"
  fi

  if [[ -f "${BUILD_DIR}/CMakeCache.txt" ]]; then
    echo "Build directory: present"
  else
    echo "Build directory: absent"
  fi
}

if (( STATUS_ONLY)); then
  status
  exit 0
fi

if ! [[ "$(uname -s)" == "Linux" || "$(uname -s)" == "MINGW"* || "$(uname -s)" == "MSYS"* ]]; then
  echo "This module wrapper is intended for Linux or the documented Windows tools." >&2
  exit 1
fi

if [[ "$(uname -s)" == "Linux" ]]; then
  command -v cmake >/dev/null || { echo "cmake is required" >&2; exit 1; }
  command -v g++ >/dev/null || command -v clang++ >/dev/null || {
    echo "A C++17 compiler (g++ or clang++) is required" >&2
    exit 1
  }
fi

if (( NO_BUILD)); then
  if [[ ! -f "${BUILD_DIR}/CMakeCache.txt" ]]; then
    echo "No existing CMake build is present in ${BUILD_DIR}" >&2
    exit 1
  fi
  echo "Existing build directory is ready: ${BUILD_DIR}"
  exit 0
fi

cmake -S "${ROOT}" -B "${BUILD_DIR}" \
  -DPEOPLE_COUNTING_BUILD_TESTS=ON \
  -DPEOPLE_COUNTING_WITH_SQLITE=ON
cmake --build "${BUILD_DIR}" --parallel "${JOBS}"
ctest --test-dir "${BUILD_DIR}" --output-on-failure

mkdir -p "${ROOT}/runtime"
echo "People Counting C++ build completed: ${BUILD_DIR}"
echo "No SafeLensAI host executable is present in this repository."
