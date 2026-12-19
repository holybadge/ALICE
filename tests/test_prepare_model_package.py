from __future__ import annotations

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).parents[1] / "scripts" / "prepare_model_package.py"
SPEC = importlib.util.spec_from_file_location("prepare_model_package", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class PrepareModelPackageTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.semantic = self.root / "inputs" / "semantic.onnx"
        self.artifact = self.root / "inputs" / "artifact.onnx"
        self.vocabulary = self.root / "inputs" / "selected_tags.csv"
        self.semantic.parent.mkdir()
        self.semantic.write_bytes(b"semantic")
        self.artifact.write_bytes(b"artifact")
        self.vocabulary.write_text(
            "tag_id,name,category,count\n1,first,0,10\n2,second,4,5\n",
            encoding="utf-8",
        )
        self.output = (self.root / "output").absolute()

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def prepare(self, mode: str = "copy") -> tuple[Path, bool]:
        return MODULE.prepare_package(
            output_root=self.output,
            model_id="test-model",
            semantic_model=self.semantic,
            source_artifact=self.artifact,
            vocabulary=self.vocabulary,
            vocabulary_id="test-tags",
            width=448,
            height=448,
            mode=mode,
        )

    def test_prepare_and_exact_reuse(self) -> None:
        target, reused = self.prepare()
        self.assertFalse(reused)
        self.assertEqual(target.name, MODULE.sha256_file(self.semantic))
        manifest = json.loads((target / "manifest.json").read_text())
        self.assertEqual(manifest["vocabulary"]["tagCount"], 2)
        self.assertEqual(manifest["categories"]["0"]["displayLimit"], 8)
        self.assertEqual((target / "model-semantic.onnx").read_bytes(), b"semantic")
        self.assertEqual(self.prepare(), (target, True))
        self.assertFalse(any(path.name.startswith(".staging-") for path in self.output.iterdir()))

    def test_hardlink_mode(self) -> None:
        target, _ = self.prepare("hardlink")
        self.assertEqual(
            (target / "model-semantic.onnx").stat().st_ino,
            self.semantic.stat().st_ino,
        )

    def test_identical_semantic_and_artifact_deduplicates_to_single_file(self) -> None:
        target, reused = MODULE.prepare_package(
            output_root=self.output,
            model_id="test-model-shared",
            semantic_model=self.semantic,
            source_artifact=self.semantic,
            vocabulary=self.vocabulary,
            vocabulary_id="test-tags",
            width=448,
            height=448,
            mode="copy",
        )
        self.assertFalse(reused)
        manifest = json.loads((target / "manifest.json").read_text())
        self.assertEqual(manifest["files"]["semanticModel"], "model.onnx")
        self.assertEqual(manifest["files"]["sourceArtifact"], "model.onnx")
        self.assertTrue((target / "model.onnx").is_file())
        self.assertFalse((target / "model-semantic.onnx").exists())
        self.assertFalse((target / "model-artifact.onnx").exists())

    def test_existing_damage_is_not_overwritten(self) -> None:
        target, _ = self.prepare()
        (target / "model-artifact.onnx").write_bytes(b"damaged")
        with self.assertRaisesRegex(RuntimeError, "damaged"):
            self.prepare()
        self.assertEqual((target / "model-artifact.onnx").read_bytes(), b"damaged")

    def test_bad_vocabulary_leaves_output_unchanged(self) -> None:
        self.vocabulary.write_text("wrong,header\n1,tag\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "header"):
            self.prepare()
        self.assertFalse(self.output.exists())

    def test_symlink_source_is_rejected(self) -> None:
        linked = self.root / "linked.onnx"
        try:
            linked.symlink_to(self.semantic)
        except OSError as error:
            # Windows requires Developer Mode or SeCreateSymbolicLinkPrivilege
            # for this fixture. Keep the rejection assertion active whenever
            # the host can create links, but do not fail an otherwise valid
            # test run solely because that optional privilege is absent.
            if getattr(error, "winerror", None) == 1314:
                self.skipTest("Windows symbolic-link privilege is unavailable")
            raise
        with self.assertRaisesRegex(ValueError, "non-symlink"):
            MODULE.prepare_package(
                output_root=self.output,
                model_id="test-model",
                semantic_model=linked,
                source_artifact=self.artifact,
                vocabulary=self.vocabulary,
                vocabulary_id="test-tags",
                width=448,
                height=448,
                mode="copy",
            )
        self.assertFalse(self.output.exists())

    def test_rejects_unsupported_preprocessing_before_creating_the_package(self) -> None:
        with self.assertRaisesRegex(ValueError, "unsupported preprocessing fit/padding/resize"):
            MODULE.prepare_package(
                output_root=self.output,
                model_id="pixai-tagger-v0.9",
                semantic_model=self.semantic,
                source_artifact=self.semantic,
                vocabulary=self.vocabulary,
                vocabulary_id="pixai-v0.9-tags",
                width=448,
                height=448,
                mode="copy",
                preset="pixai-v0.9",
                padding="center",
            )
        self.assertFalse(self.output.exists())

    def test_pixai_v09_preset_generates_nchw_rgb_sigmoid_manifest(self) -> None:
        target, reused = MODULE.prepare_package(
            output_root=self.output,
            model_id="pixai-tagger-v0.9",
            semantic_model=self.semantic,
            source_artifact=self.semantic,
            vocabulary=self.vocabulary,
            vocabulary_id="pixai-v0.9-tags",
            width=448,
            height=448,
            mode="copy",
            preset="pixai-v0.9",
        )
        self.assertFalse(reused)
        manifest = json.loads((target / "manifest.json").read_text())
        self.assertEqual(manifest["input"]["layout"], "nchw")
        self.assertEqual(manifest["input"]["channelOrder"], "rgb")
        self.assertEqual(manifest["preprocess"]["version"], 2)
        self.assertEqual(manifest["preprocess"]["fit"], "stretch")
        self.assertEqual(manifest["preprocess"]["padding"], "none")
        self.assertEqual(manifest["preprocess"]["mean"], [0.5, 0.5, 0.5])
        self.assertEqual(manifest["preprocess"]["std"], [0.5, 0.5, 0.5])
        self.assertEqual(manifest["output"]["activation"], "sigmoid")
        self.assertAlmostEqual(manifest["categories"]["0"]["threshold"], 0.30)


if __name__ == "__main__":
    unittest.main()
