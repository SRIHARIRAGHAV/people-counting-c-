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


def detection(track_id: int, y: float, confidence: float = 0.9) -> dict:
    return {
        "track_id": track_id,
        "class_id": 0,
        "confidence": confidence,
        "hit_count": 1,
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

    def run_pipeline(
        self,
        frames: list[dict],
    ) -> tuple[subprocess.CompletedProcess[str], dict, dict, dict]:
        fixture, manifest, python_config, cpp_config = self.write_files(frames)
        python_results = self.root / "python-results.json"
        cpp_results = self.root / "cpp-results.json"
        report_json = self.root / "report.json"
        report_md = self.root / "report.md"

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

        cpp_run = subprocess.run(
            [
                str(self.replay),
                "--fixture",
                str(fixture),
                "--manifest",
                str(manifest),
                "--cpp-config",
                str(cpp_config),
                "--output",
                str(cpp_results),
            ],
            cwd=CPP_ROOT,
            text=True,
            capture_output=True,
            check=False,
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
            ],
            cwd=CPP_ROOT,
            text=True,
            capture_output=True,
            check=False,
        )
        if comparison.returncode != 0:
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
