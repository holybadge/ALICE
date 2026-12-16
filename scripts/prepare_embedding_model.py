#!/usr/bin/env python3
"""Prepare and install a strict ALICE semantic embedding model package.

Packages an ONNX vision encoder (plus optional ONNX text encoder and HuggingFace
tokenizer.json) into `<model_root>/embeddings/<model_id>/<revision>/` with a
validated `embedding-manifest.json`.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import shutil
import sys
import tempfile
from pathlib import Path
from typing import Any, Literal

MaterializeMode = Literal["copy", "hardlink"]

PRESETS: dict[str, dict[str, Any]] = {
    "siglip2": {
        "maxTokenLength": 64,
        "padToMaxLength": True,
        "normalizeOutput": True,
        "quantization": "fp16",
        "preprocess": {
            "colorOrder": "rgb",
            "resizeMode": "stretchBilinear",
            "mean": [0.5, 0.5, 0.5],
            "std": [0.5, 0.5, 0.5],
            "rescale": 1.0 / 255.0,
        },
    },
    "siglip": {
        "maxTokenLength": 64,
        "padToMaxLength": True,
        "normalizeOutput": True,
        "quantization": "fp16",
        "preprocess": {
            "colorOrder": "rgb",
            "resizeMode": "stretch",
            "mean": [0.5, 0.5, 0.5],
            "std": [0.5, 0.5, 0.5],
            "rescale": 1.0 / 255.0,
        },
    },
    "clip": {
        "maxTokenLength": 77,
        "padToMaxLength": True,
        "normalizeOutput": True,
        "quantization": "fp16",
        "preprocess": {
            "colorOrder": "rgb",
            "resizeMode": "centerCrop",
            "mean": [0.48145466, 0.4578275, 0.40821073],
            "std": [0.26862954, 0.26130258, 0.27577711],
            "rescale": 1.0 / 255.0,
        },
    },
}


def default_model_root() -> Path:
    override = os.environ.get("TAGGER_MODEL_ROOT")
    if override:
        return Path(override).expanduser().absolute()
    if platform.system() == "Windows":
        local_app_data = os.environ.get("LOCALAPPDATA")
        if local_app_data:
            return Path(local_app_data) / "Tagger" / "models"
        return Path.home() / "AppData" / "Local" / "Tagger" / "models"
    xdg_data = os.environ.get("XDG_DATA_HOME")
    if xdg_data:
        return Path(xdg_data) / "tagger" / "models"
    return Path.home() / ".local" / "share" / "tagger" / "models"


def regular_source(path: Path, role: str) -> Path:
    resolved = path.expanduser().absolute()
    if resolved.is_symlink() or not resolved.is_file():
        raise ValueError(f"{role} must be a regular non-symlink file: {resolved}")
    return resolved


def safe_key(value: str, role: str) -> str:
    if not value or len(value) > 160 or any(
        ord(ch) < 0x21 or ord(ch) > 0x7E or ch in ("/", "\\") for ch in value
    ):
        raise ValueError(f"{role} must be 1..160 printable non-slash ASCII characters")
    if value in (".", ".."):
        raise ValueError(f"{role} must not be '.' or '..'")
    return value


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def discover_external_data_sidecars(onnx_path: Path) -> list[Path]:
    """Find companion external tensor data files (e.g. `vision_model.onnx_data`)."""
    candidates = [
        onnx_path.with_name(f"{onnx_path.name}_data"),
        onnx_path.with_name(f"{onnx_path.name}.data"),
    ]
    found: list[Path] = []
    for candidate in candidates:
        if candidate.exists() and not candidate.is_symlink() and candidate.is_file():
            found.append(candidate)
    return found


def materialize(source: Path, destination: Path, mode: MaterializeMode) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    if mode == "copy":
        shutil.copyfile(source, destination)
    else:
        try:
            os.link(source, destination)
        except OSError as error:
            raise RuntimeError(
                "hardlink materialization requires source and output on the same filesystem"
            ) from error


def validate_tokenizer_json(path: Path) -> None:
    try:
        parsed = json.loads(path.read_text(encoding="utf-8"))
    except Exception as error:
        raise ValueError(f"tokenizer file is not valid UTF-8 JSON: {error}") from error
    if not isinstance(parsed, dict) or not isinstance(parsed.get("model"), dict):
        raise ValueError("tokenizer.json must contain a top-level 'model' object")
    model_type = parsed["model"].get("type")
    if model_type not in ("Unigram", "BPE", "WordPiece"):
        raise ValueError(
            f"unsupported tokenizer model.type '{model_type}'; expected Unigram, BPE, or WordPiece"
        )


def prepare_embedding_package(
    *,
    model_root: Path,
    model_id: str,
    vision_model: Path,
    text_model: Path | None = None,
    tokenizer: Path | None = None,
    preset: str = "siglip2",
    display_name: str | None = None,
    revision: str | None = None,
    dimension: int | None = None,
    quantization: str | None = None,
    max_token_length: int | None = None,
    pad_to_max_length: bool | None = None,
    mode: MaterializeMode = "copy",
) -> tuple[Path, bool]:
    safe_key(model_id, "model_id")
    if preset not in PRESETS:
        raise ValueError(f"unknown preset '{preset}'; choose from {sorted(PRESETS)}")

    if (text_model is None) != (tokenizer is None):
        raise ValueError("--text-model and --tokenizer must either both be provided or both omitted")

    vision_src = regular_source(vision_model, "vision_model")
    text_src = regular_source(text_model, "text_model") if text_model else None
    tokenizer_src = regular_source(tokenizer, "tokenizer") if tokenizer else None
    if tokenizer_src is not None:
        validate_tokenizer_json(tokenizer_src)

    vision_sidecars = discover_external_data_sidecars(vision_src)
    text_sidecars = discover_external_data_sidecars(text_src) if text_src else []

    vision_rel = vision_src.name if vision_sidecars else "vision_model.onnx"
    text_rel = (
        (text_src.name if text_sidecars else "text_model.onnx")
        if text_src is not None
        else None
    )
    if text_rel is not None and text_rel == vision_rel:
        raise ValueError(
            f"visionModel and textModel resolve to the same filename '{vision_rel}'; "
            "rename one of the ONNX files when external data sidecars are present"
        )
    tokenizer_rel = "tokenizer.json" if tokenizer_src is not None else None

    if revision is None:
        digest = hashlib.sha256()
        digest.update(sha256_file(vision_src).encode("ascii"))
        for sidecar in vision_sidecars:
            digest.update(sha256_file(sidecar).encode("ascii"))
        if text_src is not None:
            digest.update(sha256_file(text_src).encode("ascii"))
            for sidecar in text_sidecars:
                digest.update(sha256_file(sidecar).encode("ascii"))
        if tokenizer_src is not None:
            digest.update(sha256_file(tokenizer_src).encode("ascii"))
        if preset == "siglip2":
            # Keep vectors indexed with the legacy resize filter in their own revision.
            digest.update(json.dumps(PRESETS[preset]["preprocess"], sort_keys=True).encode("ascii"))
        resolved_revision = digest.hexdigest()
    else:
        resolved_revision = safe_key(revision, "revision")

    preset_cfg = PRESETS[preset]
    resolved_quant = quantization or preset_cfg["quantization"]
    if resolved_quant not in ("fp16", "int8", "fp32"):
        raise ValueError("quantization must be one of: fp16, int8, fp32")

    resolved_max_len = (
        max_token_length if max_token_length is not None else preset_cfg["maxTokenLength"]
    )
    if resolved_max_len <= 0 or resolved_max_len > 4096:
        raise ValueError("max_token_length must be within [1, 4096]")

    resolved_pad = (
        pad_to_max_length if pad_to_max_length is not None else preset_cfg["padToMaxLength"]
    )

    files_obj: dict[str, str] = {"visionModel": vision_rel}
    if text_rel is not None:
        files_obj["textModel"] = text_rel
    if tokenizer_rel is not None:
        files_obj["tokenizer"] = tokenizer_rel

    manifest: dict[str, Any] = {
        "schemaVersion": 1,
        "modelId": model_id,
        "revision": resolved_revision,
        "displayName": display_name.strip() if display_name and display_name.strip() else model_id,
        "files": files_obj,
        "quantization": resolved_quant,
        "maxTokenLength": resolved_max_len,
        "padToMaxLength": resolved_pad,
        "normalizeOutput": preset_cfg["normalizeOutput"],
        "preprocess": preset_cfg["preprocess"],
    }
    if dimension is not None:
        if dimension <= 0 or dimension > 16384:
            raise ValueError("dimension must be within [1, 16384]")
        manifest["dimension"] = dimension

    manifest_bytes = (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode("utf-8")

    embeddings_parent = model_root.expanduser().absolute() / "embeddings" / model_id
    target_dir = embeddings_parent / resolved_revision

    planned_files: list[tuple[Path, str]] = [(vision_src, vision_rel)]
    for sidecar in vision_sidecars:
        planned_files.append((sidecar, sidecar.name))
    if text_src is not None and text_rel is not None:
        planned_files.append((text_src, text_rel))
        for sidecar in text_sidecars:
            planned_files.append((sidecar, sidecar.name))
    if tokenizer_src is not None and tokenizer_rel is not None:
        planned_files.append((tokenizer_src, tokenizer_rel))

    if target_dir.exists():
        existing_manifest = target_dir / "embedding-manifest.json"
        if not existing_manifest.is_file() or existing_manifest.read_bytes() != manifest_bytes:
            raise RuntimeError(
                f"existing embedding package at {target_dir} conflicts or is damaged; refusing to overwrite"
            )
        for src, rel in planned_files:
            dst = target_dir / rel
            if not dst.is_file() or sha256_file(dst) != sha256_file(src):
                raise RuntimeError(
                    f"existing embedding package file {dst} is missing or damaged; refusing to overwrite"
                )
        return target_dir, True

    embeddings_parent.mkdir(parents=True, exist_ok=True)
    staging_dir = Path(tempfile.mkdtemp(prefix=".staging-", dir=embeddings_parent))
    try:
        for src, rel in planned_files:
            materialize(src, staging_dir / rel, mode)
        (staging_dir / "embedding-manifest.json").write_bytes(manifest_bytes)
        staging_dir.rename(target_dir)
    except Exception:
        shutil.rmtree(staging_dir, ignore_errors=True)
        raise

    return target_dir, False


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Install an ONNX semantic embedding model package into ALICE."
    )
    parser.add_argument("--model-id", required=True, help="Logical model ID, e.g. siglip2-base-patch16-224")
    parser.add_argument("--display-name", help="Human-readable label shown in the ALICE UI")
    parser.add_argument("--revision", help="Optional explicit revision key (defaults to content SHA-256)")
    parser.add_argument("--vision-model", required=True, type=Path, help="Path to vision encoder .onnx file")
    parser.add_argument("--text-model", type=Path, help="Optional path to text encoder .onnx file")
    parser.add_argument("--tokenizer", type=Path, help="Optional path to HuggingFace tokenizer.json")
    parser.add_argument(
        "--preset",
        choices=sorted(PRESETS.keys()),
        default="siglip2",
        help="Preprocessing & tokenizer defaults (default: siglip2)",
    )
    parser.add_argument("--dimension", type=int, help="Optional embedding dimension hint")
    parser.add_argument(
        "--quantization",
        choices=["fp16", "int8", "fp32"],
        help="Default SQLite storage quantization (default: fp16)",
    )
    parser.add_argument("--max-token-length", type=int, help="Override max token sequence length")
    parser.add_argument(
        "--no-pad-to-max-length",
        action="store_true",
        help="Disable padding text tokens up to maxTokenLength",
    )
    parser.add_argument(
        "--model-root",
        type=Path,
        default=default_model_root(),
        help="ALICE model root directory (defaults to TAGGER_MODEL_ROOT or platform model dir)",
    )
    parser.add_argument(
        "--materialize",
        choices=["copy", "hardlink"],
        default="copy",
        help="How to place model files into the package directory (default: copy)",
    )

    args = parser.parse_args(argv)
    target, reused = prepare_embedding_package(
        model_root=args.model_root,
        model_id=args.model_id,
        vision_model=args.vision_model,
        text_model=args.text_model,
        tokenizer=args.tokenizer,
        preset=args.preset,
        display_name=args.display_name,
        revision=args.revision,
        dimension=args.dimension,
        quantization=args.quantization,
        max_token_length=args.max_token_length,
        pad_to_max_length=False if args.no_pad_to_max_length else None,
        mode=args.materialize,
    )
    result = {
        "installed": True,
        "reused": reused,
        "packageDir": str(target),
        "manifestPath": str(target / "embedding-manifest.json"),
    }
    print(json.dumps(result, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
