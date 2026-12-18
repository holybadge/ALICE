#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
appimage_directory="${repo_root}/apps/desktop/src-tauri/target/release/bundle/appimage"

"${repo_root}/scripts/stage_linux_desktop_bundle.sh"

# Linux AppImage builds often run on newer distros where linuxdeploy's bundled
# strip binary fails on modern RELR sections; NO_STRIP=1 preserves valid ELF binaries
# (sidecar and inference worker are already stripped by stage_linux_desktop_bundle.sh).
NO_STRIP="${NO_STRIP:-1}" npm --prefix "${repo_root}/apps/desktop" run tauri -- build --bundles appimage

version="$(node -p 'require(process.argv[1]).version' "${repo_root}/apps/desktop/src-tauri/tauri.conf.json")"
appimage="${appimage_directory}/ALICE_${version}_amd64.AppImage"
if [[ ! -f "${appimage}" ]]; then
  mapfile -t candidates < <(find "${appimage_directory}" -maxdepth 1 -type f -name "ALICE*${version}*.AppImage" 2>/dev/null || true)
  if [[ ${#candidates[@]} -eq 1 ]]; then
    appimage="${candidates[0]}"
  else
    printf 'missing or ambiguous ALICE AppImage for version %s under %s\n' "${version}" "${appimage_directory}" >&2
    exit 1
  fi
fi

chmod +x "${appimage}"
echo "Linux AppImage built: ${appimage}"
ls -lh "${appimage}"
