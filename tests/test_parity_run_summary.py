"""Tests for per-video and batch parity run summaries."""

from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest

CPP_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(CPP_ROOT))

from tools.write_parity_run_summary import aggregate_summary, summarize_video


class TestParityRunSummary(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_missing_video_records_exact_path_as_error(self) -> None:
        video = str(self.root / "missing video.mp4")
        output = self.root / "missing"

        record = summarize_video(
            video,
            output,
            failure_reason=f"Video does not exist: {video}",
        )

        self.assertEqual(record["video"], video)
        self.assertEqual(record["verdict"], "ERROR")
        self.assertEqual(record["failure_reason"], f"Video does not exist: {video}")
        self.assertIsNone(record["frame_count"])
        self.assertTrue((output / "video_summary.json").is_file())

    def test_report_and_manifest_supply_counts_and_verdict(self) -> None:
        output = self.root / "video"
        output.mkdir()
        (output / "tracking_fixture.manifest.json").write_text(
            json.dumps({"video": {"processed_frames": 7}}),
            encoding="utf-8",
        )
        (output / "parity_report.json").write_text(
            json.dumps({"verdict": "FAIL", "mismatches": [{}, {}]}),
            encoding="utf-8",
        )

        record = summarize_video("input.mp4", output)

        self.assertEqual(record["frame_count"], 7)
        self.assertEqual(record["mismatch_count"], 2)
        self.assertEqual(record["verdict"], "FAIL")

    def test_skipped_and_failed_launcher_results_are_not_passes(self) -> None:
        output = self.root / "video"
        output.mkdir()
        report_path = output / "parity_report.json"
        report_path.write_text(
            json.dumps({"verdict": "SKIPPED", "mismatches": []}),
            encoding="utf-8",
        )

        partial = summarize_video("partial.mp4", output)
        (output / "parity_report.json").write_text(
            json.dumps({"verdict": "PASS", "mismatches": []}),
            encoding="utf-8",
        )
        failed = summarize_video(
            "failed.mp4",
            output,
            failure_reason="Launcher failed.",
            child_exit_code=1,
        )

        self.assertEqual(partial["verdict"], "PARTIAL")
        self.assertEqual(failed["verdict"], "ERROR")
        self.assertEqual(failed["failure_reason"], "Launcher failed.")

    def test_batch_verdict_aggregates_video_results(self) -> None:
        summary = aggregate_summary(
            [
                {"video": "good.mp4", "verdict": "PASS"},
                {"video": "missing.mp4", "verdict": "ERROR"},
                {"video": "partial.mp4", "verdict": "PARTIAL"},
            ]
        )

        self.assertEqual(summary["verdict"], "ERROR")
        self.assertEqual(len(summary["videos"]), 3)


class TestMultiVideoLauncher(unittest.TestCase):
    def setUp(self) -> None:
        import yaml

        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.python_root = self.root / "python project"
        (self.python_root / "tools").mkdir(parents=True)
        for script in (
            "export_tracking_fixture.py",
            "replay_tracking_fixture.py",
        ):
            (self.python_root / "tools" / script).write_text(
                "# test stub\n",
                encoding="utf-8",
            )
        self.python_config = self.root / "python config.yaml"
        self.python_config.write_text("test: true\n", encoding="utf-8")
        self.cpp_config = self.root / "cpp config.json"
        self.cpp_config.write_text("{}\n", encoding="utf-8")
        self.weights = self.root / "model weights.pt"
        self.weights.write_bytes(b"test")
        self.videos = [
            self.root / "Good video.mp4",
            self.root / "Missing video.mp4",
            self.root / "Second video.mp4",
        ]
        self.videos[0].write_bytes(b"test")
        self.videos[2].write_bytes(b"test")

        self.config_path = self.root / "parity config.yaml"
        config = {
            "project": {
                "python_root": str(self.python_root),
                "cpp_root": str(CPP_ROOT),
            },
            "input": {
                "video": [str(path) for path in self.videos],
                "weights": str(self.weights),
            },
            "configuration": {
                "python_config": str(self.python_config),
                "cpp_config": str(self.cpp_config),
            },
            "execution": {
                "device": "cpu",
                "max_frames": 0,
                "frame_sampling": 1,
            },
            "output": {
                "reports_directory": "reports/parity_runs",
                "preserve_previous_runs": True,
            },
            "validation": {
                "run_python_tests": False,
                "run_cpp_tests": False,
                "run_synthetic_parity_tests": False,
                "compare_results": True,
            },
        }
        self.config_path.write_text(
            yaml.safe_dump(config, sort_keys=False),
            encoding="utf-8",
        )

        self.bin_dir = self.root / "bin"
        self.bin_dir.mkdir()
        self.python_wrapper = self.bin_dir / "python-stub"
        self.python_wrapper.write_text(self._python_stub(), encoding="utf-8")
        self.python_wrapper.chmod(0o755)
        cmake_stub = self.bin_dir / "cmake"
        cmake_stub.write_text(self._cmake_stub(), encoding="utf-8")
        cmake_stub.chmod(0o755)

        reports_parent = CPP_ROOT / "reports" / "parity_runs"
        reports_parent.mkdir(parents=True, exist_ok=True)
        self.report_root = Path(
            tempfile.mkdtemp(prefix="multi-video-test-", dir=reports_parent)
        )

    def tearDown(self) -> None:
        import shutil

        shutil.rmtree(self.report_root)
        self.temporary.cleanup()

    @staticmethod
    def _python_stub() -> str:
        return """#!/usr/bin/env python3
import json
import os
from pathlib import Path
import subprocess
import sys

args = sys.argv[1:]
if args and args[0] == "-c":
    if "import yaml" in args[1] or "import cv2" in args[1]:
        raise SystemExit(0)
    os.execv(sys.executable, [sys.executable, *args])
if not args:
    raise SystemExit(0)
script = Path(args[0]).name
if script in {"load_parity_config.py", "write_parity_run_summary.py"}:
    os.execv(sys.executable, [sys.executable, *args])
if script == "export_tracking_fixture.py":
    output = Path(args[args.index("--output") + 1])
    output.write_text('{"schema_version":1}\\\\n', encoding="utf-8")
    output.with_suffix(".manifest.json").write_text(
        json.dumps({"video": {"processed_frames": 4}}), encoding="utf-8"
    )
    raise SystemExit(0)
if script == "replay_tracking_fixture.py":
    output = Path(args[args.index("--output") + 1])
    output.write_text("{}\\\\n", encoding="utf-8")
    raise SystemExit(0)
if script == "compare_parity.py":
    report_json = Path(args[args.index("--report-json") + 1])
    report_md = Path(args[args.index("--report-md") + 1])
    report_json.write_text(json.dumps({"verdict": "PASS", "mismatches": []}), encoding="utf-8")
    report_md.write_text("# PASS\\\\n", encoding="utf-8")
    raise SystemExit(0)
os.execv(sys.executable, [sys.executable, *args])
"""

    @staticmethod
    def _cmake_stub() -> str:
        return """#!/usr/bin/env bash
set -eu
if [[ "${1:-}" == "--build" ]]; then
    build_dir="$2"
    mkdir -p "$build_dir"
    cat > "$build_dir/people_counting_replay" <<'PY'
#!/usr/bin/env python3
import argparse
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("--fixture")
parser.add_argument("--manifest")
parser.add_argument("--cpp-config")
parser.add_argument("--output", required=True)
args = parser.parse_args()
Path(args.output).write_text("{}\\\\n", encoding="utf-8")
PY
    chmod +x "$build_dir/people_counting_replay"
fi
"""

    def test_list_processes_valid_videos_around_missing_path(self) -> None:
        import os
        import subprocess

        environment = os.environ.copy()
        environment["PATH"] = str(self.bin_dir) + os.pathsep + environment["PATH"]
        result = subprocess.run(
            [
                str(CPP_ROOT / "scripts" / "run_parity_validation.sh"),
                "--config",
                str(self.config_path),
                "--python-executable",
                str(self.python_wrapper),
                "--build-dir",
                str(self.root / "build"),
                "--reports-dir",
                str(self.report_root),
                "--run-id",
                "batch",
            ],
            cwd=self.root,
            env=environment,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        summary = json.loads(
            (self.report_root / "batch" / "summary.json").read_text(
                encoding="utf-8"
            )
        )
        videos = summary["videos"]
        self.assertEqual(
            [record["video"] for record in videos],
            [str(path) for path in self.videos],
        )
        self.assertEqual(
            [record["verdict"] for record in videos],
            ["PASS", "ERROR", "PASS"],
        )
        self.assertEqual([record["frame_count"] for record in videos], [4, None, 4])
        self.assertEqual(
            videos[1]["failure_reason"],
            f"Video does not exist: {self.videos[1]}",
        )
        for run_name in ("video_001_Good_video", "video_003_Second_video"):
            output = self.report_root / "batch" / run_name
            for name in (
                "tracking_fixture.jsonl",
                "tracking_fixture.manifest.json",
                "python_results.json",
                "cpp_results.json",
                "parity_report.json",
            ):
                self.assertTrue((output / name).is_file(), name)
        self.assertTrue(
            (self.report_root / "batch" / "video_002_Missing_video" / "execution.log").is_file()
        )


if __name__ == "__main__":
    unittest.main()
