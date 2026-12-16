"""Compare Python and C++ recorded-video replay results."""

from __future__ import annotations

import argparse
import json
import platform
import sys
from pathlib import Path
from typing import Any


TOLERANCES = {
    "bounding_box_abs": 1e-6,
    "confidence_abs": 1e-6,
}


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Compare parity replay results.")
    parser.add_argument("--python-results", required=True)
    parser.add_argument("--cpp-results", required=True)
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--report-json", required=True)
    parser.add_argument("--report-md", required=True)
    parser.add_argument("--cxx-version", default="unknown")
    parser.add_argument("--build-config", default="unknown")
    parser.add_argument("--test-results", default="")
    return parser.parse_args()


def read_json(path: Path) -> dict[str, Any]:
    with path.open("r", encoding="utf-8") as handle:
        value = json.load(handle)
    if not isinstance(value, dict):
        raise ValueError(f"Expected JSON object: {path}")
    return value


def resolve_existing(path_text: str, label: str) -> Path:
    path = Path(path_text).expanduser().resolve()
    if not path.is_file():
        raise FileNotFoundError(f"{label} does not exist: {path}")
    return path


def add_mismatch(
    mismatches: list[dict[str, Any]],
    category: str,
    detail: str,
    **context: Any,
) -> None:
    mismatches.append(
        {
            "category": category,
            "detail": detail,
            **context,
        }
    )


def compare_frame(
    python_frame: dict[str, Any],
    cpp_frame: dict[str, Any],
    mismatches: list[dict[str, Any]],
) -> None:
    frame_index = int(python_frame.get("frame_index", -1))
    exact_fields = (
        "camera_id",
        "frame_index",
        "timestamp_ms",
        "frame_width",
        "frame_height",
        "active_track_ids",
        "active_person_count",
        "unique_person_count",
    )
    for field in exact_fields:
        if python_frame.get(field) != cpp_frame.get(field):
            add_mismatch(
                mismatches,
                "frame",
                f"{field} differs",
                frame_index=frame_index,
                python=python_frame.get(field),
                cpp=cpp_frame.get(field),
            )
    python_detections = python_frame.get("detections", [])
    cpp_detections = cpp_frame.get("detections", [])
    if len(python_detections) != len(cpp_detections):
        add_mismatch(
            mismatches,
            "frame",
            "detection count differs",
            frame_index=frame_index,
            python=len(python_detections),
            cpp=len(cpp_detections),
        )
        return
    for detection_index, (python_detection, cpp_detection) in enumerate(
        zip(python_detections, cpp_detections)
    ):
        for field in ("track_id", "class_id", "hit_count"):
            if python_detection.get(field) != cpp_detection.get(field):
                add_mismatch(
                    mismatches,
                    "frame",
                    f"detection {field} differs",
                    frame_index=frame_index,
                    detection_index=detection_index,
                    python=python_detection.get(field),
                    cpp=cpp_detection.get(field),
                )
        confidence_difference = abs(
            float(python_detection.get("confidence", 0.0))
            - float(cpp_detection.get("confidence", 0.0))
        )
        if confidence_difference > TOLERANCES["confidence_abs"]:
            add_mismatch(
                mismatches,
                "frame",
                "detection confidence differs",
                frame_index=frame_index,
                detection_index=detection_index,
                python=python_detection.get("confidence"),
                cpp=cpp_detection.get("confidence"),
            )
        python_bbox = python_detection.get("bbox", {})
        cpp_bbox = cpp_detection.get("bbox", {})
        for field in ("x1", "y1", "x2", "y2"):
            difference = abs(
                float(python_bbox.get(field, 0.0))
                - float(cpp_bbox.get(field, 0.0))
            )
            if difference > TOLERANCES["bounding_box_abs"]:
                add_mismatch(
                    mismatches,
                    "frame",
                    f"detection bbox {field} differs",
                    frame_index=frame_index,
                    detection_index=detection_index,
                    python=python_bbox.get(field),
                    cpp=cpp_bbox.get(field),
                )


def event_identity(event: dict[str, Any]) -> dict[str, Any]:
    return {
        "event_type": event.get("event_type"),
        "track_id": event.get("track_id"),
        "direction": event.get("direction"),
        "timestamp_ms": event.get("timestamp_ms"),
        "occupancy": event.get("occupancy"),
        "reporting_date": event.get("reporting_date"),
    }


def compare_events(
    python_events: list[dict[str, Any]],
    cpp_events: list[dict[str, Any]],
    mismatches: list[dict[str, Any]],
    camera_id: str,
) -> None:
    common_length = min(len(python_events), len(cpp_events))
    for index in range(common_length):
        python_event = event_identity(python_events[index])
        cpp_event = event_identity(cpp_events[index])
        if python_event != cpp_event:
            add_mismatch(
                mismatches,
                "event",
                "first differing event",
                camera_id=camera_id,
                event_index=index,
                python=python_event,
                cpp=cpp_event,
            )
            break
    if len(python_events) != len(cpp_events):
        add_mismatch(
            mismatches,
            "event_count",
            "event array length differs",
            camera_id=camera_id,
            python=len(python_events),
            cpp=len(cpp_events),
        )


def compare_camera(
    camera_id: str,
    python_camera: dict[str, Any],
    cpp_camera: dict[str, Any],
    mismatches: list[dict[str, Any]],
) -> bool:
    exact_fields = (
        "total_entries",
        "total_exits",
        "current_occupancy",
        "session_entries",
        "session_exits",
        "unique_person_count",
    )
    for field in exact_fields:
        if python_camera.get(field) != cpp_camera.get(field):
            add_mismatch(
                mismatches,
                "counting",
                f"{field} differs",
                camera_id=camera_id,
                python=python_camera.get(field),
                cpp=cpp_camera.get(field),
            )

    compare_events(
        python_camera.get("events", []),
        cpp_camera.get("events", []),
        mismatches,
        camera_id,
    )

    python_daily = python_camera.get("daily_summary", {})
    cpp_daily = cpp_camera.get("daily_summary", {})
    for field in (
        "reporting_date",
        "today_entries",
        "today_exits",
        "net_occupancy_change",
        "timezone",
        "reset_time",
    ):
        python_value = (
            python_daily.get("today_entries")
            if field == "today_entries"
            else python_daily.get("today_exits")
            if field == "today_exits"
            else python_daily.get("net_occupancy_change")
            if field == "net_occupancy_change"
            else python_daily.get(field)
        )
        cpp_value = (
            cpp_daily.get("entries")
            if field == "today_entries"
            else cpp_daily.get("exits")
            if field == "today_exits"
            else cpp_daily.get("net_occupancy_change")
            if field == "net_occupancy_change"
            else cpp_daily.get(field)
        )
        if python_value != cpp_value:
            add_mismatch(
                mismatches,
                "daily",
                f"{field} differs",
                camera_id=camera_id,
                python=python_value,
                cpp=cpp_value,
            )

    python_historical = python_camera.get("historical_daily_summaries", {})
    cpp_historical = cpp_camera.get("historical_daily_summaries", {})
    if python_historical != cpp_historical:
        add_mismatch(
            mismatches,
            "historical_daily",
            "historical daily summaries differ",
            camera_id=camera_id,
            python=python_historical,
            cpp=cpp_historical,
        )

    python_polygon = python_camera.get("polygon", {})
    cpp_polygon = cpp_camera.get("polygon", {})
    polygon_status = "NOT_REQUESTED"
    if (
        python_polygon.get("status") == "NOT_COMPARABLE"
        or cpp_polygon.get("status") == "NOT_COMPARABLE"
    ):
        polygon_status = "NOT_COMPARABLE"
    return polygon_status == "NOT_COMPARABLE"


def camera_snapshot(camera: dict[str, Any], is_python: bool) -> dict[str, Any]:
    daily = camera.get("daily_summary", {})
    return {
        "total_entries": camera.get("total_entries"),
        "total_exits": camera.get("total_exits"),
        "current_occupancy": camera.get("current_occupancy"),
        "unique_person_count": camera.get("unique_person_count"),
        "event_count": len(camera.get("events", [])),
        "daily_summary": {
            "reporting_date": daily.get("reporting_date"),
            "entries": daily.get("today_entries" if is_python else "entries"),
            "exits": daily.get("today_exits" if is_python else "exits"),
            "net_occupancy_change": daily.get("net_occupancy_change"),
            "timezone": daily.get("timezone"),
            "reset_time": daily.get("reset_time"),
        },
        "historical_daily_summaries": camera.get(
            "historical_daily_summaries",
            {},
        ),
        "polygon_status": camera.get("polygon", {}).get("status", "UNKNOWN"),
    }


def version_of(module_name: str) -> str:
    try:
        module = __import__(module_name)
        return str(getattr(module, "__version__", "unknown"))
    except ImportError:
        return "unavailable"


def markdown_report(
    report: dict[str, Any],
    manifest: dict[str, Any],
) -> str:
    execution = report["execution"]
    results = report["results"]
    camera_comparisons = report.get("camera_comparisons", [])
    lines = [
        "# Recorded-Video Counting Parity Report",
        "",
        f"**Verdict: {report['verdict']}**",
        "",
        "## Execution information",
        "",
        f"- Video: `{execution['video']['path']}`",
        f"- Resolution: {execution['video']['width']}x{execution['video']['height']}",
        f"- FPS: {execution['video']['fps']}",
        f"- Reported frames: {execution['video']['reported_frame_count']}",
        f"- Processed frames: {execution['video']['processed_frames']}",
        f"- Python: {execution['python']['version']}",
        f"- PyTorch: {execution['python']['torch']}",
        f"- Ultralytics: {execution['python']['ultralytics']}",
        f"- C++ compiler: {execution['cpp']['compiler']}",
        f"- Build configuration: {execution['cpp']['build_config']}",
        f"- Device: {execution['device']}",
        f"- Model: `{execution['model']['path']}`",
        "",
        "## Results",
        "",
        f"- Python test results: {results['python_tests']}",
        f"- C++ test results: {results['cpp_tests']}",
        f"- Synthetic fixture results: {results['synthetic_tests']}",
        f"- Frame comparisons: {results['frame_comparisons']}",
        f"- Event comparisons: {results['event_comparisons']}",
        f"- Counting comparisons: {results['counting_comparisons']}",
        f"- Daily reporting: {results['daily_reporting']}",
        f"- Polygon comparison: {results['polygon_comparison']}",
        "",
        "## Counting results by camera",
        "",
        "| Camera | Entries (Python/C++) | Exits (Python/C++) | Occupancy (Python/C++) | Unique people (Python/C++) | Events (Python/C++) | Daily summary (Python/C++) |",
        "|---|---:|---:|---:|---:|---:|---|",
    ]
    for comparison in camera_comparisons:
        python_camera = comparison.get("python") or {}
        cpp_camera = comparison.get("cpp") or {}
        python_daily = python_camera.get("daily_summary", {})
        cpp_daily = cpp_camera.get("daily_summary", {})
        lines.append(
            "| {camera} | {py_entries}/{cpp_entries} | {py_exits}/{cpp_exits} "
            "| {py_occupancy}/{cpp_occupancy} | {py_unique}/{cpp_unique} "
            "| {py_events}/{cpp_events} | {py_daily}/{cpp_daily} |".format(
                camera=comparison["camera_id"],
                py_entries=python_camera.get("total_entries", "N/A"),
                cpp_entries=cpp_camera.get("total_entries", "N/A"),
                py_exits=python_camera.get("total_exits", "N/A"),
                cpp_exits=cpp_camera.get("total_exits", "N/A"),
                py_occupancy=python_camera.get("current_occupancy", "N/A"),
                cpp_occupancy=cpp_camera.get("current_occupancy", "N/A"),
                py_unique=python_camera.get("unique_person_count", "N/A"),
                cpp_unique=cpp_camera.get("unique_person_count", "N/A"),
                py_events=python_camera.get("event_count", "N/A"),
                cpp_events=cpp_camera.get("event_count", "N/A"),
                py_daily=(
                    f"{python_daily.get('reporting_date', 'N/A')}: "
                    f"{python_daily.get('entries', 'N/A')}/"
                    f"{python_daily.get('exits', 'N/A')}, net "
                    f"{python_daily.get('net_occupancy_change', 'N/A')} "
                    f"({python_daily.get('timezone', 'N/A')})"
                ),
                cpp_daily=(
                    f"{cpp_daily.get('reporting_date', 'N/A')}: "
                    f"{cpp_daily.get('entries', 'N/A')}/"
                    f"{cpp_daily.get('exits', 'N/A')}, net "
                    f"{cpp_daily.get('net_occupancy_change', 'N/A')} "
                    f"({cpp_daily.get('timezone', 'N/A')})"
                ),
            )
        )
    if not camera_comparisons:
        lines.append("| None | N/A | N/A | N/A | N/A | N/A | N/A |")
    lines.extend(
        [
            "",
            "Daily values are entries/exits for the reporting date shown in each "
            "camera's result JSON. Historical daily summaries are included in "
            "`parity_report.json`.",
            "",
            "## Numeric tolerances",
            "",
            f"- Bounding-box absolute tolerance: {TOLERANCES['bounding_box_abs']}",
            f"- Confidence absolute tolerance: {TOLERANCES['confidence_abs']}",
            "- Tracking IDs, frame numbers, timestamps, directions, and counts: exact.",
            "",
            "## Mismatches",
            "",
        ]
    )
    if report["mismatches"]:
        for mismatch in report["mismatches"]:
            lines.append(
                f"- `{mismatch['category']}`: {mismatch['detail']} "
                f"`{json.dumps(mismatch, sort_keys=True)}"
            )
    else:
        lines.append("- None")
    lines.extend(
        [
            "",
            "## Unsupported comparisons",
            "",
        ]
    )
    if results["polygon_comparison"] == "NOT_COMPARABLE":
        lines.append(
            "- Polygon parity is NOT_COMPARABLE because the Python "
            "`occupancy/zone_engine.py` implementation is not available."
        )
    else:
        lines.append("- None")
    lines.extend(
        [
            "",
            "## Final verdict",
            "",
            report["verdict"],
            "",
        ]
    )
    return "\n".join(lines)


def main() -> int:
    args = parse_args()
    try:
        python_path = resolve_existing(args.python_results, "Python results")
        cpp_path = resolve_existing(args.cpp_results, "C++ results")
        manifest_path = resolve_existing(args.manifest, "Fixture manifest")
        python_results = read_json(python_path)
        cpp_results = read_json(cpp_path)
        manifest = read_json(manifest_path)

        mismatches: list[dict[str, Any]] = []
        python_frames = python_results.get("frames", [])
        cpp_frames = cpp_results.get("frames", [])
        if len(python_frames) != len(cpp_frames):
            add_mismatch(
                mismatches,
                "frame_count",
                "frame count differs",
                python=len(python_frames),
                cpp=len(cpp_frames),
            )
        for index in range(min(len(python_frames), len(cpp_frames))):
            compare_frame(python_frames[index], cpp_frames[index], mismatches)

        python_cameras = python_results.get("cameras", {})
        cpp_cameras = cpp_results.get("cameras", {})
        if set(python_cameras) != set(cpp_cameras):
            add_mismatch(
                mismatches,
                "camera_set",
                "camera IDs differ",
                python=sorted(python_cameras),
                cpp=sorted(cpp_cameras),
            )
        polygon_not_comparable = False
        for camera_id in sorted(set(python_cameras) & set(cpp_cameras)):
            polygon_not_comparable |= compare_camera(
                camera_id,
                python_cameras[camera_id],
                cpp_cameras[camera_id],
                mismatches,
            )

        python_summary = python_results.get("summary", {})
        cpp_summary = cpp_results.get("summary", {})
        for field in (
            "total_frames",
            "total_entries",
            "total_exits",
            "final_occupancy",
            "unique_person_count",
        ):
            if python_summary.get(field) != cpp_summary.get(field):
                add_mismatch(
                    mismatches,
                    "summary",
                    f"{field} differs",
                    python=python_summary.get(field),
                    cpp=cpp_summary.get(field),
                )

        if mismatches:
            verdict = "FAIL"
        elif polygon_not_comparable:
            verdict = "PARTIAL"
        else:
            verdict = "PASS"

        execution = {
            "video": manifest.get("video", {}),
            "model": manifest.get("model", {}),
            "device": manifest.get("device", "unknown"),
            "python": manifest.get(
                "python",
                {
                    "version": platform.python_version(),
                    "torch": version_of("torch"),
                    "ultralytics": version_of("ultralytics"),
                },
            ),
            "cpp": {
                "compiler": args.cxx_version,
                "build_config": args.build_config,
            },
            "tracking_config": manifest.get("tracking_config", {}),
            "counting_config": manifest.get("counting_config", {}),
        }
        results = {
            "python_tests": "not_run",
            "cpp_tests": "not_run",
            "synthetic_tests": "not_run",
            "frame_comparisons": "PASS" if not mismatches else "FAIL",
            "event_comparisons": "PASS" if not mismatches else "FAIL",
            "counting_comparisons": "PASS" if not mismatches else "FAIL",
            "daily_reporting": "PASS" if not mismatches else "FAIL",
            "polygon_comparison": (
                "NOT_COMPARABLE" if polygon_not_comparable else "NOT_REQUESTED"
            ),
        }
        if args.test_results:
            test_results_path = resolve_existing(
                args.test_results,
                "Test results",
            )
            test_results = read_json(test_results_path)
            results.update(
                {
                    "python_tests": test_results.get("python_tests", "not_run"),
                    "cpp_tests": test_results.get("cpp_tests", "not_run"),
                    "synthetic_tests": test_results.get(
                        "synthetic_tests",
                        "not_run",
                    ),
                }
            )
        validation_statuses = (
            results["python_tests"],
            results["cpp_tests"],
            results["synthetic_tests"],
        )
        if any(
            str(status).upper() in {"FAIL", "ERROR"}
            for status in validation_statuses
        ):
            verdict = "FAIL"
        elif verdict == "PASS" and any(
            str(status).upper() != "PASS" for status in validation_statuses
        ):
            verdict = "PARTIAL"
        report = {
            "schema_version": 1,
            "verdict": verdict,
            "execution": execution,
            "results": results,
            "camera_comparisons": [
                {
                    "camera_id": camera_id,
                    "python": (
                        camera_snapshot(python_cameras[camera_id], True)
                        if camera_id in python_cameras
                        else None
                    ),
                    "cpp": (
                        camera_snapshot(cpp_cameras[camera_id], False)
                        if camera_id in cpp_cameras
                        else None
                    ),
                }
                for camera_id in sorted(
                    set(python_cameras) | set(cpp_cameras)
                )
            ],
            "mismatches": mismatches,
            "tolerances": TOLERANCES,
        }
        report_json_path = Path(args.report_json).expanduser().resolve()
        report_md_path = Path(args.report_md).expanduser().resolve()
        report_json_path.parent.mkdir(parents=True, exist_ok=True)
        report_md_path.parent.mkdir(parents=True, exist_ok=True)
        with report_json_path.open("w", encoding="utf-8", newline="\n") as handle:
            json.dump(report, handle, ensure_ascii=False, indent=2, sort_keys=True)
            handle.write("\n")
        report_md_path.write_text(
            markdown_report(report, manifest),
            encoding="utf-8",
        )
        print(f"Parity verdict: {verdict}")
        return 0 if verdict == "PASS" else 1
    except (FileNotFoundError, RuntimeError, ValueError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
