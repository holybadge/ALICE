---
name: alice-cli
description: "ALICE local image collection CLI (`alice-gallery`, formerly `tagger_local_backend --cli`) for querying, tagging, relinking, and semantically searching local image libraries stored in ALICE's SQLite catalog. Use when the user wants to search local images by tags, filename, prompt/text, rating/favorite, AIGC generation metadata, orientation, or natural-language/reference-image semantic similarity, inspect collections, tags, installed AI models, or background jobs, relink moved library folders, or run controlled catalog operations against ALICE (`alice-gallery`)."
---

# ALICE Local CLI (`alice-gallery`)

[ALICE](https://github.com/holybadge/ALICE) (AI-assisted Local Image Collection Explorer) exposes a one-shot, JSON-structured CLI via `alice-gallery`. This skill needs only a compatible ALICE executable and a local ALICE catalog; it does not require a bot framework or plugin. See the [product guide](https://holybadge.github.io/ALICE/) for installing ALICE and indexing a library.

## Invocation & Paths

Use this skill only with the operator-authorized catalog. If the catalog is unavailable or access is denied, report the reason instead of trying other files or bypassing the host's access controls. Verify capabilities with `alice-gallery --help`: a released binary may not yet include every command in this skill. If the operator has installed a compatible build under a separate name (for example `alice-gallery-agent`), set `ALICE_BIN` to its absolute path. See the [ALICE CLI contract](https://github.com/holybadge/ALICE/blob/main/docs/api-contracts.md#3-controlled-local-cli-alice-gallery) for syntax and supported commands.

```bash
# Set ALICE_BIN and ALICE_DB explicitly for a service account.
BIN="${ALICE_BIN:-$(command -v alice-gallery)}"
DB="${ALICE_DB:-${XDG_DATA_HOME:-$HOME/.local/share}/io.github.tagger.desktop/catalog.sqlite3}"
# Strictly read-only preflight: verifies executable, expected catalog, and model coverage
# without creating, migrating, or modifying the catalog or model root.
"$BIN" --database "$DB" doctor --require-catalog
```

- `alice-gallery --version` / `alice-gallery -V` — Print `alice-gallery X.Y.Z`; no catalog access. Check `alice-gallery --help` for features if packages share a version or an older binary does not recognize `--version`.
- `alice-gallery` / `alice-gallery --help` / `alice-gallery -h` — Text help (does not open a database or touch the model repository).
- `alice-gallery help` — Versioned JSON help (no `--database` required).
- `alice-gallery [--database /abs/path/to/catalog.sqlite3] doctor [options]` — Service-account diagnostics (strictly immutable by default; SQL-read-only with `--allow-live-wal`). Checks executable identity, optional catalog existence/schema/counts, installed tagger and embedding models, and coverage thresholds without creating the catalog or parent directories, migrating SQLite schemas, or cleaning `.staging-*` directories. Rejects `.`/`..` traversal, symlinked ancestors/files/sidecars, and `--model-repository` (exit `2`). By default (`readOnly: true`, `strictlyImmutable: true`), any `-journal` fails closed with `journal_unreadable` and any `-wal` (including zero-byte) or `-shm` fails closed with `wal_unreadable` so zero files or sidecars are created or modified; reliable immutable inspection requires the catalog to remain quiescent throughout the run (preflight and postflight probes detect sidecar or file changes, not atomic writer exclusion). Pass `--allow-live-wal` only when inspecting a live WAL catalog where both `-wal` and `-shm` already exist and no `-journal` exists (`readOnly: false`, `sqlReadOnly: true`, `strictlyImmutable: false`; rollback journals and incomplete WAL/SHM pairs still fail closed, and because SQLite's WAL reader maps `-shm`, it may recreate `-shm` in a writable directory if a concurrent writer closes mid-check). Returns exit `0` when ready, exit `1` with `error.code == "diagnostics_failed"` and the full `result` report when any check fails.
- Put startup options before the subcommand. `--database=/abs/path` and `--model-repository=/abs/path` are also accepted; `--` can end startup options.
- `--database /abs/path/to/catalog.sqlite3` is **required** for catalog commands other than `help`/`doctor` and must be an **absolute path**. Run `doctor --require-catalog` (or verify the file exists) before querying; do not search arbitrary home directories or let normal commands silently initialize an empty catalog.
- `--model-repository /abs/path/to/repository` **imports** a model repository into the model root (`${XDG_DATA_HOME:-$HOME/.local/share}/tagger/models`, overrideable via `TAGGER_MODEL_ROOT`); it does not merely select a directory for one command.
- `--stdio` is reserved for desktop NDJSON RPC sidecar mode over `stdin`/`stdout` (incompatible with CLI subcommands).
- All startup paths and file-path flags (e.g. `--reference-image`, `--params-file`) should be absolute paths.

## Output Format, Pagination & Exit Codes

- Default stdout is a single-line JSON envelope:
  - Success: `{"schemaVersion":1,"ok":true,"command":"...","result":{...}}`
  - Error: `{"schemaVersion":1,"ok":false,"command":"...","error":{"code":"...","message":"..."}}`
- `--json-lines` emits one compact JSON array entry per line on success, with **no** envelope or pagination metadata. Command errors still emit the JSON envelope.
- For `images query` pagination, omit `--json-lines` and pass `result.nextCursor` to `--cursor` with identical filters and sort settings.
- Exit codes:
  - `0`: success
  - `1`: runtime/service error, not found, failed `doctor` checks (`error.code == "diagnostics_failed"` with the full `result` report), or a waited job that did not end in `succeeded` (failed/cancelled jobs may emit a result envelope with exit code `1`)
  - `2`: usage, validation, missing `--confirm-destructive`, or startup error (startup failures go to `stderr`)

## Commands

### Diagnostics & Metadata

- `help` — Print versioned JSON command list, notes, and destructive RPC guard list (no `--database` needed).
- `doctor [--require-catalog] [--allow-live-wal] [--min-images N] [--min-available-images N] [--require-tag-model ID]... [--require-embedding-model ID]... [--require-text-search] [--min-tag-coverage R] [--min-embedding-coverage R]` — Service-account preflight verifying the executable, optional catalog (`--database`), installed tagger/embedding models, and tag/embedding coverage ratios (`0.0–1.0`) without creating or migrating catalogs. By default strictly immutable (any `-wal`, `-shm`, or `-journal` fails closed); `--allow-live-wal` enables SQL-read-only live-WAL inspection when both `-wal` and `-shm` exist and no `-journal` exists (rollback journals still fail closed, and SQLite's WAL reader maps `-shm` and may recreate `-shm` in a writable directory if a concurrent writer closes mid-check).
- `health` — Report application version, catalog schema version, capabilities, and ONNX Runtime backend probes (`onnxCpu`, `onnxCuda`, etc.). Note: opens the catalog normally (not strictly read-only).
- `collections list [--json-lines]` — List all collections (IDs, names, counts).
- `models list [--json-lines]` — List installed auto-tagger models.
- `jobs list [--status STATUS] [--limit N] [--json-lines]` — List background jobs (default `--limit 50`).
- `jobs wait <job-id> [--poll-ms N] [--timeout-sec N]` — Poll a job until terminal (`succeeded`, `failed`, `cancelled`) or timeout. Defaults: `--poll-ms 200` (`1–60000`), `--timeout-sec 600` (`0–86400`).

### Tags & Deterministic Image Queries

- `tags search <query> [--limit N] [--json-lines]` — Search tag vocabulary by name/alias to obtain tag UUIDv7 IDs.
- `images tags <image-id>` — Get effective tags and manual accept/reject decisions for one image UUIDv7.
- `images tags-batch <image-id>...` — Get `result.items[]` with effective tags and manual decisions for up to 100 unique candidate images. An unknown ID fails the batch.
- `images previews <image-id>... [--profile economy|balanced|quality]` — Resolve cached preview paths for up to 24 unique images (`balanced` by default). Check each item's `ready` and `code`; a successful command can include unavailable items. The result contains paths, not Base64.
- `images query [options]` — Deterministic catalog query:
  - `--collection ID` — Filter by collection UUIDv7
  - `--filename TEXT [--match substring|prefix|exact]` — Filename filter (`--match` requires `--filename`; default `substring`)
  - `--text QUERY` — Full-text search (including notes and AIGC prompt FTS5 metadata)
  - `--favorite true|false` — Filter by favorite flag (`true`/`1` or `false`/`0`)
  - `--min-rating N`, `--max-rating N` — Filter by rating range
  - `--has-note true|false` — Filter images with/without notes
  - `--has-generation-metadata true|false` — Filter images with/without AIGC generation metadata
  - `--generator NAME` — Filter by AIGC generator name
  - `--tag-all ID` (repeatable, AND), `--tag-any ID` (repeatable, OR), `--tag-none ID` (repeatable, NOT)
  - `--orientation landscape|portrait|square`
  - `--sort FIELD` — `importedAt` (default, `desc`), `modifiedAt`, `filename`, `width`, `height`, `fileSize`, `hue`, `lightness`, `random`
  - `--direction asc|desc` (default `desc`)
  - `--cursor TOKEN` — Continue pagination using `result.nextCursor` from a previous envelope response
  - `--limit N` (default `50`, max `500`)
  - `--compact`, `--json-lines`

### Semantic Search & Embeddings

- `embeddings models [--json-lines]` — List installed and indexed semantic embedding models (`modelId`, `modelRevision`).
- `embeddings missing --model ID --revision REV [--collection ID] [--limit N] [--json-lines]` — List unindexed available image IDs (default `--limit 256`).
- `embeddings search --model ID --revision REV [options]` — Multimodal semantic Top-K search:
  - Query sources (combine as needed):
    - `--text QUERY` — Natural-language text search (Chinese/English depending on model)
    - `--reference-image /abs/path/img.png` — Image-to-image search using an external file
    - `--like IMAGE_ID` (repeatable) — Positive seed image UUIDv7
    - `--dislike IMAGE_ID` (repeatable) — Negative seed image UUIDv7
    - `--negative-weight W` — Weight for negative seeds
    - `--vector JSON_ARRAY` — Raw embedding vector
  - Filters & controls:
    - `--collection ID`, `--tag-all ID` (repeatable), `--orientation landscape|portrait|square`
    - `--min-score S` — Minimum similarity threshold
    - `--include-seeds` — Keep seed images in results (excluded by default)
    - `--limit N` (default `50`), `--compact`, `--json-lines`
- `embeddings clusters --model ID --revision REV [--collection ID] [--min-similarity S] [--max-group-size N] [--limit N] [--json-lines]` — Find L3 semantically similar image clusters.
- `embeddings index --model ID --revision REV [--collection ID] [--batch-size N] [--backend auto|windowsMl|onnxCuda|onnxCpu] [--wait [--poll-ms N] [--timeout-sec N]]` — Enqueue a recoverable background embedding job and optionally poll until completion.
  - **Note**: One-shot CLI commands do **not** start or wake desktop background workers. If a queued job does not progress, start a backend on the same catalog or trigger a desktop RPC to wake its worker; `--wait` only polls catalog job status.

### Catalog Maintenance

- `catalog relink --from OLD_PREFIX --to NEW_PREFIX [--apply] [--no-verify] [--sample-limit N]` — Update stored catalog path prefixes after moving a library root folder (does **not** move original files on disk).
  - Previews (dry-run) by default; pass `--apply` to commit changes.
  - Verifies relocated files on disk by default; pass `--no-verify` to skip disk checks.
  - `--sample-limit N` controls preview sample count (default `10`).

### Generic RPC Escape Hatch

- `rpc <method> [--params JSON | --params-file PATH] [--confirm-destructive]` (`--params` and `--params-file` are mutually exclusive)

Invoke any supported `LocalService` NDJSON RPC method (all payloads use `camelCase` and `schemaVersion: 1`), including features without dedicated shorthand flags:
- OKLab dominant-color queries (`images.query` with `query.colors`, plus `sort.field` values `tagConfidence`, `colorWeight`, `colorSimilarity`)
- AIGC generation metadata lookup (`images.generationMetadata.get`)
- LoRA `.txt` caption sidecars (`tags.sidecar.import`, `tags.sidecar.export` — preserves existing `.txt` by default; `overwrite: true` replaces a regular file only when the new caption is nonempty; colliding targets report `ambiguous_target`)
- Batch tag lookup (`images.tags.batchGet`) and manual tag edits (`images.tags.manual`)
- Directory scanning (`directories.scan`), file import (`images.importFiles`), file copy (`images.files.copy`), availability check (`images.availability.check`)
- Collection management (`collections.create`, `collections.rename`, `collections.cover.set`, `collections.images.add`, `collections.images.remove`)
- Saved queries (`savedQueries.list`, `savedQueries.create`, `savedQueries.rename`, `savedQueries.delete`)
- Duplicate detection & review (`duplicates.detect`, `duplicates.create`, `duplicates.list`, `duplicates.similar`, `duplicates.review`, `duplicates.excludePair`)
- Tagger inference jobs (`inference.create`), backups (`catalog.backup`), and path relink (`catalog.relinkPrefix`)

## Common Workflows

### Find candidates and prepare local previews

1. Determine the requested quantity and filters. Resolve exact vocabulary names/IDs rather than guessing tag UUIDs. Prefer deterministic tag intersections for named subjects; use semantic search for visual concepts if a compatible text model and indexed images are available.
2. For direct CLI calls, use `--compact` on either search and read `result.items[]` (`score` is `null` for deterministic searches). Without it, semantic results use `result.hits[].image` and `.score`, not `result.items`. Use the envelope while checking errors or paginating. Set a bounded candidate limit.
3. Inspect one `images tags-batch` for the candidate IDs, then one `images previews --profile economy` for shortlisted IDs only, if visuals are needed. Reuse preview references by `(imageId, profile)` in the same request. Do not read the original or repeat the same thumbnail into model context. Never serialize previews as Base64 into tool arguments or assistant text.
4. Return only the requested number of verified results, or state the shortfall. `images previews` prepares local files; it does not send images to a chat or network destination. Only share files through a separately authorized mechanism when explicitly requested.

### 1. Search images by tag name (resolve tag ID → query images)

```bash
"$BIN" --database "$DB" tags search "blue_sky" --limit 5
"$BIN" --database "$DB" images query --tag-all "$TAG_UUID" --limit 20 --compact
```

### 2. Search AIGC images by prompt/generator & paginate

```bash
"$BIN" --database "$DB" images query \
  --has-generation-metadata true --generator ComfyUI --text "masterpiece" --limit 50
# Continue with next page using result.nextCursor:
"$BIN" --database "$DB" images query \
  --has-generation-metadata true --generator ComfyUI --text "masterpiece" --limit 50 \
  --cursor "<NEXT_CURSOR>"
```

### 3. Semantic text search

```bash
"$BIN" --database "$DB" embeddings models
"$BIN" --database "$DB" embeddings search \
  --model "$MODEL_ID" --revision "$REVISION" \
  --text "sunset over ocean" --limit 20 --compact
```

### 4. Relink moved library folder (preview first, then apply)

```bash
"$BIN" --database "$DB" catalog relink --from /old/pics --to /new/pics
# Only after explicit confirmation:
"$BIN" --database "$DB" catalog relink --from /old/pics --to /new/pics --apply
```

### 5. Advanced RPC query (e.g. dominant color)

```bash
"$BIN" --database "$DB" rpc images.query --params '{
  "schemaVersion": 1,
  "query": {
    "colors": { "all": [{ "rgb": 3368601, "tolerance": 0.15 }], "any": [], "none": [] },
    "sort": { "field": "colorSimilarity", "direction": "desc" },
    "limit": 20
  }
}'
```

### 6. Create a collection and import selected files (explicitly requested local writes)

Do not create collections or import files merely to answer a search. If the operator asks, write JSON to a temporary file and use `--params-file` to avoid shell quoting errors. For `collections.create` use exactly `schemaVersion: 1`, a fresh canonical lowercase UUIDv7 under `id`, `name`, and `createdAt` as Unix milliseconds. Do not send `collectionId` to this method. After success use `result.collection.id` as `collectionId` in `images.importFiles`, with `schemaVersion: 1`, `paths` (absolute paths), and `importedAt` (Unix milliseconds). Check per-file results. On `invalid_params`, consult the RPC contract instead of repeatedly guessing payloads or bypassing CLI validation through direct SQLite writes. `collections.images.add` can add an already indexed image without copying its file.

## Safety & Destructive Guards

The following RPC methods are guarded as destructive and **require explicit `--confirm-destructive`** (otherwise exit code `2` with `destructive_confirmation_required`):
- `images.deleteOriginals` (also requires `"confirmation": "deleteOriginalFiles"` inside `--params`; deletes files from disk)
- `images.removeFromIndex` (supports `"dryRun": true` to preflight blocking jobs without mutating the catalog)
- `collections.delete`
- `embeddings.deleteModel`
- `savedQueries.delete`
- `catalog.relinkPrefix` when `"dryRun": false` (use `catalog relink` without `--apply` to preview safely first)

Never pass `--confirm-destructive` or `--apply` on destructive/mutating operations unless the user has explicitly confirmed the action.