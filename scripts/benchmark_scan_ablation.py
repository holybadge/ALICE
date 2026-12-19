#!/usr/bin/env python3
"""Run a directory-scan factorial ablation with synthetic images and disposable catalogs."""

from __future__ import annotations

import argparse
from contextlib import closing
from dataclasses import asdict
from itertools import product
import json
from pathlib import Path
from random import Random
import shutil
import sqlite3
import tempfile
import time

from PIL import Image, PngImagePlugin

from benchmark_directory_import import compare_catalogs, read_catalog
from benchmark_support import LocalBackendBenchmark, isolated_environment, uuid7


FACTORS = {
    "P": "ALICE_ABLATION_SINGLE_PREP_WORKER",
    "M": "ALICE_ABLATION_SINGLE_METADATA_WRITES",
    "R": "ALICE_ABLATION_UNSCOPED_RECONCILIATION",
}
CHECKPOINT_FACTOR = {"C": "ALICE_ABLATION_NO_AUTO_CHECKPOINT"}
COLLECTION = "ablation target"
PROMPT = "synthetic ablation fixture"


def check(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def generate_corpus(root: Path, count: int, siblings: int) -> tuple[list[Path], list[Path]]:
    pixels = Random(20261219)
    targets = []
    for index in range(count):
        directory = root / "target" / f"batch-{index // 64:03d}"
        directory.mkdir(parents=True, exist_ok=True)
        # 50% of files carry an A1111 payload; the other half are JPEGs.
        path = directory / f"sample-{index:05d}{'.png' if index % 2 == 0 else '.jpg'}"
        image = Image.frombytes("RGB", (32, 32), pixels.randbytes(32 * 32 * 3))
        image = image.resize((384, 384), Image.Resampling.BILINEAR)
        if index % 2 == 0:
            metadata = PngImagePlugin.PngInfo()
            metadata.add_text("parameters", f"{PROMPT} {index}\nNegative prompt: blur\n"
                              f"Steps: 24, Sampler: Euler, CFG scale: 7, Seed: {index}, Model: synth-v1")
            image.save(path, pnginfo=metadata, compress_level=3)
        else:
            image.save(path, quality=85)
        targets.append(path)
    sibling_root = root / "target-sibling"
    sibling_root.mkdir()
    sample = Image.new("RGB", (48, 48), (80, 120, 160))
    sibling_paths = []
    for index in range(siblings):
        path = sibling_root / f"unrelated-{index:05d}.jpg"
        sample.save(path)
        sibling_paths.append(path)
    return targets, sibling_paths


def scan(runner: LocalBackendBenchmark, root: Path, collection: str | None, count: int) -> dict:
    runner.begin_rss_window()
    job_id = uuid7()
    measured = runner.run_job("directories.scan", {
        "schemaVersion": 1, "id": job_id, "root": str(root),
        "collectionId": collection, "createdAt": time.time_ns() // 1_000_000,
    }, job_id, 180)
    check(measured.completed == measured.total == count,
          f"directory job expected {count} candidates, got {measured.completed}/{measured.total}")
    return {**asdict(measured), "peak_rss_bytes": runner.peak_rss_bytes}


def seed_catalog(stock: Path, work: Path, siblings: list[Path]) -> tuple[Path, str]:
    root = work / "seed"
    root.mkdir()
    database = root / "catalog.sqlite3"
    with LocalBackendBenchmark(stock, database, environment(root, "")) as runner:
        scan(runner, siblings[0].parent, None, len(siblings))
    collection = uuid7()
    with closing(sqlite3.connect(database)) as connection, connection:
        now = time.time_ns() // 1_000_000
        connection.execute("INSERT INTO collections(uuid,name,created_at,updated_at) VALUES(?,?,?,?)",
                           (collection, COLLECTION, now, now))
    return database, collection


def environment(root: Path, off: str) -> dict[str, str]:
    env = isolated_environment(root)
    for factor, variable in (FACTORS | CHECKPOINT_FACTOR).items():
        env.pop(variable, None)
        if factor in off:
            env[variable] = "1"
    return env


def metadata_snapshot(database: Path, expected_count: int) -> list[tuple]:
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as connection:
        rows = connection.execute(
            "SELECT ia.normalized_path, gm.generator, gm.positive_prompt, gm.negative_prompt, "
            "gm.model_name, gm.sampler, gm.seed, gm.steps, gm.cfg_scale, gm.raw_json "
            "FROM image_generation_metadata gm JOIN image_assets ia ON ia.image_id = gm.image_id "
            "ORDER BY ia.normalized_path"
        ).fetchall()
        indexed = connection.execute(
            "SELECT count(*) FROM image_search_fts WHERE generation_text MATCH ?", (f'"{PROMPT}"',)
        ).fetchone()[0]
        check(len(rows) == indexed == expected_count,
              f"expected {expected_count} metadata and FTS rows, got {len(rows)} and {indexed}")
        for path, generator, positive, negative, model, sampler, seed, steps, cfg, _ in rows:
            index = int(Path(path).stem.split("-")[-1])
            check((generator, positive, negative, model, sampler, seed, steps, cfg) ==
                  ("a1111", f"{PROMPT} {index}", "blur", "synth-v1", "Euler", str(index), 24, 7.0),
                  f"unexpected generation metadata for sample {index}")
        return rows


def run_trial(backend: Path, work: Path, seed: Path, collection: str, off: str,
              targets: list[Path], siblings: list[Path]) -> tuple[dict, list[dict]]:
    target_root, sibling_root = work / "target", work / "target-sibling"
    removed = targets[::4]

    def snapshot(expected_paths: set[Path], missing: set[Path]) -> list[dict]:
        summary, records, paths = read_catalog(database, [target_root, sibling_root])
        check(paths == expected_paths and summary["importedImages"] == len(expected_paths)
              and summary["desktopAssets"] == len(expected_paths), "catalog file coverage differs")
        missing_keys = {"source-1/" + path.relative_to(target_root).as_posix() for path in missing}
        for record in records:
            asset, = record["assets"]
            expected = "missing" if asset["source"] in missing_keys else "available"
            check(asset["availability"] == record["metadata"]["availability"] == expected,
                  f"incorrect availability for {asset['source']}")
            membership = [COLLECTION] if asset["source"].startswith("source-1/") else []
            check(record["collections"] == membership and bool(record["swatches"]),
                  f"membership or palette missing for {asset['source']}")
        return records

    expected_paths = set(targets + siblings)
    with tempfile.TemporaryDirectory(dir=work, prefix="trial-") as raw_trial:
        trial = Path(raw_trial)
        database = trial / "catalog.sqlite3"
        shutil.copyfile(seed, database)
        with LocalBackendBenchmark(backend, database, environment(trial, off)) as runner:
            result = {"import": scan(runner, target_root, collection, len(targets))}
            first = snapshot(expected_paths, set())
            initial_metadata = metadata_snapshot(database, len(targets) // 2)
            result["unchanged"] = scan(runner, target_root, collection, len(targets))
            unchanged = snapshot(expected_paths, set())
            checks = compare_catalogs(first, unchanged)
            check(checks["catalogStable"], f"unchanged rescan differs: {checks}")
            check(metadata_snapshot(database, len(targets) // 2) == initial_metadata,
                  "generation metadata changed on unchanged rescan")
            # The sibling is deliberately absent but outside the scan scope.
            held: list[tuple[Path, Path]] = []
            try:
                for index, path in enumerate([*removed, siblings[0]]):
                    parked = trial / f"parked-{index}"
                    path.rename(parked)
                    held.append((parked, path))
                result["removed"] = scan(runner, target_root, collection, len(targets) - len(removed))
                after = snapshot(expected_paths, set(removed))
                for record in after:
                    record["metadata"]["availability"] = "available"
                    record["assets"][0]["availability"] = "available"
                checks = compare_catalogs(first, after)
                check(checks["catalogStable"], f"removal rescan changed more than availability: {checks}")
                check(metadata_snapshot(database, len(targets) // 2) == initial_metadata,
                      "generation metadata changed on removal rescan")
            finally:
                for parked, path in held:
                    parked.rename(path)
    # UUIDs are allocated per independent catalog but checked within each trial.
    for record in first:
        del record["uuid"], record["assets"][0]["uuid"]
    return result, first


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stock", type=Path, required=True, help="unmodified alice-gallery")
    parser.add_argument("--ablation", type=Path, required=True, help="alice-gallery with the benchmark patch")
    parser.add_argument("--output", type=Path, required=True, help="new JSON report path")
    parser.add_argument("--images", type=int, default=1024, help="even number of target images")
    parser.add_argument("--siblings", type=int, default=4096, help="out-of-scope images")
    parser.add_argument("--repeats", type=int, default=5, help="measured repetitions per arm")
    parser.add_argument("--checkpoint-diagnostic", action="store_true",
                        help="compare M and C only; requires the additional checkpoint patch")
    args = parser.parse_args()
    if args.images < 4 or args.images % 2 or args.siblings < 1 or args.repeats < 1:
        parser.error("--images must be even and >= 4; --siblings and --repeats must be positive")
    if args.output.exists():
        parser.error("--output already exists")
    stock, ablation = (path.resolve(strict=True) for path in (args.stock, args.ablation))
    if stock.samefile(ablation):
        parser.error("--stock and --ablation must identify separate builds")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.checkpoint_diagnostic:
        arms = ["", "M", "C", "MC"]
    else:
        arms = ["".join(f for f, off in zip(FACTORS, combination) if off)
                for combination in product((False, True), repeat=len(FACTORS))] + ["stock"]
    rng = Random(20261219)
    runs = []
    with tempfile.TemporaryDirectory(dir=args.output.resolve().parent, prefix="scan-ablation-") as raw_work:
        work = Path(raw_work)
        targets, siblings = generate_corpus(work, args.images, args.siblings)
        corpus_bytes = sum(path.stat().st_size for path in targets)
        seed, collection = seed_catalog(stock, work, siblings)
        reference = None
        for block in range(args.repeats + 1):
            order = arms.copy()
            rng.shuffle(order)
            for arm in order:
                is_stock = arm == "stock"
                name = arm or "full"
                print(f"block {block}: {name}", flush=True)
                timings, records = run_trial(stock if is_stock else ablation, work, seed, collection,
                                             "" if is_stock else arm, targets, siblings)
                if reference is None:
                    reference = records
                check(records == reference, f"output is not equivalent for {name}")
                runs.append({"block": block, "warmup": block == 0, "arm": name, **timings})
    result = {"schema_version": 1, "target_images": args.images, "target_bytes": corpus_bytes,
              "out_of_scope_images": args.siblings, "removed_images": len(targets[::4]),
              "repeats": args.repeats, "checkpoint_diagnostic": args.checkpoint_diagnostic,
              "catalog_checks_passed": True, "runs": runs}
    with args.output.open("x", encoding="utf-8") as output:
        json.dump(result, output, indent=2)
        output.write("\n")


if __name__ == "__main__":
    main()
