# Windows Build Guide

> **Document Type**: Living Technical Reference

This guide covers building ALICE on Windows 10/11 (x64) with MSVC, vcpkg, Windows ML / ONNX Runtime, and packaging the Online Evergreen Windows ML NSIS installer.

## Prerequisites

| Component | Requirement |
| --- | --- |
| OS | Windows 10 / 11 x64 |
| Shell | PowerShell 7 (`pwsh`) |
| C++ Toolchain | Visual Studio 2022 or 2026 ("Desktop development with C++" + x64 MSVC C++ Redistributable `VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT`) |
| Dependency Manager | `vcpkg` (`VCPKG_ROOT` set or on `PATH`), using target triplet `x64-windows-alice` and host triplet `x64-windows-static` |
| Windows ML / ORT | `Microsoft.Windows.AI.MachineLearning` `2.6.93` (includes `onnxruntime.dll` and `DirectML.dll`) |
| Frontend Toolchain | Node.js >= 22.12 LTS (`npm`) |
| Rust Toolchain | Rust stable (`x86_64-pc-windows-msvc`, `rustfmt`) |
| Python | Python 3.11+ (notice staging, terms audit, unit tests, and source assembly) |

Keep the repository and build directory in short paths (for example `C:\ws\ALICE` and `C:\b\alice`) to stay within Windows path limits when building OpenCV through `vcpkg`.

### Custom vcpkg Triplet (`x64-windows-alice`)

[`cmake/triplets/x64-windows-alice.cmake`](../cmake/triplets/x64-windows-alice.cmake) links C++ dependencies statically with `/MT` (`MultiThreaded`) while building `ffmpeg` dynamically so its 5 DLLs ([`scripts/windows-ffmpeg-dlls.txt`](../scripts/windows-ffmpeg-dlls.txt)) sit alongside the backend executables for LGPL-2.1-or-later compliance. Dependencies are declared in [`vcpkg.json`](../vcpkg.json) (`jsoncpp`, `opencv4[ffmpeg,jpeg,png,webp]`, `openssl`, `sqlite3`).

## 1. Prepare Windows ML & Toolchain

In PowerShell 7 from the repository root:

```powershell
pwsh -NoProfile -File scripts/prepare_windows_onnxruntime.ps1
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
npm run doctor
```

`prepare_windows_onnxruntime.ps1` verifies the NuGet SHA-256 and extracts `Microsoft.Windows.AI.MachineLearning.dll`, `onnxruntime.dll`, `DirectML.dll`, headers, and license notices into `.ci/onnxruntime-windows`. Pass `-UseLegacyCpuOrt` or `-EnableCuda` for specialized local debugging, or set `ONNXRUNTIME_ROOT_DIR` to use an existing SDK.

## 2. Build & Develop Locally

```powershell
# Build C++ sidecar + worker, run targeted CTest, /MT audit, smoke test, and stage binaries
npm run build:backend

# Start desktop dev mode (syncs Windows ML DLLs to src-tauri/target/debug/ and launches tauri dev)
npm run dev

# Full pre-submission verification
npm run check
```

Forward custom arguments to [`scripts/build_windows_host.ps1`](../scripts/build_windows_host.ps1) via `--`:

```powershell
npm run build:backend -- -BuildDirectory C:\b\alice -VcpkgRoot C:\vcpkg -Fresh
```

Key flags: `-ConfigureOnly`, `-Fresh`, `-BuildDirectory <dir>` (or `ALICE_BUILD_DIR`), and `-OnnxRuntimeRoot <dir>`. Build logs are written to `<build>/alice-build-logs/`.

## 3. Windows ML NuGet Staging & NSIS Packaging

Official Windows releases target the **Online Evergreen Windows ML NSIS** installer (`-Installer nsis -WebView2Mode Online`). The installer reuses an existing WebView2 Evergreen Runtime or downloads Microsoft's Evergreen bootstrapper on demand, displays interactive Microsoft component terms before installation and upgrades, and rejects silent/passive flags (`/S`, `/P`). `Managed` and `Offline` WebView2 modes are reserved for internal testing.

### Pinned Windows ML NuGet Staging

[`scripts/stage_windows_ml_nsis.ps1`](../scripts/stage_windows_ml_nsis.ps1) and [`scripts/windows-ml.proj`](../scripts/windows-ml.proj) verify the SHA-256 digests of four pinned NuGet packages (`Microsoft.WindowsAppSDK` `2.6.5`, its Runtime and `Microsoft.WindowsAppSDK.ML` `2.6.5` bridge packages, and `Microsoft.Windows.AI.MachineLearning` `2.6.93`) and copy the three Windows ML DLLs via Windows App SDK native `SelfContained` MSBuild rules.

### Build the Installer

Pass the linked vcpkg share directory, Windows ML SDK root, and sidecar build directory explicitly:

```powershell
$build = "C:\b\alice"
./scripts/build_windows_installer.ps1 -Installer nsis -WebView2Mode Online `
  -VcpkgShareDirectory "$build/vcpkg_installed/x64-windows-alice/share" `
  -OnnxRuntimeRoot ".ci/onnxruntime-windows" `
  -BuildDirectory $build
```

Useful options:
- `-NsisCompression zlib` — Faster compression (default uses Tauri's LZMA setting)
- `-Profile Release|Debug` — Build profile (default `Release`)
- `-MsvcRuntimeDirectory <dir>` — Explicit `Microsoft.VC*.CRT` directory override (pair with `-OnnxRuntimeRoot`)
- `npm run package -- --stage-only` — Run `scripts/stage_windows_desktop_bundle.ps1` only

Installers and audit artifacts are written to `.ci/windows-installers/<run-id>/` (with raw Tauri bundles in `apps/desktop/src-tauri/target/release/bundle/`). The installer does not add the CLI to `PATH`. Run `.\alice-gallery.exe --help` from the ALICE installation directory, or invoke the executable by absolute path.

### Automated Packaging Audits

`build_windows_installer.ps1` enforces:
1. `/MT` static linkage on `alice-gallery.exe` and `tagger_inference_worker.exe`, plus the 4 official x64 app-local MSVC Release CRT DLLs (`msvcp140.dll`, `msvcp140_1.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`) and 5 dynamic FFmpeg DLLs.
2. Clean Windows ML + DirectML runtime closure with generated `resources/windows/runtime/manifest.sha256`.
3. Project notices (`LICENSE`, `NOTICE`, `WINDOWS-ML-EXCEPTION.txt`) and all 18 files in `notices/` (including `microsoft-components.txt`).
4. Absence of symlinks or directory junctions across source and staging trees.

Verify an unpacked Online installer directory with:

```powershell
pwsh -NoProfile -File scripts/test_windows_bundle.ps1 -ApplicationDirectory $unpacked -RequireGuiSubsystem -RequireBackend windowsMl -RequireProjectNotices
python scripts/check_windows_terms.py $unpacked --unpacked-online
```

## 4. Optional Code Signing

Official builds ship unsigned by default and publish `SHA256SUMS.txt` for download integrity verification. When integrating Authenticode code signing (hardware/CA certificate via `signtool` or Microsoft Artifact Signing), follow this signing order so manifest digests remain consistent:

1. Build Release `alice-desktop.exe`, `alice-gallery.exe`, and `tagger_inference_worker.exe`.
2. Sign ALICE-authored executables in isolated release staging (leaving Microsoft-signed third-party DLLs untouched) with SHA-256 and a trusted RFC 3161 timestamp server.
3. Regenerate `manifest.sha256` from the signed sidecar executables before running bundle audits.
4. Configure Tauri `certificateThumbprint` or `signCommand` to sign the desktop binary, NSIS installer, and uninstaller, then generate final `SHA256SUMS.txt`.
5. Verify every signed binary (`signtool verify /pa /all /v` or `Get-AuthenticodeSignature`) and validate installation on a Windows 11 machine.
