# Domain Model & Database

> **Document Type**: Living Technical Reference

ALICE persists all catalog state in a local SQLite database (`catalog.sqlite3`) configured in WAL mode (`PRAGMA journal_mode = WAL`, `PRAGMA synchronous = NORMAL`, `PRAGMA foreign_keys = ON`, `PRAGMA busy_timeout = 5000`). The database is designed to scale smoothly up to 100,000 images across multiple collections.

## Core Domain Entities

- **Identity Model**: Tables use internal 64-bit `INTEGER PRIMARY KEY` columns for fast joins and cursor tie-breakers, paired with stable RFC 9562 **UUIDv7** identifiers (`uuid`) for all external APIs, jobs, and exchange formats.
- **`collections` & `collection_images`**: Logical image groupings with optional custom `cover_image_id` and per-collection ordering (`position`). Removing an image from a collection deletes only its membership row; deleting a collection removes its memberships, collection-scoped `saved_queries`, and any images orphaned from all collections while leaving original files on disk untouched.
- **`images` & `image_assets`**: Separates logical image content (dimensions, EXIF orientation, MIME type, alpha/animation flags, timestamps, perceptual fingerprints, dominant color metadata, `active_inference_run_id`) from physical file locations (`image_assets`). Standard desktop imports deduplicate by canonical file path; `.taggerpack` imports match existing images by `content_sha256`.
- **`image_user_attributes`**: Stores user-owned favorites, 0–5 ratings, and notes (up to 4,000 characters), kept separate from model-predicted rating tags.
- **`image_color_swatches`**: Stores up to 6 weighted visual dominant colors per image in OKLab and sRGB (extracted deterministically via spectral-residual saliency-weighted OKLab clustering and candidate merging). Rank 0 is mirrored onto `images.primary_oklab_*` and scalar hue/saturation/lightness/bucket columns.
- **Tag Pipeline (`tag_vocabularies`, `tags`, `models`, `inference_runs`, `tag_observations`, `manual_tag_decisions`, `effective_image_tags`)**:
  - `tag_observations` records immutable per-run model or imported predictions.
  - `manual_tag_decisions` records explicit user `accepted` or `rejected` overrides.
  - `effective_image_tags` is a materialized current-state table rebuilt atomically in the same transaction as inference persistence or manual tag edits: imported observations are overlaid by the image's `active_inference_run_id`, then `manual accepted` overrides and `manual rejected` removals are applied.
- **`image_embeddings`**: Stores per-model semantic vectors keyed by `PRIMARY KEY (model_id, model_revision, image_id)` with `ON DELETE CASCADE` from `images(id)`. Supports `fp16` (`dimension * 2` bytes), `int8` (`dimension` bytes + `scale > 0`), and `fp32` (`dimension * 4` bytes) alongside original `l2_norm`.
- **Duplicate Review (`duplicate_groups`, `duplicate_group_members`, `duplicate_exclusions`)**: Stores `candidate`, `confirmed` (with required `canonical_image_id`), and `ignored` groups from deterministic L1/L2 fingerprint detection (`strict` or `variants` standards). User "not duplicate" pairs in `duplicate_exclusions` are stored in sorted internal-ID order and block future candidate grouping and L3 semantic clustering across excluded pairs.
- **`jobs` & `saved_queries`**: Persistent, recoverable background job queue (`scan`, `thumbnail`, `duplicateDetection`, `inference`, `modelInstall`, `embeddings.index`) with atomic `BEGIN IMMEDIATE` claiming (`queued → running`) and startup recovery (`running → queued` preserving completed progress). `saved_queries` persists schema-versioned (`queryVersion: 1`) filter drafts up to 64 KiB.

## Indexing & Query Execution

All desktop filters compile into parameterized SQL in `libs/catalog`:

- **Tag Logic**: `effective_image_tags` is indexed on `(tag_id, image_id)` for `AND`/`OR`/`NOT` (`EXISTS` / `NOT EXISTS`) queries and `(tag_id, confidence DESC, image_id DESC)` for confidence sorting.
- **Color Queries**: `image_color_swatches` is indexed by `color_bucket` (`idx_color_swatches_bucket`) to filter dominant-color membership and score OKLab distance or matched color weight (`colorWeight` / `colorSimilarity`).
- **Keyset Cursor Pagination**: Every sort appends `images.id` as a deterministic tie-breaker and captures a first-page `snapshotImportedAt` + max internal `id` bound so concurrent imports keep pagination stable. Cursors are base64url-encoded JSON bound to a SHA-256 hash of the normalized query.
- **In-Memory Semantic Index Cache**: `CatalogDatabase::SemanticIndexCache` lazily loads contiguous vector buffers per `(model_id, model_revision)`, invalidates automatically across processes via `PRAGMA data_version`, and scores cosine similarity using runtime-detected `AVX2 + FMA + F16C` on x86_64 with a portable scalar fallback and multi-threaded chunking.

## Schema Snapshot and Migrations

The generated [schema snapshot](schema.sql) shows the current tables, indexes, and triggers. It contains DDL only: it does not populate `schema_migrations` and must not be used to initialize or upgrade an ALICE catalog.

The executable SQL lives in [`libs/catalog/migrations/`](../libs/catalog/migrations/). CMake embeds each migration's SQL and SHA-256 checksum. On open, `CatalogDatabase::open` verifies recorded checksums, applies each pending migration in its own `BEGIN IMMEDIATE` transaction, and runs `PRAGMA foreign_key_check`. It rejects catalogs with mismatched checksums or a schema newer than this application. Keep released migration files unchanged; add a new version for schema changes.

| Version | Summary |
| --- | --- |
| `v1` | Base catalog, tag materialization, swatches, duplicates, jobs, and saved queries |
| `v2` | Fingerprint cache source identity (`file_size`, `mtime`), tone mean/stddev, and timestamp |
| `v3` | `inference_execution_jobs` and `inference_execution_items` |
| `v4` | Distinct input descriptors (`local_catalog` vs. `uploaded`) on execution items |
| `v5` | `image_user_attributes` (favorite, 0–5 rating, notes) |
| `v6` | Ranked multi-swatch dominant colors and `primary_oklab_*` rename |
| `v7` | Extended `inference_runs.backend` values (`onnx_winml`, `onnx_directml`) |
| `v8` | `image_embeddings` table with `(model_id, model_revision, image_id)` primary key |
| `v9` | FTS5 trigram index for filenames and user notes |
| `v10` | Embedded generation metadata and FTS indexing of prompts and model names |

After adding a migration, regenerate the snapshot from the repository root using Python with SQLite 3.37+ and FTS5 enabled:

```bash
uv run --no-project python scripts/generate_schema_snapshot.py
```

Linux CI replays the migrations and checks the snapshot for changes with `--check`.

## `.taggerpack` v3 Exchange Format

Implemented in `apps/desktop/src-tauri/src/data_exchange/`, `.taggerpack` is a ZIP archive for sharing collections with or without original image files:

- **Structure**: Root `manifest.json` (`format: "alice-image-exchange"`, `version: 3`, `exportedAt`, `images[]`) plus optional `originals/<contentSha256>.<ext>` entries. Importers also read `version: 2` archives (`originals/<uuid>.<ext>`).
- **Content Addressing & Integrity**: Every v3 image entry carries a 64-character lowercase `contentSha256` (and `archivePath`, `archiveSize`, `archiveSha256` when originals are included). On import, existing catalog images are matched by `contentSha256` across machines, and tag conflicts follow user-selected skip, merge, or overwrite policies.
- **Data-only Export**: The exporter reads local originals to compute content hashes but does not include their bytes. It reports and skips missing or unreadable originals. If none of the selected records can be hashed, it does not replace the destination file.
- **Privacy & Safety Limits**: Exports omit local filesystem paths, optionally filter by content rating, and optionally strip favorites, ratings, and notes. Archives are bounded to 100,000 images, 100,001 ZIP entries, 64 MiB manifest, and 50 GiB total uncompressed payload. Importers reject path traversal, duplicate or case-colliding entries, symlinks, and undeclared files, staging extracted originals atomically into `imported-assets/<uuid>/`.

## `.alicebackup` Snapshot Format

Implemented in `apps/desktop/src-tauri/src/catalog_backup.rs`, `.alicebackup` is a full-catalog SQLite snapshot ZIP for local backup and hot-reload restore:

- **Structure**: Contains `backup-manifest.json` (`format: "alice-catalog-backup"`, `version: 1`, `appVersion`, `createdAt`, `schemaVersion`, `databaseFile`, `databaseSize`, `databaseSha256`, `imageCount`, `collectionCount`) and `catalog.sqlite3`.
- **Consistent Creation & Restore**: The sidecar executes SQLite `VACUUM INTO` (`catalog.backup` RPC) to produce a consistent single-file database snapshot, which Rust hashes and zips. Restore verifies the SQLite header, SHA-256 digest, and `schemaVersion <= 10` bound, preserves a safety copy of the active database, swaps in the restored file, and hot-restarts the sidecar.
