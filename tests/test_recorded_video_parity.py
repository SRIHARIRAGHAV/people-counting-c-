"""Deterministic tests for the recorded-video parity pipeline."""

from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CPP_ROOT = Path(__file__).resolve().parents[1]
PYTHON_ROOT = CPP_ROOT.parent / "people-counting"
PYTHON_REPLAY = PYTHON_ROOT / "tools" / "replay_tracking_fixture.py"
COMPARE = CPP_ROOT / "tools" / "compare_parity.py"


class TestParityRunnerManifestFilename(unittest.TestCase):
    def test_runners_reference_the_exported_manifest_path(self) -> None:
        fixture_path = Path("tracking_fixture.jsonl")
        expected_manifest = fixture_path.with_suffix(".manifest.json")
        self.assertEqual(expected_manifest.name, "tracking_fixture.manifest.json")

        bash_runner = (CPP_ROOT / "scripts" / "run_parity_validation.sh").read_text(
            encoding="utf-8"
        )
        powershell_runner = (
            CPP_ROOT / "scripts" / "run_parity_validation.ps1"
        ).read_text(encoding="utf-8")
        exporter = (
            PYTHON_ROOT / "tools" / "export_tracking_fixture.py"
        ).read_text(encoding="utf-8")

        self.assertIn(
            'MANIFEST="$RUN_DIR/tracking_fixture.manifest.json"',
            bash_runner,
        )
        self.assertNotIn('cp "$FIXTURE.manifest.json"', bash_runner)
        self.assertIn(
            '$Manifest = Join-Path $RunDir "tracking_fixture.manifest.json"',
            powershell_runner,
        )
        self.assertNotIn('Copy-Item "$fixture.manifest.json"', powershell_runner)
        self.assertIn(
            'output_path.with_suffix(".manifest.json")',
            exporter,
        )


def detection(
    track_id: int,
    y: float,
    confidence: float = 0.9,
    hit_count: int = 1,
) -> dict:
    return {
        "track_id": track_id,
        "class_id": 0,
        "confidence": confidence,
        "hit_count": hit_count,
        "bbox": {"x1": 40.0, "y1": y, "x2": 60.0, "y2": y + 20.0},
    }


def frame(
    camera_id: str,
    frame_index: int,
    timestamp_ms: int,
    detections: list[dict],
) -> dict:
    return {
        "schema_version": 1,
        "camera_id": camera_id,
        "frame_index": frame_index,
        "timestamp_ms": timestamp_ms,
        "frame_width": 100,
        "frame_height": 100,
        "detections": detections,
    }


class TestRecordedVideoParity(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.replay = Path(
            os.environ.get(
                "PEOPLE_COUNTING_REPLAY",
                CPP_ROOT / "build" / "people_counting_replay",
            )
        ).resolve()
        if not self.replay.is_file():
            self.skipTest(f"C++ replay executable not found: {self.replay}")

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def write_files(self, frames: list[dict]) -> tuple[Path, Path, Path, Path]:
        fixture = self.root / "fixture.jsonl"
        manifest = self.root / "manifest.json"
        python_config = self.root / "python.yaml"
        cpp_config = self.root / "cpp.json"
        fixture.write_text(
            "".join(json.dumps(item, separators=(",", ":")) + "\n" for item in frames),
            encoding="utf-8",
        )
        manifest.write_text(
            json.dumps(
                {
                    "schema_version": 1,
                    "exporter_version": "test",
                    "video": {
                        "path": "synthetic.mp4",
                        "width": 100,
                        "height": 100,
                        "fps": 10.0,
                        "reported_frame_count": len(frames),
                        "processed_frames": len(frames),
                        "frame_sampling": 1,
                        "max_frames": 0,
                    },
                    "model": {"path": "synthetic.pt", "sha256": "0" * 64},
                    "device": "cpu",
                    "python": {
                        "version": "test",
                        "torch": "test",
                        "ultralytics": "test",
                    },
                    "tracking_config": {"enabled": True},
                    "counting_config": {},
                    "camera_ids": ["camera-a", "camera-b"],
                }
            ),
            encoding="utf-8",
        )
        python_config.write_text(
            "counting:\n"
            "  camera_id: camera-a\n"
            "  line:\n"
            "    point_a: [0, 50]\n"
            "    point_b: [100, 50]\n"
            "  entry_direction: a_to_b\n"
            "  exit_direction: b_to_a\n"
            "  crossing_confirmation_frames: 1\n"
            "  duplicate_cooldown_seconds: 0\n"
            "  lost_track_frames: 2\n"
            "  persistence_path: ':memory:'\n"
            "tracking:\n"
            "  enabled: true\n"
            "  track_buffer: 2\n",
            encoding="utf-8",
        )
        cpp_config.write_text(
            json.dumps(
                {
                    "persistence_path": "",
                    "tracking": {"enabled": True},
                    "cameras": [
                        {
                            "camera_id": camera_id,
                            "line": {
                                "point_a": [0, 50],
                                "point_b": [100, 50],
                                "crossing_confirmation_frames": 1,
                                "lost_track_frames": 2,
                            },
                            "entry_direction": "a_to_b",
                            "exit_direction": "b_to_a",
                            "duplicate_prevention": {
                                "enabled": True,
                                "cooldown_seconds": 0,
                            },
                            "tracking": {"enabled": True},
                        }
                        for camera_id in ("camera-a", "camera-b")
                    ],
                }
            ),
            encoding="utf-8",
        )
        return fixture, manifest, python_config, cpp_config

    def run_cpp_replay(
        self,
        fixture: Path,
        manifest: Path,
        cpp_config: Path,
        output: Path,
    ) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                str(self.replay),
                "--fixture",
                str(fixture),
                "--manifest",
                str(manifest),
                "--cpp-config",
                str(cpp_config),
                "--output",
                str(output),
            ],
            cwd=CPP_ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

    def run_pipeline(
        self,
        frames: list[dict],
        validation_statuses: dict[str, str] | None = None,
    ) -> tuple[subprocess.CompletedProcess[str], dict, dict, dict]:
        fixture, manifest, python_config, cpp_config = self.write_files(frames)
        python_results = self.root / "python-results.json"
        cpp_results = self.root / "cpp-results.json"
        report_json = self.root / "report.json"
        report_md = self.root / "report.md"
        test_results = self.root / "test-results.json"
        test_results.write_text(
            json.dumps(
                validation_statuses
                or {
                    "python_tests": "PASS",
                    "cpp_tests": "PASS",
                    "synthetic_tests": "PASS",
                }
            ),
            encoding="utf-8",
        )

        python_run = subprocess.run(
            [
                sys.executable,
                str(PYTHON_REPLAY),
                "--fixture",
                str(fixture),
                "--manifest",
                str(manifest),
                "--python-config",
                str(python_config),
                "--output",
                str(python_results),
            ],
            cwd=PYTHON_ROOT,
            text=True,
            capture_output=True,
            check=False,
        )
        if python_run.returncode != 0:
            self.fail(python_run.stderr)

        cpp_run = self.run_cpp_replay(
            fixture,
            manifest,
            cpp_config,
            cpp_results,
        )
        if cpp_run.returncode != 0:
            self.fail(cpp_run.stderr)

        comparison = subprocess.run(
            [
                sys.executable,
                str(COMPARE),
                "--python-results",
                str(python_results),
                "--cpp-results",
                str(cpp_results),
                "--manifest",
                str(manifest),
                "--report-json",
                str(report_json),
                "--report-md",
                str(report_md),
                "--test-results",
                str(test_results),
            ],
            cwd=CPP_ROOT,
            text=True,
            capture_output=True,
            check=False,
        )
        if comparison.returncode not in (0, 1):
            self.fail(comparison.stdout + comparison.stderr)
        return (
            comparison,
            json.loads(python_results.read_text(encoding="utf-8")),
            json.loads(cpp_results.read_text(encoding="utf-8")),
            json.loads(report_json.read_text(encoding="utf-8")),
        )

    def test_line_replay_and_camera_isolation(self) -> None:
        frames = [
            frame("camera-a", 0, 1000, [detection(1, 10)]),
            frame("camera-a", 1, 1100, [detection(1, 45)]),
            frame("camera-a", 2, 1200, [detection(1, 46)]),
            frame("camera-a", 3, 1300, []),
            frame("camera-a", 4, 1400, [detection(1, 45)]),
            frame("camera-a", 5, 1500, [detection(1, 10)]),
            frame("camera-a", 6, 1600, [detection(1, 10)]),
            frame("camera-a", 7, 1700, [detection(2, 10)]),
            frame("camera-a", 8, 1800, [detection(2, 45)]),
            frame("camera-b", 9, 1900, [detection(1, 10)]),
            frame("camera-b", 10, 2000, [detection(1, 45)]),
            frame("camera-b", 11, 2100, [detection(3, 10), detection(4, 10)]),
            frame("camera-b", 12, 2200, [detection(3, 45), detection(4, 45)]),
        ]
        _, python_results, cpp_results, report = self.run_pipeline(frames)
        self.assertEqual(report["verdict"], "PASS")
        self.assertEqual(python_results["summary"], cpp_results["summary"])
        self.assertEqual(
            python_results["cameras"]["camera-a"]["total_entries"],
            2,
        )
        self.assertEqual(
            python_results["cameras"]["camera-a"]["total_exits"],
            1,
        )
        self.assertEqual(
            python_results["cameras"]["camera-b"]["total_entries"],
            3,
        )
        self.assertEqual(
            cpp_results["cameras"]["camera-b"]["current_occupancy"],
            3,
        )
        camera_a_report = next(
            item
            for item in report["camera_comparisons"]
            if item["camera_id"] == "camera-a"
        )
        self.assertEqual(camera_a_report["python"]["total_entries"], 2)
        self.assertEqual(camera_a_report["cpp"]["total_entries"], 2)
        self.assertEqual(camera_a_report["python"]["event_count"], 3)
        self.assertEqual(camera_a_report["cpp"]["event_count"], 3)

    def test_empty_event_history_is_serialized(self) -> None:
        fixture, manifest, _, cpp_config = self.write_files(
            [frame("camera-a", 0, 1000, [])]
        )
        cpp_results = self.root / "cpp-results.json"

        result = self.run_cpp_replay(fixture, manifest, cpp_config, cpp_results)

        self.assertEqual(result.returncode, 0, result.stderr)
        replay = json.loads(cpp_results.read_text(encoding="utf-8"))
        self.assertEqual(replay["cameras"]["camera-a"]["events"], [])
        self.assertEqual(
            replay["cameras"]["camera-a"]["historical_daily_summaries"],
            {},
        )
        self.assertEqual(
            replay["cameras"]["camera-b"]["historical_daily_summaries"],
            {},
        )

    def test_exported_frame_uses_manifest_camera_id_when_omitted(self) -> None:
        fixture, manifest, _, cpp_config = self.write_files(
            [frame("camera-a", 0, 1000, [detection(1, 10, hit_count=7)])]
        )
        fixture_record = json.loads(fixture.read_text(encoding="utf-8"))
        fixture_record.pop("camera_id")
        fixture.write_text(json.dumps(fixture_record) + "\n", encoding="utf-8")
        manifest_record = json.loads(manifest.read_text(encoding="utf-8"))
        manifest_record.pop("camera_ids")
        manifest_record["counting_config"] = {"camera_id": "camera-a"}
        manifest.write_text(json.dumps(manifest_record), encoding="utf-8")
        cpp_results = self.root / "cpp-results.json"

        result = self.run_cpp_replay(fixture, manifest, cpp_config, cpp_results)

        self.assertEqual(result.returncode, 0, result.stderr)
        replay = json.loads(cpp_results.read_text(encoding="utf-8"))
        self.assertEqual(replay["frames"][0]["camera_id"], "camera-a")
        self.assertEqual(
            replay["frames"][0]["detections"][0]["hit_count"],
            7,
        )
        self.assertEqual(list(replay["cameras"]), ["camera-a"])

    def test_skipped_validation_is_not_a_pass_verdict(self) -> None:
        _, _, _, report = self.run_pipeline(
            [
                frame("camera-a", 0, 1000, []),
                frame("camera-b", 1, 1100, []),
            ],
            {
                "python_tests": "PASS",
                "cpp_tests": "SKIPPED",
                "synthetic_tests": "PASS",
            },
        )

        self.assertEqual(report["verdict"], "PARTIAL")
        self.assertEqual(report["results"]["cpp_tests"], "SKIPPED")

    def test_missing_required_frame_field_has_context(self) -> None:
        fixture, manifest, _, cpp_config = self.write_files(
            [frame("camera-a", 0, 1000, [])]
        )
        fixture_record = json.loads(fixture.read_text(encoding="utf-8"))
        fixture_record.pop("timestamp_ms")
        fixture.write_text(json.dumps(fixture_record) + "\n", encoding="utf-8")
        result = self.run_cpp_replay(
            fixture,
            manifest,
            cpp_config,
            self.root / "invalid-results.json",
        )

        self.assertNotEqual(result.returncode, 0)
        self.assertIn(str(fixture), result.stderr)
        self.assertIn("line 1 frame 0", result.stderr)
        self.assertIn("missing required field 'timestamp_ms'", result.stderr)
        self.assertIn("expected integer", result.stderr)

    def test_duplicate_and_mixed_ids_are_rejected(self) -> None:
        invalid_cases = [
            [detection(1, 10), detection(1, 20)],
            [detection(1, 10), {"track_id": -1, "class_id": 0, "confidence": 0.9,
                                "bbox": {"x1": 40, "y1": 20, "x2": 60, "y2": 40}}],
            [{"track_id": -7, "class_id": 0, "confidence": 0.9,
              "bbox": {"x1": 40, "y1": 20, "x2": 60, "y2": 40}}],
        ]
        for detections in invalid_cases:
            fixture, manifest, _, cpp_config = self.write_files(
                [frame("camera-a", 0, 1000, detections)]
            )
            result = subprocess.run(
                [
                    str(self.replay),
                    "--fixture",
                    str(fixture),
                    "--manifest",
                    str(manifest),
                    "--cpp-config",
                    str(cpp_config),
                    "--output",
                    str(self.root / "invalid.json"),
                ],
                cwd=CPP_ROOT,
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("ERROR:", result.stderr)


if __name__ == "__main__":
    unittest.main()
