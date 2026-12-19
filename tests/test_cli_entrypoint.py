"""Exercise the real backend entrypoint without using the user's catalog."""

import contextlib
import json
import os
from pathlib import Path
import sqlite3
import stat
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

    def test_doctor_is_strictly_read_only_and_never_initializes_state(self):
        # 1. doctor without --database succeeds and creates nothing.
        no_db = self.invoke("doctor")
        self.assert_success(no_db)
        no_db_env = json.loads(no_db.stdout)
        self.assertTrue(no_db_env["ok"])
        self.assertEqual(no_db_env["command"], "doctor")
        self.assertTrue(no_db_env["result"]["ready"])
        self.assertTrue(no_db_env["result"]["readOnly"])
        self.assertEqual(no_db_env["result"]["catalog"]["status"], "not_specified")
        self.assertFalse(no_db_env["result"]["models"]["rootExists"])

        # 2. doctor --require-catalog without --database fails cleanly with exit 1.
        req_cat = self.invoke("doctor", "--require-catalog")
        self.assertEqual(req_cat.returncode, 1, req_cat.stderr)
        req_cat_env = json.loads(req_cat.stdout)
        self.assertFalse(req_cat_env["ok"])
        self.assertEqual(req_cat_env["error"]["code"], "diagnostics_failed")
        self.assertFalse(req_cat_env["result"]["ready"])

        # 3. doctor with missing --database fails without creating parent dir or file.
        missing_db = self.root / "uncreated" / "catalog.sqlite3"
        missing = self.invoke("--database", str(missing_db), "doctor")
        self.assertEqual(missing.returncode, 1, missing.stderr)
        missing_env = json.loads(missing.stdout)
        self.assertFalse(missing_env["ok"])
        self.assertEqual(missing_env["error"]["code"], "diagnostics_failed")
        self.assertEqual(missing_env["result"]["catalog"]["status"], "missing")
        self.assertFalse(missing_db.parent.exists())

        # 4. --model-repository is rejected cleanly (exit 2) without side effects.
        with_repo = self.invoke(
            "--model-repository", str(self.root / "some-repo"), "doctor"
        )
        self.assertEqual(with_repo.returncode, 2, with_repo.stderr)
        with_repo_env = json.loads(with_repo.stdout)
        self.assertFalse(with_repo_env["ok"])
        self.assertEqual(with_repo_env["error"]["code"], "invalid_argument")

        # Confirm zero filesystem side effects across all checks above.
        self.assertEqual(list(self.root.iterdir()), [])

    def test_doctor_verifies_catalog_models_readonly_dir_and_version_parity(self):
        version_out = self.invoke("--version")
        self.assert_success(version_out)
        cli_version = version_out.stdout.strip().split()[-1]

        # Initialize catalog via health and verify applicationVersion matches --version.
        health_out = self.invoke("--database", str(self.catalog), "health")
        self.assert_success(health_out)
        health_env = json.loads(health_out.stdout)
        self.assertEqual(health_env["result"]["applicationVersion"], cli_version)

        # Import 2 valid PNGs into a dedicated subdirectory for read-only testing.
        def png_chunk(kind, data):
            return (struct.pack(">I", len(data)) + kind + data
                    + struct.pack(">I", zlib.crc32(kind + data)))

        ro_dir = self.root / "readonly-cat"
        ro_dir.mkdir()
        ro_db = ro_dir / "catalog.sqlite3"
        sources = []
        for idx, color in enumerate((b"\x10\x20\x30", b"\x40\x50\x60")):
            img = self.root / f"doc-{idx}.png"
            img.write_bytes(
                b"\x89PNG\r\n\x1a\n"
                + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 2, 0, 0, 0))
                + png_chunk(b"IDAT", zlib.compress((b"\x00" + color * 8) * 8))
                + png_chunk(b"IEND", b"")
            )
            sources.append(img)

        imp = self.invoke(
            "--database", str(ro_db), "rpc", "images.importFiles", "--params",
            json.dumps({"schemaVersion": 1, "paths": [str(p) for p in sources],
                        "importedAt": 1}),
        )
        self.assert_success(imp)

        # Create an installed embedding model under TAGGER_MODEL_ROOT.
        emb_dir = self.models / "embeddings" / "demo-text-emb"
        emb_dir.mkdir(parents=True)
        (emb_dir / "vision.onnx").write_bytes(b"v")
        (emb_dir / "text.onnx").write_bytes(b"t")
        (emb_dir / "tokenizer.json").write_text("{}", encoding="utf-8")
        (emb_dir / "embedding-manifest.json").write_text(json.dumps({
            "schemaVersion": 1,
            "modelId": "demo-text-emb",
            "revision": "v1",
            "displayName": "Demo Text Emb",
            "dimension": 4,
            "files": {
                "visionModel": "vision.onnx",
                "textModel": "text.onnx",
                "tokenizer": "tokenizer.json",
            },
        }), encoding="utf-8")

        # Index 1 of the 2 images for demo-text-emb.
        search = json.loads(self.invoke(
            "--database", str(ro_db), "images", "query", "--compact"
        ).stdout)["result"]["items"]
        first_id = search[0]["imageId"]
        upsert = self.invoke(
            "--database", str(ro_db), "rpc", "embeddings.upsert", "--params",
            json.dumps({
                "schemaVersion": 1,
                "items": [{
                    "imageId": first_id,
                    "modelId": "demo-text-emb",
                    "modelRevision": "v1",
                    "vector": [0.5, 0.5, 0.5, 0.5],
                    "quantization": "fp16",
                    "updatedAt": 10,
                }],
            }),
        )
        self.assert_success(upsert)

        # Create a staging directory right before doctor; doctor must not delete it.
        staging_keep = self.models / ".staging-preserve"
        staging_keep.mkdir(parents=True)
        (staging_keep / "marker").write_text("keep", encoding="utf-8")

        # Make catalog directory and DB read-only on POSIX (when non-root) and run doctor.
        restricted = os.name != "nt" and os.geteuid() != 0
        if restricted:
            os.chmod(ro_db, stat.S_IRUSR | stat.S_IRGRP | stat.S_IROTH)
            os.chmod(ro_dir, stat.S_IRUSR | stat.S_IXUSR)
        try:
            doc_ok = self.invoke(
                "--database", str(ro_db), "doctor",
                "--require-catalog",
                "--min-images", "2",
                "--min-available-images", "2",
                "--require-embedding-model", "demo-text-emb",
                "--require-text-search",
                "--min-embedding-coverage", "0.5",
            )
            self.assert_success(doc_ok)
            env = json.loads(doc_ok.stdout)
            self.assertTrue(env["ok"])
            self.assertEqual(env["result"]["executable"]["version"], cli_version)
            self.assertTrue(env["result"]["strictlyImmutable"])
            self.assertEqual(env["result"]["catalog"]["readMode"], "immutable")
            self.assertEqual(env["result"]["catalog"]["imageCount"], 2)
            self.assertFalse((ro_dir / "catalog.sqlite3-wal").exists())
            self.assertFalse((ro_dir / "catalog.sqlite3-shm").exists())
            self.assertTrue((staging_keep / "marker").is_file())

            # Exceeding coverage threshold fails with exit 1 and full result.
            doc_fail = self.invoke(
                "--database", str(ro_db), "doctor",
                "--min-embedding-coverage", "0.9",
                "--require-tag-model", "missing-tagger",
            )
            self.assertEqual(doc_fail.returncode, 1, doc_fail.stderr)
            fail_env = json.loads(doc_fail.stdout)
            self.assertFalse(fail_env["ok"])
            self.assertEqual(fail_env["error"]["code"], "diagnostics_failed")
            self.assertEqual(fail_env["result"]["catalog"]["imageCount"], 2)
        finally:
            if restricted:
                os.chmod(ro_dir, stat.S_IRWXU)
                os.chmod(ro_db, stat.S_IRUSR | stat.S_IWUSR)

        # Uninitialized plain SQLite DB fails without being modified.
        plain_db = self.root / "plain.sqlite3"
        with contextlib.closing(sqlite3.connect(plain_db)) as conn:
            with conn:
                conn.execute("CREATE TABLE other_app(x INTEGER)")
        plain_before = plain_db.read_bytes()
        doc_plain = self.invoke("--database", str(plain_db), "doctor")
        self.assertEqual(doc_plain.returncode, 1, doc_plain.stderr)
        plain_env = json.loads(doc_plain.stdout)
        self.assertEqual(plain_env["result"]["catalog"]["status"], "uninitialized")
        self.assertEqual(plain_db.read_bytes(), plain_before)

        # Traversal '..' in --database must be rejected before normalization so
        # doctor cannot silently inspect an unintended sibling catalog.
        dotdot_path = str(ro_dir / "nonexistent" / ".." / "catalog.sqlite3")
        doc_dotdot = self.invoke("--database", dotdot_path, "doctor")
        self.assertEqual(doc_dotdot.returncode, 1, doc_dotdot.stderr)
        dotdot_env = json.loads(doc_dotdot.stdout)
        self.assertEqual(dotdot_env["result"]["catalog"]["status"], "invalid_path")

        # Stale WAL (nonempty -wal without -shm) fails closed without creating -shm.
        stale_dir = self.root / "stale-wal-entry"
        stale_dir.mkdir()
        stale_db = stale_dir / "catalog.sqlite3"
        stale_db.write_bytes(ro_db.read_bytes())
        (stale_dir / "catalog.sqlite3-wal").write_bytes(b"\x00" * 64)
        for extra_args in ([], ["--allow-live-wal"]):
            doc_stale = self.invoke("--database", str(stale_db), "doctor", *extra_args)
            self.assertEqual(doc_stale.returncode, 1, doc_stale.stderr)
            stale_env = json.loads(doc_stale.stdout)
            self.assertEqual(stale_env["result"]["catalog"]["status"], "wal_unreadable")
            self.assertFalse((stale_dir / "catalog.sqlite3-shm").exists())

        # --help must advertise standalone doctor usage and --allow-live-wal.
        help_text = self.invoke("--help").stdout
        self.assertIn("alice-gallery [--database /absolute/path/catalog.sqlite3] doctor [options]", help_text)
        self.assertIn("--allow-live-wal", help_text)


if __name__ == "__main__":
    SIDECAR = str(Path(sys.argv.pop(1)).resolve(strict=True))
    unittest.main()
