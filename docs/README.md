# ALICE Developer Documentation

This directory holds the developer-facing architecture, database, API, inference, UI, build, testing, and compliance references for **ALICE** (`0.2.1`, SQLite schema `v9`).

For end-user installation, quick start, model import, and everyday usage in English and Simplified Chinese, see the [ALICE User Documentation](https://holybadge.github.io/ALICE/).

## Technical References

| Document | Scope |
| --- | --- |
| [System Architecture](architecture.md) | Process topology, repository layout, data directories, and platform boundaries |
| [Domain Model & Database](domain-and-database.md) | Core entities, SQLite schema `v9`, migration chain, `.taggerpack` v3, and `.alicebackup` |
| [API & Protocol Contracts](api-contracts.md) | Desktop NDJSON RPC allowlist, native viewer IPC, `--cli` JSON contract, and query schema |
| [Inference & Models](inference-and-models.md) | Tagger and semantic embedding pipelines, model packages, Chinese tag dictionary, and execution providers |
| [UI System](ui-system.md) | Frontend layout, virtualized views, theme tokens, native viewer window behavior, and localization |
| [Linux Build Guide](build-linux.md) | Ubuntu/Debian dependencies, ONNX Runtime, CMake presets, Tauri build, and `.deb` packaging |
| [Windows Build Guide](build-windows.md) | MSVC/vcpkg (`x64-windows-alice`), Windows ML NuGet staging, NSIS installer packaging, and code signing |
| [Testing & Verification](testing.md) | Automated C++, Rust, Python, CDP/WebKit UI, Windows bundle, and inference regression suites |
| [Licensing & Compliance](licensing-and-compliance.md) | `GPL-3.0-only`, `WINDOWS-ML-EXCEPTION.txt` v1.1, dynamic FFmpeg (LGPL-2.1-or-later), notices, and corresponding source |
| [Roadmap](roadmap.md) | Product positioning, explicit non-goals, milestone backbone (`0.2.2`–`0.5.0+`), and release quality gates |

## SQLite Schema Migrations

`libs/catalog` embeds each migration SQL file and its SHA-256 checksum at CMake configure time:

- [schema-v1.sql](schema-v1.sql) — Core catalog tables (`collections`, `images`, `image_assets`, `collection_images`, `tags`, `models`, `inference_runs`, `tag_observations`, `manual_tag_decisions`, `effective_image_tags`, `image_color_swatches`, `duplicate_*`, `jobs`, `saved_queries`)
- [schema-v2.sql](schema-v2.sql) — Fingerprint source identity, tone statistics, and reuse timestamps
- [schema-v3.sql](schema-v3.sql) — Persistent inference execution jobs and ordered item tables
- [schema-v4.sql](schema-v4.sql) — Disjoint local-catalog vs. uploaded inference execution input descriptors
- [schema-v5.sql](schema-v5.sql) — User-owned `image_user_attributes` (favorites, ratings, notes)
- [schema-v6.sql](schema-v6.sql) — Ranked visual dominant color swatches and `primary_oklab_*` columns
- [schema-v7.sql](schema-v7.sql) — Extended `inference_runs.backend` values for Windows ML and DirectML
- [schema-v8.sql](schema-v8.sql) — Per-model isolated `image_embeddings` vectors for multimodal search and L3 clustering
- [schema-v9.sql](schema-v9.sql) — FTS5 trigram full-text index (`image_search_fts`) over image filenames and user notes with trigger maintenance
- [schema-v10.sql](schema-v10.sql) — embedded AIGC generation metadata (`image_generation_metadata`) and FTS5 trigram expansion to index generation prompts and model names

## Related Repository Guides

- [Contributing Guide](../CONTRIBUTING.md)
- [Scripts Index](../scripts/README.md)
- [Desktop App Notes](../apps/desktop/README.md)
- [Branding Assets](../assets/branding/README.md)
