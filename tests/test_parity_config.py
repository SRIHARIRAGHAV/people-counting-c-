"""Tests for parity YAML validation and path resolution."""

from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import yaml

CPP_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(CPP_ROOT))

from tools.load_parity_config import ConfigError, load_config
from tools.compare_parity import markdown_report
from tools.write_skipped_parity_report import build_skipped_report, main as write_skipped_report


class TestParityConfig(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.cpp_root = self.root / "cpp"
        self.python_root = self.root / "python"
        self.cpp_root.mkdir()
        self.python_root.mkdir()
        self.config_path = self.root / "parity.yaml"
        self.config = {
            "project": {
                "python_root": "../python",
                "cpp_root": str(self.cpp_root),
            },
            "input": {
                "video": "media/clip.mp4",
                "weights": str(self.root / "models" / "model.pt"),
            },
            "configuration": {
                "python_config": "configs/config.yaml",
                "cpp_config": "tests/parity.json",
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
                "run_python_tests": True,
                "run_cpp_tests": True,
                "run_synthetic_parity_tests": True,
                "compare_results": True,
            },
        }
        self.write_config()

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def write_config(self) -> None:
        self.config_path.write_text(
            yaml.safe_dump(self.config, sort_keys=False),
            encoding="utf-8",
        )

    def load(self) -> dict:
        return load_config(
            self.config_path,
            self.cpp_root,
            self.root,
        )

    def test_resolves_project_relative_and_absolute_paths(self) -> None:
        loaded = self.load()
        self.assertEqual(loaded["project"]["python_root"], str(self.python_root))
        self.assertIsInstance(loaded["input"]["video"], str)
        self.assertEqual(
            loaded["input"]["video"],
            str(self.cpp_root / "media" / "clip.mp4"),
        )
        self.assertEqual(
            loaded["input"]["weights"],
            str(self.root / "models" / "model.pt"),
        )
        self.assertEqual(
            loaded["configuration"]["python_config"],
            str(self.python_root / "configs" / "config.yaml"),
        )
        self.assertEqual(
            loaded["configuration"]["cpp_config"],
            str(self.cpp_root / "tests" / "parity.json"),
        )
        self.assertEqual(
            loaded["output"]["reports_directory"],
            str(self.cpp_root / "reports" / "parity_runs"),
        )

    def test_cli_path_overrides_resolve_from_caller(self) -> None:
        loaded = load_config(
            self.config_path,
            self.cpp_root,
            self.root,
            {
                "video": "override/clip.mp4",
                "python_config": "alternate/config.yaml",
            },
        )
        self.assertEqual(
            loaded["input"]["video"],
            str(self.root / "override" / "clip.mp4"),
        )
        self.assertEqual(
            loaded["configuration"]["python_config"],
            str(self.root / "alternate" / "config.yaml"),
        )

    def test_video_path_list_preserves_entries_and_resolves_each_path(self) -> None:
        absolute_path = str(self.root / "absolute video.mp4")
        self.config["input"]["video"] = [
            "media/video one.mp4",
            absolute_path,
        ]
        self.write_config()

        loaded = self.load()

        self.assertEqual(
            loaded["input"]["video"],
            [
                str(self.cpp_root / "media" / "video one.mp4"),
                absolute_path,
            ],
        )

    def test_video_list_rejects_empty_or_non_string_entries(self) -> None:
        for invalid_video in ([], ["valid.mp4", 7]):
            self.config["input"]["video"] = invalid_video
            self.write_config()
            with self.subTest(invalid_video=invalid_video):
                with self.assertRaisesRegex(ConfigError, "input.video"):
                    self.load()

    def test_absolute_video_override_is_preserved_and_spaces_are_supported(self) -> None:
        absolute_path = str(self.root / "video with spaces.mp4")
        loaded = load_config(
            self.config_path,
            self.cpp_root,
            self.root,
            {"video": absolute_path},
        )
        self.assertEqual(loaded["input"]["video"], absolute_path)

    def test_missing_field_has_a_specific_error(self) -> None:
        del self.config["input"]["weights"]
        self.write_config()
        with self.assertRaisesRegex(ConfigError, r"input\.weights is required"):
            self.load()

    def test_invalid_device_is_rejected(self) -> None:
        self.config["execution"]["device"] = "gpu"
        self.write_config()
        with self.assertRaisesRegex(ConfigError, "execution.device"):
            self.load()

    def test_invalid_sampling_and_validation_types_are_rejected(self) -> None:
        self.config["execution"]["frame_sampling"] = 0
        self.write_config()
        with self.assertRaisesRegex(ConfigError, "frame_sampling"):
            self.load()

        self.config["execution"]["frame_sampling"] = 1
        self.config["validation"]["compare_results"] = "true"
        self.write_config()
        with self.assertRaisesRegex(ConfigError, "compare_results"):
            self.load()

    def test_reports_directory_cannot_escape_project_reports(self) -> None:
        self.config["output"]["reports_directory"] = "/tmp/outside-reports"
        self.write_config()
        with self.assertRaisesRegex(ConfigError, "must remain inside"):
            self.load()

    def test_malformed_yaml_is_reported(self) -> None:
        self.config_path.write_text("project: [unterminated\n", encoding="utf-8")
        with self.assertRaisesRegex(ConfigError, "Invalid YAML"):
            self.load()


class TestSkippedParityReport(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_comparison_skip_is_not_reported_as_pass(self) -> None:
        manifest = {
            "video": {
                "path": "/input/video.mp4",
                "width": 640,
                "height": 480,
                "fps": 30,
                "reported_frame_count": 1,
                "processed_frames": 1,
            },
            "model": {"path": "/input/model.pt"},
            "device": "cpu",
            "python": {"version": "test", "torch": "test", "ultralytics": "test"},
        }
        test_results = {
            "python_tests": "SKIPPED",
            "cpp_tests": "PASS",
            "synthetic_tests": "SKIPPED",
        }
        report = build_skipped_report(manifest, test_results, "test compiler")
        markdown = markdown_report(report, manifest)
        self.assertEqual(report["verdict"], "SKIPPED")
        self.assertIn("**Verdict: SKIPPED**", markdown)
        self.assertEqual(report["results"]["python_tests"], "SKIPPED")
        self.assertEqual(report["results"]["cpp_tests"], "PASS")
        self.assertTrue(
            all(
                report["results"][key] == "SKIPPED"
                for key in (
                    "frame_comparisons",
                    "event_comparisons",
                    "counting_comparisons",
                    "daily_reporting",
                    "polygon_comparison",
                )
            )
        )

    def test_writer_creates_json_and_markdown_with_skipped_verdict(self) -> None:
        manifest_path = self.root / "manifest.json"
        test_results_path = self.root / "test_results.json"
        report_json = self.root / "parity_report.json"
        report_md = self.root / "parity_report.md"
        manifest_path.write_text(
            json.dumps(
                {
                    "video": {
                        "path": "video.mp4",
                        "width": 640,
                        "height": 480,
                        "fps": 30,
                        "reported_frame_count": 1,
                        "processed_frames": 1,
                    },
                    "model": {"path": "model.pt"},
                    "device": "cpu",
                    "python": {
                        "version": "test",
                        "torch": "test",
                        "ultralytics": "test",
                    },
                }
            ),
            encoding="utf-8",
        )
        test_results_path.write_text(
            json.dumps(
                {
                    "python_tests": "SKIPPED",
                    "cpp_tests": "SKIPPED",
                    "synthetic_tests": "SKIPPED",
                }
            ),
            encoding="utf-8",
        )
        with patch(
            "sys.argv",
            [
                "write_skipped_parity_report.py",
                "--manifest",
                str(manifest_path),
                "--test-results",
                str(test_results_path),
                "--report-json",
                str(report_json),
                "--report-md",
                str(report_md),
            ],
        ):
            self.assertEqual(write_skipped_report(), 0)
        self.assertEqual(json.loads(report_json.read_text())["verdict"], "SKIPPED")
        self.assertIn("**Verdict: SKIPPED**", report_md.read_text())


if __name__ == "__main__":
    unittest.main()
