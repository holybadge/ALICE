from __future__ import annotations

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).parents[1] / "scripts" / "prepare_embedding_model.py"
SPEC = importlib.util.spec_from_file_location("prepare_embedding_model", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class PrepareEmbeddingModelTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.inputs = self.root / "inputs"
        self.inputs.mkdir()
        self.vision = self.inputs / "vision_model.onnx"
        self.text = self.inputs / "text_model.onnx"
        self.tokenizer = self.inputs / "tokenizer.json"
        self.vision.write_bytes(b"fake-vision-onnx")
        self.text.write_bytes(b"fake-text-onnx")
        self.tokenizer.write_text(
            json.dumps({"model": {"type": "Unigram", "vocab": [["<pad>", 0.0]]}}),
            encoding="utf-8",
        )
        self.model_root = (self.root / "model-root").absolute()

    def tearDown(self) -> None:
        self.temporary.cleanup()

    def test_install_siglip2_full_package_and_reuse(self) -> None:
        target, reused = MODULE.prepare_embedding_package(
            model_root=self.model_root,
            model_id="siglip2-base-patch16-224",
            display_name="SigLIP 2 Base (224)",
            vision_model=self.vision,
            text_model=self.text,
            tokenizer=self.tokenizer,
            preset="siglip2",
            dimension=768,
        )
        self.assertFalse(reused)
        self.assertEqual(target.parent.parent.name, "embeddings")
        manifest = json.loads((target / "embedding-manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["schemaVersion"], 1)
        self.assertEqual(manifest["modelId"], "siglip2-base-patch16-224")
        self.assertEqual(manifest["displayName"], "SigLIP 2 Base (224)")
        self.assertEqual(manifest["dimension"], 768)
        self.assertEqual(manifest["maxTokenLength"], 64)
        self.assertEqual(manifest["files"]["visionModel"], "vision_model.onnx")
        self.assertEqual(manifest["files"]["textModel"], "text_model.onnx")
        self.assertEqual(manifest["files"]["tokenizer"], "tokenizer.json")
        self.assertEqual(manifest["preprocess"]["resizeMode"], "stretchBilinear")

        # Exact reuse succeeds without creating staging leftovers.
        target2, reused2 = MODULE.prepare_embedding_package(
            model_root=self.model_root,
            model_id="siglip2-base-patch16-224",
            display_name="SigLIP 2 Base (224)",
            vision_model=self.vision,
            text_model=self.text,
            tokenizer=self.tokenizer,
            preset="siglip2",
            dimension=768,
        )
        self.assertTrue(reused2)
        self.assertEqual(target, target2)

    def test_clip_preset_and_external_data_sidecars(self) -> None:
        custom_vision = self.inputs / "clip_vision.onnx"
        custom_sidecar = self.inputs / "clip_vision.onnx_data"
        custom_vision.write_bytes(b"clip-vision-graph")
        custom_sidecar.write_bytes(b"clip-vision-weights")

        target, reused = MODULE.prepare_embedding_package(
            model_root=self.model_root,
            model_id="clip-vit-b32",
            vision_model=custom_vision,
            preset="clip",
        )
        self.assertFalse(reused)
        manifest = json.loads((target / "embedding-manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["maxTokenLength"], 77)
        self.assertEqual(manifest["preprocess"]["resizeMode"], "centerCrop")
        self.assertEqual(manifest["files"]["visionModel"], "clip_vision.onnx")
        self.assertNotIn("textModel", manifest["files"])
        self.assertTrue((target / "clip_vision.onnx_data").is_file())

    def test_rejects_unpaired_text_model_or_invalid_tokenizer(self) -> None:
        with self.assertRaisesRegex(ValueError, "both be provided"):
            MODULE.prepare_embedding_package(
                model_root=self.model_root,
                model_id="bad-pair",
                vision_model=self.vision,
                text_model=self.text,
            )

        bad_tok = self.inputs / "bad_tokenizer.json"
        bad_tok.write_text(json.dumps({"model": {"type": "UnknownType"}}), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "unsupported tokenizer"):
            MODULE.prepare_embedding_package(
                model_root=self.model_root,
                model_id="bad-tok",
                vision_model=self.vision,
                text_model=self.text,
                tokenizer=bad_tok,
            )

    def test_existing_damage_is_not_overwritten(self) -> None:
        target, _ = MODULE.prepare_embedding_package(
            model_root=self.model_root,
            model_id="siglip2-damage",
            vision_model=self.vision,
            revision="v1",
        )
        (target / "vision_model.onnx").write_bytes(b"corrupted")
        with self.assertRaisesRegex(RuntimeError, "damaged"):
            MODULE.prepare_embedding_package(
                model_root=self.model_root,
                model_id="siglip2-damage",
                vision_model=self.vision,
                revision="v1",
            )


if __name__ == "__main__":
    unittest.main()
