import argparse
from contextlib import closing, redirect_stdout
import copy
import importlib.util
import io
import json
from pathlib import Path
import sqlite3
import sys
import tempfile
import unittest
from unittest.mock import patch


REPOSITORY = Path(__file__).parents[1]
sys.path.insert(0, str(REPOSITORY / "scripts"))
SPEC = importlib.util.spec_from_file_location(
    "benchmark_directory_import", REPOSITORY / "scripts" / "benchmark_directory_import.py"
)
MODULE = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(MODULE)
from benchmark_support import JobMeasurement


def create_catalog(database: Path, source: Path) -> None:
    with closing(sqlite3.connect(database)) as connection:
        for version in range(1, 7):
            migration = REPOSITORY / "libs/catalog/migrations" / f"schema-v{version}.sql"
            connection.executescript(migration.read_text(encoding="utf-8"))
        connection.execute(
            "INSERT INTO images(id,uuid,mime_type,width,height,imported_at,updated_at) "
            "VALUES(1,'image-uuid','image/png',8,8,1,1)"
        )
        connection.execute(
            "INSERT INTO image_assets(id,uuid,image_id,provider,provider_asset_id,"
            "normalized_path,display_name,normalized_name,created_at,updated_at) "
            "VALUES(1,'asset-uuid',1,'desktop_path',?,?,'picture.png','picture.png',1,1)",
            (str(source), str(source)),
        )
        connection.execute(
            "INSERT INTO image_color_swatches(image_id,rank,weight,oklab_l,oklab_a,"
            "oklab_b,color_bucket,rgb) VALUES(1,0,1,0.5,0.1,0.2,1,123)"
        )
        connection.commit()


class DirectoryBenchmarkTest(unittest.TestCase):
    def test_snapshot_hides_absolute_roots_and_compares_values(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            database = root / "catalog.sqlite3"
            source_root = root / "private-source"
            create_catalog(database, source_root / "picture.png")
            summary, records, persisted = MODULE.read_catalog(database, [source_root])
            self.assertEqual(summary["importedImages"], 1)
            self.assertEqual(summary["colorSwatches"], 1)
            self.assertEqual(records[0]["assets"][0]["source"], "source-1/picture.png")
            self.assertEqual(persisted, {source_root / "picture.png"})
            self.assertTrue(MODULE.compare_catalogs(records, copy.deepcopy(records))["catalogStable"])
            changed = copy.deepcopy(records)
            changed[0]["swatches"][0]["weight"] = 0.9
            checks = MODULE.compare_catalogs(records, changed)
            self.assertFalse(checks["palettesStable"])
            self.assertFalse(checks["catalogStable"])
            self.assertTrue(checks["uuidsStable"])
            changed = copy.deepcopy(records)
            changed[0]["uuid"] = "new-uuid"
            self.assertFalse(MODULE.compare_catalogs(records, changed)["uuidsStable"])
            self.assertFalse(MODULE.compare_catalogs(records, [])["imageCountStable"])
            # Successful removal also exercises reliable SQLite handle closure on Windows.
            database.unlink()

    def test_catalog_connection_closes_after_query_error(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            database = Path(directory) / "catalog.sqlite3"
            sqlite3.connect(database).close()
            connection = sqlite3.connect(database)
            with patch.object(MODULE.sqlite3, "connect", return_value=connection):
                with self.assertRaises(sqlite3.OperationalError):
                    MODULE.read_catalog(database, [Path(directory)])
            with self.assertRaises(sqlite3.ProgrammingError):
                connection.execute("SELECT 1")
            database.unlink()

    def test_passes_share_runner_and_database_and_write_reports(self) -> None:
        instances = []

        class FakeBackend:
            initial_rss_bytes = 100
            peak_rss_bytes = 200

            def __init__(self, backend, database, environment):
                self.database = database
                self.jobs = 0
                self.windows = 0
                instances.append(self)

            def __enter__(self):
                return self

            def __exit__(self, *args):
                pass

            def begin_rss_window(self):
                self.windows += 1

            def run_job(self, method, params, job_id, timeout):
                if self.jobs == 0:
                    create_catalog(self.database, Path(params["root"]) / "picture.png")
                self.jobs += 1
                return JobMeasurement(0.001, 0.0005, 2, 1, 1)

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            sources = root / "images"
            sources.mkdir()
            image = sources / "picture.png"
            image.write_bytes(b"unchanged input")
            backend = root / "backend.exe"
            backend.touch()
            report_path, snapshot_path = root / "report.json", root / "snapshot.json"
            args = argparse.Namespace(
                roots=[sources], backend=backend, timeout=5, passes=2,
                output=report_path, catalog_snapshot=snapshot_path,
            )
            with patch.object(MODULE, "parse_arguments", return_value=args), \
                    patch.object(MODULE, "LocalBackendBenchmark", FakeBackend), \
                    redirect_stdout(io.StringIO()):
                self.assertEqual(MODULE.main(), 0)
            result = json.loads(report_path.read_text())
            self.assertEqual(len(instances), 1)
            self.assertEqual(instances[0].jobs, 2)
            self.assertEqual(instances[0].windows, 1)
            self.assertFalse(instances[0].database.exists())
            self.assertEqual(result["passCount"], 2)
            self.assertTrue(result["passes"][1]["stabilityAgainstFirstPass"]["catalogStable"])
            self.assertEqual(result["totalMilliseconds"], result["passes"][0]["totalMilliseconds"])
            self.assertEqual(result["importedImages"], 1)
            self.assertIn("not GUI", result["firstProgressMeaning"])
            snapshot = json.loads(snapshot_path.read_text())
            self.assertEqual(snapshot["images"][0]["assets"][0]["source"], "source-1/picture.png")
            self.assertEqual(image.read_bytes(), b"unchanged input")

            args.output = image
            with patch.object(MODULE, "parse_arguments", return_value=args):
                with self.assertRaisesRegex(SystemExit, "outside the source"):
                    MODULE.main()
            self.assertEqual(image.read_bytes(), b"unchanged input")


if __name__ == "__main__":
    unittest.main()
