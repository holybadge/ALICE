# Inference & Models

> **Document Type**: Living Technical Reference

ALICE runs all AI inference locally through `libs/inference` and the isolated `tagger_inference_worker` subprocess. Model weights are user-supplied external assets imported on demand.

## Tagger Pipeline

The built-in tagger profile targets `wd-eva02-large-tagger-v3` and compatible Waifu Diffusion v3 ONNX taggers:

- **Input & Preprocessing (`preprocess.version: 1`)**: Decodes the first frame, applies EXIF orientation, composites alpha onto white, fits into a centered 448×448 square (`containSquare`) with bicubic resizing, and outputs `NHWC` `float32` BGR tensors.
- **Vocabulary (`selected_tags.csv`)**: Strict 4-column CSV (`tag_id,name,category,count`) matching model output column order. Categories map to `0` (`general`: threshold `0.35`, candidate limit `64`, display limit `8`), `4` (`character`: threshold `0.85`, candidate limit `32`, display limit `8`), and `9` (`rating`: 4 classes, `argmax`).
- **Batching & Persistence**: Fixed-batch ONNX models run at batch size `1`; dynamic ONNX models run up to batch size `4`. Predictions are persisted per image with `persistSuccessfulInference`, atomically updating `inference_runs`, `tag_observations`, `active_inference_run_id`, and `effective_image_tags`.

Version 2 supports `containSquare` with centered padding and bicubic resizing, `centerCrop` with no padding and bicubic resizing, or `stretch` with no padding and either bicubic or bilinear resizing. The runtime and package tool reject other combinations rather than silently using a different preprocessing pipeline.

### Tagger Model Package Layout

Installed tagger packages live under `MODEL_ROOT/<model-id>/<semantic-sha256>/`:

```text
MODEL_ROOT/
└── wd-eva02-large-tagger-v3/
    └── <semantic-sha256>/
        ├── manifest.json
        ├── model.onnx
        └── selected_tags.csv
```

- **Repository Import (`models.install` v2 / `--model-repository`)**: Accepts an absolute, regular, non-symlink directory containing top-level `model.onnx` and `selected_tags.csv`. The C++ installer rejects Git LFS pointer files and symlinks, validates the CSV schema, stages files inside an undiscoverable `MODEL_ROOT/.staging-*` directory, computes SHA-256 digests, writes a strict schema v1 `manifest.json`, re-verifies hashes and tag counts, and atomically renames the package into place. When `semanticModel` and `sourceArtifact` share identical bytes, both roles map to a single `model.onnx`. After install, the backend hot-reloads `ModelRegistry` and notifies any active `tagger_inference_worker` via `reload-models`.
- **Standalone Packaging**: `scripts/prepare_model_package.py` prepares distributable strict packages, and `tagger_model_package_install` installs either repository directories or prepared `manifest.json` packages from the command line.
- **Startup Isolation**: `alice-gallery` isolates any corrupted or duplicate `(modelId, revision)` packages at startup, reporting `status: "degraded"` and controlled `modelDiagnostics` codes in `health` while keeping valid packages and gallery features operational.

## Semantic Embedding Pipeline

Multimodal semantic search and L3 similarity clustering use optional **SigLIP 2**, **SigLIP**, or **CLIP** ONNX packages stored under `MODEL_ROOT/embeddings/`:

```text
MODEL_ROOT/
└── embeddings/
    └── <model-id>/
        └── <revision>/
            ├── embedding-manifest.json
            ├── vision_model.onnx      # plus optional external weights (.onnx_data)
            ├── text_model.onnx        # optional, enables natural-language search
            └── tokenizer.json         # paired with text_model.onnx (Unigram / BPE / WordPiece)
```

- **Packaging & Import**: Import directly from Settings (`embeddings.models.install`) or prepare packages with `scripts/prepare_embedding_model.py` (`--preset siglip2|siglip|clip`). For dynamic-shape SigLIP 2 exports, keep model IDs `siglip2-base-patch16-256` or `siglip2-so400m-patch14-384` so the runtime resolves the matching 256 or 384 square input size.
- **Indexing (`embeddings.index`)**: Runs incrementally inside `tagger_inference_worker`, writing L2-normalized vectors into SQLite `image_embeddings` (`fp16`, `int8`, or `fp32`).
- **Search & L3 Clustering**: Supports natural-language text queries, external reference images, positive/negative example re-ranking, combined deterministic filters (`embeddings.search`), and L3 near-duplicate/variant clustering (`embeddings.clusters`) that respects `duplicate_exclusions`.

## Chinese Tag Translation Dictionary

- **Bundled Dictionary**: `apps/desktop/public/tag-translations-zh.json` ships 10,860 Simplified Chinese translations keyed by `wd-eva02-large-tagger-v3` tag names (authored for ALICE under `GPL-3.0-only`).
- **Display & Custom Overrides**: `apps/desktop/src-tauri/src/tag_translations.rs` supports Chinese-first, bilingual, and English-only display modes, plus importing custom CSV, TSV, or JSON translation dictionaries persisted in `<app-data-dir>/tag-translations-custom.json` (`tag_translations_get_custom`, `tag_translations_import_custom`, `tag_translations_reset_custom`, `tag_translations_set_language`).

## Hardware Execution Providers

The `health` RPC reports runtime-probed `inferenceBackends[]` entries (`{id, name, hardwareAccelerated, available, reason}`), and `inference.create` / `embeddings.index` allow automatic selection or an explicit backend override.

| Platform | Default Acceleration | Optional Acceleration | Notes |
| --- | --- | --- | --- |
| **Windows (x64)** | **Windows ML + DirectML** (`windowsMl` / `onnxDirectml`) | On-demand vendor Execution Providers (e.g., NVIDIA TensorRT RTX) via Settings (`inference.windowsMl.installProviders`) | Bundles `Microsoft.Windows.AI.MachineLearning.dll`, `onnxruntime.dll`, and `DirectML.dll` app-locally; works across NVIDIA, AMD, Intel, and Qualcomm GPUs/NPUs |
| **Linux (x64)** | **CPU** (`onnxCpu`) | Native/source builds can import local **NVIDIA CUDA** (`onnxCuda`) in Settings (`install_cuda_runtime` / `use_bundled_inference_runtime`) | The official Flatpak bundles CPU `libonnxruntime.so.1`; host CUDA inference is not supported in the Flatpak. The `linux-release-trt` preset still builds the standalone TensorRT 11 CLI benchmark tools. |

### VRAM Lifecycle

`InferenceWorkerSupervisor` spawns `tagger_inference_worker` only when inference or embedding jobs are queued and shuts it down cleanly after 30 seconds of idle time (`TAGGER_INFERENCE_WORKER_IDLE_MS`), releasing all GPU contexts and VRAM back to the OS.
