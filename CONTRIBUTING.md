# Contributing to ALICE

ALICE (`0.2.1`) is a C++20 local image catalog with a React/TypeScript/Tauri 2 desktop client and a Rust + `wgpu` + `egui` native viewer. Review the platform build guide before configuring a checkout:

- [Linux Build Guide](docs/build-linux.md)
- [Windows Build Guide](docs/build-windows.md)
- [Developer Documentation Index](docs/README.md)

## Repository Layout

- `apps/desktop/` — React/TypeScript UI, Tauri 2 host, and native `wgpu` + `egui` viewer
- `apps/local-backend/` — `tagger_local_backend` sidecar and one-shot `--cli` entry point
- `apps/inference-worker/` — Isolated `tagger_inference_worker` subprocess
- `libs/` — Reusable `core`, `catalog`, `inference`, `service`, and `transport` C++20 libraries
- `tools/` — Standalone CLI utilities for inference, comparison, and model package installation
- `scripts/`, `tests/`, `docs/` — Build/packaging automation, test suites, and developer documentation

Keep model weights, vocabularies, ONNX Runtime/TensorRT installations, build trees, staged sidecars, catalog databases, and personal images outside Git.

## Language Convention

English is the primary language for developer documentation (`docs/*.md`), code comments, commit messages, and pull requests. The root [`README.md`](README.md) defaults to Simplified Chinese, with an English companion in [`README.en.md`](README.en.md) and a bilingual user documentation site (`site/`).

## Contribution Licensing

ALICE is licensed under [`GPL-3.0-only`](LICENSE) with the limited [`WINDOWS-ML-EXCEPTION.txt`](WINDOWS-ML-EXCEPTION.txt) (version 1.1) additional permission under GPLv3 Section 7. See [`NOTICE`](NOTICE) and [Licensing & Compliance](docs/licensing-and-compliance.md) for full details.

For contributions intended for Windows builds that rely on this permission, state in your pull request whether you grant the exception for your changes:

> I license my contributions in this pull request under GPL-3.0-only and grant the additional permission in WINDOWS-ML-EXCEPTION.txt version 1.1 for the contributions I am authorized to license.

Identify any third-party material or changes covered only by GPL-3.0-only. Maintainers record the grant scope before including changes in builds relying on the exception. No copyright assignment is requested.

## Verification Before Submitting

Run the targeted test suites for the areas you changed (see [Testing & Verification](docs/testing.md)), and run these baseline repository checks before opening a pull request:

```sh
git diff --check
npm run version:check
npm run docs:check
```

Update the corresponding technical doc under `docs/` whenever a stable API, schema, build, or UI contract changes. Keep commits focused, describe user-visible behavior and test coverage in your pull request, and include migration notes when changing persisted data.
