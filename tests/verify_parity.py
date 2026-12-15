"""Execute the deterministic Python half of the shared C++ parity fixture."""
from __future__ import annotations

import json
import os
from pathlib import Path
import sys

TEST_DIR = Path(__file__).resolve().parent
REFERENCE = Path(
    os.environ.get(
        "PEOPLE_COUNTING_REFERENCE",
        TEST_DIR.parent.parent / "people-counting",
    )
).resolve()
if not REFERENCE.is_dir():
    raise SystemExit(f"Python reference missing: {REFERENCE}")
sys.path.insert(0, str(REFERENCE))

from counting.line_counter import LineCounter
from tracking.bytetrack_manager import Track


with (TEST_DIR / "parity_config.json").open("r", encoding="utf-8") as handle:
    config_document = json.load(handle)
with (TEST_DIR / "parity_vectors.json").open("r", encoding="utf-8") as handle:
    vectors = json.load(handle)

camera = next(
    item for item in config_document["cameras"] if item["camera_id"] == "parity-line"
)
python_config = {
    "counting": {
        "camera_id": camera["camera_id"],
        "line": camera["line"],
        "entry_direction": camera["entry_direction"],
        "exit_direction": camera["exit_direction"],
        "crossing_confirmation_frames": camera["line"]["crossing_confirmation_frames"],
        "dead_zone": camera["line"]["dead_zone"],
        "lost_track_frames": camera["line"]["lost_track_frames"],
        "duplicate_prevention_enabled": camera["duplicate_prevention"]["enabled"],
        "duplicate_cooldown_seconds": camera["duplicate_prevention"]["cooldown_seconds"],
        "persistence_path": ":memory:",
    }
}

counter = LineCounter(python_config, REFERENCE)
observed = []
for frame in vectors["line"]:
    track_id = int(frame["track_id"])
    y = float(frame["y"])
    events = counter.process_tracks(
        [Track(track_id, (40.0, y, 60.0, y + 20.0), 0.9)]
    )
    observed.extend(event["event_type"] for event in events)

assert observed == ["ENTRY", "EXIT"], observed
assert counter.total_entries == 1, counter.total_entries
assert counter.total_exits == 1, counter.total_exits
assert counter.current_occupancy == 0, counter.current_occupancy
counter.occupancy.close()
print("python parity vectors: PASS")
