import importlib.util
import os
from pathlib import Path
import sqlite3
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch


SCRIPT = Path(__file__).parents[1] / "scripts" / "benchmark_support.py"
SPEC = importlib.util.spec_from_file_location("benchmark_support", SCRIPT)
MODULE = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
sys.modules[SPEC.name] = MODULE
SPEC.loader.exec_module(MODULE)

DUPLICATE_SCRIPT = Path(__file__).parents[1] / "scripts" / "benchmark_duplicates.py"
DUPLICATE_SPEC = importlib.util.spec_from_file_location(
    "benchmark_duplicates", DUPLICATE_SCRIPT
)
DUPLICATE_MODULE = importlib.util.module_from_spec(DUPLICATE_SPEC)
assert DUPLICATE_SPEC.loader is not None
DUPLICATE_SPEC.loader.exec_module(DUPLICATE_MODULE)


class BenchmarkSupportTest(unittest.TestCase):
    def test_percentile_handles_empty_and_singleton_samples(self) -> None:
        self.assertIsNone(MODULE.percentile([], 0.5))
        self.assertEqual(MODULE.percentile([17], 0.95), 17.0)

    def test_percentile_uses_stable_nearest_rank(self) -> None:
        values = [50, 10, 40, 20, 30]
        self.assertEqual(MODULE.percentile(values, 0), 10.0)
        self.assertEqual(MODULE.percentile(values, 0.5), 30.0)
        self.assertEqual(MODULE.percentile(values, 0.95), 50.0)
        self.assertEqual(MODULE.percentile(values, 1), 50.0)

    def test_percentile_rejects_invalid_fraction(self) -> None:
        with self.assertRaises(ValueError):
            MODULE.percentile([1], -0.1)
        with self.assertRaises(ValueError):
            MODULE.percentile([1], 1.1)

    def test_rss_window_uses_current_sample_as_new_baseline(self) -> None:
        benchmark = object.__new__(MODULE.LocalBackendBenchmark)
        benchmark._process = type("Process", (), {"pid": -1})()
        benchmark._rss_lock = threading.Lock()
        with patch.object(MODULE, "_read_rss_bytes", return_value=12345):
            self.assertEqual(benchmark.begin_rss_window(), 12345)
        self.assertEqual(benchmark.initial_rss_bytes, 12345)
        self.assertEqual(benchmark.peak_rss_bytes, 12345)
        self.assertIsNone(benchmark.begin_rss_window())
        self.assertIsNone(benchmark.initial_rss_bytes)
        self.assertIsNone(benchmark.peak_rss_bytes)

    @unittest.skipUnless(os.name == "nt" or Path("/proc/self/status").exists(),
                         "RSS measurement requires Windows or Linux")
    def test_current_process_has_real_resident_memory(self) -> None:
        rss = MODULE._read_rss_bytes(os.getpid())
        self.assertIsNotNone(rss)
        self.assertGreater(rss, 1024 * 1024)
        self.assertIsNone(MODULE._read_rss_bytes(-1))

    def test_sampler_waits_between_samples_and_can_stop(self) -> None:
        benchmark = object.__new__(MODULE.LocalBackendBenchmark)
        benchmark._process = type("Process", (), {"pid": -1})()
        benchmark._rss_lock = threading.Lock()
        benchmark._sampling_stopped = threading.Event()
        benchmark.peak_rss_bytes = None
        sample_times = []

        def sample(_pid):
            sample_times.append(time.perf_counter())
            if len(sample_times) == 4:
                benchmark._sampling_stopped.set()
            return 12345

        with patch.object(MODULE, "_read_rss_bytes", side_effect=sample):
            sampler = threading.Thread(target=benchmark._sample_rss, daemon=True)
            sampler.start()
            sampler.join(timeout=2)
            benchmark._sampling_stopped.set()
            sampler.join(timeout=1)
        self.assertFalse(sampler.is_alive())
        self.assertEqual(len(sample_times), 4)
        self.assertGreaterEqual(sample_times[-1] - sample_times[0], 0.045)
        self.assertEqual(benchmark.peak_rss_bytes, 12345)

    def test_appdata_is_isolated(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            environment = MODULE.isolated_environment(root)
            for name in ("APPDATA", "LOCALAPPDATA", "XDG_DATA_HOME", "TAGGER_MODEL_ROOT"):
                self.assertTrue(Path(environment[name]).is_relative_to(root))

    def test_duplicate_reset_explicitly_removes_orphan_members(self) -> None:
        connection = sqlite3.connect(":memory:")
        connection.executescript(
            "CREATE TABLE jobs(id INTEGER);"
            "CREATE TABLE duplicate_groups(id INTEGER PRIMARY KEY);"
            "CREATE TABLE duplicate_group_members(group_id INTEGER,image_id INTEGER);"
            "CREATE TABLE duplicate_exclusions(image_id_a INTEGER,image_id_b INTEGER);"
            "CREATE TABLE benchmark_selected_images(uuid TEXT PRIMARY KEY);"
            "CREATE TABLE images("
            "uuid TEXT PRIMARY KEY,content_hash BLOB,exact_hash_algorithm TEXT,"
            "phash BLOB,dhash BLOB,center_phash BLOB,analysis_version INTEGER,"
            "fingerprint_file_size INTEGER,fingerprint_modified_at INTEGER,"
            "fingerprint_mean REAL,fingerprint_deviation REAL,"
            "fingerprint_updated_at INTEGER);"
            "INSERT INTO jobs VALUES(1);"
            "INSERT INTO duplicate_groups VALUES(1);"
            "INSERT INTO duplicate_group_members VALUES(1,7);"
            "INSERT INTO duplicate_exclusions VALUES(7,8);"
            "INSERT INTO benchmark_selected_images VALUES('selected');"
            "INSERT INTO images VALUES("
            "'selected',X'00','sha256',X'01',X'02',X'03',1,1,2,3,4,5);"
        )
        DUPLICATE_MODULE.reset_detection_state(connection, cold=True)
        for table in (
            "jobs", "duplicate_groups", "duplicate_group_members",
            "duplicate_exclusions",
        ):
            self.assertEqual(
                connection.execute(f"SELECT count(*) FROM {table}").fetchone()[0],
                0,
            )
        self.assertTrue(
            all(
                value is None
                for value in connection.execute(
                    "SELECT " + ",".join(DUPLICATE_MODULE.FINGERPRINT_COLUMNS)
                    + " FROM images WHERE uuid='selected'"
                ).fetchone()
            )
        )
        connection.close()


if __name__ == "__main__":
    unittest.main()
