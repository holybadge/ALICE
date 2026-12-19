#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
flatpak_dir="${repo_root}/packaging/flatpak"
staging_dir="${flatpak_dir}/.flatpak-staging"
repo_dir="${repo_root}/build-flatpak-repo"
app=io.github.tagger.desktop
flathub_repo=https://dl.flathub.org/repo/flathub.flatpakrepo

if [[ "$(uname -m)" != x86_64 ]]; then
  echo 'the Linux release bundle must be built on x86_64' >&2
  exit 1
fi
for tool in flatpak flatpak-builder eu-strip git python3 tar; do
  command -v "${tool}" >/dev/null || {
    echo "required tool is unavailable: ${tool}" >&2
    exit 1
  }
done
cd "${repo_root}"
version="$(python3 -c 'import json; print(json.load(open("apps/desktop/src-tauri/tauri.conf.json"))["version"])')"
bundle_out="${repo_root}/ALICE_${version}_x86_64.flatpak"

# Copy source, not host build outputs or node_modules. Include non-ignored
# working-tree files under the build inputs so local edits can be packaged.
rm -rf -- "${staging_dir}"
mkdir -p -- "${staging_dir}"
trap 'rm -rf -- "${staging_dir}"' EXIT
git ls-files -z --cached --others --exclude-standard -- \
  CMakeLists.txt LICENSE NOTICE WINDOWS-ML-EXCEPTION.txt cmake libs apps tools \
  docs/schema-v\*.sql scripts/stage_frontend_notices.py packaging/flatpak \
  | tar --create --file=- --null --files-from=- \
  | tar --extract --file=- --directory="${staging_dir}"

flatpak --user remote-add --if-not-exists flathub "${flathub_repo}"
flatpak-builder --user --install-deps-from=flathub --arch=x86_64 --default-branch=stable \
  --disable-rofiles-fuse --force-clean --state-dir="${repo_root}/build-flatpak-state" \
  --repo="${repo_dir}" --jobs="${ALICE_FLATPAK_JOBS:-$(nproc)}" \
  "${repo_root}/build-flatpak" "${flatpak_dir}/${app}.yml"
flatpak build-bundle --arch=x86_64 --runtime-repo="${flathub_repo}" \
  "${repo_dir}" "${bundle_out}" "${app}" stable
printf 'Linux Flatpak bundle built: %s\n' "${bundle_out}"
ls -lh "${bundle_out}"
