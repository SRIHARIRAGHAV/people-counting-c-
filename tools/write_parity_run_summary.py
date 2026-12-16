"""Create per-video and aggregate summaries for parity batch runs."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Any


ALLOWED_VERDICTS = {"PASS", "FAIL", "PARTIAL", "ERROR"}


def _read_json(path: Path) -> dict[str, Any] | None:
    if not path.is_file():
        return None
    with path.open("r", encoding="utf-8") as handle:
        value = json.load(handle)
    if not isinstance(value, dict):
        raise ValueError(f"Expected a JSON object in {path}")
    return value


def summarize_video(
    video: str,
    output_directory: Path,
    failure_reason: str | None = None,
    child_exit_code: int = 0,
) -> dict[str, Any]:
    output_directory.mkdir(parents=True, exist_ok=True)
    manifest = _read_json(output_directory / "tracking_fixture.manifest.json")
    report = _read_json(output_directory / "parity_report.json")
    frame_count: int | None = None
    if manifest is not None:
        video_metadata = manifest.get("video", {})
        if isinstance(video_metadata, dict):
            count = video_metadata.get("processed_frames")
            if type(count) is int and count >= 0:
                frame_count = count
    elif (output_directory / "tracking_fixture.jsonl").is_file():
        with (output_directory / "tracking_fixture.jsonl").open(
            "r",
            encoding="utf-8",
        ) as handle:
            frame_count = sum(1 for line in handle if line.strip())

    mismatches: int | None = None
    if report is None:
        verdict = "ERROR"
        reason = failure_reason or "Parity report was not generated."
    else:
        raw_verdict = str(report.get("verdict", "ERROR")).upper()
        verdict = "PARTIAL" if raw_verdict == "SKIPPED" else raw_verdict
        if verdict not in ALLOWED_VERDICTS:
            verdict = "ERROR"
        raw_mismatches = report.get("mismatches")
        mismatches = len(raw_mismatches) if isinstance(raw_mismatches, list) else None
        if failure_reason:
            reason = failure_reason
        elif verdict == "FAIL":
            reason = f"Parity comparison found {mismatches or 0} mismatch(es)."
        elif verdict == "PARTIAL":
            reason = "Parity validation was partial or result comparison was skipped."
        elif verdict == "ERROR":
            reason = "Parity report contains an invalid or error verdict."
        else:
            reason = None
        if child_exit_code != 0 and verdict == "PASS":
            verdict = "ERROR"
            reason = failure_reason or (
                f"Launcher exited with status {child_exit_code} after writing a PASS report."
            )

    record = {
        "video": video,
        "output_directory": str(output_directory.resolve()),
        "frame_count": frame_count,
        "verdict": verdict,
        "mismatch_count": mismatches,
        "failure_reason": reason,
    }
    (output_directory / "video_summary.json").write_text(
        json.dumps(record, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    (output_directory / "video_summary.md").write_text(
        markdown_video_summary(record),
        encoding="utf-8",
    )
    return record


def markdown_video_summary(record: dict[str, Any]) -> str:
    reason = record["failure_reason"] or "None"
    return "\n".join(
        [
            f"# Video parity summary: {record['verdict']}",
            "",
            f"- Video: `{record['video']}`",
            f"- Frames: {record['frame_count'] if record['frame_count'] is not None else 'N/A'}",
            f"- Mismatches: {record['mismatch_count'] if record['mismatch_count'] is not None else 'N/A'}",
            f"- Failure reason: {reason}",
            "",
        ]
    )


def aggregate_summary(records: list[dict[str, Any]]) -> dict[str, Any]:
    verdicts = {record["verdict"] for record in records}
    if "ERROR" in verdicts:
        overall_verdict = "ERROR"
    elif "FAIL" in verdicts:
        overall_verdict = "FAIL"
    elif "PARTIAL" in verdicts:
        overall_verdict = "PARTIAL"
    else:
        overall_verdict = "PASS"
    return {
        "schema_version": 1,
        "verdict": overall_verdict,
        "videos": records,
    }


def markdown_aggregate_summary(summary: dict[str, Any]) -> str:
    lines = [
        "# Recorded-video parity batch summary",
        "",
        f"**Overall verdict: {summary['verdict']}**",
        "",
        "| Video | Frames | Verdict | Mismatches | Failure reason |",
        "|---|---:|---|---:|---|",
    ]
    for record in summary["videos"]:
        reason = (record["failure_reason"] or "None").replace("|", "\\|")
        video = record["video"].replace("|", "\\|")
        frames = record["frame_count"]
        mismatches = record["mismatch_count"]
        lines.append(
            f"| `{video}` | {frames if frames is not None else 'N/A'} "
            f"| {record['verdict']} "
            f"| {mismatches if mismatches is not None else 'N/A'} "
            f"| {reason} |"
        )
    lines.append("")
    return "\n".join(lines)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)

    video_parser = subparsers.add_parser("video")
    video_parser.add_argument("--video", required=True)
    video_parser.add_argument("--output-directory", required=True, type=Path)
    video_parser.add_argument("--failure-reason", default="")
    video_parser.add_argument("--child-exit-code", type=int, default=0)

    batch_parser = subparsers.add_parser("batch")
    batch_parser.add_argument("--output-json", required=True, type=Path)
    batch_parser.add_argument("--output-md", required=True, type=Path)
    batch_parser.add_argument("--record-json", action="append", required=True)
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    try:
        if args.command == "video":
            record = summarize_video(
                args.video,
                args.output_directory,
                args.failure_reason or None,
                args.child_exit_code,
            )
            print(json.dumps(record, ensure_ascii=False, separators=(",", ":")))
            return 0

        records = [json.loads(value) for value in args.record_json]
        summary = aggregate_summary(records)
        args.output_json.parent.mkdir(parents=True, exist_ok=True)
        args.output_json.write_text(
            json.dumps(summary, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        args.output_md.write_text(
            markdown_aggregate_summary(summary),
            encoding="utf-8",
        )
        print(f"Batch parity verdict: {summary['verdict']}")
        return 0 if summary["verdict"] == "PASS" else 1
    except (OSError, ValueError, TypeError) as exc:
        print(f"ERROR: {exc}")
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
