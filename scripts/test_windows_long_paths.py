#!/usr/bin/env python3
"""Exercise a real Windows sidecar with isolated long-path PNGs and catalogs.

Never changes LongPathsEnabled. Ordinary and extended image paths must work
and share catalog identity, including when system long-path policy is disabled.
The catalog-path scenario separately checks an explicit extended argv path.
"""
from __future__ import annotations

import argparse
from contextlib import closing
import ctypes
import hashlib
import json
import os
from pathlib import Path
import queue
import shutil
import sqlite3
import struct
import subprocess
import tempfile
import threading
import time
import winreg
import xml.etree.ElementTree as ET
import zlib


def extended(path: Path) -> str:
    value = str(path.absolute())
    if value.startswith("\\\\?\\"):
        return value
    if value.startswith("\\\\"):
        return "\\\\?\\UNC\\" + value[2:]
    return "\\\\?\\" + value


def embedded_manifest(path: Path) -> str:
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    signatures = {
        "LoadLibraryExW": ([ctypes.c_wchar_p, ctypes.c_void_p, ctypes.c_uint32], ctypes.c_void_p),
        "FindResourceW": ([ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p], ctypes.c_void_p),
        "SizeofResource": ([ctypes.c_void_p, ctypes.c_void_p], ctypes.c_uint32),
        "LoadResource": ([ctypes.c_void_p, ctypes.c_void_p], ctypes.c_void_p),
        "LockResource": ([ctypes.c_void_p], ctypes.c_void_p),
        "FreeLibrary": ([ctypes.c_void_p], ctypes.c_int),
    }
    for name, (arguments, result) in signatures.items():
        getattr(kernel, name).argtypes = arguments
        getattr(kernel, name).restype = result
    # LOAD_LIBRARY_AS_DATAFILE: do not execute the inspected PE or its DLLs.
    module = kernel.LoadLibraryExW(str(path), None, 2)
    if not module:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        resource = kernel.FindResourceW(module, 1, 24)
        if not resource:
            raise ctypes.WinError(ctypes.get_last_error())
        size = kernel.SizeofResource(module, resource)
        data = kernel.LockResource(kernel.LoadResource(module, resource))
        if not data or not size:
            raise ctypes.WinError(ctypes.get_last_error())
        return ctypes.string_at(data, size).decode("utf-8-sig").rstrip("\0")
    finally:
        kernel.FreeLibrary(module)


def fixture_png() -> bytes:
    def chunk(name: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    rows = b"".join(b"\0" + bytes([210, 60, 90, 40, 180, 120, 80, 110, 220]) for _ in range(2))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 3, 2, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def request(number: int, method: str, params: dict) -> dict:
    return {"v": 1, "id": f"00000000-0000-7000-8000-{number:012d}", "method": method, "params": params}


def run_backend(executable: Path, database: str, environment: dict, requests: list[dict],
                wait_for_jobs: tuple[str, ...] = ()) -> dict:
    frames: list[dict] = []
    output: queue.Queue[str | None] = queue.Queue()
    errors: list[str] = []
    with subprocess.Popen(
        [str(executable), "--stdio", "--database", database], cwd=executable.parent, env=environment,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, encoding="utf-8",
    ) as process:
        def read_output() -> None:
            for line in process.stdout:
                output.put(line)
            output.put(None)

        reader = threading.Thread(target=read_output, daemon=True)
        error_reader = threading.Thread(target=lambda: errors.append(process.stderr.read()), daemon=True)
        reader.start()
        error_reader.start()
        try:
            process.stdin.write("".join(json.dumps(value, ensure_ascii=False) + "\n" for value in requests))
            process.stdin.flush()
            remaining = {value["id"] for value in requests}
            jobs = set(wait_for_jobs)
            deadline = time.monotonic() + 45
            while remaining or jobs:
                if time.monotonic() >= deadline:
                    raise TimeoutError("Sidecar requests or jobs timed out")
                try:
                    line = output.get(timeout=0.2)
                except queue.Empty:
                    continue
                if line is None:
                    break
                frame = json.loads(line)
                frames.append(frame)
                remaining.discard(frame.get("id"))
                data = frame.get("data", {})
                if frame.get("event") == "job.updated" and data.get("status") in ("succeeded", "failed", "cancelled"):
                    jobs.discard(data.get("id"))
            process.stdin.close()
            process.wait(timeout=10)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
            reader.join(timeout=5)
            error_reader.join(timeout=5)
        while not output.empty():
            line = output.get_nowait()
            if line is not None and line.strip():
                frames.append(json.loads(line))
        if process.returncode != 0:
            raise RuntimeError(f"Sidecar exited with {process.returncode}: {''.join(errors)}")
        responses = [frame for frame in frames if "id" in frame]
        if sorted(frame["id"] for frame in responses) != sorted(value["id"] for value in requests):
            raise RuntimeError("Sidecar did not return exactly one response for every request")
        if any(frame.get("ok") is not True for frame in responses):
            raise RuntimeError(f"Sidecar RPC failed: {responses}")
        for job in wait_for_jobs:
            states = [frame["data"].get("status") for frame in frames
                      if frame.get("event") == "job.updated" and frame.get("data", {}).get("id") == job]
            if not states or states[-1] != "succeeded":
                raise RuntimeError(f"Sidecar job {job} did not succeed: {states}")
        return {"exitCode": process.returncode, "stderr": "".join(errors), "frames": frames}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sidecar", type=Path, required=True)
    parser.add_argument("--runtime-directory", type=Path, required=True)
    parser.add_argument("--desktop", type=Path, help="Also check the actual desktop PE manifest")
    parser.add_argument("--report", type=Path, required=True)
    options = parser.parse_args()
    if os.name != "nt":
        parser.error("Windows is required")
    sidecar = options.sidecar.resolve(strict=True)
    runtime = options.runtime_directory.resolve(strict=True)
    report: dict = {"schemaVersion": 1, "checks": {}, "scenarios": {}}
    root = Path(tempfile.mkdtemp(prefix="ALICE-long-path-"))
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SYSTEM\CurrentControlSet\Control\FileSystem") as key:
            report["longPathsEnabled"] = bool(winreg.QueryValueEx(key, "LongPathsEnabled")[0])
        for role, path in (("sidecar", sidecar), ("desktop", options.desktop)):
            if path is None:
                continue
            path = path.resolve(strict=True)
            manifest = embedded_manifest(path)
            node = ET.fromstring(manifest.lstrip()).find(".//{http://schemas.microsoft.com/SMI/2016/WindowsSettings}longPathAware")
            report[role] = {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "manifest": manifest}
            report["checks"][role + "ManifestOptIn"] = node is not None and node.text.strip().lower() == "true"
        launch = root / "launch"
        launch.mkdir()
        copied = launch / "alice-gallery.exe"
        shutil.copy2(sidecar, copied)
        for dll in runtime.glob("*.dll"):
            shutil.copy2(dll, launch / dll.name)
        environment = os.environ.copy()
        environment.update({"TAGGER_MODEL_ROOT": str(root / "models"), "APPDATA": str(root),
                            "LOCALAPPDATA": str(root), "TEMP": str(root), "TMP": str(root),
                            "PATH": str(launch) + ";" + os.environ["SystemRoot"] + "\\System32;" + os.environ["SystemRoot"]})
        deep = root / "images"
        while len(str(deep)) < 320:
            deep = deep / ("nested-" + "x" * 25)
        os.makedirs(extended(deep))
        image = deep / "图库-café-📁.png"
        png = fixture_png()
        Path(extended(image)).write_bytes(png)
        # TEMP may contain a short (8.3) user directory on hosted runners.
        # Match the importer's canonical parent, but exercise both original
        # input spellings and compare the entire portable suffix verbatim.
        logical_image = (root.resolve(strict=True) / image.relative_to(root)).as_posix()
        report["expectedLogicalPath"] = logical_image
        report["imagePathLength"] = len(str(image))
        report["imageUtf16Length"] = len(str(image).encode("utf-16-le")) // 2
        database = root / "catalog.sqlite3"
        import_params = {"schemaVersion": 1, "importedAt": 1000}
        requests = [request(1, "health", {}),
                    request(2, "images.importFiles", {**import_params, "paths": [str(image)]}),
                    request(3, "images.importFiles", {**import_params, "paths": [extended(image)]}),
                    request(4, "images.importFiles", {**import_params, "paths": [extended(image)]}),
                    request(5, "images.query", {"schemaVersion": 1, "query": {"sort": {"field": "filename", "direction": "asc"}, "limit": 10}})]
        result = run_backend(copied, str(database), environment, requests)
        report["scenarios"]["longImage"] = result
        report["checks"]["sidecarExit"] = result["exitCode"] == 0
        responses = {value["id"]: value for value in result["frames"] if "id" in value}
        ordinary = responses.get(requests[1]["id"], {}).get("result", {})
        first = responses.get(requests[2]["id"], {}).get("result", {})
        second = responses.get(requests[3]["id"], {}).get("result", {})
        report["checks"]["extendedImport"] = first.get("failed") == 0 and first.get("imported", 0) + first.get("reused", 0) == 1
        report["checks"]["extendedRepeatSameUuid"] = second.get("reused") == 1 and first.get("items", [{}])[0].get("imageId") == second.get("items", [{}])[0].get("imageId")
        report["checks"]["ordinaryImport"] = ordinary.get("imported") == 1 and ordinary.get("failed") == 0
        report["checks"]["ordinaryExtendedSameUuid"] = ordinary.get("items", [{}])[0].get("imageId") is not None and ordinary.get("items", [{}])[0].get("imageId") == first.get("items", [{}])[0].get("imageId")
        with closing(sqlite3.connect(database)) as connection:
            report["catalog"] = {
                "images": connection.execute("SELECT uuid,width,height,file_size FROM images").fetchall(),
                "assets": connection.execute("SELECT uuid,normalized_path,file_identity FROM image_assets").fetchall(),
                "swatches": connection.execute("SELECT COUNT(*) FROM image_color_swatches").fetchone()[0],
                "quickCheck": connection.execute("PRAGMA quick_check").fetchone()[0],
                "foreignKeyCheck": connection.execute("PRAGMA foreign_key_check").fetchall(),
            }
        catalog = report["catalog"]
        report["checks"]["singleImageAndAsset"] = len(catalog["images"]) == len(catalog["assets"]) == 1
        report["checks"]["metadata"] = bool(catalog["images"]) and catalog["images"][0][1:] == (3, 2, len(png)) and catalog["swatches"] > 0
        report["checks"]["catalogIntegrity"] = catalog["quickCheck"] == "ok" and not catalog["foreignKeyCheck"]
        report["checks"]["stableLogicalPath"] = bool(catalog["assets"]) and catalog["assets"][0][1] == logical_image
        query = responses.get(requests[4]["id"], {}).get("result", {}).get("items", [])
        image_id = ordinary.get("items", [{}])[0].get("imageId")
        report["checks"]["querySameUuid"] = len(query) == 1 and query[0].get("imageId") == image_id
        if image_id:
            copies = deep / "copies"
            os.makedirs(extended(copies))
            thumbnail_job = "00000000-0000-7000-8000-000000001000"
            scan_job = "00000000-0000-7000-8000-000000001001"
            ancestor_scan_job = "00000000-0000-7000-8000-000000001002"
            followup = [
                request(20, "images.original.resolve", {"schemaVersion": 1, "imageId": image_id}),
                request(21, "images.preview.fetch", {"schemaVersion": 1, "imageId": image_id}),
                request(22, "images.files.copy", {"schemaVersion": 1, "imageIds": [image_id], "destination": str(copies)}),
                request(23, "thumbnails.create", {"schemaVersion": 1, "id": thumbnail_job, "imageIds": [image_id], "createdAt": 1001}),
            ]
            follow_result = run_backend(copied, str(database), environment, followup, (thumbnail_job,))
            report["scenarios"]["reopenedOriginalPreviewCopyThumbnail"] = follow_result
            follow_responses = {value["id"]: value for value in follow_result["frames"] if "id" in value}
            original = follow_responses.get(followup[0]["id"], {}).get("result", {})
            preview = follow_responses.get(followup[1]["id"], {}).get("result", {})
            report["checks"]["originalLogicalPathAfterRestart"] = original.get("path") == logical_image and original.get("fileSize") == len(png)
            report["checks"]["previewAfterRestart"] = preview.get("width") == 3 and preview.get("height") == 2 and bool(preview.get("base64"))
            report["checks"]["copyToLongDirectory"] = Path(extended(copies / image.name)).read_bytes() == png
            availability = run_backend(copied, str(database), environment, [
                request(24, "images.availability.check", {"schemaVersion": 1, "imageIds": [image_id]}),
            ])
            report["scenarios"]["availabilityBeforeScan"] = availability
            items = next(frame["result"]["items"] for frame in availability["frames"] if "id" in frame)
            report["checks"]["longSourceAvailable"] = items == [{"imageId": image_id, "availability": "available"}]
            report["checks"]["thumbnailDidNotMarkSourceMissing"] = not any(
                frame.get("event") == "image.availability.changed" and frame["data"].get("availability") == "missing"
                for frame in follow_result["frames"]
            )
            # Remove only the copied fixture before scanning; no second image is expected.
            Path(extended(copies / image.name)).unlink()
            scan_result = run_backend(copied, str(database), environment, [
                request(30, "directories.scan", {"schemaVersion": 1, "id": scan_job, "root": str(deep), "collectionId": None, "createdAt": 1002}),
            ], (scan_job,))
            report["scenarios"]["longDirectoryScan"] = scan_result
            report["checks"]["scanSucceeded"] = any(value.get("data", {}).get("id") == scan_job and value["data"].get("status") == "succeeded" and value["data"].get("total") == 1 and value["data"].get("completed") == 1 for value in scan_result["frames"])
            ancestor_result = run_backend(copied, str(database), environment, [
                request(31, "directories.scan", {"schemaVersion": 1, "id": ancestor_scan_job, "root": str(root / "images"), "collectionId": None, "createdAt": 1003}),
            ], (ancestor_scan_job,))
            report["scenarios"]["shortAncestorScan"] = ancestor_result
            report["checks"]["shortAncestorFindsLongImage"] = any(value.get("data", {}).get("id") == ancestor_scan_job and value["data"].get("status") == "succeeded" and value["data"].get("total") == 1 and value["data"].get("completed") == 1 for value in ancestor_result["frames"])
            fetch_result = run_backend(copied, str(database), environment, [
                request(40, "thumbnails.fetch", {"schemaVersion": 1, "imageIds": [image_id]}),
                request(41, "images.query", requests[4]["params"]),
            ])
            report["scenarios"]["thumbnailAndQueryAfterScan"] = fetch_result
            fetched = {value["id"]: value.get("result", {}) for value in fetch_result["frames"] if "id" in value}
            thumbnails = fetched.get(request(40, "", {})["id"], {}).get("items", [])
            report["checks"]["thumbnailAfterRestart"] = len(thumbnails) == 1 and thumbnails[0].get("ready") is True and bool(thumbnails[0].get("base64"))
            scanned = fetched.get(request(41, "", {})["id"], {}).get("items", [])
            report["checks"]["scanReusesUuid"] = len(scanned) == 1 and scanned[0].get("imageId") == image_id
        report["checks"]["sourceUnchanged"] = Path(extended(image)).read_bytes() == png
        long_database = extended(deep / "catalog.sqlite3")
        long_result = run_backend(copied, long_database, environment, [request(10, "health", {})])
        report["scenarios"]["longDatabase"] = long_result
        report["checks"]["extendedDatabase"] = long_result["exitCode"] == 0 and any(frame.get("result", {}).get("status") == "ok" for frame in long_result["frames"])
        # The application should add the OS-only prefix at its filesystem
        # boundary.  Pass the same deep catalog as an ordinary absolute path
        # to exercise a real user-configured data root, rather than relying on
        # callers to manufacture an extended-path argv.
        ordinary_long_database = deep / "ordinary-catalog.sqlite3"
        ordinary_result = run_backend(copied, str(ordinary_long_database), environment, [request(11, "health", {})])
        report["scenarios"]["ordinaryLongDatabase"] = ordinary_result
        report["checks"]["ordinaryDatabase"] = (
            ordinary_result["exitCode"] == 0 and
            any(frame.get("result", {}).get("status") == "ok" for frame in ordinary_result["frames"])
        )
    except Exception as error:
        report["error"] = f"{type(error).__name__}: {error}"
    finally:
        # root is a unique direct child returned by mkdtemp, never user input.
        if root.parent.resolve() != Path(tempfile.gettempdir()).resolve() or not root.name.startswith("ALICE-long-path-"):
            raise RuntimeError("Refusing to clean an unexpected test root")
        shutil.rmtree(extended(root))
        report["checks"]["temporaryRootRemoved"] = not root.exists()
        report["allChecksPass"] = "error" not in report and all(report["checks"].values())
        options.report.parent.mkdir(parents=True, exist_ok=True)
        options.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"allChecksPass": report["allChecksPass"], "checks": report["checks"], "report": str(options.report)}, ensure_ascii=True))
    return 0 if report["allChecksPass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
