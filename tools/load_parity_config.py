"""Load, validate, and resolve the recorded-video parity YAML configuration."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
from typing import Any

try:
    import yaml
except ImportError:
    yaml = None


class ConfigError(ValueError):
    """Raised when the parity YAML configuration is invalid."""


def _mapping(value: Any, label: str) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise ConfigError(f"{label} must be a YAML mapping.")
    return value


def _keys(
    value: dict[str, Any],
    required: set[str],
    label: str,
) -> None:
    missing = sorted(required - value.keys())
    unknown = sorted(str(key) for key in value.keys() - required)
    if missing:
        raise ConfigError(f"{label}.{missing[0]} is required.")
    if unknown:
        raise ConfigError(f"{label}.{unknown[0]} is not a supported setting.")


def _string(value: Any, label: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise ConfigError(f"{label} must be a non-empty string.")
    if any(character in value for character in ("\0", "\n", "\r")):
        raise ConfigError(f"{label} cannot contain control characters.")
    return value.strip()


def _path(value: Any, label: str, base: Path) -> str:
    path_text = _string(value, label)
    path = Path(path_text).expanduser()
    if not path.is_absolute():
        path = base / path
    return str(path.resolve(strict=False))


def _video_path(value: Any, label: str, base: Path) -> str:
    path_text = _string(value, label)
    path = Path(path_text)
    if path.is_absolute():
        return path_text
    return str((base / path).resolve(strict=False))


def _video_paths(value: Any, base: Path) -> str | list[str]:
    if isinstance(value, str):
        return _video_path(value, "input.video", base)
    if not isinstance(value, list) or not value:
        raise ConfigError(
            "input.video must be a non-empty string or a non-empty list of strings."
        )
    return [
        _video_path(item, f"input.video[{index}]", base)
        for index, item in enumerate(value)
    ]


def _boolean(value: Any, label: str) -> bool:
    if type(value) is not bool:
        raise ConfigError(f"{label} must be true or false.")
    return value


def _integer(value: Any, label: str, minimum: int) -> int:
    if type(value) is not int or value < minimum:
        raise ConfigError(f"{label} must be an integer >= {minimum}.")
    return value


def load_config(
    config_path: Path,
    cpp_root: Path,
    caller_dir: Path,
    overrides: dict[str, Any] | None = None,
) -> dict[str, Any]:
    if yaml is None:
        raise ConfigError(
            "PyYAML is required to read parity_config.yaml. Install it with "
            "`python3 -m pip install PyYAML` or from the Python project's "
            "requirements.txt."
        )

    actual_cpp_root = cpp_root.expanduser().resolve(strict=False)
    try:
        with config_path.expanduser().open("r", encoding="utf-8") as handle:
            raw = yaml.safe_load(handle)
    except FileNotFoundError as exc:
        raise ConfigError(f"Configuration file does not exist: {config_path}") from exc
    except yaml.YAMLError as exc:
        raise ConfigError(f"Invalid YAML in {config_path}: {exc}") from exc

    root = _mapping(raw, "configuration")
    _keys(
        root,
        {"project", "input", "configuration", "execution", "output", "validation"},
        "configuration",
    )
    project = _mapping(root["project"], "project")
    _keys(project, {"python_root", "cpp_root"}, "project")
    inputs = _mapping(root["input"], "input")
    _keys(inputs, {"video", "weights"}, "input")
    paths = _mapping(root["configuration"], "configuration")
    _keys(paths, {"python_config", "cpp_config"}, "configuration")
    execution = _mapping(root["execution"], "execution")
    _keys(execution, {"device", "max_frames", "frame_sampling"}, "execution")
    output = _mapping(root["output"], "output")
    _keys(
        output,
        {"reports_directory", "preserve_previous_runs"},
        "output",
    )
    validation = _mapping(root["validation"], "validation")
    _keys(
        validation,
        {
            "run_python_tests",
            "run_cpp_tests",
            "run_synthetic_parity_tests",
            "compare_results",
        },
        "validation",
    )

    declared_cpp_root = Path(
        _path(project["cpp_root"], "project.cpp_root", actual_cpp_root)
    )
    if declared_cpp_root != actual_cpp_root:
        raise ConfigError(
            "project.cpp_root must identify this project directory: "
            f"{actual_cpp_root} (configured: {declared_cpp_root})."
        )

    options = overrides or {}
    configured_python_root = _path(
        options.get("python_root", project["python_root"]),
        "project.python_root",
        caller_dir if "python_root" in options else actual_cpp_root,
    )
    python_root = Path(configured_python_root)
    video = _video_paths(
        options.get("video", inputs["video"]),
        caller_dir if "video" in options else actual_cpp_root,
    )
    weights = _path(
        options.get("weights", inputs["weights"]),
        "input.weights",
        caller_dir if "weights" in options else actual_cpp_root,
    )
    python_config = _path(
        options.get("python_config", paths["python_config"]),
        "configuration.python_config",
        caller_dir if "python_config" in options else python_root,
    )
    cpp_config = _path(
        options.get("cpp_config", paths["cpp_config"]),
        "configuration.cpp_config",
        actual_cpp_root,
    )
    reports_directory = Path(
        _path(
            options.get("reports_directory", output["reports_directory"]),
            "output.reports_directory",
            actual_cpp_root,
        )
    )
    reports_root = (actual_cpp_root / "reports").resolve(strict=False)
    try:
        reports_directory.relative_to(reports_root)
    except ValueError as exc:
        raise ConfigError(
            "output.reports_directory must remain inside "
            f"{reports_root}: {reports_directory}."
        ) from exc

    device = _string(
        options.get("device", execution["device"]),
        "execution.device",
    )
    if device not in {"cpu", "cuda"}:
        raise ConfigError("execution.device must be either 'cpu' or 'cuda'.")
    max_frames = _integer(
        options.get("max_frames", execution["max_frames"]),
        "execution.max_frames",
        0,
    )
    frame_sampling = _integer(
        options.get("frame_sampling", execution["frame_sampling"]),
        "execution.frame_sampling",
        1,
    )
    preserve_previous_runs = _boolean(
        output["preserve_previous_runs"],
        "output.preserve_previous_runs",
    )
    if not preserve_previous_runs:
        raise ConfigError(
            "output.preserve_previous_runs must be true; the runner never "
            "deletes previous report directories."
        )
    validated_switches = {
        name: _boolean(value, f"validation.{name}")
        for name, value in validation.items()
    }

    return {
        "project": {
            "python_root": configured_python_root,
            "cpp_root": str(actual_cpp_root),
        },
        "input": {"video": video, "weights": weights},
        "configuration": {
            "python_config": python_config,
            "cpp_config": cpp_config,
        },
        "execution": {
            "device": device,
            "max_frames": max_frames,
            "frame_sampling": frame_sampling,
        },
        "output": {
            "reports_directory": str(reports_directory),
            "preserve_previous_runs": preserve_previous_runs,
        },
        "validation": validated_switches,
    }


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--cpp-root", required=True, type=Path)
    parser.add_argument("--caller-dir", required=True, type=Path)
    parser.add_argument("--video")
    parser.add_argument("--weights")
    parser.add_argument("--python-config")
    parser.add_argument("--cpp-config")
    parser.add_argument("--python-root")
    parser.add_argument("--device")
    parser.add_argument("--max-frames", type=int)
    parser.add_argument("--frame-sampling", type=int)
    parser.add_argument("--reports-directory")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    overrides = {
        "video": args.video,
        "weights": args.weights,
        "python_config": args.python_config,
        "cpp_config": args.cpp_config,
        "python_root": args.python_root,
        "device": args.device,
        "max_frames": args.max_frames,
        "frame_sampling": args.frame_sampling,
        "reports_directory": args.reports_directory,
    }
    active_overrides = {
        key: value for key, value in overrides.items() if value is not None
    }
    try:
        config = load_config(
            args.config,
            args.cpp_root,
            args.caller_dir,
            active_overrides,
        )
        json.dump(config, sys.stdout, ensure_ascii=False)
        sys.stdout.write("\n")
        return 0
    except ConfigError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
