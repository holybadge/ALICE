#!/usr/bin/env python3
"""Benchmark duplicate detection against an isolated catalog copy.

The source catalog is opened read-only. Jobs, candidate groups, exclusions and
fingerprints are changed only in a temporary SQLite backup which is discarded
when the process exits.
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import sqlite3
import tempfile
import time

from benchmark_support import LocalBackendBenchmark, isolated_environment, uuid7


FINGERPRINT_COLUMNS = (
    "content_hash",
    "exact_hash_algorithm",
    "phash",
    "dhash",
    "center_phash",
    "analysis_version",
    "fingerprint_file_size",
    "fingerprint_modified_at",
    "fingerprint_mean",
    "fingerprint_deviation",
    "fingerprint_updated_at",
)


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("--database", type=Path, required=True)
    parser.add_argument("--backend", type=Path, default=Path("build/tagger_local_backend"))
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--count", type=int, default=3565)
    selection.add_argument("--all", action="store_true")
    parser.add_argument("--path-root", action="append", type=Path, default=[])
    parser.add_argument("--timeout", type=float, default=3600.0,
                        help="timeout in seconds for each phase")
    return parser.parse_args()


def select_images(
    connection: sqlite3.Connection,
    path_roots: list[Path],
    requested_count: int | None,
) -> tuple[list[str], Counter[str]]:
    normalized_roots = [root.resolve(strict=True) for root in path_roots]
    rows = connection.execute(
        "SELECT i.uuid,COALESCE(i.mime_type,'unknown'),ia.normalized_path "
        "FROM images i JOIN image_assets ia ON ia.image_id=i.id "
        "WHERE i.availability='available' AND ia.provider='desktop_path' "
        "AND ia.availability='available' ORDER BY i.id,ia.id"
    )
    image_ids: list[str] = []
    formats: Counter[str] = Counter()
    seen: set[str] = set()
    for image_id, mime_type, raw_path in rows:
        if image_id in seen:
            continue
        candidate = Path(raw_path)
        if normalized_roots and not any(
            candidate == root or candidate.is_relative_to(root)
            for root in normalized_roots
        ):
            continue
        seen.add(image_id)
        image_ids.append(str(image_id))
        formats[str(mime_type)] += 1
        if requested_count is not None and len(image_ids) >= requested_count:
            break
    return image_ids, formats


def install_selection(connection: sqlite3.Connection, image_ids: list[str]) -> None:
    connection.execute("CREATE TABLE benchmark_selected_images(uuid TEXT PRIMARY KEY)")
    connection.executemany(
        "INSERT INTO benchmark_selected_images(uuid) VALUES(?)",
        ((image_id,) for image_id in image_ids),
    )


def reset_detection_state(connection: sqlite3.Connection, cold: bool) -> None:
    connection.execute("DELETE FROM jobs")
    connection.execute("DELETE FROM duplicate_group_members")
    connection.execute("DELETE FROM duplicate_groups")
    connection.execute("DELETE FROM duplicate_exclusions")
    if cold:
        assignments = ",".join(f"{column}=NULL" for column in FINGERPRINT_COLUMNS)
        connection.execute(
            f"UPDATE images SET {assignments} "
            "WHERE uuid IN (SELECT uuid FROM benchmark_selected_images)"
        )
    connection.commit()


def fingerprint_count(connection: sqlite3.Connection) -> int:
    return int(
        connection.execute(
            "SELECT count(*) FROM images "
            "WHERE uuid IN (SELECT uuid FROM benchmark_selected_images) "
            "AND exact_hash_algorithm='sha256' AND length(content_hash)=32 "
            "AND phash IS NOT NULL AND dhash IS NOT NULL "
            "AND center_phash IS NOT NULL AND analysis_version=1 "
            "AND fingerprint_file_size IS NOT NULL "
            "AND fingerprint_modified_at IS NOT NULL "
            "AND fingerprint_mean IS NOT NULL "
            "AND fingerprint_deviation IS NOT NULL "
            "AND fingerprint_updated_at IS NOT NULL"
        ).fetchone()[0]
    )


def group_statistics(connection: sqlite3.Connection) -> dict[str, object]:
    algorithms = {
        str(algorithm): {"groups": int(groups), "members": int(members)}
        for algorithm, groups, members in connection.execute(
            "SELECT g.algorithm,count(DISTINCT g.id),count(m.image_id) "
            "FROM duplicate_groups g JOIN duplicate_group_members m ON m.group_id=g.id "
            "GROUP BY g.algorithm ORDER BY g.algorithm"
        )
    }
    group_count, member_rows, unique_images = connection.execute(
        "SELECT count(DISTINCT g.id),count(m.image_id),count(DISTINCT m.image_id) "
        "FROM duplicate_groups g "
        "LEFT JOIN duplicate_group_members m ON m.group_id=g.id"
    ).fetchone()
    return {
        "groups": int(group_count),
        "memberRows": int(member_rows),
        "uniqueCandidateImages": int(unique_images),
        "algorithms": algorithms,
    }


def main() -> int:
    args = parse_arguments()
    database = args.database.resolve(strict=True)
    backend = args.backend.resolve(strict=True)
    if not args.all and (args.count is None or args.count < 2):
        raise SystemExit("--count must be at least 2")
    if args.timeout <= 0:
        raise SystemExit("--timeout must be positive")

    with tempfile.TemporaryDirectory(prefix="tagger-duplicate-benchmark-") as raw_root:
        root = Path(raw_root)
        copied_database = root / "catalog.sqlite3"
        source = sqlite3.connect(f"file:{database}?mode=ro", uri=True)
        target = sqlite3.connect(copied_database)
        target.execute("PRAGMA foreign_keys=ON")
        source.backup(target)
        source.close()
        image_ids, formats = select_images(
            target, args.path_root, None if args.all else args.count
        )
        if len(image_ids) < 2:
            raise SystemExit("catalog supplied fewer than two matching desktop images")
        if not args.all and len(image_ids) != args.count:
            raise SystemExit(
                f"catalog only supplied {len(image_ids)} matching desktop images"
            )
        install_selection(target, image_ids)
        reset_detection_state(target, cold=True)
        target.close()

        phases: list[dict[str, object]] = []
        environment = isolated_environment(root)
        with LocalBackendBenchmark(backend, copied_database, environment) as runner:
            for name, standard, cold in (
                ("strictCold", "strict", True),
                ("strictHot", "strict", False),
                ("variantsHot", "variants", False),
            ):
                connection = sqlite3.connect(copied_database)
                reset_detection_state(connection, cold=cold)
                before_fingerprints = fingerprint_count(connection)
                connection.close()

                initial_rss = runner.begin_rss_window()
                job_id = uuid7()
                measurement = runner.run_job(
                    "duplicates.detect",
                    {
                        "schemaVersion": 1,
                        "id": job_id,
                        "imageIds": image_ids,
                        "standard": standard,
                        "createdAt": int(time.time() * 1000),
                    },
                    job_id,
                    args.timeout,
                )
                connection = sqlite3.connect(copied_database)
                after_fingerprints = fingerprint_count(connection)
                groups = group_statistics(connection)
                connection.close()
                phases.append(
                    {
                        "name": name,
                        "standard": standard,
                        "cacheState": "cold" if cold else "hot",
                        "totalMilliseconds": round(measurement.total_seconds * 1000, 3),
                        "imagesPerSecond": round(
                            measurement.completed / measurement.total_seconds, 3
                        ),
                        "firstProgressMilliseconds": round(
                            measurement.first_progress_seconds * 1000, 3
                        ) if measurement.first_progress_seconds is not None else None,
                        "completedImages": measurement.completed,
                        "totalImages": measurement.total,
                        "eventCount": measurement.event_count,
                        "fingerprintsBefore": before_fingerprints,
                        "fingerprintsAfter": after_fingerprints,
                        "isolatedImages": len(image_ids) - after_fingerprints,
                        "sidecarInitialRssBytes": initial_rss,
                        "sidecarPeakRssBytes": runner.peak_rss_bytes,
                        **groups,
                    }
                )

        result = {
            "schemaVersion": 1,
            "requestedImages": len(image_ids),
            "sourceFormats": dict(sorted(formats.items())),
            "sourceCatalogBytes": database.stat().st_size,
            "selection": "all" if args.all else "stable-id-prefix",
            "exclusionsPolicy": "cleared-in-temporary-copy",
            "phases": phases,
        }
        print(json.dumps(result, separators=(",", ":"), sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
