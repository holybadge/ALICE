<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/branding/alice-banner-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="assets/branding/alice-banner-light.png" />
    <img src="assets/branding/alice-banner-light.png" alt="ALICE — Smart local library for organizing, search, and sharing" width="100%" />
  </picture>

  <p>
    <a href="README.md">简体中文</a> | <strong>English</strong>
  </p>
  <p>
    <a href="https://holybadge.github.io/ALICE/?lang=en">Showcase &amp; User Guide</a> |
    <a href="https://github.com/holybadge/ALICE/releases/latest">Download v0.2.2</a> |
    <a href="docs/README.md">Developer Docs</a> |
    <a href="docs/architecture.md">Architecture</a> |
    <a href="CONTRIBUTING.md">Contributing</a>
  </p>
</div>

---

## Overview

**A smart local image library for automated organizing, search, and sharing.**

Automate cataloging with tags, offline semantics, and rich metadata so references surface in seconds and curated sets share in one click. ALICE (`v0.2.2`) keeps every original file untouched in place on disk. Organize massive collections by structured tags and image metadata (resolution, aspect ratio, dominant colors, file size, container format, and AIGC generation parameters), import optional local AI models for batch auto-tagging and natural-language or visual search, and automate workflows through an open local CLI.

## ALICE in Action

[![Watch ALICE search a local gallery by description](site/assets/demos/preview.jpg)](https://holybadge.github.io/ALICE/?lang=en&demo=semantic-search#demos)

[Search by tag (0:09)](https://holybadge.github.io/ALICE/?lang=en&demo=tag-search#demos) | [Search by description (0:08)](https://holybadge.github.io/ALICE/?lang=en&demo=semantic-search#demos) | [Find similar images (0:07)](https://holybadge.github.io/ALICE/?lang=en&demo=similar-images#demos) | [Auto-tag with AI (0:42)](https://holybadge.github.io/ALICE/?lang=en&demo=auto-tagging#demos) | [Image details (0:08)](https://holybadge.github.io/ALICE/?lang=en&demo=sidebar#demos)

<table>
  <tr>
    <td width="50%">
      <img src="site/assets/brand/showcase-sidebar.png" alt="ALICE masonry gallery and structured metadata sidebar" />
      <br /><sub><strong>Gallery &amp; Metadata Sidebar</strong>: categorized character, general, and rating tags alongside dimensions, size, and format</sub>
    </td>
    <td width="50%">
      <img src="site/assets/brand/showcase-similar.png" alt="ALICE visual similarity and perceptual fingerprint search" />
      <br /><sub><strong>Visual Search &amp; Deduplication</strong>: switch between semantic similarity and perceptual fingerprints with a live threshold slider</sub>
    </td>
  </tr>
</table>

## Key Capabilities

- **Tag-Driven Auto-Organization**: Index local folders with zero copying or renaming. Combine `AND` / `OR` / `NOT` tag queries, a built-in 10,860-entry bilingual tag dictionary with custom CSV / TSV / JSON overrides, saved filters, and optional offline ONNX taggers (`wd-eva02-large-tagger-v3` and compatible models) to classify thousands of references automatically.
- **Offline Semantic & Visual Search**: Import SigLIP 2 or CLIP models locally to search by English or Chinese natural-language descriptions, find similar images from external references, and refine results with similarity thresholds — running in an isolated worker that exits idle to free 100% of GPU VRAM.
- **Rich Image Metadata Filtering**: Automatically extract and combine filters across resolution, aspect ratio, dominant colors, file size, container format, ratings, and AIGC generation parameters (WebUI / ComfyUI / NovelAI) to pinpoint exact reference specs.
- **Fast Gallery & Native wgpu Viewer**: Browse smoothly in virtualized masonry, grid, or list views with `F11` fullscreen and live folder watching. Open originals in the independent Rust + `wgpu` + `egui` viewer featuring GPU tiled zoom, non-destructive rotation, ICC color management, animated playback controls, and mirror / grayscale view helpers.
- **One-Click Sharing & Safe Migration**: Export curated sets as portable `.taggerpack` v3 bundles, write LoRA `.txt` tag sidecars with conflict protection, take SHA-256 verified `.alicebackup` catalog snapshots, relink moved drive paths losslessly, and review exact SHA-256, perceptual fingerprint, and semantic near-duplicates side by side.
- **Controlled Local CLI for Scripts & Agents**: Invoke `alice-gallery` with zero open network ports for versioned JSON and `--json-lines` output, sharing the exact same validation and SQLite WAL catalog as the desktop app (explicit confirmation required for destructive actions). Run `alice-gallery --help` without opening a catalog.

## User Guide & Platforms

Full bilingual guides (quick start, installation, model setup, hardware acceleration, CLI, and troubleshooting) are published at:

- **Online Showcase & User Guide (English / 简体中文)**: [https://holybadge.github.io/ALICE/?lang=en](https://holybadge.github.io/ALICE/?lang=en)
- **Local Site Preview**: Serve `site/` locally if working from a source checkout.

### Supported Platforms

| Platform | Distribution | Acceleration | Notes |
| --- | --- | --- | --- |
| **Windows** (Windows 10 / 11, x64) | NSIS desktop installer from [GitHub Releases](https://github.com/holybadge/ALICE/releases/latest) | Built-in Windows ML + DirectML, plus optional vendor EPs (e.g., TensorRT RTX) in Settings | Interactive acceptance of Microsoft component terms is required during installation and upgrade (silent `/S` and `/P` flags are rejected) |
| **Linux** (x86_64) | Official Flatpak from [GitHub Releases](https://github.com/holybadge/ALICE/releases/latest) | Built-in CPU inference; local NVIDIA CUDA import for source or native builds | [Installation, folder access, and migration](docs/build-linux.md#5-official-linux-release-flatpak) |

> **Windows runtime privacy note**: ALICE collects no telemetry of its own. The Windows build uses Microsoft Edge WebView2 (with Microsoft Defender SmartScreen enabled by default) and Windows ML (which may send usage diagnostics to Microsoft); see [`NOTICE`](NOTICE) for details and Microsoft privacy links.

### Auto-Tagging Speed Guide

![ALICE Auto-Tagging Speed Guide](site/assets/tagger-benchmark-en.png)

See [Hardware Acceleration in the User Guide](https://holybadge.github.io/ALICE/docs.html?lang=en#hardware-benchmark) for setup and model recommendations.

## Local Architecture & Developer Docs

![ALICE Local Architecture](site/assets/brand/architecture-en.png)

ALICE decouples its desktop shell, GPU viewer, local catalog service, and inference worker into separate local processes:

- **Desktop Client (`apps/desktop/`)**: React 19 + TypeScript + Tauri 2
- **Native Viewer (`apps/desktop/src-tauri/src/native_viewer/`)**: Independent Rust + `wgpu` + `egui` window
- **Local Sidecar (`apps/local-backend/`, `libs/`)**: C++20 service with SQLite WAL (`schema v10`) over private `stdin` / `stdout` NDJSON RPC
- **Inference Worker (`apps/inference-worker/`)**: On-demand isolated subprocess for tagger and embedding inference

| Guide | Topics |
| --- | --- |
| [Developer Docs Index](docs/README.md) | Complete index of technical docs and SQLite migrations (`v1`–`v10`) |
| [System Architecture](docs/architecture.md) | Process topology, repository layout, data directories, platform boundaries |
| [Domain Model & Database](docs/domain-and-database.md) | Entities, SQLite `schema v10`, `.taggerpack` v3, `.alicebackup` |
| [API & Protocol Contracts](docs/api-contracts.md) | NDJSON RPC allowlist, native viewer IPC, CLI JSON contract, query schema |
| [Inference & Models](docs/inference-and-models.md) | Tagger & embedding pipelines, model packages, tag dictionary, EPs |
| [UI System](docs/ui-system.md) | Virtualized views, themes & contrast tokens, native viewer UI, localization |
| [Linux Build Guide](docs/build-linux.md) | Flatpak releases, native packaging, dependencies, and development commands |
| [Windows Build Guide](docs/build-windows.md) | MSVC / vcpkg (`x64-windows-alice`), Windows ML NuGet staging, NSIS packaging |
| [Testing & Verification](docs/testing.md) | CTest, Cargo tests, Python tests, CDP / WebKit UI tests, regression tooling |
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
