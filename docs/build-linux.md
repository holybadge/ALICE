# Linux Build Guide

> **Document Type**: Living Technical Reference

This guide covers setting up a Linux development environment (Ubuntu 24.04+ / Debian x64), building the C++20 backend and Tauri desktop client, and packaging `.deb` installers.

## Prerequisites

| Component | Requirement |
| --- | --- |
| OS | Ubuntu 24.04+ / Debian x64 |
| C++ Toolchain | GCC or Clang (C++20), CMake >= 3.21, Ninja |
| System Libraries | OpenSSL, SQLite3, JsonCpp, OpenCV 4 (`core`, `imgproc`, `imgcodecs`, `videoio`), WebKitGTK 4.1 |
| ONNX Runtime | Official Linux x64 C/C++ SDK (e.g., CPU `1.22.0` baseline) |
| Frontend Toolchain | Node.js >= 22.12 LTS (`npm`) |
| Rust Toolchain | Rust stable (`cargo`, `rustfmt`) |
| Python (optional) | Python 3.10+ for unit tests and package audits |

## 1. Install System Dependencies

```bash
sudo bash scripts/install_linux_build_dependencies.sh
```

Pass `--cpp-only` to install only the C++ backend dependencies.

## 2. Configure ONNX Runtime

CMake and `scripts/dev.mjs` discover ONNX Runtime in this order:

1. `-DONNXRUNTIME_ROOT_DIR=<path>`
2. Environment variable `ONNXRUNTIME_ROOT_DIR` or `ORT_ROOT`
3. `~/.local/share/ALICE-deps/onnxruntime-*`
4. `/opt/onnxruntime`

To install the official CPU SDK into the user dependency directory:

```bash
mkdir -p ~/.local/share/ALICE-deps
curl -fsSL "https://github.com/microsoft/onnxruntime/releases/download/v1.22.0/onnxruntime-linux-x64-1.22.0.tgz" \
  | tar -xz -C ~/.local/share/ALICE-deps
mv ~/.local/share/ALICE-deps/onnxruntime-linux-x64-1.22.0 ~/.local/share/ALICE-deps/onnxruntime-1.22.0
```

Verify the full toolchain with:

```bash
npm run doctor
```

## 3. CMake Presets & Direct C++ Build

Root [`CMakePresets.json`](../CMakePresets.json) defines three Linux Ninja presets:

| Preset | Build Dir | Purpose |
| --- | --- | --- |
| `linux-debug` | `build/linux-debug` | Default development and CTest preset (`TAGGER_ENABLE_STANDALONE_TENSORRT=OFF`) |
| `linux-release` | `build/linux-release` | Release desktop sidecar (`TAGGER_ENABLE_STANDALONE_TENSORRT=OFF`) |
| `linux-release-trt` | `build/linux-release-trt` | Release build with standalone TensorRT CLI tools (`TAGGER_ENABLE_STANDALONE_TENSORRT=ON`) |

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
```

## 4. Day-to-Day `npm run` Entry Points

Root [`package.json`](../package.json) wraps [`scripts/dev.mjs`](../scripts/dev.mjs) for unified workflows:

| Command | Action |
| --- | --- |
| `npm run doctor` | Check compilers, system libraries, ONNX Runtime, Node, Rust, and staged sidecar |
| `npm run dev` | Incrementally build and stage C++ sidecar, ensure desktop npm deps, and launch `tauri dev` |
| `npm run dev -- --no-backend` | Launch `tauri dev` reusing the already-staged sidecar |
| `npm run desktop:dev` | Run Vite dev server only |
| `npm run build:backend` | Configure and build `linux-debug`, staging binaries into `apps/desktop/src-tauri/binaries/` |
| `npm run build:backend -- --release` | Build and stage `linux-release` |
| `npm run build:desktop` | Run `tsc --noEmit && vite build` in `apps/desktop` |
| `npm run check:fast` | Run version sync, frontend build, and `cargo fmt` / `cargo check` |
| `npm run check` | Run full pre-submission verification (version sync, C++ CTest, frontend tests, Rust fmt/test) |

## 5. `.deb` Packaging & Release Audit

Official Linux desktop packages bundle a private CPU `libonnxruntime.so.1` (users opt into local NVIDIA CUDA runtimes at runtime via Settings).

```bash
TAGGER_LINUX_ORT_ROOT=~/.local/share/ALICE-deps/onnxruntime-1.22.0 npm run package
```

Additional packaging options:
- `npm run package -- --appimage` — Build an AppImage bundle
- `npm run package -- --stage-only` — Stage the Release sidecar, worker, private ORT, and notices without building `.deb`

`scripts/build_linux_desktop_deb.sh` orchestrates:

1. `scripts/stage_linux_desktop_bundle.sh`: builds and strips `alice-gallery` and `tagger_inference_worker`, stages `runtime/lib/libonnxruntime.so.1`, generates the SHA-256/ELF/`ldd`/health manifest, and collects `runtime/notices/` (requiring `LICENSE`, `ThirdPartyNotices.txt`, and `VERSION_NUMBER` in the ORT SDK root).
2. Tauri `.deb` build (output in `apps/desktop/src-tauri/target/release/bundle/deb/`).
3. `scripts/patch_linux_desktop_deb.py` and `scripts/audit_linux_desktop_deb.py`: computes Debian `Depends` via `dpkg-shlibdeps` across all three binaries and the private ORT library, verifies package metadata and notice digests, and confirms clean CPU-only ELF linkage.

Build release `.deb` packages on the target baseline distribution so Debian soname dependencies match the target OS. The package audit runs the installed CLI's help, health, and an image query without Tauri's library-path setup.

DEB installs `/usr/bin/alice-gallery`. With Flatpak, run `flatpak run --command=alice-gallery io.github.tagger.desktop --help`; for catalog commands, use an absolute path visible in the sandbox (typically `$HOME/.var/app/io.github.tagger.desktop/data/io.github.tagger.desktop/catalog.sqlite3` for the desktop catalog).

## Optional Tooling

- **Model packaging Python tools**: `uv sync --extra model-tools --extra dev`
- **Model & embedding preparation**: `scripts/prepare_model_package.py` and `scripts/prepare_embedding_model.py`
