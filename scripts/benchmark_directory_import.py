#!/usr/bin/env python3
"""Benchmark read-only directory scans using one disposable catalog and runner."""

from __future__ import annotations

import argparse
from collections import Counter
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import tempfile
import time

from benchmark_support import LocalBackendBenchmark, isolated_environment, percentile, uuid7


SUPPORTED_EXTENSIONS = {".jpg", ".jpeg", ".png", ".gif", ".webp"}


def candidate_files(roots: list[Path]) -> list[Path]:
    result: set[Path] = set()
    for root in roots:
        for directory, names, files in os.walk(root, followlinks=False):
            names[:] = [name for name in names if not (Path(directory) / name).is_symlink()]
            for name in files:
                path = Path(directory) / name
                if path.suffix.lower() in SUPPORTED_EXTENSIONS and path.is_file() and not path.is_symlink():
                    result.add(path.resolve())
    return sorted(result, key=lambda path: path.as_posix())


def display_relative(path: Path, roots: list[Path]) -> str:
    for root in roots:
        if path == root or path.is_relative_to(root):
            return f"{root.name}/{path.relative_to(root).as_posix()}"
    return path.name


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("roots", nargs="+", type=Path)
    parser.add_argument("--backend", type=Path, default=Path("build/tagger_local_backend"))
    parser.add_argument("--timeout", type=float, default=900.0)
    parser.add_argument("--passes", type=int, default=1,
                        help="Scan each root N times in the same process and temporary catalog.")
    parser.add_argument("--output", type=Path, help="Also write the JSON report to this file.")
    parser.add_argument("--catalog-snapshot", type=Path,
                        help="Export final catalog values for A/B comparison (no absolute source paths).")
    return parser.parse_args()


def snapshot_source(path: Path, roots: list[Path]) -> str:
    for index, root in enumerate(roots, start=1):
        if path.is_relative_to(root):
            return f"source-{index}/{path.relative_to(root).as_posix()}"
    raise RuntimeError("catalog contains an asset outside the selected source roots")


def read_catalog(database: Path, roots: list[Path]) -> tuple[dict, list[dict], set[Path]]:
    # sqlite's connection context manager only commits/rolls back. Explicitly
    # close even on exceptions so TemporaryDirectory can remove files on Windows.
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as connection:
        connection.row_factory = sqlite3.Row
        rows = connection.execute("SELECT * FROM images ORDER BY id").fetchall()
        assets: dict[int, list[dict]] = {}
        persisted_paths: set[Path] = set()
        for asset in connection.execute(
            "SELECT image_id,uuid,normalized_path,availability FROM image_assets "
            "WHERE provider='desktop_path' ORDER BY normalized_path"
        ):
            path = Path(asset["normalized_path"])
            persisted_paths.add(path)
            assets.setdefault(asset["image_id"], []).append({
                "source": snapshot_source(path, roots),
                "uuid": asset["uuid"],
                "availability": asset["availability"],
            })
        swatches: dict[int, list[dict]] = {}
        for row in connection.execute("SELECT * FROM image_color_swatches ORDER BY image_id,rank"):
            value = dict(row)
            swatches.setdefault(value.pop("image_id"), []).append(value)
        memberships: dict[int, list[str]] = {}
        for row in connection.execute(
            "SELECT ci.image_id,c.name FROM collection_images ci "
            "JOIN collections c ON c.id=ci.collection_id ORDER BY ci.image_id,c.name"
        ):
            memberships.setdefault(row[0], []).append(row[1])
        metadata_fields = (
            "mime_type", "file_size", "width", "height", "orientation", "has_alpha",
            "frame_count", "modified_at", "availability",
        )
        color_fields = (
            "primary_oklab_l", "primary_oklab_a", "primary_oklab_b", "hue",
            "saturation", "lightness", "color_bucket", "transparent_ratio",
        )
        records = [{
            "uuid": row["uuid"],
            "assets": assets.get(row["id"], []),
            "metadata": {key: row[key] for key in metadata_fields},
            "primaryColor": {key: row[key] for key in color_fields},
            "swatches": swatches.get(row["id"], []),
            "collections": memberships.get(row["id"], []),
        } for row in rows]
        records.sort(key=lambda record: tuple(asset["source"] for asset in record["assets"]))
        formats = Counter(str(row["mime_type"] or "unknown") for row in rows)
        summary = {
            "importedImages": len(rows),
            "desktopAssets": sum(len(value) for value in assets.values()),
            "sourceFormats": dict(sorted(formats.items())),
            "colorSwatches": sum(len(value) for value in swatches.values()),
        }
        return summary, records, persisted_paths


def compare_catalogs(first: list[dict], current: list[dict]) -> dict[str, bool]:
    def by_source(records: list[dict]) -> dict:
        return {tuple(asset["source"] for asset in row["assets"]): row for row in records}

    before, after = by_source(first), by_source(current)
    same_sources = before.keys() == after.keys() and len(first) == len(current)

    def same_fields(*fields: str) -> bool:
        return same_sources and all(
            all(before[key][field] == after[key][field] for field in fields)
            for key in before
        )

    checks = {
        "imageCountStable": len(first) == len(current),
        "sourcesStable": same_sources,
        "uuidsStable": same_fields("uuid", "assets"),
        "metadataStable": same_fields("metadata"),
        "palettesStable": same_fields("primaryColor", "swatches"),
        "membershipsStable": same_fields("collections"),
    }
    return {**checks, "catalogStable": all(checks.values())}


def write_json(path: Path, value: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True) + "\n",
                    encoding="utf-8")


def main() -> int:
    args = parse_arguments()
    backend = args.backend.resolve(strict=True)
    roots = [root.resolve(strict=True) for root in args.roots]
    if args.timeout <= 0:
        raise SystemExit("--timeout must be positive")
    if args.passes <= 0:
        raise SystemExit("--passes must be positive")
    for original, root in zip(args.roots, roots):
        if not root.is_dir() or original.is_symlink():
            raise SystemExit(f"scan root must be a non-symlink directory: {root}")
    # A report path must never overwrite or introduce a file in the source corpus.
    for output in (args.output, args.catalog_snapshot):
        if output is not None and any(output.resolve().is_relative_to(root) for root in roots):
            raise SystemExit("report and snapshot paths must be outside the source directories")
    if args.output is not None and args.catalog_snapshot is not None:
        if args.output.resolve() == args.catalog_snapshot.resolve():
            raise SystemExit("--output and --catalog-snapshot must use different files")
    candidates = candidate_files(roots)

    with tempfile.TemporaryDirectory(prefix="tagger-import-benchmark-") as raw_root:
        benchmark_root = Path(raw_root)
        database = benchmark_root / "catalog.sqlite3"
        environment = isolated_environment(benchmark_root)
        started = time.perf_counter()
        deadline = started + args.timeout
        passes = []
        first_catalog: list[dict] | None = None
        final_catalog: list[dict] = []
        with LocalBackendBenchmark(backend, database, environment) as runner:
            for pass_index in range(args.passes):
                pass_started = started if pass_index == 0 else time.perf_counter()
                if pass_index:
                    runner.begin_rss_window()
                job_measurements = []
                event_count = 0
                candidate_count = 0
                first_progress: float | None = None
                for scan_root in roots:
                    job_id = uuid7()
                    job_started = time.perf_counter()
                    measurement = runner.run_job(
                        "directories.scan",
                        {
                            "schemaVersion": 1,
                            "id": job_id,
                            "root": str(scan_root),
                            "collectionId": None,
                            "createdAt": int(time.time() * 1000),
                        },
                        job_id,
                        deadline - time.perf_counter(),
                    )
                    job_measurements.append(round(measurement.total_seconds * 1000, 3))
                    event_count += measurement.event_count
                    candidate_count += measurement.total
                    if first_progress is None and measurement.first_progress_seconds is not None:
                        first_progress = job_started - pass_started + measurement.first_progress_seconds
                terminal = time.perf_counter() - pass_started
                initial_rss, peak_rss = runner.initial_rss_bytes, runner.peak_rss_bytes
                summary, final_catalog, persisted_paths = read_catalog(database, roots)
                stability = compare_catalogs(first_catalog, final_catalog) if first_catalog is not None else None
                if first_catalog is None:
                    first_catalog = final_catalog
                unpersisted = [path for path in candidates if path not in persisted_paths]
                passes.append({
                    "pass": pass_index + 1,
                    "phase": "initial-import" if pass_index == 0 else "unchanged-rescan",
                    "candidateFiles": candidate_count,
                    **summary,
                    "unpersistedCandidates": len(unpersisted),
                    "unpersistedFiles": [display_relative(path, roots) for path in unpersisted[:20]],
                    "totalMilliseconds": round(terminal * 1000, 3),
                    "firstProgressMilliseconds": round(first_progress * 1000, 3) if first_progress is not None else None,
                    "imagesPerSecond": round(summary["importedImages"] / terminal, 3),
                    "jobCount": len(job_measurements),
                    "jobMillisecondsP50": percentile(job_measurements, 0.50),
                    "jobMillisecondsP95": percentile(job_measurements, 0.95),
                    "eventCount": event_count,
                    "sidecarInitialRssBytes": initial_rss,
                    "sidecarPeakRssBytes": peak_rss,
                    "stabilityAgainstFirstPass": stability,
                })

        # Legacy top-level timing/count fields continue to describe the first scan.
        result = {
            "schemaVersion": 1,
            "roots": [root.name for root in roots],
            **{key: value for key, value in passes[0].items()
               if key not in ("pass", "phase", "stabilityAgainstFirstPass")},
            "catalogBytes": database.stat().st_size,
            "passCount": args.passes,
            "passes": passes,
            "firstProgressMeaning": "first job.updated with completed > 0; not GUI first paint",
            "rssMetric": "WorkingSetSize" if os.name == "nt" else "VmRSS",
        }
        if args.catalog_snapshot is not None:
            write_json(args.catalog_snapshot, {
                "schemaVersion": 1,
                "sourcePathPolicy": "source-N/relative-path; absolute roots omitted",
                "comparisonNote": "UUIDs must remain stable across passes; independent catalogs create different UUIDs.",
                "images": final_catalog,
            })
        if args.output is not None:
            write_json(args.output, result)
        print(json.dumps(result, separators=(",", ":"), sort_keys=True))
    return 0 if all(
        entry["stabilityAgainstFirstPass"] is None
        or entry["stabilityAgainstFirstPass"]["catalogStable"] for entry in passes
    ) else 2


if __name__ == "__main__":
    raise SystemExit(main())
