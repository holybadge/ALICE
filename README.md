<div align="center">
  <img src="assets/branding/alice-logo.svg" width="128" height="128" alt="ALICE Logo: open spellbook with three gold stars" />
  <h1>ALICE</h1>
  <p><strong>AI-assisted Local Image Collection Explorer</strong></p>
  <p>A local-first, offline-capable, open-source smart image gallery for curating and sharing collections</p>
  <p>
    <strong>English</strong> | <a href="README.zh-CN.md">简体中文</a>
  </p>
  <p>
    <a href="https://holybadge.github.io/ALICE/">User Documentation</a> ·
    <a href="docs/README.md">Developer Docs</a> ·
    <a href="docs/architecture.md">Architecture</a> ·
    <a href="CONTRIBUTING.md">Contributing</a>
  </p>
</div>

---

## Overview

ALICE (`0.2.1`) is a local-first desktop gallery built for image collectors and creators who want full ownership of their files and fast organization on disk. Start with a lightweight local gallery out of the box, then import local AI models on demand for automatic tagging, bilingual natural-language search, reverse image search, and semantic similarity grouping.

## Key Features

- **Fast Local Gallery & Native Viewer**: Switch smoothly between masonry, grid, and list layouts with `F11` fullscreen browsing, multi-collection membership, custom covers, watched directories, favorites, ratings, and notes. Open originals in an independent Rust + `wgpu` + `egui` viewer with GPU tiled rendering, non-destructive rotation, and directional preloading.
- **Multi-Dimensional Filtering**: Combine filename search, English/Chinese tag queries (`AND` / `OR` / `NOT`), OKLab dominant-color matching (up to 6 colors sorted by color share), dimensions, orientation, animation, alpha, dates, duplicate status, and saved filter presets.
- **Optional Local AI**: Import `wd-eva02-large-tagger-v3` (and compatible ONNX taggers) for auto-tagging with a built-in 10,860-entry Chinese tag dictionary plus custom CSV/TSV/JSON overrides, or import SigLIP 2 / CLIP models for English/Chinese natural-language search, external reference-image queries, positive/negative example refinement, and L3 similarity clustering.
- **Hardware Acceleration & VRAM Lifecycle**: Ships with **Windows ML + DirectML** out of the box on Windows (plus optional vendor Execution Providers in Settings) and CPU + optional local NVIDIA CUDA on Linux. Inference runs in an isolated subprocess that exits automatically when idle to free VRAM.
- **Sharing, Backups & Automation**: Share collections via content-addressed `.taggerpack` v3 archives (with or without originals, rating filters, and conflict resolution), create SHA-256 verified `.alicebackup` snapshots with hot-reload restore, and automate local queries via the versioned `--cli` interface.

## User Documentation & Quick Start

Full bilingual user guides (installation, quick start, model import, hardware acceleration, and troubleshooting) are published at:

- **Online User Documentation (EN / 简体中文)**: [https://holybadge.github.io/ALICE/](https://holybadge.github.io/ALICE/)
- **Local Site Preview**: Run a local static preview from `site/` if working from a source checkout.

### Platform Distribution Summary

| Platform | Package | Acceleration | Notes |
| --- | --- | --- | --- |
| **Windows 10 / 11 (x64)** | Unsigned Online Evergreen Windows ML NSIS installer | Built-in Windows ML + DirectML + optional vendor EPs | Requires interactive acceptance of Microsoft component terms (silent `/S` and `/P` installs are rejected) |
| **Linux (x64)** | `.deb` package (Ubuntu x64) or source build | Private CPU ONNX Runtime + optional local NVIDIA CUDA | Build from source on other distributions |

> **Windows runtime privacy note**: ALICE collects no telemetry of its own. The Windows build uses Microsoft Edge WebView2 (with Microsoft Defender SmartScreen enabled by default) and Windows ML (which may send usage diagnostics to Microsoft); see [`NOTICE`](NOTICE) for details and Microsoft privacy links.

## Architecture & Developer Documentation

ALICE decouples its desktop shell, GPU viewer, local catalog service, and inference worker into separate local processes:

- **Desktop Client (`apps/desktop/`)**: React 19 + TypeScript + Tauri 2
- **Native Viewer (`apps/desktop/src-tauri/src/native_viewer/`)**: Independent Rust + `wgpu` + `egui` window
- **Local Sidecar (`apps/local-backend/`, `libs/`)**: C++20 service with SQLite WAL (`schema v8`) over private `stdin`/`stdout` NDJSON RPC
- **Inference Worker (`apps/inference-worker/`)**: On-demand isolated subprocess for tagger and embedding inference

| Guide | Topics |
| --- | --- |
| [Developer Docs Index](docs/README.md) | Complete index of technical docs and SQLite migrations (`v1`–`v8`) |
| [System Architecture](docs/architecture.md) | Process topology, repository layout, data directories, platform boundaries |
| [Domain Model & Database](docs/domain-and-database.md) | Entities, SQLite `schema v8`, `.taggerpack` v3, `.alicebackup` |
| [API & Protocol Contracts](docs/api-contracts.md) | NDJSON RPC allowlist, native viewer IPC, `--cli` JSON contract, query schema |
| [Inference & Models](docs/inference-and-models.md) | Tagger & embedding pipelines, model packages, tag dictionary, EPs |
| [UI System](docs/ui-system.md) | Virtualized views, themes & contrast tokens, native viewer UI, localization |
| [Linux Build Guide](docs/build-linux.md) | Dependencies, ONNX Runtime, CMake presets, `npm run` commands, `.deb` packaging |
| [Windows Build Guide](docs/build-windows.md) | MSVC/vcpkg (`x64-windows-alice`), Windows ML NuGet staging, NSIS packaging |
| [Testing & Verification](docs/testing.md) | CTest, Cargo tests, Python tests, CDP/WebKit UI tests, regression tooling |
| [Licensing & Compliance](docs/licensing-and-compliance.md) | `GPL-3.0-only`, `WINDOWS-ML-EXCEPTION.txt` v1.1, dynamic FFmpeg, notices |

### Building from Source

```bash
# Check toolchain prerequisites
npm run doctor

# Start desktop development mode (builds/stages C++ sidecar + launches Tauri)
npm run dev

# Run full verification suite
npm run check
```

See [CONTRIBUTING.md](CONTRIBUTING.md), [Linux Build Guide](docs/build-linux.md), and [Windows Build Guide](docs/build-windows.md) for platform setup.

## License

- **ALICE source code, branding, and bundled Chinese tag dictionary**: [`GPL-3.0-only`](LICENSE).
- **Windows component linking exception**: Windows builds apply [`WINDOWS-ML-EXCEPTION.txt`](WINDOWS-ML-EXCEPTION.txt) (v1.1, GPLv3 Section 7) strictly for combining ALICE with the specified unmodified Windows ML, MSVC CRT, and WebView2 components.
- **Dynamic FFmpeg on Windows**: Links FFmpeg dynamically under LGPL-2.1-or-later (`notices/ffmpeg.txt`), supporting user replacement of ABI-compatible DLLs.
- **Third-party attributions**: Full dependency, model, and runtime notices are documented in [`NOTICE`](NOTICE) and [Licensing & Compliance](docs/licensing-and-compliance.md).
