"""Exercise the real backend entrypoint without using the user's catalog."""

import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib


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

    def test_version_is_plain_text_and_does_not_initialize_state(self):
        results = [self.invoke(flag) for flag in ("--version", "-V")]
        for result in results:
            self.assert_success(result)
            self.assertRegex(result.stdout, r"^alice-gallery \d+\.\d+\.\d+\n$")
        self.assertEqual(results[0].stdout, results[1].stdout)
        mixed = self.invoke(f"--database={self.catalog}", "--version")
        self.assertEqual(mixed.returncode, 2)
        self.assertIn("must be used on its own", mixed.stderr)
        self.assertEqual(list(self.root.iterdir()), [])

    def test_gnu_startup_option_syntax(self):
        result = self.invoke(f"--database={self.catalog}", "--", "health")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["command"], "health")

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
            ("--database=", "health"),
            ("--",),
            (f"--database={self.catalog}", "--database", str(self.catalog), "health"),
            ("--stdio", f"--database={self.catalog}", "--", "health"),
            ("--unknown-option",),
        ):
            with self.subTest(args=args):
                result = self.invoke(*args)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, "")
                self.assertNotEqual(result.stderr, "")
                self.assertEqual(list(self.root.iterdir()), [])

    def test_agent_search_tags_and_previews_without_workers(self):
        def png_chunk(kind, data):
            return (struct.pack(">I", len(data)) + kind + data
                    + struct.pack(">I", zlib.crc32(kind + data)))

        sources = []
        for index, color in enumerate((b"\x20\x40\x80", b"\x70\x50\x30")):
            source = self.root / f"candidate-{index}.png"
            source.write_bytes(
                b"\x89PNG\r\n\x1a\n"
                + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 2, 0, 0, 0))
                + png_chunk(b"IDAT", zlib.compress((b"\x00" + color * 8) * 8))
                + png_chunk(b"IEND", b"")
            )
            sources.append(source)

        def run(*args):
            result = self.invoke("--database", str(self.catalog), *args)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            envelope = json.loads(result.stdout)
            self.assertTrue(envelope["ok"])
            return envelope["result"]

        imported = run(
            "rpc", "images.importFiles", "--params",
            json.dumps({"schemaVersion": 1, "paths": [str(path) for path in sources],
                        "importedAt": 1}),
        )
        self.assertEqual(imported["imported"], 2)

        search = run("images", "query", "--filename", "candidate",
                     "--sort", "filename", "--direction", "asc", "--compact")
        items = search["items"]
        self.assertEqual([item["displayName"] for item in items],
                         [source.name for source in sources])
        ids = [item["imageId"] for item in items]
        tags = run("images", "tags-batch", *ids, ids[0])["items"]
        self.assertEqual([tag["imageId"] for tag in tags], ids)
        self.assertTrue(all(tag["effectiveTags"] == [] for tag in tags))

        sources[0].unlink()
        args = ("images", "previews", *ids, ids[1], "--profile", "economy")
        previews = run(*args)["items"]
        self.assertEqual([item["imageId"] for item in previews], ids)
        missing, ready = previews
        self.assertFalse(missing["ready"])
        self.assertIsNone(missing["path"])
        self.assertEqual(missing["code"], "source_unavailable_or_changed")
        self.assertTrue(ready["ready"])
        self.assertEqual(ready["profile"], "economy")
        self.assertEqual(ready["mimeType"], "image/jpeg")
        self.assertIsNone(ready["code"])
        thumbnail = Path(ready["path"])
        self.assertTrue(thumbnail.is_absolute())
        self.assertNotEqual(thumbnail, sources[1])
        self.assertTrue(thumbnail.read_bytes().startswith(b"\xff\xd8"))
        self.assertNotIn("base64", ready)
        cached_mtime = thumbnail.stat().st_mtime_ns
        self.assertEqual(run(*args)["items"], previews)
        self.assertEqual(thumbnail.stat().st_mtime_ns, cached_mtime)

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
