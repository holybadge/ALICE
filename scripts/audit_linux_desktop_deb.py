#!/usr/bin/env python3
"""Audit a final ALICE Debian package, including its staged sidecar."""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from importlib import import_module
from pathlib import Path
from typing import Any, cast

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
_bundle_audit = import_module("scripts.linux_bundle_audit")
audit = _bundle_audit.audit
sha256 = _bundle_audit.sha256


REQUIRED_DEPENDENCIES = {
    "libc6",
    "libgcc-s1",
    "libsqlite3-0",
    "libstdc++6",
    "libwebkit2gtk-4.1-0",
}

REQUIRED_DEPENDENCY_FAMILIES = {
    "GTK 3": re.compile(r"^libgtk-3-0(?:t64)?$"),
    "jsoncpp": re.compile(r"^libjsoncpp\d+(?:t64)?$"),
    "OpenCV core": re.compile(r"^libopencv-core\d+(?:t64)?$"),
    "OpenCV imgcodecs": re.compile(r"^libopencv-imgcodecs\d+(?:t64)?$"),
    "OpenCV imgproc": re.compile(r"^libopencv-imgproc\d+(?:t64)?$"),
    "OpenCV videoio": re.compile(r"^libopencv-videoio\d+(?:t64)?$"),
}


def missing_required_dependencies(dependency_names: list[str]) -> list[str]:
    present = set(dependency_names)
    missing = sorted(REQUIRED_DEPENDENCIES - present)
    for label, pattern in REQUIRED_DEPENDENCY_FAMILIES.items():
        if not any(pattern.match(name) for name in present):
            missing.append(label)
    return missing


def parse_dependencies(value: str) -> list[str]:
    dependencies = []
    for item in value.replace("\n", " ").split(","):
        name = re.split(r"\s|\(", item.strip(), maxsplit=1)[0]
        if name:
            dependencies.append(name)
    return dependencies


def smoke_installed_cli(sidecar: Path, data: Path) -> None:
    # Exercise the installed layout without Tauri or developer loader overrides.
    environment = os.environ.copy()
    environment.pop("LD_LIBRARY_PATH", None)
    environment["TAGGER_MODEL_ROOT"] = str(data / "models")
    environment["TAGGER_THUMBNAIL_ENGINE"] = "opencv"
    environment["XDG_CACHE_HOME"] = str(data / "cache")
    database = data / "catalog.sqlite3"

    def cli(*args: str) -> str:
        result = subprocess.run(
            (str(sidecar), *args), stdin=subprocess.DEVNULL,
            capture_output=True, text=True, env=environment, timeout=15,
        )
        if result.returncode != 0:
            raise ValueError(f"installed CLI {' '.join(args)} failed: {result.stderr.strip()}")
        return result.stdout

    if "alice-gallery --database" not in cli("--help") or database.exists():
        raise ValueError("installed CLI did not show help without opening a catalog")
    base = ("--database", str(database))
    health = json.loads(cli(*base, "health"))
    if not health.get("ok") or not any(
        backend.get("id") == "onnxCpu" and backend.get("available") is True
        for backend in health.get("result", {}).get("inferenceBackends", [])
    ):
        raise ValueError("installed CLI health did not find the CPU backend")
    query = json.loads(cli(*base, "images", "query", "--limit", "1"))
    if not query.get("ok") or query.get("command") != "images query":
        raise ValueError("installed CLI did not complete a catalog query")


def audit_deb(package: Path) -> dict[str, object]:
    if not package.is_file():
        raise ValueError(f"Debian package does not exist: {package}")
    fields = {
        name: subprocess.run(
            ("dpkg-deb", "--field", str(package), name),
            check=True,
            text=True,
            stdout=subprocess.PIPE,
        ).stdout.strip()
        for name in ("Package", "Depends", "Provides", "Replaces", "Conflicts")
    }
    if fields["Package"] != "alice-desktop":
        raise ValueError("Debian package identity must be alice-desktop")
    expected_compatibility = {
        "Provides": "tagger (= 0.1.0)",
        "Replaces": "tagger (<= 0.1.0)",
        "Conflicts": "tagger (<= 0.1.0)",
    }
    for name, expected in expected_compatibility.items():
        if fields[name] != expected:
            raise ValueError(f"Debian package {name} field is incorrect")
    dependency_names = parse_dependencies(fields["Depends"])
    missing = missing_required_dependencies(dependency_names)
    duplicates = sorted(
        name for name in set(dependency_names) if dependency_names.count(name) > 1
    )
    if missing:
        raise ValueError("package dependencies are incomplete: " + ", ".join(missing))
    if duplicates:
        raise ValueError("package dependencies contain duplicates: " + ", ".join(duplicates))

    with tempfile.TemporaryDirectory(prefix="tagger-deb-audit-") as root:
        subprocess.run(
            ("dpkg-deb", "--extract", str(package), root),
            check=True,
            stdout=subprocess.DEVNULL,
        )
        extracted = Path(root)
        sidecar = extracted / "usr/bin/alice-gallery"
        worker = extracted / "usr/bin/tagger_inference_worker"
        if (extracted / "usr/bin/tagger_local_backend").exists():
            raise ValueError("package contains the retired tagger_local_backend executable")
        runtime_candidates = [
            extracted / "usr/lib/ALICE/runtime/lib",
            extracted / "usr/lib/Tagger/runtime/lib",
        ]
        runtime_dir = next(
            (candidate for candidate in runtime_candidates if candidate.is_dir()),
            runtime_candidates[0],
        )
        embedded_manifest_path = runtime_dir / "manifest.json"
        if not embedded_manifest_path.is_file():
            raise ValueError("package is missing its runtime manifest")
        embedded_manifest = json.loads(embedded_manifest_path.read_text(encoding="utf-8"))
        actual = cast(
            dict[str, Any],
            audit(
                sidecar,
                runtime_dir,
                inference_worker=worker,
            ),
        )
        if actual["sidecar"]["loaderSearchPaths"] != ["$ORIGIN/../lib/ALICE/runtime/lib"]:
            raise ValueError("installed CLI cannot locate the private runtime relative to its binary")
        smoke_installed_cli(sidecar, extracted / "cli-smoke")
        crypto = {"libcrypto.so.3": {"libssl3", "libssl3t64"}, "libcrypto.so.4": {"libssl4"}}
        for binary in (actual["sidecar"], actual["inferenceWorker"]):
            if not any(soname in binary["needed"] and names.intersection(dependency_names)
                       for soname, names in crypto.items()):
                raise ValueError("Debian OpenSSL dependency does not match the ELF ABI")
        if embedded_manifest.get("noticeSha256") != actual["noticeSha256"]:
            raise ValueError("packaged notices do not match the runtime manifest")
        expected_sidecar_hash = embedded_manifest.get("sidecar", {}).get("sha256")
        expected_worker_hash = embedded_manifest.get("inferenceWorker", {}).get("sha256")
        expected_runtime_hash = (
            embedded_manifest.get("privateRuntime", [{}])[0].get("sha256")
        )
        if expected_sidecar_hash != sha256(sidecar):
            raise ValueError("packaged sidecar does not match its manifest")
        if expected_worker_hash != sha256(worker):
            raise ValueError("packaged inference worker does not match its manifest")
        runtime = runtime_dir / "libonnxruntime.so.1"
        if expected_runtime_hash != sha256(runtime):
            raise ValueError("packaged ONNX Runtime does not match its manifest")
        forbidden_files = sorted(
            path.name
            for path in extracted.rglob("*")
            if path.is_file()
            and path.name.startswith((
                "libnvinfer", "libcudart", "libonnxruntime_providers_cuda",
                "libonnxruntime_providers_tensorrt",
            ))
        )
        if forbidden_files:
            raise ValueError("package contains GPU runtime libraries: " + ", ".join(forbidden_files))

    return {
        "schemaVersion": 1,
        "package": package.name,
        "bytes": package.stat().st_size,
        "sha256": sha256(package),
        "dependencies": dependency_names,
        "sidecarSha256": actual["sidecar"]["sha256"],
        "workerSha256": actual["inferenceWorker"]["sha256"],
        "noticeSha256": actual["noticeSha256"],
        "runtimeSha256": actual["privateRuntime"][0]["sha256"],
        "health": actual["smoke"]["health"],
        "cli": "ok",
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--deb", type=Path, required=True)
    arguments = parser.parse_args()
    try:
        result = audit_deb(arguments.deb)
    except (OSError, subprocess.SubprocessError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(result, ensure_ascii=True, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
