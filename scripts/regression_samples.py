#!/usr/bin/env python3
"""Create, verify, and resolve the local inference regression sample manifest."""

from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any


DECODER_IDS = (
    "decode-animated-gif",
    "decode-very-large",
    "decode-large-alpha",
    "touhou-wide-rgba",
)


@dataclass(frozen=True)
class RootBinding:
    name: str
    path: Path


def parse_root(value: str) -> RootBinding:
    name, separator, raw_path = value.partition("=")
    if not separator or not name or not raw_path:
        raise argparse.ArgumentTypeError("root must use NAME=PATH")
    return RootBinding(name=name, path=Path(raw_path).expanduser().resolve())


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--manifest",
        type=Path,
        default=Path("tests/regression/samples-v1.json"),
        help="versioned sample manifest",
    )
    parser.add_argument(
        "--root",
        type=parse_root,
        action="append",
        default=[],
        metavar="NAME=PATH",
        help="bind a logical source root; repeat for each root",
    )
    parser.add_argument(
        "--group",
        action="append",
        help="only process these sample groups; repeat to select multiple groups",
    )
    parser.add_argument(
        "--print-paths",
        action="store_true",
        help="print resolved paths after successful verification",
    )
    parser.add_argument(
        "--null",
        action="store_true",
        help="with --print-paths, delimit paths with NUL instead of newline",
    )
    parser.add_argument(
        "--update",
        action="store_true",
        help="refresh checksum and image header metadata in the manifest",
    )
    parser.add_argument(
        "--verify-decoder", type=Path, metavar="BINARY",
        help="verify the four decoder fixtures and run tagger_image_decoder_tests",
    )
    args = parser.parse_args()
    if args.verify_decoder and (args.update or args.group or args.print_paths):
        parser.error("--verify-decoder cannot be combined with --update, --group or --print-paths")
    return args


def load_manifest(path: Path) -> dict[str, Any]:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError as error:
        raise RuntimeError(f"manifest not found: {path}") from error
    except json.JSONDecodeError as error:
        raise RuntimeError(f"invalid manifest JSON: {error}") from error
    if not isinstance(value, dict) or value.get("schemaVersion") != 1:
        raise RuntimeError("unsupported or missing manifest schemaVersion")
    if not isinstance(value.get("samples"), list):
        raise RuntimeError("manifest samples must be an array")
    return value


def bind_roots(manifest: dict[str, Any], bindings: list[RootBinding]) -> dict[str, Path]:
    declared = manifest.get("roots")
    if not isinstance(declared, list) or not all(isinstance(name, str) for name in declared):
        raise RuntimeError("manifest roots must be an array of names")
    roots: dict[str, Path] = {}
    for binding in bindings:
        if binding.name in roots:
            raise RuntimeError(f"duplicate root binding: {binding.name}")
        roots[binding.name] = binding.path
    missing = sorted(set(declared) - roots.keys())
    unknown = sorted(roots.keys() - set(declared))
    if missing:
        raise RuntimeError("missing root bindings: " + ", ".join(missing))
    if unknown:
        raise RuntimeError("unknown root bindings: " + ", ".join(unknown))
    return roots


def safe_sample_path(root: Path, relative_path: str) -> Path:
    if not relative_path or Path(relative_path).is_absolute():
        raise RuntimeError(f"sample path must be relative: {relative_path!r}")
    path = (root / relative_path).resolve()
    if not path.is_relative_to(root):
        raise RuntimeError(f"sample escapes its root: {relative_path!r}")
    return path


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as file:
        while chunk := file.read(1024 * 1024):
            digest.update(chunk)
    return digest.hexdigest()


def image_metadata(path: Path) -> dict[str, Any]:
    try:
        from PIL import Image
    except ImportError as error:
        raise RuntimeError("--update requires Pillow") from error

    old_limit = Image.MAX_IMAGE_PIXELS
    Image.MAX_IMAGE_PIXELS = None
    try:
        with Image.open(path) as image:
            return {
                "width": image.width,
                "height": image.height,
                "mode": image.mode,
                "frames": getattr(image, "n_frames", 1),
                "format": image.format,
            }
    finally:
        Image.MAX_IMAGE_PIXELS = old_limit


def selected_samples(manifest: dict[str, Any], groups: list[str] | None) -> list[dict[str, Any]]:
    requested = set(groups or [])
    samples: list[dict[str, Any]] = []
    seen_ids: set[str] = set()
    for raw_sample in manifest["samples"]:
        if not isinstance(raw_sample, dict):
            raise RuntimeError("every sample must be an object")
        sample_id = raw_sample.get("id")
        group = raw_sample.get("group")
        if not isinstance(sample_id, str) or not sample_id:
            raise RuntimeError("every sample requires a non-empty id")
        if sample_id in seen_ids:
            raise RuntimeError(f"duplicate sample id: {sample_id}")
        seen_ids.add(sample_id)
        if requested and group not in requested:
            continue
        samples.append(raw_sample)
    if requested:
        available = {sample.get("group") for sample in manifest["samples"]}
        unknown = sorted(requested - available)
        if unknown:
            raise RuntimeError("unknown sample groups: " + ", ".join(unknown))
    return samples


def verify_or_update(
    manifest: dict[str, Any], roots: dict[str, Path], samples: list[dict[str, Any]], update: bool
) -> tuple[list[Path], list[str]]:
    paths: list[Path] = []
    errors: list[str] = []
    for sample in samples:
        sample_id = sample["id"]
        root_name = sample.get("root")
        relative_path = sample.get("path")
        if not isinstance(root_name, str) or root_name not in roots:
            errors.append(f"{sample_id}: invalid root {root_name!r}")
            continue
        if not isinstance(relative_path, str):
            errors.append(f"{sample_id}: path must be a string")
            continue
        try:
            path = safe_sample_path(roots[root_name], relative_path)
        except RuntimeError as error:
            errors.append(f"{sample_id}: {error}")
            continue
        if not path.is_file():
            errors.append(f"{sample_id}: file not found: {path}")
            continue
        paths.append(path)
        actual_hash = sha256_file(path)
        if update:
            sample["sha256"] = actual_hash
            sample["bytes"] = path.stat().st_size
            sample["image"] = image_metadata(path)
        elif sample.get("sha256") != actual_hash:
            errors.append(
                f"{sample_id}: checksum mismatch: expected {sample.get('sha256')}, got {actual_hash}"
            )
    return paths, errors


def main() -> int:
    args = parse_args()
    try:
        manifest = load_manifest(args.manifest)
        roots = bind_roots(manifest, args.root)
        samples = selected_samples(manifest, args.group)
        if args.verify_decoder:
            # The C++ test expects GIF, two size-limit fixtures, then wide RGBA.
            by_id = {item["id"]: item for item in samples}
            missing = [key for key in DECODER_IDS if key not in by_id]
            if missing:
                raise RuntimeError("missing decoder samples: " + ", ".join(missing))
            samples = [by_id[key] for key in DECODER_IDS]
        paths, errors = verify_or_update(manifest, roots, samples, args.update)
        if errors:
            raise RuntimeError("\n".join(errors))
        if args.update:
            args.manifest.write_text(
                json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
            )
        print(
            f"Verified {len(paths)} samples from {len(roots)} roots"
            + (" and updated the manifest" if args.update else ""),
            file=sys.stderr,
        )
        if args.verify_decoder:
            return subprocess.run([args.verify_decoder, *paths], check=False).returncode
        if args.print_paths:
            delimiter = "\0" if args.null else "\n"
            sys.stdout.write(delimiter.join(str(path) for path in paths))
            if paths:
                sys.stdout.write(delimiter)
        return 0
    except (RuntimeError, OSError) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
