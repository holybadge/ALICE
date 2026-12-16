#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
deb_directory="${repo_root}/apps/desktop/src-tauri/target/release/bundle/deb"

"${repo_root}/scripts/stage_linux_desktop_bundle.sh"
npm --prefix "${repo_root}/apps/desktop" run tauri -- build --bundles deb

# Preserve earlier candidates for upgrade tests; only patch this build's output.
version="$(node -p 'require(process.argv[1]).version' "${repo_root}/apps/desktop/src-tauri/tauri.conf.json")"
package="${deb_directory}/ALICE_${version}_amd64.deb"
if [[ ! -f "${package}" || "$(dpkg-deb --field "${package}" Version)" != "${version}" ]]; then
  printf 'missing or mismatched ALICE Debian package: %s\n' "${package}" >&2
  exit 1
fi
python3 "${repo_root}/scripts/patch_linux_desktop_deb.py" --deb "${package}"
python3 "${repo_root}/scripts/audit_linux_desktop_deb.py" --deb "${package}"
