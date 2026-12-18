#!/usr/bin/env python3
"""Audit and describe the Linux desktop sidecar runtime closure."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
from typing import Iterable


FORBIDDEN_NEEDED_PREFIXES = ("libnvinfer.so", "libcudart.so")
FORBIDDEN_PATH_FRAGMENTS = ("/opt/onnxruntime", "/usr/local/cuda")
SYSTEM_PREFIXES = ("/lib/", "/usr/lib/")
AUDIT_SYSTEM_LIBRARY_DIRS = (
    "/usr/lib/x86_64-linux-gnu",
    "/lib/x86_64-linux-gnu",
    "/usr/lib",
    "/lib",
)


def parse_dynamic_section(output: str) -> tuple[list[str], list[str]]:
    needed = re.findall(r"\(NEEDED\).*?\[(.+?)\]", output)
    search_paths: list[str] = []
    for value in re.findall(r"\((?:RPATH|RUNPATH)\).*?\[(.*?)\]", output):
        search_paths.extend(part for part in value.split(":") if part)
    return needed, search_paths


def parse_ldd(output: str) -> dict[str, str | None]:
    dependencies: dict[str, str | None] = {}
    for raw_line in output.splitlines():
        line = raw_line.strip()
        missing = re.match(r"(\S+) => not found$", line)
        if missing:
            dependencies[missing.group(1)] = None
            continue
        resolved = re.match(r"(\S+) => (/\S+)", line)
        if resolved:
            dependencies[resolved.group(1)] = resolved.group(2)
            continue
        direct = re.match(r"(/\S+) \(", line)
        if direct:
            path = direct.group(1)
            dependencies[Path(path).name] = path
    return dependencies


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run_tool(arguments: Iterable[str], env: dict[str, str] | None = None) -> str:
    return subprocess.run(
        list(arguments),
        check=True,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=env,
    ).stdout


def audit_environment(runtime_dir: Path) -> dict[str, str]:
    environment = os.environ.copy()
    environment["LD_LIBRARY_PATH"] = ":".join(
        (str(runtime_dir.resolve()), *AUDIT_SYSTEM_LIBRARY_DIRS)
    )
    return environment


def smoke_health(sidecar: Path, runtime_dir: Path) -> None:
    request = (
        '{"v":1,"id":"00000000-0001-7000-8000-000000000001",'
        '"method":"health","params":{}}\n'
    )
    with tempfile.TemporaryDirectory(prefix="tagger-linux-bundle-") as root:
        root_path = Path(root)
        environment = audit_environment(runtime_dir)
        for variable, child in (
            ("XDG_DATA_HOME", "data"),
            ("XDG_CACHE_HOME", "cache"),
            ("XDG_CONFIG_HOME", "config"),
            ("XDG_STATE_HOME", "state"),
        ):
            environment[variable] = str(root_path / child)
        process = subprocess.run(
            (str(sidecar), "--stdio", "--database", str(root_path / "catalog.sqlite3")),
            input=request,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=environment,
            timeout=15,
            check=False,
        )
    if process.returncode != 0:
        raise ValueError(
            f"sidecar health smoke exited with {process.returncode}: "
            + process.stderr.strip()
        )
    try:
        response = json.loads(process.stdout.splitlines()[0])
    except (IndexError, json.JSONDecodeError) as error:
        raise ValueError("sidecar health smoke returned invalid JSON") from error
    if not response.get("ok") or response.get("result", {}).get("status") != "ok":
        raise ValueError("sidecar health smoke did not report ok")
    backends = response.get("result", {}).get("inferenceBackends", [])
    if not any(
        isinstance(item, dict)
        and item.get("id") == "onnxCpu"
        and item.get("available") is True
        for item in backends
    ):
        raise ValueError(
            "sidecar health smoke did not load the private ONNX Runtime CPU backend"
        )


def audit_binary(
    binary: Path,
    runtime_dir: Path,
    role: str,
    runtime_needed: list[str],
    runtime_search_paths: list[str],
) -> tuple[dict[str, object], list[dict[str, str]]]:
    if not binary.is_file():
        raise ValueError(f"{role} does not exist: {binary}")
    dynamic = run_tool(("readelf", "-d", str(binary)))
    needed, search_paths = parse_dynamic_section(dynamic)
    forbidden_needed = sorted(
        name
        for name in (*needed, *runtime_needed)
        if name.startswith(FORBIDDEN_NEEDED_PREFIXES)
    )
    forbidden_paths = sorted(
        path
        for path in (*search_paths, *runtime_search_paths)
        if any(fragment in path for fragment in FORBIDDEN_PATH_FRAGMENTS)
    )
    if forbidden_needed:
        raise ValueError(
            f"{role} has forbidden GPU runtime dependencies: "
            + ", ".join(forbidden_needed)
        )
    if forbidden_paths:
        raise ValueError(
            f"{role} has forbidden absolute loader paths: "
            + ", ".join(forbidden_paths)
        )
    pinned_ort = sorted(
        name for name in needed if name.startswith("libonnxruntime.so")
    )
    if pinned_ort:
        raise ValueError(
            f"{role} must load libonnxruntime.so.1 dynamically instead of linking "
            f"an exact symbol-versioned DT_NEEDED dependency: "
            + ", ".join(pinned_ort)
        )

    environment = audit_environment(runtime_dir)
    resolved = parse_ldd(run_tool(("ldd", str(binary)), environment))
    missing = sorted(name for name, path in resolved.items() if path is None)
    if missing:
        raise ValueError(
            f"{role} has unresolved runtime dependencies: " + ", ".join(missing)
        )

    dependencies = []
    for name, path in sorted(resolved.items()):
        assert path is not None
        resolved_path = Path(path).resolve()
        bundled = resolved_path.parent == runtime_dir.resolve()
        dependencies.append(
            {
                "soname": name,
                "source": "private-runtime" if bundled else "system",
            }
        )
        if not bundled and not str(resolved_path).startswith(SYSTEM_PREFIXES):
            raise ValueError(
                f"{role} dependency resolves outside private runtime or system roots: {name}"
            )

    summary = {
        "file": binary.name,
        "bytes": binary.stat().st_size,
        "sha256": sha256(binary),
        "needed": sorted(needed),
        "loaderSearchPaths": search_paths,
    }
    return summary, dependencies


def notice_hashes(runtime_dir: Path) -> dict[str, str]:
    notices = runtime_dir.parent / "notices"
    result = {}
    for name in (
        "LICENSE", "NOTICE", "WINDOWS-ML-EXCEPTION.txt", "frontend.txt", "onnxruntime/LICENSE",
        "onnxruntime/ThirdPartyNotices.txt", "onnxruntime/VERSION_NUMBER",
    ):
        path = notices / name
        if not path.is_file() or not path.read_bytes().strip():
            raise ValueError(f"missing or empty runtime notice: {name}")
        result[name] = sha256(path)
    return result


def audit(
    sidecar: Path,
    runtime_dir: Path,
    inference_worker: Path | None = None,
) -> dict[str, object]:
    runtime = runtime_dir / "libonnxruntime.so.1"
    if not runtime.is_file():
        raise ValueError(f"private ONNX Runtime is missing: {runtime}")

    runtime_needed, runtime_search_paths = parse_dynamic_section(
        run_tool(("readelf", "-d", str(runtime)))
    )
    runtime_resolved = parse_ldd(
        run_tool(("ldd", str(runtime)), audit_environment(runtime_dir))
    )
    runtime_missing = sorted(
        name for name, path in runtime_resolved.items() if path is None
    )
    if runtime_missing:
        raise ValueError(
            "private ONNX Runtime has unresolved dependencies: "
            + ", ".join(runtime_missing)
        )
    for name, path in sorted(runtime_resolved.items()):
        assert path is not None
        resolved_path = Path(path).resolve()
        if (
            resolved_path.parent != runtime_dir.resolve()
            and not str(resolved_path).startswith(SYSTEM_PREFIXES)
        ):
            raise ValueError(
                f"private ONNX Runtime dependency resolves outside system roots: {name}"
            )
    sidecar_summary, dependencies = audit_binary(
        sidecar, runtime_dir, "sidecar", runtime_needed, runtime_search_paths
    )
    worker_summary = None
    if inference_worker is not None:
        worker_summary, _ = audit_binary(
            inference_worker,
            runtime_dir,
            "inference worker",
            runtime_needed,
            runtime_search_paths,
        )

    smoke_health(sidecar, runtime_dir)

    manifest: dict[str, object] = {
        "schemaVersion": 1,
        "platform": "linux-x86_64",
        "noticeSha256": notice_hashes(runtime_dir),
        "sidecar": sidecar_summary,
        "privateRuntime": [
            {
                "file": "lib/libonnxruntime.so.1",
                "bytes": runtime.stat().st_size,
                "sha256": sha256(runtime.resolve()),
                "needed": sorted(runtime_needed),
                "loaderSearchPaths": runtime_search_paths,
            }
        ],
        "resolvedDependencies": dependencies,
        "smoke": {"health": "ok"},
    }
    if worker_summary is not None:
        manifest["inferenceWorker"] = worker_summary
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--sidecar", type=Path, required=True)
    parser.add_argument("--inference-worker", type=Path)
    parser.add_argument("--runtime-dir", type=Path, required=True)
    parser.add_argument("--manifest", type=Path)
    arguments = parser.parse_args()
    try:
        manifest = audit(
            arguments.sidecar,
            arguments.runtime_dir,
            inference_worker=arguments.inference_worker,
        )
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        parser.error(str(error))
    rendered = json.dumps(manifest, ensure_ascii=True, indent=2, sort_keys=True) + "\n"
    if arguments.manifest:
        arguments.manifest.write_text(rendered, encoding="utf-8")
    else:
        print(rendered, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
