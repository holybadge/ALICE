# System Architecture

> **Document Type**: Living Technical Reference

ALICE (`0.2.1`) uses a local-first, multi-process desktop architecture where storage, image decoding, and AI inference execute directly on the user's machine.

## Process Topology

```mermaid
flowchart LR
    subgraph Desktop["Desktop Client (Linux / Windows)"]
        UI["React 19 + TypeScript UI\nGallery / Search / Jobs / Settings"]
        Tauri["Tauri 2 Host (Rust)\nWindowing / RPC Allowlist / tagger-asset://"]
        Viewer["Native Viewer Process\nRust + wgpu + egui"]
        UI <-->|Tauri commands & events| Tauri
        Tauri -->|stdin/stdout IPC & UUID resolve| Viewer
    end

    subgraph Backend["Local C++20 Sidecar (alice-gallery)"]
        RPC["NDJSON RPC Transport"]
        Service["LocalService Facade"]
        Catalog["Catalog & SQLite (WAL)"]
        Workers["Typed Background Workers\nScan / Thumbnail / Duplicate / Model Install"]
        Supervisor["InferenceWorkerSupervisor"]
        RPC --> Service
        Service --> Catalog
        Service --> Workers
        Service --> Supervisor
    end

    subgraph Inference["Isolated Inference Subprocess (tagger_inference_worker)"]
        InfWorker["Inference & Embedding Worker"]
        Engines["ONNX Runtime\nWindows ML / DirectML / CUDA / CPU"]
        InfWorker --> Engines
    end

    Tauri <-->|Private stdin/stdout NDJSON| RPC
    CLI["alice-gallery"] --> Service
    Supervisor -->|On-demand spawn & idle exit| InfWorker
    Catalog --> DB[("catalog.sqlite3")]
    InfWorker --> DB
    InfWorker --> Models[("Local Model Packages")]
```

### Runtime Components

1. **Desktop Client (`apps/desktop/`)**: React 19, TypeScript, and Vite hosted inside a Tauri 2 (`io.github.tagger.desktop`) frameless window. The Rust host (`apps/desktop/src-tauri/src/`) manages sidecar lifecycle, enforces the fixed RPC allowlist, serves thumbnails via the custom `tagger-asset://` protocol, monitors watched directories (`notify`), and handles `.taggerpack` and `.alicebackup` archives.
2. **Native Image Viewer (`apps/desktop/src-tauri/src/native_viewer/`)**: Independent Rust process rendered with `wgpu` + `egui` + `winit`. Each initial open spawns an isolated viewer instance with its own `viewerId`, pagination session, directional raw-byte prefetcher (bounded at 96 MiB total / 48 MiB per file), and GPU tiled mipmap renderer (up to 4096 px tiles with linear-light mipmaps and trilinear downsampling).
3. **Local Backend Sidecar (`apps/local-backend/`)**: C++20 process communicating exclusively over private `stdin`/`stdout` NDJSON frames (logs go to `stderr`). It owns SQLite WAL access, typed background job workers (`directories.scan`, `thumbnails.create`, `duplicates.detect`, `models.install`), and the `InferenceWorkerSupervisor`.
4. **Isolated Inference Worker (`apps/inference-worker/`)**: Separate C++20 executable (`tagger_inference_worker`) spawned on demand by `InferenceWorkerSupervisor` whenever tagger or semantic-embedding jobs are queued. It processes jobs over a dedicated SQLite WAL connection, forwards `job.updated` frames to the parent, and exits automatically after an idle timeout (default 30 seconds, configurable via `TAGGER_INFERENCE_WORKER_IDLE_MS`) to release GPU VRAM. Setting `TAGGER_INPROCESS_INFERENCE_WORKER=1` runs the worker in-process for diagnostics.
5. **One-Shot Local CLI (`alice-gallery`)**: Reuses `LocalService` directly in-process against the SQLite database for script and local agent automation.

## Repository Layout

| Path | Responsibility |
| --- | --- |
| `apps/desktop/` | React/TypeScript frontend (`src/`), Tauri 2 host and native viewer (`src-tauri/src/`), static assets (`public/`) |
| `apps/local-backend/` | `alice-gallery` sidecar and CLI runner |
| `apps/inference-worker/` | `tagger_inference_worker` isolated inference subprocess |
| `libs/core/` | Shared primitives, RFC 9562 UUIDv7 generation/validation, hashing, filesystem helpers |
| `libs/catalog/` | SQLite `CatalogDatabase`, embedded schema migrations (`v1`..`v8`), repositories, query builder, SIMD semantic cache |
| `libs/inference/` | Tagger and embedding model registries, preprocessing, ONNX Runtime / Windows ML / optional TensorRT engines |
| `libs/service/` | Transport-neutral `LocalService` JSON facade, strict DTO validation, query-bound cursors, background workers |
| `libs/transport/` | 1 MiB bounded NDJSON RPC v1 framing, method dispatch, and structured error mapping |
| `tools/` | Standalone CLI utilities (`tagger_model_infer`, `tagger_model_compare`, `tagger_model_package_install`, `tagger_model_registry_list`, `tagger_tensorrt_cache_publish`) |
| `scripts/` | Cross-platform `dev.mjs` entry point, Linux/Windows build/staging/packaging scripts, notice/compliance tooling, tests, and benchmarks |
| `tests/` | C++ integration tests (`CMakeLists.txt`), Python `unittest` suites, PowerShell packaging/terms checks, and regression fixtures |
| `docs/` | Developer documentation and SQLite schema files (`schema-v1.sql`..`schema-v8.sql`) |

## Executable Naming and Upgrade Compatibility

The user-facing product name is **ALICE**. Internal identifiers are preserved for upgrade and configuration compatibility across releases:

- C++ namespace `tagger::` and internal executables `tagger_inference_worker`, `tagger_model_*`
- Environment variables prefixed with `TAGGER_*`
- Tauri application identifier `io.github.tagger.desktop` and custom protocol `tagger-asset://`
- Exchange archive extension `.taggerpack`

### Local CLI and Desktop Sidecar

The public command is `alice-gallery` (`alice-gallery.exe` on Windows), not `alice`, to avoid colliding with existing tools. A bare invocation prints text help. CLI commands use `alice-gallery --database /absolute/path/catalog.sqlite3 <command> [options]`; Tauri launches the sidecar by absolute path with `--stdio`. Mode selection never depends on stdin being a TTY or on the filename.

- If a script invokes `tagger_local_backend --cli`, switch it to `alice-gallery` and drop `--cli`. The new binary still accepts the old delimiter during migration, but installers do not provide an executable with the old name. Integrations that used implicit NDJSON must add `--stdio`.
- The rename does not change the catalog format or location, model storage, app identifier, or NDJSON framing. The inference worker keeps its internal name and is discovered next to the renamed sidecar.
- The official Linux Flatpak exposes the CLI through `flatpak run --command=alice-gallery io.github.tagger.desktop`. A local `.deb` installs the command in `/usr/bin`. On Windows, invoke the executable from the application directory.

## Data Directory Structure

Application data paths are resolved by the Tauri platform layer:

- **Linux**: `$XDG_DATA_HOME/io.github.tagger.desktop/` (catalog) and `$XDG_DATA_HOME/tagger/models/` (model root, overrideable via `TAGGER_MODEL_ROOT`)
- **Windows**: `%LOCALAPPDATA%\io.github.tagger.desktop\` (catalog) and `%LOCALAPPDATA%\Tagger\models\` (model root, overrideable via `TAGGER_MODEL_ROOT`)

Inside the application data directory:

```text
<app-data-dir>/
├── catalog.sqlite3            # SQLite WAL database (schema v8)
├── thumbnails/v6/             # Content-keyed JPEG thumbnail cache (economy/balanced/quality)
├── imported-assets/<uuid>/    # Extracted originals from .taggerpack imports
└── tag-translations-custom.json # Optional user-imported tag dictionary overrides
```

## Platform Boundaries

- **IPC & Filesystem Security**: The local backend binds no network ports. Tauri launches the packaged sidecar binary by fixed bundle path, enforces a strict RPC method allowlist, and resolves original image paths inside Rust/C++ using image UUIDs. All CLI `--database`, `--model-repository`, and import paths must be absolute, regular, non-symlink paths.
- **Linux Runtime**: The official Flatpak is built against the GNOME SDK. It gets GTK/WebKitGTK, SQLite and OpenSSL from the GNOME runtime, and bundles JsonCpp, OpenCV, FFmpeg and a private CPU `libonnxruntime.so.1`. Local `.deb` builds get their system libraries through APT and also bundle CPU ONNX Runtime. Before creating the WebKitGTK WebView, Tauri sets `WEBKIT_DISABLE_DMABUF_RENDERER=1` for stable live window resizing. Native builds support importing local NVIDIA CUDA runtimes in Settings; the Flatpak does not support host CUDA inference.
- **Windows Runtime**: Official Windows builds statically link C++ dependencies with `/MT` via the `x64-windows-alice` vcpkg triplet while dynamically linking FFmpeg (5 DLLs) for LGPL-2.1-or-later compliance. The bundle places `Microsoft.Windows.AI.MachineLearning.dll`, `onnxruntime.dll`, `DirectML.dll`, and the 4 app-local MSVC CRT DLLs alongside the sidecar executables so Windows resolves app-local binaries directly.
