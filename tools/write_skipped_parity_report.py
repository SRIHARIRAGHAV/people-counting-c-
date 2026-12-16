"""Write parity report artifacts when result comparison was explicitly skipped."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Any

try:
    from .compare_parity import TOLERANCES, markdown_report
except ImportError:
    from compare_parity import TOLERANCES, markdown_report


def build_skipped_report(
    manifest: dict[str, Any],
    test_results: dict[str, Any],
    cxx_version: str,
    build_config: str = "Release",
) -> dict[str, Any]:
    return {
        "schema_version": 1,
        "verdict": "SKIPPED",
        "execution": {
            "video": manifest.get("video", {}),
            "model": manifest.get("model", {}),
            "device": manifest.get("device", "unknown"),
            "python": manifest.get("python", {}),
            "cpp": {
                "compiler": cxx_version,
                "build_config": build_config,
            },
            "tracking_config": manifest.get("tracking_config", {}),
            "counting_config": manifest.get("counting_config", {}),
        },
        "results": {
            "python_tests": test_results.get("python_tests", "not_run"),
            "cpp_tests": test_results.get("cpp_tests", "not_run"),
            "synthetic_tests": test_results.get("synthetic_tests", "not_run"),
            "frame_comparisons": "SKIPPED",
            "event_comparisons": "SKIPPED",
            "counting_comparisons": "SKIPPED",
            "daily_reporting": "SKIPPED",
            "polygon_comparison": "SKIPPED",
        },
        "mismatches": [],
        "tolerances": TOLERANCES,
    }


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--test-results", required=True, type=Path)
    parser.add_argument("--report-json", required=True, type=Path)
    parser.add_argument("--report-md", required=True, type=Path)
    parser.add_argument("--cxx-version", default="unknown")
    parser.add_argument("--build-config", default="Release")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    try:
        manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
        test_results = json.loads(args.test_results.read_text(encoding="utf-8"))
        report = build_skipped_report(
            manifest,
            test_results,
            args.cxx_version,
            args.build_config,
        )
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(
            json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
        args.report_md.write_text(
            markdown_report(report, manifest),
            encoding="utf-8",
        )
        print("Parity comparison skipped; reports are marked SKIPPED.")
        return 0
    except (OSError, ValueError, TypeError) as exc:
        print(f"ERROR: {exc}")
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
