# Licensing & Compliance

> **Document Type**: Living Technical Reference

This document summarizes ALICE's licensing structure, Windows component linking exception, dynamic FFmpeg compliance, third-party notice staging, and corresponding-source packaging. For authoritative legal text, refer to [`LICENSE`](../LICENSE), [`WINDOWS-ML-EXCEPTION.txt`](../WINDOWS-ML-EXCEPTION.txt), and [`NOTICE`](../NOTICE).

## 1. Project License (`GPL-3.0-only`)

- All ALICE-authored source code (C++, Rust, TypeScript, CSS, Python, Shell, SQL, CMake), documentation, the ALICE spellbook logo (`assets/branding/alice-logo.svg`, `apps/desktop/public/alice-logo.svg`), and the bundled Chinese tag dictionary (`apps/desktop/public/tag-translations-zh.json`, 10,860 entries) are licensed under **GNU General Public License version 3 only (`GPL-3.0-only`)**.
- External user-supplied AI models (`model.onnx`, `selected_tags.csv`, SigLIP/CLIP weights), TensorRT caches, and user image libraries are independent assets governed by their respective publishers' licenses and remain outside Git and ALICE's GPL distribution.

## 2. `WINDOWS-ML-EXCEPTION.txt` v1.1 (GPLv3 Section 7)

[`WINDOWS-ML-EXCEPTION.txt`](../WINDOWS-ML-EXCEPTION.txt) (version 1.1) grants an additional permission under GPLv3 Section 7 strictly for combining and conveying ALICE on Windows with these unmodified Microsoft components under their own terms:

1. **`Microsoft.Windows.AI.MachineLearning` NuGet runtime**: `Microsoft.Windows.AI.MachineLearning.dll`, `onnxruntime.dll`, `DirectML.dll`, plus their SDK headers and import libraries.
2. **Release MSVC C++ runtime**: Static C/C++/compiler support runtime linked by MSVC (`/MT`), headers, import libraries, and the 4 app-local release redistributable DLLs (`msvcp140.dll`, `msvcp140_1.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`).
3. **Microsoft Edge WebView2**: `WebView2LoaderStatic.lib`, interface headers, and the Microsoft Edge WebView2 Evergreen Runtime.

Key legal boundaries of this exception:
- ALICE itself, its integration code, modifications, and build/installation scripts remain under `GPL-3.0-only`, and full GPLv3 Section 6 Corresponding Source obligations continue to apply.
- The exception applies only to the specified Microsoft components and excludes separately obtained vendor Execution Providers, WebView2 Fixed Version Runtime, and standalone ONNX Runtime packages.
- Contributors indicate in pull requests whether they grant `WINDOWS-ML-EXCEPTION.txt` v1.1 for their changes (see [`CONTRIBUTING.md`](../CONTRIBUTING.md)).

### Windows Installer Interactive Terms & Privacy Notices

- The Online Evergreen Windows ML NSIS installer (`apps/desktop/src-tauri/windows/component-terms.nsh`) requires interactive acceptance of `notices/microsoft-components.txt` for both fresh installations and upgrades, and rejects unattended `/S` and `/P` flags.
- `NOTICE` and installer disclosures document Microsoft Edge WebView2's default Microsoft Defender SmartScreen telemetry and Windows ML diagnostics with links to Microsoft's privacy documentation.

## 3. Dynamic FFmpeg (LGPL-2.1-or-later) on Windows

Windows builds use [`cmake/triplets/x64-windows-alice.cmake`](../cmake/triplets/x64-windows-alice.cmake) to link OpenCV statically with `/MT` while compiling FFmpeg dynamically (`--enable-shared --disable-static --disable-autodetect`, LGPL-2.1-or-later configuration without GPL or nonfree components) for animated GIF decoding.

- **Bundled DLLs**: Five shared libraries listed in [`scripts/windows-ffmpeg-dlls.txt`](../scripts/windows-ffmpeg-dlls.txt) (`avcodec-61.dll`, `avformat-61.dll`, `avutil-59.dll`, `swresample-5.dll`, `swscale-8.dll`) are staged next to `tagger_local_backend.exe` and `tagger_inference_worker.exe`, with the full LGPL-2.1 text in `notices/ffmpeg.txt`.
- **User DLL Replacement**: With ALICE closed, users can replace those FFmpeg DLLs with ABI-compatible modified versions and reverse-engineer for debugging such modifications. Release checksums in `manifest.sha256` identify original release files and are verified by audit scripts rather than enforced at application launch.

## 4. Third-Party Notice Staging

| Script | Responsibility |
| --- | --- |
| `scripts/stage_frontend_notices.py` | Collects production npm dependency licenses from `apps/desktop/package-lock.json` into `frontend.txt` (used by both Linux and Windows packaging) |
| `scripts/stage_windows_notices.py` | Collects all 18 files in Windows `notices/`: Windows ML SDK notices, 9 vcpkg native port copyrights (including FFmpeg LGPL-2.1), Rust target crate notices + bundled `epaint_default_fonts` TTF attributions + MPL-2.0 crate notices, WebView2 SDK BSD notice, NSIS notices, frontend notices, and `microsoft-components.txt` |
| `scripts/check_windows_terms.py` | Audits bundled components, Microsoft component terms, font attributions, and NSIS script rules at build time or against an unpacked Online installer (`--unpacked-online`) |
| `scripts/scan_release_licenses.py` | Scans Cargo, root npm, desktop npm, and uv lockfiles into a unified JSON license report for release review |

On Linux, `scripts/stage_linux_desktop_bundle.sh` stages project notices (`LICENSE`, `NOTICE`), frontend production notices, and the bundled ONNX Runtime SDK notices into `runtime/notices/`; system libraries come from Debian `Depends` (`/usr/share/doc/<pkg>/copyright`).

## 5. Windows Corresponding-Source Packaging

`scripts/assemble_windows_source.py` assembles a self-contained corresponding-source review archive (covering ALICE source, lockfiles, build/packaging scripts, vcpkg SPDX port trees and downloads, FFmpeg configure flags and patches, npm production tarballs + source snapshots, and Cargo crates including MPL-2.0 crate sources) with `inventory.json` and `SHA256SUMS.txt`:

```powershell
python scripts/assemble_windows_source.py `
  --vcpkg $env:VCPKG_ROOT `
  --share <build>/vcpkg_installed/x64-windows-alice/share `
  --trees "$env:LOCALAPPDATA/vcpkg/registries/git-trees" `
  --npm-cache (npm config get cache) `
  --sources <pre-fetched-source-dir> `
  --output <output-archive.zip>
```

Before invoking, run `npm ci` in `apps/desktop/` so production dependency notices can be verified, and verify the resulting archive with `tests/test_windows_source.py`.
