# Linux Build Guide

> **Document Type**: Living Technical Reference

To install the official Linux download, see [Flatpak installation](#5-official-linux-release-flatpak). The development instructions below cover building the C++20 backend and Tauri desktop client on Ubuntu/Debian x86_64.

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

## 5. Official Linux Release (Flatpak)

The official Linux x86_64 download on [GitHub Releases](https://github.com/holybadge/ALICE/releases) is `ALICE_<version>_x86_64.flatpak`. ALICE itself is installed from that file, not from Flathub. The GNOME runtime comes from Flathub. The bundle includes CPU ONNX Runtime; host NVIDIA CUDA inference is not supported in the Flatpak.

After installing Flatpak for your distribution, replace `VERSION` with the GitHub release version:

```bash
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user --bundle ./ALICE_VERSION_x86_64.flatpak
flatpak run io.github.tagger.desktop
```

For an upgrade, close ALICE and install the newer GitHub bundle with the same command. `flatpak update` can update the Flathub runtime; it does not fetch new ALICE bundles from GitHub.

The sandbox can access your XDG Pictures folder read/write and Downloads read-only. For long-lived indexing or watching outside those folders, authorize just the directory you need and restart ALICE. Use `:rw` instead of `:ro` only if you need operations such as writing tag sidecars.

```bash
flatpak override --user --filesystem=/absolute/path/to/images:ro io.github.tagger.desktop
```

**Migrating from `.deb`, AppImage, or a native build:** Flatpak uses separate data under `~/.var/app/io.github.tagger.desktop/`. In the old app, export an `.alicebackup` using **Settings → Data & migration**, save it in Pictures or another accessible folder, then close the old app. Grant the Flatpak access to the original image roots and restore the backup in the Flatpak. Backups do not include the source images or installed AI models; keep the images at the same paths (or relink moved roots) and reinstall or reimport models as needed. Re-add watched directories in **Settings → Folders & watching**: watcher settings are stored separately and are not restored from the backup. Keep the old installation until you verify the restore.

The Flatpak cannot move files to the host system Trash. Use **Remove from index** to keep the originals, or delete them with the host file manager if you want the option to restore them from Trash. Permanent deletion in ALICE still requires explicit confirmation.

The Flatpak does not install a host `alice-gallery` command. Run it inside the sandbox; use absolute paths that the sandbox can access:

```bash
flatpak run --command=alice-gallery io.github.tagger.desktop --help
flatpak run --command=alice-gallery io.github.tagger.desktop \
  --database "$HOME/.var/app/io.github.tagger.desktop/data/io.github.tagger.desktop/catalog.sqlite3" health
```

### Building the release bundle

Install `flatpak` and `flatpak-builder` on a Linux x86_64 host, then run `npm run package -- --flatpak` (or `bash scripts/build_linux_desktop_flatpak.sh` without host Node.js). This builds in the GNOME SDK, not against host libraries; allow network access and storage for the SDK/runtime, dependency downloads and build outputs. Release CI installs the exact bundle and runs an installed-app smoke test for the desktop, CLI, CPU runtime, and inference worker.

## 6. Local Native Packages

Native `.deb` and AppImage remain available for local builds; they are not official Linux Release downloads. Native builds support opt-in CUDA import via Settings. Build a `.deb` on the target distribution to match its library ABIs:

```bash
TAGGER_LINUX_ORT_ROOT=~/.local/share/ALICE-deps/onnxruntime-1.22.0 npm run package
sudo apt install ./ALICE_VERSION_amd64.deb
```

- `npm run package -- --appimage` builds an AppImage.
- `npm run package -- --stage-only` stages the sidecar, worker, private ONNX Runtime, and notices without creating a package.
- `scripts/build_linux_desktop_deb.sh` builds through Tauri, derives package dependencies with `dpkg-shlibdeps`, and audits the staged binaries, CPU runtime, notices, and installed CLI. The `.deb` installs `alice-gallery` in `/usr/bin`.

## Optional Tooling

- **Model packaging Python tools**: `uv sync --extra model-tools --extra dev`
- **Model & embedding preparation**: `scripts/prepare_model_package.py` and `scripts/prepare_embedding_model.py`
