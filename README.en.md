<div align="center">
  <img src="assets/branding/alice-logo.svg" width="128" height="128" alt="ALICE Logo" />
  <h1>ALICE</h1>
  <p><strong>AI-assisted Local Image Collection Explorer</strong></p>
  <p>Skip manual sorting — find local images in seconds by tags, color &amp; offline AI</p>
  <p>
    <a href="README.md">简体中文</a> | <strong>English</strong>
  </p>
  <p>
    <a href="https://holybadge.github.io/ALICE/">User Guide</a> |
    <a href="docs/README.md">Developer Docs</a> |
    <a href="docs/architecture.md">Architecture</a> |
    <a href="CONTRIBUTING.md">Contributing</a>
  </p>
</div>

---

## Overview

Remember the image, not the filename. ALICE (`0.2.1`) is a tag-driven, open-source local smart image library built to end messy folder hunting. Keep every original untouched on disk, curate and retrieve images instantly by tags and OKLab dominant colors out of the box, add offline AI auto-tagging and bilingual semantic search on demand, and drive your catalog from scripts or agents via an open CLI.

## ALICE in action

[![Watch ALICE search a local gallery by description](site/assets/demos/preview.jpg)](https://holybadge.github.io/ALICE/?lang=en&demo=semantic-search#demos)

[Search by description (0:08)](https://holybadge.github.io/ALICE/?lang=en&demo=semantic-search#demos) | [Find similar images (0:07)](https://holybadge.github.io/ALICE/?lang=en&demo=similar-images#demos) | [Search by tag (0:09)](https://holybadge.github.io/ALICE/?lang=en&demo=tag-search#demos) | [Auto-tag with AI (0:42)](https://holybadge.github.io/ALICE/?lang=en&demo=auto-tagging#demos) | [Image details (0:08)](https://holybadge.github.io/ALICE/?lang=en&demo=sidebar#demos)

## Key Features

- **Tag-Driven Library Management**: Organize collections around structured tags with `AND` / `OR` / `NOT` filtering, a built-in 10,860-entry Chinese tag dictionary plus custom CSV/TSV/JSON overrides, bilingual alias search, one-click standard tag copying, saved queries, and up to 6-color OKLab dominant-color ranking.
- **Offline Local AI (Auto-Tagging & Semantic Search)**: Import `wd-eva02-large-tagger-v3` (and compatible ONNX taggers) for batch auto-tagging, and SigLIP 2 / CLIP models for English/Chinese natural-language search, external reference-image queries, and positive/negative example refinement — entirely offline with an isolated worker that exits when idle to free VRAM.
- **Open, Agent-Friendly CLI**: Automate local workflows or connect AI agents via `alice-gallery`, with versioned JSON, `--json-lines` output, and explicit confirmation for designated destructive actions. Run `alice-gallery --help` without opening a catalog.
- **Fast Local Gallery & File Management**: Zero-copy indexing, multi-collection membership, custom covers, folder watching, virtualized masonry/grid/list views with `F11` fullscreen, and an independent Rust + `wgpu` + `egui` native viewer with GPU tiled zoom and non-destructive rotation — plus portable `.taggerpack` v3 sharing bundles and SHA-256 verified `.alicebackup` snapshots.
- **Duplicate & Similarity Review**: Inspect exact SHA-256 duplicates, perceptual dHash/aHash variants, and optional L3 semantic near-duplicate clusters side by side to keep the best copy.
- **Simple, Nearly Out-of-the-Box Setup**: Works immediately with no account or cloud dependency. Windows ships with **Windows ML + DirectML** GPU acceleration built in (plus optional vendor EPs in Settings); Linux ships with CPU inference built in and supports enabling local NVIDIA CUDA, with guided in-app model import.

## User Documentation & Platforms

Full bilingual guides (quick start, installation, model setup, hardware acceleration, CLI, and troubleshooting) are published at:

- **Online User Guide (EN / 简体中文)**: [https://holybadge.github.io/ALICE/](https://holybadge.github.io/ALICE/)
- **Local Site Preview**: Serve `site/` locally if working from a source checkout.

### Supported Platforms

| Platform | Distribution | Acceleration | Notes |
| --- | --- | --- | --- |
| **Windows** (Windows 10 / 11) | Per-user desktop installer | Built-in Windows ML + DirectML + optional vendor EPs | Interactive acceptance of Microsoft component terms is required during installation and upgrade (silent `/S` and `/P` flags are rejected) |
| **Linux** (x86_64) | Official Flatpak from [GitHub Releases](https://github.com/holybadge/ALICE/releases) | Built-in CPU inference; local CUDA import for source or native builds only | [Installation, folder access, and migration](docs/build-linux.md#5-official-linux-release-flatpak) |

> **Windows runtime privacy note**: ALICE collects no telemetry of its own. The Windows build uses Microsoft Edge WebView2 (with Microsoft Defender SmartScreen enabled by default) and Windows ML (which may send usage diagnostics to Microsoft); see [`NOTICE`](NOTICE) for details and Microsoft privacy links.

### Auto-Tagging Speed Guide

![ALICE Auto-Tagging Speed Guide](site/assets/tagger-benchmark-en.png)

See [Hardware Acceleration in the User Guide](https://holybadge.github.io/ALICE/docs.html?lang=en#hardware-benchmark) for setup and model recommendations.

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
| [API & Protocol Contracts](docs/api-contracts.md) | NDJSON RPC allowlist, native viewer IPC, CLI JSON contract, query schema |
| [Inference & Models](docs/inference-and-models.md) | Tagger & embedding pipelines, model packages, tag dictionary, EPs |
| [UI System](docs/ui-system.md) | Virtualized views, themes & contrast tokens, native viewer UI, localization |
| [Linux Build Guide](docs/build-linux.md) | Flatpak releases, native packaging, dependencies, and development commands |
| [Windows Build Guide](docs/build-windows.md) | MSVC/vcpkg (`x64-windows-alice`), Windows ML NuGet staging, NSIS packaging |
| [Testing & Verification](docs/testing.md) | CTest, Cargo tests, Python tests, CDP/WebKit UI tests, regression tooling |
| [Licensing & Compliance](docs/licensing-and-compliance.md) | `GPL-3.0-only`, `WINDOWS-ML-EXCEPTION.txt` v1.1, dynamic FFmpeg, notices |
| [Roadmap](docs/roadmap.md) | Product guardrails, milestone backbone (`0.2.2`–`0.5.0+`), and release quality gates |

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
