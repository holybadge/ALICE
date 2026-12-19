#!/usr/bin/env python3
"""Prepare a strict, installable tagger model package."""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import os
import shutil
import tempfile
from pathlib import Path
from typing import Literal

MaterializeMode = Literal["copy", "hardlink"]


def regular_source(path: Path, role: str) -> Path:
    path = path.expanduser().absolute()
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"{role} must be a regular non-symlink file: {path}")
    return path


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def tag_count(path: Path) -> int:
    with path.open("r", encoding="utf-8", newline="") as stream:
        reader = csv.DictReader(stream)
        required = ["tag_id", "name", "category", "count"]
        if reader.fieldnames != required:
            raise ValueError(
                "vocabulary header must be exactly tag_id,name,category,count"
            )
        count = 0
        for line_number, row in enumerate(reader, start=2):
            if None in row or any(row[field] is None for field in required):
                raise ValueError(f"vocabulary row {line_number} is malformed")
            count += 1
        if count == 0:
            raise ValueError("vocabulary must contain at least one tag")
        return count


def safe_identifier(value: str, role: str) -> str:
    if not value or len(value) > 256 or any(
        not (character.isascii() and (character.isalnum() or character in "._-"))
        for character in value
    ):
        raise ValueError(f"{role} is not a valid identifier")
    return value


def materialize(source: Path, destination: Path, mode: MaterializeMode) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    if mode == "copy":
        shutil.copyfile(source, destination)
    else:
        try:
            os.link(source, destination)
        except OSError as error:
            raise RuntimeError(
                "hardlink materialization requires source and output on the same "
                "filesystem"
            ) from error


def manifest_document(
    *,
    model_id: str,
    vocabulary_id: str,
    semantic_hash: str,
    artifact_hash: str,
    vocabulary_hash: str,
    vocabulary_count: int,
    width: int,
    height: int,
    semantic_filename: str = "model-semantic.onnx",
    artifact_filename: str = "model-artifact.onnx",
    layout: str = "nhwc",
    channel_order: str = "bgr",
    preprocess_version: int = 1,
    fit: str = "containSquare",
    padding: str = "center",
    resize: str = "bicubic",
    rescale: float | None = None,
    mean: list[float] | None = None,
    std: list[float] | None = None,
    output_activation: str = "none",
    general_threshold: float = 0.35,
    character_threshold: float = 0.85,
) -> dict[str, object]:
    preprocess: dict[str, object] = {
        "version": preprocess_version,
        "orientation": "applyExif",
        "alphaComposite": "white",
        "fit": fit,
        "padding": padding,
        "resize": resize,
        "acceptedUploadEncodings": ["image/webp", "image/png"],
    }
    if preprocess_version >= 2:
        preprocess["rescale"] = rescale if rescale is not None else (1.0 / 255.0)
        preprocess["mean"] = mean if mean is not None else [0.5, 0.5, 0.5]
        preprocess["std"] = std if std is not None else [0.5, 0.5, 0.5]

    document: dict[str, object] = {
        "schemaVersion": 1,
        "id": model_id,
        "revision": f"sha256:{semantic_hash}",
        "artifactRevision": f"sha256:{artifact_hash}",
        "files": {
            "semanticModel": semantic_filename,
            "sourceArtifact": artifact_filename,
            "vocabulary": "selected_tags.csv",
        },
        "vocabulary": {
            "id": vocabulary_id,
            "revision": f"sha256:{vocabulary_hash}",
            "tagCount": vocabulary_count,
        },
        "input": {
            "width": width,
            "height": height,
            "layout": layout,
            "tensorType": "float32",
            "channelOrder": channel_order,
        },
        "preprocess": preprocess,
        "categories": {
            "0": {
                "name": "general",
                "threshold": general_threshold,
                "candidateLimit": 64,
                "displayLimit": 8,
                "selection": "topConfidence",
            },
            "4": {
                "name": "character",
                "threshold": character_threshold,
                "candidateLimit": 32,
                "displayLimit": 8,
                "selection": "topConfidence",
            },
            "9": {
                "name": "rating",
                "candidateLimit": 4,
                "displayLimit": 1,
                "selection": "argmax",
            },
        },
    }
    if output_activation != "none":
        document["output"] = {"activation": output_activation}
    return document


def validate_existing(
    target: Path, expected_manifest: bytes, expected_hashes: dict[str, str]
) -> None:
    if target.is_symlink() or not target.is_dir():
        raise RuntimeError(f"existing package target is unsafe: {target}")
    manifest = target / "manifest.json"
    if manifest.is_symlink() or not manifest.is_file():
        raise RuntimeError(f"existing package manifest is missing or unsafe: {manifest}")
    if manifest.read_bytes() != expected_manifest:
        raise RuntimeError(f"existing package manifest conflicts with source: {target}")
    for relative, expected_hash in expected_hashes.items():
        path = target / relative
        if path.is_symlink() or not path.is_file() or sha256_file(path) != expected_hash:
            raise RuntimeError(f"existing package file is damaged: {path}")


def prepare_package(
    *,
    output_root: Path,
    model_id: str,
    semantic_model: Path,
    source_artifact: Path,
    vocabulary: Path,
    vocabulary_id: str,
    width: int,
    height: int,
    mode: MaterializeMode,
    preset: str = "wd-v3",
    layout: str | None = None,
    channel_order: str | None = None,
    preprocess_version: int | None = None,
    fit: str | None = None,
    padding: str | None = None,
    resize: str | None = None,
    output_activation: str | None = None,
    general_threshold: float | None = None,
    character_threshold: float | None = None,
) -> tuple[Path, bool]:
    if not output_root.is_absolute():
        raise ValueError("output root must be an absolute path")
    model_id = safe_identifier(model_id, "model ID")
    vocabulary_id = safe_identifier(vocabulary_id, "vocabulary ID")
    if width <= 0 or height <= 0:
        raise ValueError("input width and height must be positive")
    if preset == "pixai-v0.9":
        resolved_layout = layout or "nchw"
        resolved_channel_order = channel_order or "rgb"
        resolved_preprocess_version = preprocess_version or 2
        resolved_fit = fit or "stretch"
        resolved_resize = resize or "bicubic"
        resolved_output_activation = output_activation or "sigmoid"
        resolved_general_threshold = (
            general_threshold if general_threshold is not None else 0.30
        )
        resolved_character_threshold = (
            character_threshold if character_threshold is not None else 0.85
        )
    else:
        resolved_layout = layout or "nhwc"
        resolved_channel_order = channel_order or "bgr"
        resolved_preprocess_version = preprocess_version or 1
        resolved_fit = fit or "containSquare"
        resolved_resize = resize or "bicubic"
        resolved_output_activation = output_activation or "none"
        resolved_general_threshold = (
            general_threshold if general_threshold is not None else 0.35
        )
        resolved_character_threshold = (
            character_threshold if character_threshold is not None else 0.85
        )

    # Match the runtime's manifest validation; don't generate a package it can't load.
    resolved_padding = padding or ("center" if resolved_fit == "containSquare" else "none")
    resize_contract = (resolved_fit, resolved_padding, resolved_resize)
    supported_contracts = {("containSquare", "center", "bicubic")}
    if resolved_preprocess_version == 2:
        supported_contracts.update({
            ("centerCrop", "none", "bicubic"),
            ("stretch", "none", "bicubic"),
            ("stretch", "none", "bilinear"),
        })
    if resolved_preprocess_version not in {1, 2} or resize_contract not in supported_contracts:
        raise ValueError("unsupported preprocessing fit/padding/resize for this version")

    semantic_model = regular_source(semantic_model, "semantic model")
    source_artifact = regular_source(source_artifact, "source artifact")
    vocabulary = regular_source(vocabulary, "vocabulary")

    semantic_hash = sha256_file(semantic_model)
    artifact_hash = sha256_file(source_artifact)
    vocabulary_hash = sha256_file(vocabulary)
    vocabulary_count = tag_count(vocabulary)
    shared_model = semantic_hash == artifact_hash
    semantic_filename = "model.onnx" if shared_model else "model-semantic.onnx"
    artifact_filename = "model.onnx" if shared_model else "model-artifact.onnx"
    document = manifest_document(
        model_id=model_id,
        vocabulary_id=vocabulary_id,
        semantic_hash=semantic_hash,
        artifact_hash=artifact_hash,
        vocabulary_hash=vocabulary_hash,
        vocabulary_count=vocabulary_count,
        width=width,
        height=height,
        semantic_filename=semantic_filename,
        artifact_filename=artifact_filename,
        layout=resolved_layout,
        channel_order=resolved_channel_order,
        preprocess_version=resolved_preprocess_version,
        fit=resolved_fit,
        padding=resolved_padding,
        resize=resolved_resize,
        output_activation=resolved_output_activation,
        general_threshold=resolved_general_threshold,
        character_threshold=resolved_character_threshold,
    )
    manifest_bytes = (
        json.dumps(document, ensure_ascii=False, separators=(",", ":")) + "\n"
    ).encode("utf-8")
    if shared_model:
        expected_hashes = {
            "model.onnx": semantic_hash,
            "selected_tags.csv": vocabulary_hash,
        }
        sources = {
            "model.onnx": semantic_model,
            "selected_tags.csv": vocabulary,
        }
    else:
        expected_hashes = {
            "model-semantic.onnx": semantic_hash,
            "model-artifact.onnx": artifact_hash,
            "selected_tags.csv": vocabulary_hash,
        }
        sources = {
            "model-semantic.onnx": semantic_model,
            "model-artifact.onnx": source_artifact,
            "selected_tags.csv": vocabulary,
        }

    output_root.mkdir(parents=True, exist_ok=True)
    if output_root.is_symlink() or not output_root.is_dir():
        raise RuntimeError("output root must be a non-symlink directory")
    model_directory = output_root / model_id
    target = model_directory / semantic_hash
    if target.exists() or target.is_symlink():
        validate_existing(target, manifest_bytes, expected_hashes)
        return target, True

    staging_root = Path(tempfile.mkdtemp(prefix=".staging-", dir=output_root))
    try:
        staged_revision = staging_root / model_id / semantic_hash
        staged_revision.mkdir(parents=True)
        for relative, source in sources.items():
            materialize(source, staged_revision / relative, mode)
        (staged_revision / "manifest.json").write_bytes(manifest_bytes)
        validate_existing(staged_revision, manifest_bytes, expected_hashes)

        model_directory.mkdir(exist_ok=True)
        if model_directory.is_symlink() or not model_directory.is_dir():
            raise RuntimeError("model package parent is unsafe")
        try:
            staged_revision.rename(target)
        except OSError:
            if not (target.exists() or target.is_symlink()):
                raise
            validate_existing(target, manifest_bytes, expected_hashes)
            return target, True
        validate_existing(target, manifest_bytes, expected_hashes)
        return target, False
    finally:
        shutil.rmtree(staging_root, ignore_errors=True)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-root", type=Path, required=True)
    parser.add_argument("--model-id", required=True)
    parser.add_argument("--semantic-model", type=Path, required=True)
    parser.add_argument("--source-artifact", type=Path, required=True)
    parser.add_argument("--vocabulary", type=Path, required=True)
    parser.add_argument("--vocabulary-id", required=True)
    parser.add_argument("--width", type=int, default=448)
    parser.add_argument("--height", type=int, default=448)
    parser.add_argument(
        "--preset",
        choices=("wd-v3", "pixai-v0.9"),
        default="wd-v3",
        help="manifest contract preset (wd-v3: NHWC BGR [0,255]; pixai-v0.9: NCHW RGB [-1,1] + sigmoid)",
    )
    parser.add_argument("--layout", choices=("nhwc", "nchw"), default=None)
    parser.add_argument("--channel-order", choices=("bgr", "rgb"), default=None)
    parser.add_argument("--preprocess-version", type=int, choices=(1, 2), default=None)
    parser.add_argument("--fit", choices=("containSquare", "stretch", "centerCrop"), default=None)
    parser.add_argument("--padding", choices=("center", "none"), default=None)
    parser.add_argument("--resize", choices=("bicubic", "bilinear"), default=None)
    parser.add_argument("--output-activation", choices=("none", "sigmoid"), default=None)
    parser.add_argument("--general-threshold", type=float, default=None)
    parser.add_argument("--character-threshold", type=float, default=None)
    parser.add_argument(
        "--materialize",
        choices=("copy", "hardlink"),
        default="copy",
        help="hardlink is development-only and shares source file inodes",
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    target, reused = prepare_package(
        output_root=args.output_root.expanduser().absolute(),
        model_id=args.model_id,
        semantic_model=args.semantic_model,
        source_artifact=args.source_artifact,
        vocabulary=args.vocabulary,
        vocabulary_id=args.vocabulary_id,
        width=args.width,
        height=args.height,
        mode=args.materialize,
        preset=args.preset,
        layout=args.layout,
        channel_order=args.channel_order,
        preprocess_version=args.preprocess_version,
        fit=args.fit,
        padding=args.padding,
        resize=args.resize,
        output_activation=args.output_activation,
        general_threshold=args.general_threshold,
        character_threshold=args.character_threshold,
    )
    print(f"state={'reused' if reused else 'prepared'}")
    print(f"directory={target}")
    print(f"manifest={target / 'manifest.json'}")
    if args.materialize == "hardlink":
        print("warning=hardlink package shares mutable source file inodes")


if __name__ == "__main__":
    main()
