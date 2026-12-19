# ALICE Developer Documentation

This directory holds the developer-facing architecture, database, API, inference, UI, build, testing, and compliance references for **ALICE** (`0.2.2`, SQLite schema `v10`).

For end-user installation, quick start, model import, and everyday usage in English and Simplified Chinese, see the [ALICE User Documentation](https://holybadge.github.io/ALICE/).

## Technical References

| Document | Scope |
| --- | --- |
| [System Architecture](architecture.md) | Process topology, repository layout, data directories, and platform boundaries |
| [Domain Model & Database](domain-and-database.md) | Core entities, SQLite migration history, `.taggerpack` v3, and `.alicebackup` |
| [API & Protocol Contracts](api-contracts.md) | Desktop NDJSON RPC allowlist, native viewer IPC, CLI JSON contract, and query schema |
| [Inference & Models](inference-and-models.md) | Tagger and semantic embedding pipelines, model packages, Chinese tag dictionary, and execution providers |
| [UI System](ui-system.md) | Frontend layout, virtualized views, theme tokens, native viewer window behavior, and localization |
| [Linux Build Guide](build-linux.md) | Flatpak releases, Ubuntu/Debian development, and native packaging |
| [Windows Build Guide](build-windows.md) | MSVC/vcpkg (`x64-windows-alice`), Windows ML NuGet staging, NSIS installer packaging, and code signing |
| [Testing & Verification](testing.md) | Automated C++, Rust, Python, CDP/WebKit UI, Windows bundle, and inference regression suites |
| [Licensing & Compliance](licensing-and-compliance.md) | `GPL-3.0-only`, `WINDOWS-ML-EXCEPTION.txt` v1.1, dynamic FFmpeg (LGPL-2.1-or-later), notices, and corresponding source |
| [Roadmap](roadmap.md) | Product positioning, explicit non-goals, milestone backbone (`0.2.2`–`0.5.0+`), and release quality gates |

## SQLite Schema

See the generated [current schema snapshot](schema.sql) for the catalog DDL. The application uses the [versioned migration chain](domain-and-database.md#schema-snapshot-and-migrations), not the snapshot, to initialize and upgrade catalogs.

## Related Repository Guides

- [Contributing Guide](../CONTRIBUTING.md)
- [Scripts Index](../scripts/README.md)
- [Desktop App Notes](../apps/desktop/README.md)
- [Branding Assets](../assets/branding/README.md)
