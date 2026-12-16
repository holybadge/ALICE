# ALICE Desktop Application

The desktop client is built with Tauri 2. At startup, the Rust host launches the C++ `tagger_local_backend` sidecar and stores `catalog.sqlite3` in the platform application-data directory. The frontend communicates with the backend exclusively through the Rust RPC command allowlist.

## Local Development

From the repository root, use `npm run dev` (which installs frontend dependencies, builds and stages the sidecar, and starts Tauri dev mode).

To run frontend and Tauri commands directly from `apps/desktop`:

```sh
npm ci
npm run build
npm run tauri build -- --no-bundle
```

When staging the sidecar manually, query the Rust host triple with `rustc -vV` and copy the built binary to:

```text
apps/desktop/src-tauri/binaries/tagger_local_backend-<target-triple>[.exe]
```

## Windows Packaging

Windows releases are built as unsigned Online Evergreen Windows ML NSIS installers via [`scripts/build_windows_installer.ps1`](../../scripts/build_windows_installer.ps1), passing `-VcpkgShareDirectory`, `-OnnxRuntimeRoot`, and `-BuildDirectory`.

The installer bundles `LICENSE`, `NOTICE`, `WINDOWS-ML-EXCEPTION.txt`, and the third-party files in `notices/` (including `microsoft-components.txt`), and presents the Microsoft component terms interactively during installation and upgrades.

For complete setup, packaging, and compliance details, see the [Windows Build Guide](../../docs/build-windows.md) and [Licensing and Compliance](../../docs/licensing-and-compliance.md).
