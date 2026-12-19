# API & Protocol Contracts

> **Document Type**: Living Technical Reference

ALICE separates its local interfaces into four explicit contracts: the desktop-to-sidecar NDJSON RPC transport, the native viewer IPC protocol, the one-shot CLI, and the unified query schema. All external JSON payloads use `camelCase` keys and explicit `schemaVersion: 1`.

## 1. Desktop-to-Sidecar NDJSON RPC

Tauri spawns `alice-gallery --stdio --database <absolute-path>` and exchanges newline-delimited UTF-8 JSON frames (max 1 MiB per frame) over `stdin`/`stdout`. Protocol framing uses `"v": 1` with RFC 9562 UUIDv7 request IDs; asynchronous progress uses event frames on the same stream:

```json
{"v":1,"id":"0194...","method":"health","params":{}}
{"v":1,"id":"0194...","ok":true,"result":{"schemaVersion":1,"status":"ok"}}
{"v":1,"id":"0194...","ok":false,"error":{"code":"invalid_params","message":"...","retryable":false}}
{"v":1,"event":"job.updated","data":{"id":"0194...","type":"inference","status":"running","completed":12,"total":60,"updatedAt":1784800000000}}
```

Transport error codes: `invalid_request`, `invalid_params`, `frame_too_large`, `method_not_found`, `seed_not_indexed`, and `service_error`.

### Frontend RPC Allowlist

`apps/desktop/src-tauri/src/backend_process.rs` (`allowed_methods()`) restricts WebView calls to the following methods:

| Domain | Allowed Methods |
| --- | --- |
| System & Runtime | `health`, `catalog.backup`, `catalog.relinkPrefix`, `inference.windowsMl.status`, `inference.windowsMl.installProviders` |
| Collections | `collections.list`, `collections.create`, `collections.rename`, `collections.cover.set`, `collections.delete`, `collections.images.add`, `collections.images.remove` |
| Images & Files | `images.query`, `images.summaries`, `images.attributes.update`, `images.availability.check`, `images.importFiles`, `images.files.copy`, `images.removeFromIndex`, `images.deleteOriginals`, `images.preview.fetch`, `images.generationMetadata.get`, `directories.scan` |
| Saved Queries | `savedQueries.list`, `savedQueries.create`, `savedQueries.rename`, `savedQueries.delete` |
| Thumbnails | `thumbnails.create`, `thumbnails.fetch` |
| Tags | `tags.search`, `images.tags.get`, `images.tags.batchGet`, `images.tags.manual`, `tags.sidecar.export`, `tags.sidecar.import` |
| Models & Tagger | `models.list`, `models.install`, `inference.create` |
| Semantic Search | `embeddings.models.list`, `embeddings.models.install`, `embeddings.index`, `embeddings.missing`, `embeddings.upsert`, `embeddings.search`, `embeddings.clusters`, `embeddings.deleteModel` |
| Duplicates | `duplicates.detect`, `duplicates.create`, `duplicates.list`, `duplicates.review`, `duplicates.excludePair`, `duplicates.similar` |
| Jobs | `jobs.list`, `jobs.update` |

Internal sidecar methods (`thumbnails.resolve`, `images.original.resolve`, `jobs.create`, `jobs.claim`) stay inside the Rust/C++ boundary and are called only by the Tauri host or backend workers.

### High-Risk Operation Guards

- **`images.deleteOriginals`**: Accepts 1–100 unique image UUIDv7s with an exact confirmation token (`"confirmation": "deleteOriginalFiles"`). Pre-flight verifies every target has a single regular non-symlink desktop asset matching stored `size`/`mtime` and no active scan/thumbnail/inference jobs, then deletes files and cleans up catalog rows with per-item failure reporting (`asset_changed`, `file_delete_failed`, `catalog_cleanup_failed`).
- **`images.tags.manual`**: Accepts 1–500 `imageIds`, 1–100 `tagIds`, and a maximum Cartesian product of 5,000 for operations `accept`, `reject`, and `removeManualDecision`.
- **`thumbnails.create` / `thumbnails.fetch`**: Supports `economy` (384 px / Q50), `balanced` (640 px / Q58), and `quality` (768 px / Q70) profiles. The desktop frontend loads cached bytes through the Tauri `tagger-asset://` custom protocol.

## 2. Native Viewer Command Interface

The Tauri host (`apps/desktop/src-tauri/src/native_viewer_host.rs`) exposes two commands to the frontend:

- **`native_preview_open`**: Accepts up to 10,000 image summaries (UUID, display metadata, optional thumbnail proxy payload up to 32 MiB total), `activeImageId`, theme (`light` | `dark`), and an optional `viewerId`. When `viewerId` is omitted, Rust spawns a new `alice-desktop` native viewer subprocess and returns its `viewerId`; when provided, it updates that existing viewer instance.
- **`native_preview_theme`**: Broadcasts `light` or `dark` theme updates to all active viewer windows.

The host resolves original file paths and expected byte sizes for the active item and its immediate neighbors via internal `images.original.resolve` and sends them to the viewer child over private `stdin`. As the user navigates, the viewer sends UUID-only `resolve` and `preview` requests on `stdout`, plus `{event: "navigate", viewerId, imageId, direction}` when approaching the end of a paginated list so React can load the next page for that viewer session.

## 3. Controlled Local CLI (`alice-gallery`)

`alice-gallery --database /abs/path/to/catalog.sqlite3 <command> [options]` provides a script- and agent-friendly interface backed by `LocalService` (`apps/local-backend/cli_runner.cpp`). The standalone [ALICE CLI Skill](../skills/alice-cli/SKILL.md) provides agent-facing usage examples. Startup paths must be absolute. `--model-repository` imports a model repository; it does not just select a directory for the duration of the command.

Run `alice-gallery --help` (`-h`, or no arguments) for text help, `alice-gallery --version` (`-V`) for a plain-text version, `alice-gallery help` for versioned JSON help, or `alice-gallery [--database /abs/path/to/catalog.sqlite3] doctor [options]` for service-account diagnostics (strictly immutable by default; SQL-read-only with `--allow-live-wal`). None of these creates a catalog or parent directory, migrates an existing catalog, or initializes/modifies the model root; default `doctor` also writes zero WAL/SHM/journal sidecars. `doctor` rejects `--model-repository` with exit code `2` so it never imports models. Use version flags on their own. Other commands open the catalog normally, which can create or migrate it and register installed model metadata. They are not strictly read-only. Startup path options accept space-separated or `--option=/absolute/path` syntax. A standalone `--` before the command ends startup option parsing; it is not used in `--stdio` mode.

### Output & Exit Codes

- Default output is a single-line JSON envelope:
  ```json
  {"schemaVersion":1,"ok":true,"command":"health","result":{...}}
  {"schemaVersion":1,"ok":false,"command":"...","error":{"code":"...","message":"..."}}
  ```
- `--json-lines` emits one compact JSON array entry per line on success, with no envelope or pagination metadata. For `images query` pagination, omit `--json-lines` and pass `result.nextCursor` to `--cursor` with identical filters and sort settings. Command errors still use the JSON envelope.
- Exit codes: `0` (success), `1` (runtime error, not found, failed `doctor` checks with `error.code == "diagnostics_failed"`, or a wait that did not end in success), `2` (usage, validation, or startup error). Startup errors go to stderr; failed or cancelled jobs and failed `doctor` runs return a result envelope with exit code `1`.

### CLI Commands

| Command | Purpose |
| --- | --- |
| `help` | Print command list and destructive-method guard list |
| `doctor [--require-catalog] [--allow-live-wal] [--min-images N] [--min-available-images N] [--require-tag-model ID]... [--require-embedding-model ID]... [--require-text-search] [--min-tag-coverage R] [--min-embedding-coverage R]` | Service-account diagnostics verifying the executable, optional catalog, installed models, and tag/embedding coverage thresholds (strictly immutable by default with zero files/sidecars created; SQL-read-only with `--allow-live-wal`; never migrates schemas or cleans model staging) |
| `health` | Report app version, catalog schema version, capabilities, and backend probes |
| `collections list [--json-lines]` | List collections |
| `models list [--json-lines]` | List installed tagger models |
| `tags search <query> [--limit N] [--json-lines]` | Search vocabulary tags |
| `images query [filters...] [--sort FIELD] [--direction asc\|desc] [--limit N] [--compact] [--json-lines]` | Run deterministic catalog query |
| `images tags <image-id>` | Fetch effective tags and manual decisions for one image |
| `images tags-batch <image-id>... [--json-lines]` | Fetch effective tags and manual decisions for up to 100 unique images |
| `images previews <image-id>... [--profile economy\|balanced\|quality] [--json-lines]` | Resolve or generate local preview files for up to 24 unique images |
| `embeddings models [--json-lines]` | List installed and indexed semantic models |
| `embeddings missing --model ID --revision REV [--collection ID] [--limit N] [--json-lines]` | List unindexed available images |
| `embeddings search --model ID --revision REV [--text QUERY] [--reference-image PATH] [--like ID]... [--dislike ID]... [--negative-weight W] [--vector JSON] [filters...] [--min-score S] [--limit N] [--compact] [--json-lines]` | Run multimodal semantic search with optional deterministic filters |
| `embeddings clusters --model ID --revision REV [--collection ID] [--min-similarity S] [--max-group-size N] [--limit N] [--json-lines]` | Run L3 semantic similarity clustering |
| `embeddings index --model ID --revision REV [options] [--wait]` | Enqueue a recoverable background embedding job and optionally wait |
| `jobs list [--status STATUS] [--limit N] [--json-lines]` | List background jobs |
| `jobs wait <job-id> [--poll-ms N] [--timeout-sec N]` | Poll a job until terminal or timeout |
| `catalog relink --from OLD_PREFIX --to NEW_PREFIX [--apply] [--no-verify] [--sample-limit N]` | Preview or apply a catalog path-prefix update; does not move originals |
| `rpc <method> [--params JSON \| --params-file PATH] [--confirm-destructive]` | Invoke any supported NDJSON RPC method |

One-shot commands do not start or wake desktop workers. If an indexing job remains queued, start a backend on the same catalog or trigger a desktop RPC to wake its worker. `--wait` only polls the catalog.

`doctor` accepts an optional `--database /abs/path/to/catalog.sqlite3` (rejecting `.`/`..` traversal components and symlinked ancestors/files/sidecars) and rejects `--model-repository` (exit `2`). By default (`readOnly: true`, `sqlReadOnly: true`, `strictlyImmutable: true`, `readMode: "immutable"`), quiescent, cleanly closed catalogs are inspected with SQLite `immutable=1`, `SQLITE_OPEN_NOFOLLOW`, `PRAGMA temp_store=MEMORY`, and a postflight stability recheck of sidecars and the main file; any `-journal` sidecar fails closed with `journal_unreadable`, any `-wal` (including zero-byte) or `-shm` sidecar fails closed with `wal_unreadable`, and main-file size/mtime changes during inspection fail closed with `unreadable` so zero files or sidecars are created or modified. Reliable immutable inspection requires the catalog to remain quiescent throughout the operation; preflight and postflight probes detect sidecar or file changes but cannot provide atomic exclusion against concurrent writers. Pass `--allow-live-wal` only when intentionally inspecting a live WAL catalog where both `-wal` and `-shm` already exist and no `-journal` exists (`readMode: "live_wal_readonly"`, `readOnly: false`, `sqlReadOnly: true`, `strictlyImmutable: false`, `PRAGMA query_only=ON`, `SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE`; incomplete WAL/SHM pairs and rollback journals still fail closed). `--allow-live-wal` never creates the catalog or parent directory, never runs migrations, and never writes SQL data, but because SQLite's WAL reader maps `-shm`, it cannot guarantee zero `-shm` interaction or creation in a writable directory if a concurrent writer closes mid-check. Coverage ratios return `0.0` for empty catalogs, use the highest coverage among installed dimension-consistent revisions per model ID, prefer indexed quantization over manifest `defaultQuantization`, and exclude models with stored or manifest dimension mismatches. When `--require-text-search` is combined with `--require-embedding-model`, at least one required model must be text-search-ready (and indexed when the catalog is non-empty). Duplicate singleton thresholds and option-like model IDs exit `2`.

RPC methods `images.deleteOriginals`, `images.removeFromIndex`, `collections.delete`, `embeddings.deleteModel`, and `savedQueries.delete` require `--confirm-destructive`. So does `catalog.relinkPrefix` when `dryRun` is `false`. Omitting confirmation exits with code `2` and `destructive_confirmation_required`. With the dedicated `catalog relink` command, previews are the default and `--apply` confirms the change.

`images.removeFromIndex` accepts `dryRun: true` to check for blocking jobs without mutating the catalog. A successful preflight does not reserve those records. `tags.sidecar.export` preserves existing `.txt` captions by default; explicit `overwrite: true` replaces a regular file only when the new caption is nonempty. Multiple selected images resolving to one caption path in the same request are reported as `ambiguous_target` instead of writing it.

### Agent Search & Preview Workflow

1. Use `images query --compact` or `embeddings search … --compact` to retrieve candidates. Both return `result.items[]` entries with `imageId`, `displayName`, `path`, `width`, `height`, `availability`, and `score` (`null` for deterministic queries). Ordering, pagination for queries, and semantic model metadata are preserved in the normal envelope. Without `--compact`, both commands retain their original shape, including `result.hits[].image` for semantic search.
2. Use `images tags-batch` to inspect candidates' `effectiveTags` and `manualDecisions` in one call. Both batch commands require UUIDv7 image IDs, deduplicate them in first-seen order, and return `result.items[]`. An unknown ID fails the tag batch.
3. Use `images previews` for shortlisted IDs only. It reuses the local thumbnail cache or generates a preview synchronously without starting a worker. Each item includes `imageId`, `profile` (default `balanced`), `ready`, `path`, `mimeType`, and `code`. A successful call can contain unavailable items (`ready: false`, `path: null`), with reason `no_desktop_asset`, `source_unavailable_or_changed`, `thumbnail_unavailable`, or `thumbnail_generation_failed`. Check each item before use. Paths are local cache paths, not image payloads; no Base64 is returned. Do not treat them as durable delivery URLs.

## 4. Query & Semantic Search Schema

### Deterministic Filter (`images.query`)

```json
{
  "schemaVersion": 1,
  "query": {
    "collectionId": "optional-uuidv7",
    "filename": { "match": "exact|prefix|substring", "value": "fragment", "extensions": ["png"] },
    "textQuery": "optional-fts-query",
    "tags": { "all": ["tag-uuidv7"], "any": [], "none": [], "sources": ["model", "imported", "manual"], "minimumConfidence": 0.5 },
    "colors": { "all": [{"bucket": 0}, {"rgb": 3368601, "tolerance": 0.1}], "any": [], "none": [] },
    "minimumWidth": 1,
    "maximumWidth": 10000,
    "minimumHeight": 1,
    "maximumHeight": 10000,
    "orientation": "landscape|portrait|square",
    "hasAlpha": true,
    "animated": false,
    "favorite": true,
    "minimumRating": 0,
    "maximumRating": 5,
    "hasNote": true,
    "hasGenerationMetadata": true,
    "generator": "ComfyUI",
    "modifiedAfter": 1784764799999,
    "modifiedBefore": 1784851200000,
    "availability": ["available"],
    "duplicateStatuses": ["candidate", "confirmed"],
    "sort": { "field": "importedAt|modifiedAt|filename|width|height|fileSize|tagConfidence|hue|lightness|random|colorWeight|colorSimilarity", "direction": "asc|desc", "tagId": "optional-uuidv7" },
    "limit": 60
  },
  "cursor": "optional-base64url-cursor"
}
```

- `limit` accepts 1–500 (desktop gallery pages at 60).
- `tags`, when present, requires all four arrays (`all`, `any`, `none`, `sources`) and accepts optional `minimumConfidence`.
- `colors` accepts up to 24 total color predicates across `all`/`any`/`none`, matching against any dominant swatch in OKLab space (`tolerance` in `0..1`). Scalar color/transparency bounds (`colorBuckets`, `colorSimilarity`, `minimumHue`/`maximumHue`, `minimumSaturation`/`maximumSaturation`, `minimumLightness`/`maximumLightness`, `minimumTransparentRatio`) are also accepted.
- `embeddings.search` combines semantic scoring (`queryText`, `referenceImagePath`, positive `like` seeds, negative `dislike` seeds, or raw `vector`, with `minimumScore`) with the same deterministic `filter` object to run hard-filtered Top-K semantic retrieval.
