# Scripts Index

Helper scripts for building, packaging, testing, compliance auditing, and benchmarking ALICE. For day-to-day development, use the root `npm` scripts (`npm run doctor`, `npm run dev`, `npm run check`, `npm run package`), which invoke `scripts/dev.mjs` and `CMakePresets.json`.

See also: [Windows Build Guide](../docs/build-windows.md), [Linux Build Guide](../docs/build-linux.md), [Testing Guide](../docs/testing.md), and [Licensing and Compliance](../docs/licensing-and-compliance.md).

## Development & Checks

- `dev.mjs`: Cross-platform entry point for toolchain checks, C++ builds, tests, and packaging (invoked by root `package.json`).
- `check_docs.mjs`: Validates relative Markdown links, `docs/README.md` index coverage, and SQLite schema version parity (`npm run docs:check`).
- `generate_schema_snapshot.py`: Regenerates `docs/schema.sql` from the catalog migrations; `--check` verifies freshness without writing.
- `check_version_sync.mjs`: Verifies version parity across `package.json`, `apps/desktop/package.json`, `Cargo.toml`, `tauri.conf.json`, and `CMakeLists.txt` (`npm run version:check`).
- `install_linux_build_dependencies.sh`: Installs Ubuntu/Debian C++ and Tauri desktop build dependencies (`--cpp-only` for C++ only).
- `update_brand_icons.mjs`: Regenerates web, Windows, and Linux icons from the SVG brand master.
- `scan_release_licenses.py`: Inventories declared dependency licenses across Cargo, npm, and uv lockfiles.

## Linux Packaging & Audit

- `stage_linux_desktop_bundle.sh`: Stages the Linux Tauri sidecar, inference worker, and runtime resources.
- `build_linux_desktop_flatpak.sh`: Builds the official Linux x86_64 Flatpak inside the GNOME SDK.
- `smoke_linux_desktop_flatpak.sh`: Checks the installed Flatpak desktop, CLI, CPU inference runtime, and worker.
- `build_linux_desktop_deb.sh`: Builds and patches a local Linux `.deb` package.
- `patch_linux_desktop_deb.py`: Patches staged metadata and paths in the generated Linux `.deb` package.
- `audit_linux_desktop_deb.py`: Audits `.deb` contents, dependencies, and runtime layout.
- `linux_bundle_audit.py`: Verifies Linux desktop bundle binaries and shared-library closure.

## Windows Build, Packaging & Compliance

- `prepare_windows_onnxruntime.ps1`: Downloads and verifies a pinned Windows ONNX Runtime release.
- `build_windows_host.ps1`: Builds the Windows x64 C++ sidecar and worker, runs targeted unit tests and `/MT` audits, runs a sidecar smoke check, and stages runtime binaries.
- `stage_windows_desktop_bundle.ps1`: Stages the Windows Tauri sidecar, inference worker, and runtime DLLs.
- `stage_windows_ml_nsis.ps1` and `windows-ml.proj`: Stages Windows ML runtime binaries from pinned NuGet packages.
- `stage_frontend_notices.py`: Collects upstream license and notice files for locked desktop production npm packages.
- `stage_windows_notices.py`: Assembles Windows ML SDK, vcpkg, Cargo, FFmpeg, font, and frontend third-party notices using `windows-ffmpeg-dlls.txt` and `licenses/windows/*`.
- `check_windows_terms.py`: Verifies bundled components, Microsoft terms, and NSIS installer rules at build time or against an unpacked directory (`--unpacked-online`).
- `assemble_windows_source.py`: Assembles and verifies the Windows corresponding-source archive and manifest.
- `build_windows_installer.ps1`: Builds the Windows ML NSIS installer with full notice staging and compliance verification.

## Automated Tests & Regression

- `test_desktop_interactions.mjs`: Frontend CDP end-to-end interaction test suite (`npm run desktop:test`).
- `test_sidebar_interactions.mjs`: Sidebar interaction test suite.
- `test_desktop_webkit.py`: Linux WebKit end-to-end desktop test suite.
- `test_windows_sidecar.ps1`: Launches the Windows sidecar in an isolated Unicode directory and verifies RPC startup and runtime probes.
- `test_windows_bundle.ps1`: Audits a staged or installed Windows application directory, DLL closure, SHA-256 manifest, and sidecar smoke test.
- `test_windows_long_paths.py`: Exercises the Windows sidecar with extended-length image and catalog paths.
- `regression_samples.py`: Verifies local regression sample manifests and runs C++ decoder boundary checks (`--verify-decoder`).
- `run_inference_regression.py`: Runs the `tagger_model_compare` inference accuracy regression gate.

## Model Utilities & Benchmarks

- `prepare_model_package.py`: Stages and verifies tagger model installation packages.
- `prepare_embedding_model.py`: Prepares CLIP, SigLIP, and SigLIP 2 semantic embedding model packages.
- `check_semantic_relevance.py`: Evaluates semantic search ranking against labeled fixtures.
- `convert_onnx_fp16.py`: Converts ONNX models from FP32 to FP16.
- `benchmark_gallery.mjs`: Synthetic gallery scroll and render benchmark (`npm run desktop:benchmark`).
- `benchmark_support.py`: Shared helpers for Python benchmark scripts.
- `benchmark_directory_import.py`: Benchmarks directory scanning and import throughput.
- `benchmark_scan_ablation.py`: Compares stock and experimentally patched sidecars on a synthetic corpus. To reproduce the recorded design, build stock `4a9c2bd` in Release, apply `benchmarks/directory-scan-ablation.patch` to a detached worktree at the same revision, rebuild, and pass their executable paths as `--stock` and `--ablation`. The optional `benchmarks/directory-scan-checkpoint-diagnostic.patch` is used with `--checkpoint-diagnostic` for the WAL checkpoint follow-up. Run with `uv run --no-project --with pillow==12.3.0 python scripts/benchmark_scan_ablation.py --help` from the repository root for controls and output format.
- `benchmark_duplicates.py`: Benchmarks duplicate detection performance.
