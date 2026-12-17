# ALICE Roadmap

This document tracks the high-level product milestones, scope boundaries, and engineering priorities for **ALICE** (`0.2.1` baseline, SQLite schema `v8`). Detailed implementation plans and audit records are maintained outside Git.

## Positioning & Non-Goals

ALICE is a **local-first, zero-copy smart image gallery** built around structured tags, OKLab dominant colors, optional offline ONNX inference, and an open `--cli`.

**Explicit non-goals (guardrails):**

- **No black-box file ingestion**: originals always remain in place on disk.
- **No built-in image editor or generator**: integrate smoothly with external tools (Photoshop, ComfyUI, PureRef, upscalers) via drag-out, clipboard, and open-with instead of duplicating them.
- **No hosted public SaaS or account system**: multi-device workflows rely on portable bundles, local backup/restore, path relinking, and optional self-hosted services.
- **No bundled heavy LLM runtime or embedded Python environment**: deterministic local models stay in the isolated ONNX worker; generative VLM workflows connect to user-managed local endpoints (e.g., Ollama / `llama-server`).
- **No native mobile clients**: lightweight mobile browsing is deferred to a future self-hosted read-only Web/PWA companion.

## Milestone Backbone

| Phase | Target | Theme | Core Outcomes |
| --- | --- | --- | --- |
| **Phase 0** | `0.2.2` | **P0 Stabilization Hotfix** | Close data-safety and availability blockers: scoped selection in search results (preventing cross-scope delete), transactional WAL-safe `.alicebackup` restore with readiness verification, automatic embedding invalidation on same-path file overwrite, bounded/non-blocking `embeddings.clusters`, plus high-impact UI/filter/state-sync bug fixes. |
| **Phase 1** | `0.3.0` | **Trustworthy Local Gallery** | **Data safety & watcher reliability** (trailing-edge debounce watcher with manage/unwatch UI, single-instance lock, system trash delete by default, backup fault-injection tests); **large-catalog performance & desktop flow** (independent vector cache generation, persistent content-hash index for `.taggerpack`, cursor-based embedding indexing, attribute filters + SQLite FTS5, drag-in / drag-out / copy-image-to-clipboard); **unified search & settings polish** (consolidate top search bar modes into a unified dropdown/command bar with one-step immediate tag search instead of two-step candidate→Apply, Settings "About" section with version/repo/manual update check, remove redundant tooltips & `?` help popups on self-evident settings); **onboarding & viewer polish** (clear empty-library onboarding, in-app model downloader with mirror support, WinML EP progress/cancel, native viewer paging fix & window reuse); **Smart Collections** (elevating `saved_queries` to first-class sidebar collections). |
| **Phase 2** | `0.4.0` | **Creator Workflows & Cross-Distro Distribution** | AIGC generation metadata parsing & prompt search (ComfyUI / A1111 / Forge / NovelAI); LoRA `.txt` sidecar import/export; native `wgpu` viewer triage & artist helpers (favorites/rating/tagging, 1:1 physical pixels, animated GIF/WebP playback, always-on-top/flip/grayscale); expanded multi-task ONNX tagger support (e.g., PixAI Tagger); root-folder relink & portable mode; Linux Flatpak/AppImage packaging; Windows code signing & in-app updater; **redesigned Local User Page** (asset overview, tag/character insights, triage shortcuts, zero cloud accounts) and full UI localization (`i18n`). |
| **Phase 3** | `0.5.0+` | **Ecosystem, Self-Hosted Services & Platform Expansion** | Demand-gated expansion driven by real usage: macOS Apple Silicon (`CoreML` EP + Metal + notarization); local ONNX OCR into FTS5; zero-port browser clipper via Native Messaging; BYO local VLM connector; Linux non-NVIDIA GPU EPs (ROCm / OpenVINO / Vulkan); and the self-hosted network stack (LAN/self-hosted inference node → read-only Web/PWA sharing → content-addressed incremental sync). |

## Cross-Release Quality Gates

Every release milestone requires:

1. Full green verification across C++ (`ctest`), Rust (`cargo fmt` / `cargo test`), Python, desktop UI/E2E tests, `npm run version:check`, and `npm run docs:check`.
2. Automated migration and backup/restore verification for any schema or persistence change.
3. Synthetic scale benchmarks (50k / 100k+ catalog queries, semantic cache rebuild frequency, worst-case clustering latency, and idle VRAM release) before shipping performance-sensitive changes.
4. Strict licensing compliance (`GPL-3.0-only`, `WINDOWS-ML-EXCEPTION.txt` v1.1, dynamic LGPL FFmpeg notices/corresponding source — evaluating lightweight MIT/BSD GIF decoding once cost-verified rather than bundling FFmpeg indefinitely for unscheduled video features).
