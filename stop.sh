#!/usr/bin/env bash

set -Eeuo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PID_FILE="${ROOT}/runtime/people-counting.pid"
TIMEOUT="${STOP_TIMEOUT_SECONDS:-10}"

if [[ ! -f "${PID_FILE}" ]]; then
  echo "No application PID file found; nothing to stop."
  exit 0
fi

pid="$(cat "${PID_FILE}" 2>/dev/null || true)"
if [[ ! "$pid" =~ ^[0-9]+$ ]] || ! kill -0 "$pid" 2>/dev/null; then
  rm -f "${PID_FILE}"
  echo "Removed stale or invalid PID file."
  exit 0
fi

if [[ -r "/proc/${pid}/cmdline" ]]; then
  cmdline="$(tr '\0' ' ' < "/proc/${pid}/cmdline")"
  case "${cmdline}" in
    *"${ROOT}"*|*"SafeLens"*|*"safelens"*) ;;
    *) echo "Refusing to stop PID ${pid}: it does not belong to this project." >&2; exit 1 ;;
  esac
else
  echo "Cannot verify PID ${pid}; refusing to stop it." >&2
  exit 1
fi

kill -TERM "$pid"
for ((i=0; i<TIMEOUT*10; i++)); do
  kill -0 "$pid" 2>/dev/null || break
  sleep 0.1
done

if kill -0 "$pid" 2>/dev/null; then
  echo "Process did not stop gracefully; sending SIGKILL to PID ${pid}" >&2
  kill -KILL "$pid"
fi

rm -f "${PID_FILE}"
echo "Stopped PID ${pid} and removed the PID file."
