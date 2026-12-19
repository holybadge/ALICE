# ALICE Roadmap

ALICE is a local-first, zero-copy image gallery with structured search and optional offline inference. This roadmap tracks work still open. See the [developer documentation](README.md) for what ships today and [GitHub Releases](https://github.com/holybadge/ALICE/releases) for release history.

## Product Boundaries

- Keep originals in place; do not require a managed vault, hosted account system, or telemetry.
- Integrate with editors and generators rather than building either into ALICE.
- Keep heavyweight generative models and Python runtimes out of the application bundle. Optional connectors should use user-managed endpoints.

## Next Release

| Area | Remaining work |
| --- | --- |
| Desktop distribution | Evaluate Windows Authenticode signing and a signed updater channel. Verify packaging on the target systems before publishing. |
| Agent CLI | Ship the [CLI and standalone Skill](api-contracts.md#3-controlled-local-cli-alice-gallery). Add service-account diagnostics that verify the executable, expected catalog and model coverage without opening or initializing an unintended catalog. |
| Performance | Benchmark GPU throughput on real hardware. Extend directory-scan measurements to 50k and 100k out-of-scope assets on Linux and Windows using the [benchmark driver](../scripts/README.md#model-utilities--benchmarks); separate prefix-query and batch-update effects. Measure semantic cache rebuilds, worst-case clustering, and idle VRAM release before changing those paths. |

## Agent Search & Delivery

Evaluate batch tag-name and alias lookup and hybrid candidate retrieval against representative tasks before changing ranking. Use the existing [CLI search and preview contract](api-contracts.md#agent-search--preview-workflow) as the compatibility baseline.

The [AstrBot extension](https://github.com/holybadge/astrbot_plugin_alice_gallery) is maintained separately (repository access required). ALICE ships neither the extension nor its development documents; the CLI and Skill work without it.

## Longer-Term, Demand-Gated

- Platform support: macOS on Apple Silicon (CoreML, Metal, notarization) and additional Linux inference providers (ROCm, OpenVINO, Vulkan).
- Local workflows: offline OCR integrated with catalog search, a Native Messaging browser clipper, and a user-managed local VLM connector.
- Self-hosted workflows: LAN inference first, then read-only web/PWA sharing, then incremental synchronization. Each step is contingent on demonstrated demand and a clear permission model.

## Release Quality Gates

- Pass the [C++, Rust, Python, desktop, documentation, and version checks](testing.md).
- Verify catalog migration and backup/restore for any persistence change.
- Run workload-specific scale benchmarks before shipping performance-sensitive changes.
- Preserve [license compliance](licensing-and-compliance.md), including the Windows ML exception and FFmpeg notices and corresponding source.
