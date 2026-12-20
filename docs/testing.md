# Testing & Verification

> **Document Type**: Living Technical Reference

ALICE verifies changes across five layers: C++ backend unit/integration tests, Rust/Tauri tests, Python tooling/compliance tests, browser-driven desktop UI tests, and platform packaging/inference regression checks.

## Core Commands

Run from the repository root:

| Command | Scope |
| --- | --- |
| `npm run check` | Full pre-submission gate: version sync, C++ CTest, frontend build + CDP interaction tests, Rust `fmt` + `test` |
| `npm run check:fast` | Fast local pre-check: version sync, frontend build, Rust `fmt` + `check` |
| `npm run version:check` | Verifies version parity (`0.2.3`) across `package.json`, `apps/desktop/package.json`, `Cargo.toml`, `tauri.conf.json`, `CMakeLists.txt`, and lockfiles |
| `npm run docs:check` | Validates relative Markdown links, index coverage, and schema version parity across the SQL snapshot, migration files, CMake, C++, and Rust |
| `uv run --no-project python scripts/generate_schema_snapshot.py --check` | Replays migrations in an in-memory SQLite database and checks that `docs/schema.sql` is up to date; also runs in Linux CI |
| `npm run test:cpp` | Builds all C++ targets and runs `ctest --preset linux-debug` (or Windows host test suite) |
| `npm run test:rust` | Runs `cargo fmt --all -- --check` and `cargo test --locked` in `apps/desktop/src-tauri/` |
| `npm run test:desktop` | Runs `tsc --noEmit`, Vite build, and headless Chrome/Edge CDP interaction tests (`scripts/test_desktop_interactions.mjs`) |
| `npm run test:python` | Runs Python `unittest` suites under `tests/test_*.py` |

## Layer-by-Layer Suites

### 1. C++ Backend (`CTest`)

Unit and integration tests live in `libs/*/tests/`, `apps/local-backend/cli_runner_test.cpp`, and `tests/CMakeLists.txt`:

```bash
# Linux
ctest --preset linux-debug --output-on-failure

# Windows (via build_windows_host.ps1 or direct CTest)
ctest --preset windows-release --output-on-failure
```

Coverage includes SQLite migrations (`v1`..`v10`), repository CRUD and cursor pagination, tag materialization, dominant color extraction, perceptual fingerprinting and duplicate detection, `tagger_image_decoder_unit` (including dynamic FFmpeg GIF decoding on Windows), NDJSON RPC framing, CLI runner, and semantic embedding search/clustering.

For CLI changes, run `ctest --test-dir <build-dir> --output-on-failure -R 'tagger_agent_cli_(unit|entrypoint)'`. The unit suite checks command behavior and mutation guards. The entrypoint suite needs Python 3 and a built sidecar; it verifies bare invocation and help without catalog or model initialization, rejects invalid mode combinations, and runs health against a temporary catalog in CLI and explicit NDJSON modes.

### 2. Rust Host & Native Viewer (`cargo test`)

```bash
cargo fmt --manifest-path apps/desktop/src-tauri/Cargo.toml --all -- --check
cargo test --manifest-path apps/desktop/src-tauri/Cargo.toml --locked
```

Covers sidecar process lifecycle and stderr diagnostics, `tagger-asset://` route parsing, `.taggerpack` v2/v3 export/import validation, `.alicebackup` verification, directory watching, tag translation overrides, and inference runtime selection.

### 3. Python Unit Tests (`tests/test_*.py`)

```bash
python3 -m unittest discover -s tests -p "test_*.py" -v
```

The Python suite covers Linux `.deb` and bundle audits (`test_linux_bundle_audit.py`, `test_linux_desktop_deb_audit.py`), Windows terms and corresponding-source assembly (`test_windows_terms.py`, `test_windows_source.py`), model/embedding package preparation (`test_prepare_model_package.py`, `test_prepare_embedding_model.py`), regression samples, semantic relevance helpers, and benchmark utilities.

### 4. Frontend Interaction & Linux WebKit E2E

- **Headless CDP Interaction Suite**: `npm run desktop:test` runs `scripts/test_desktop_interactions.mjs` against `apps/desktop/interaction-harness.html` and `app-harness.html`, verifying keyboard/focus contracts, portal layering, theme contrast (≥ 4.5:1 text and ≥ 3:1 focus across all 6 palettes × light/dark), draft/applied filter transitions, and gallery interactions. Override browser detection with `CHROME_BIN=/path/to/chromium`.
- **Sidebar Suite**: `node scripts/test_sidebar_interactions.mjs`
- **Gallery Benchmark**: `npm run desktop:benchmark` (`scripts/benchmark_gallery.mjs`)
- **Linux WebKit E2E**: `python3 scripts/test_desktop_webkit.py` exercises the real WebKitGTK desktop application end to end.

### 5. Linux Flatpak Release Smoke Test

The Linux release job installs the built Flatpak, verifies the sidecar connection from the real desktop on Xvfb, then runs CLI checks and requires an isolated CPU worker to persist the expected tag from a synthetic ONNX model (`scripts/smoke_linux_desktop_flatpak.sh`). To repeat the test locally, install the bundle with `flatpak install --user --bundle`, then run `dbus-run-session -- bash scripts/smoke_linux_desktop_flatpak.sh` with Xvfb and xauth installed. It uses a disposable catalog.

### 6. Windows Sidecar, Bundle & Installer Terms Tests

Run in PowerShell 7 on Windows:

```powershell
# Isolated Unicode sidecar startup and RPC probe
pwsh -NoProfile -File scripts/test_windows_sidecar.ps1

# Extended-length path coverage
python scripts/test_windows_long_paths.py --help

# Bundle, WebView2 mode, and interactive component-terms regression suites
pwsh -NoProfile -File tests/test_windows_bundle.ps1
pwsh -NoProfile -File tests/test_windows_webview2_modes.ps1
pwsh -NoProfile -File tests/test_windows_component_terms.ps1

# Unpacked Online installer audit + 18-notice terms check
pwsh -NoProfile -File scripts/test_windows_bundle.ps1 -ApplicationDirectory $unpacked -RequireGuiSubsystem -RequireBackend windowsMl -RequireProjectNotices
python scripts/check_windows_terms.py $unpacked --unpacked-online
```

### 7. Inference & Semantic Regression Tooling

- **Decoder & Sample Manifests**: `python3 scripts/regression_samples.py --verify-decoder` validates fixtures under `tests/regression/`.
- **Tagger Accuracy Regression**: `python3 scripts/run_inference_regression.py` runs `tagger_model_compare` against policy files (`tests/regression/eva02-fp16-policy-v1.json`, `bounded-preprocess-policy-v1.json`, `eva02-tensorrt11-fp16-policy-v1.json`).
- **Semantic Relevance**: `python3 scripts/check_semantic_relevance.py` evaluates semantic ranking against labeled fixtures.
- **Performance Benchmarks**: `scripts/benchmark_directory_import.py`, `scripts/benchmark_duplicates.py`, and `scripts/benchmark_gallery.mjs`.
