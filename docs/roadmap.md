# ALICE Roadmap

This document tracks the high-level product milestones, scope boundaries, and engineering priorities for **ALICE** (`0.2.2` release baseline; SQLite schema `v10` on `main`). Detailed implementation plans and audit records are maintained outside Git.

## Positioning & Non-Goals

ALICE is a **local-first, zero-copy smart image gallery** built around structured tags, OKLab dominant colors, optional offline ONNX inference, and an open CLI.

**Explicit non-goals (guardrails):**

- **No black-box file ingestion**: originals always remain in place on disk.
- **No built-in image editor or generator**: integrate smoothly with external tools (Photoshop, ComfyUI, PureRef, upscalers) via drag-out, clipboard, and open-with instead of duplicating them.
- **No hosted public SaaS or account system**: multi-device workflows rely on portable bundles, local backup/restore, path relinking, and optional self-hosted services.
- **No bundled heavy LLM runtime or embedded Python environment**: deterministic local models stay in the isolated ONNX worker; generative VLM workflows connect to user-managed local endpoints (e.g., Ollama / `llama-server`).
- **No native mobile clients**: lightweight mobile browsing is deferred to a future self-hosted read-only Web/PWA companion.

## Milestone Backbone

| Phase | Target | Theme | Core Outcomes |
| --- | --- | --- | --- |
| **Phase 0** | `0.2.2` | **P0 Stabilization Hotfix** *(Done)* | Close data-safety and availability blockers: scoped selection in search results (preventing cross-scope delete), transactional WAL-safe `.alicebackup` restore with readiness verification, automatic embedding invalidation on same-path file overwrite, bounded/non-blocking `embeddings.clusters`, plus high-impact UI/filter/state-sync bug fixes. |
| **Phase 1** | `0.3.0` | **Trustworthy Local Gallery** *(Done)* | **Data safety & watcher reliability** (trailing-edge debounce watcher with manage/unwatch UI, single-instance lock, system trash delete by default, backup/trash tests, CI Rust test gate); **large-catalog performance & desktop flow** (per-model vector cache fingerprint, persistent content-hash index for `.taggerpack`, keyset-paginated embedding indexing, `favorite`/`rating`/`hasNote` filters + SQLite `schema v9` FTS5 trigram search, drag-in import, copy-image-to-clipboard, CLI cursor & `jobs wait`); **unified search & settings polish** (embedded search mode dropdown, one-step immediate tag search, Settings "About" with manual update check, Settings help declutter); **onboarding & viewer polish** (actionable empty-library onboarding, in-app resumable model downloader with HF/ModelScope mirrors & SHA-256 verification, native viewer single-window reuse & end-of-queue paging); **Smart Collections** (first-class sidebar presets + saved queries). |
| **Phase 2** | `0.4.0` | **Creator Workflows & Cross-Distro Distribution** *(Core Complete)* | **AIGC & LoRA workflows** (`schema v10` metadata parsing for ComfyUI / A1111 / Forge / NovelAI with FTS5 prompt search & detail panel viewer; bidirectional LoRA `.txt` tag sidecar import/export); **native `wgpu` viewer upgrades** (live favorite/rating/tag triage, 1:1 physical pixels, animated GIF/WebP playback with frame stepping, always-on-top / horizontal flip / grayscale artist helpers, ICC/CICP color-profile conversion to sRGB via `moxcms` shared with clipboard image copy); **multi-task ONNX tagger contract** (NCHW/RGB/preprocess-v2/sigmoid support + `pixai-v0.9` packager preset); **large-gallery scan & worker pipeline** (fixed-pool concurrent image preparation, offloaded & batched AIGC metadata persistence, indexed prefix availability reconciliation, lost-wakeup fix across all background workers); **portability & migration** (root-folder prefix relink via RPC/CLI/Settings + `--data-dir` / `ALICE_DATA_DIR` / portable marker mode); **redesigned Local User Page, tabbed Settings UI/UX with cross-tab search & full EN `i18n`** (100% EN coverage across desktop UI); **Linux cross-distro packaging** (AppImage & Flatpak build scripts/manifests). *Remaining release-infra follow-ups: Windows Authenticode signing & `tauri-plugin-updater` release channel, and real-hardware GPU throughput benchmarks.* |
| **Phase 3** | `0.5.0+` | **Ecosystem, Self-Hosted Services & Platform Expansion** | Demand-gated expansion driven by real usage: macOS Apple Silicon (`CoreML` EP + Metal + notarization); local ONNX OCR into FTS5; zero-port browser clipper via Native Messaging; BYO local VLM connector; Linux non-NVIDIA GPU EPs (ROCm / OpenVINO / Vulkan); and the self-hosted network stack (LAN/self-hosted inference node → read-only Web/PWA sharing → content-addressed incremental sync). |

## Cross-Release Quality Gates

Every release milestone requires:

1. Full green verification across C++ (`ctest`), Rust (`cargo fmt` / `cargo test`), Python, desktop UI/E2E tests, `npm run version:check`, and `npm run docs:check`.
2. Automated migration and backup/restore verification for any schema or persistence change.
3. Synthetic scale benchmarks (50k / 100k+ catalog queries, semantic cache rebuild frequency, worst-case clustering latency, and idle VRAM release) before shipping performance-sensitive changes.
4. Strict licensing compliance (`GPL-3.0-only`, `WINDOWS-ML-EXCEPTION.txt` v1.1, dynamic LGPL FFmpeg notices/corresponding source — evaluating lightweight MIT/BSD GIF decoding once cost-verified rather than bundling FFmpeg indefinitely for unscheduled video features).
