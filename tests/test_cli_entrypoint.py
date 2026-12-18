"""Exercise the real backend entrypoint without using the user's catalog."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SIDECAR = None


class CliEntrypointTest(unittest.TestCase):
    def setUp(self):
        if SIDECAR is None:
            self.skipTest("run through CTest with the built sidecar")
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.catalog = self.root / "catalog.sqlite3"
        self.models = self.root / "models"

    def invoke(self, *args, ndjson=None):
        return subprocess.run(
            [SIDECAR, *args],
            env={**os.environ, "TAGGER_MODEL_ROOT": str(self.models),
                 "TAGGER_THUMBNAIL_ENGINE": "opencv"},
            stdin=subprocess.DEVNULL if ndjson is None else None,
            input=ndjson,
            capture_output=True,
            encoding="utf-8",
            timeout=10,
            check=False,
        )

    def assert_success(self, result):
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, "")

    def test_help_does_not_initialize_catalog_or_models(self):
        for args in ((), ("--help",), ("-h",)):
            with self.subTest(args=args):
                help_text = self.invoke(*args)
                self.assert_success(help_text)
                self.assertIn("catalog relink", help_text.stdout)
                self.assertIn("--has-generation-metadata", help_text.stdout)
                self.assertIn("alice-gallery --stdio", help_text.stdout)

        for args in (
            ("help",),
            ("--cli", "help"),
            ("--cli", "--help"),
            ("--database", str(self.catalog),
             "--model-repository", str(self.root / "missing-repository"),
             "help"),
        ):
            with self.subTest(args=args):
                help_json = self.invoke(*args)
                self.assert_success(help_json)
                envelope = json.loads(help_json.stdout)
                self.assertEqual(envelope["schemaVersion"], 1)
                self.assertTrue(envelope["ok"])
                self.assertEqual(envelope["command"], "help")

        self.assertEqual(list(self.root.iterdir()), [])

    def test_health_requires_database_then_uses_json(self):
        missing_path = self.invoke("health")
        self.assertEqual(missing_path.returncode, 2)
        self.assertIn("--database", missing_path.stderr)
        self.assertEqual(missing_path.stdout, "")

        health = self.invoke("--database", str(self.catalog), "health")
        self.assertEqual(health.returncode, 0, health.stderr)
        envelope = json.loads(health.stdout)
        self.assertTrue(envelope["ok"])
        self.assertEqual(envelope["command"], "health")
        self.assertTrue(self.catalog.is_file())

    def test_invalid_mode_or_startup_path_does_not_create_catalog(self):
        for args in (
            ("--database", str(self.catalog)),
            ("--stdio",),
            ("--stdio", "--database", str(self.catalog), "health"),
            ("--stdio", "--database", str(self.catalog), "--cli", "help"),
            ("--database", "catalog.sqlite3", "health"),
            ("--unknown-option",),
        ):
            with self.subTest(args=args):
                result = self.invoke(*args)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, "")
                self.assertNotEqual(result.stderr, "")
                self.assertEqual(list(self.root.iterdir()), [])

    def test_stdio_mode_exchanges_ndjson(self):
        request_id = "00000000-0001-7000-8000-000000000001"
        request = json.dumps({"v": 1, "id": request_id, "method": "health", "params": {}})
        result = self.invoke("--stdio", "--database", str(self.catalog), ndjson=request + "\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        envelope = json.loads(result.stdout)
        self.assertEqual(envelope["v"], 1)
        self.assertEqual(envelope["id"], request_id)
        self.assertTrue(envelope["ok"])
        self.assertEqual(envelope["result"]["status"], "ok")


if __name__ == "__main__":
    SIDECAR = str(Path(sys.argv.pop(1)).resolve(strict=True))
    unittest.main()
