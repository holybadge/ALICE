#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
flatpak_dir="${repo_root}/packaging/flatpak"
staging_dir="${flatpak_dir}/.flatpak-staging"
build_dir="${repo_root}/build-flatpak"
repo_dir="${repo_root}/build-flatpak-repo"

for tool in flatpak flatpak-builder; do
  command -v "${tool}" >/dev/null || {
    echo "required tool is unavailable: ${tool}" >&2
    exit 1
  }
done

"${repo_root}/scripts/stage_linux_desktop_bundle.sh"
npm --prefix "${repo_root}/apps/desktop" run tauri -- build --no-bundle

version="$(node -p 'require(process.argv[1]).version' "${repo_root}/apps/desktop/src-tauri/tauri.conf.json")"
tauri_root="${repo_root}/apps/desktop/src-tauri"

rm -rf "${staging_dir}"
mkdir -p "${staging_dir}/runtime"
install -m 0755 "${tauri_root}/target/release/alice-desktop" "${staging_dir}/alice-desktop"
install -m 0755 "${tauri_root}/binaries/tagger_local_backend-x86_64-unknown-linux-gnu" "${staging_dir}/tagger_local_backend"
install -m 0755 "${tauri_root}/binaries/tagger_inference_worker-x86_64-unknown-linux-gnu" "${staging_dir}/tagger_inference_worker"
cp -a "${tauri_root}/resources/linux/runtime/." "${staging_dir}/runtime/"
install -m 0644 "${tauri_root}/icons/128x128.png" "${staging_dir}/icon-128.png"
install -m 0644 "${tauri_root}/icons/32x32.png" "${staging_dir}/icon-32.png"
install -m 0644 "${flatpak_dir}/io.github.tagger.desktop.metainfo.xml" "${staging_dir}/io.github.tagger.desktop.metainfo.xml"

cat > "${staging_dir}/io.github.tagger.desktop.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=ALICE
Comment=Local-first zero-copy smart image gallery
Exec=alice-desktop %U
Icon=io.github.tagger.desktop
Terminal=false
Categories=Graphics;Viewer;Photography;
StartupNotify=true
EOF

flatpak-builder --force-clean --repo="${repo_dir}" "${build_dir}" "${flatpak_dir}/io.github.tagger.desktop.yml"
bundle_out="${repo_root}/ALICE_${version}_x86_64.flatpak"
flatpak build-bundle "${repo_dir}" "${bundle_out}" io.github.tagger.desktop

rm -rf "${staging_dir}"
echo "Linux Flatpak bundle built: ${bundle_out}"
ls -lh "${bundle_out}"
