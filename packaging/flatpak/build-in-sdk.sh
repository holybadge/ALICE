#!/usr/bin/env bash
# Run as the final module inside org.gnome.Sdk; do not use the host toolchain.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."
ort_root="${1:?missing ONNX Runtime SDK}"
dest="${FLATPAK_DEST:?not running inside flatpak-builder}"
tauri_root="$PWD/apps/desktop/src-tauri"
runtime="${tauri_root}/resources/linux/runtime"
triple=x86_64-unknown-linux-gnu

npm ci --prefix apps/desktop --no-audit --no-fund
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="${dest}" \
  -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON \
  -DCMAKE_INSTALL_RPATH="\$ORIGIN/../lib/ALICE/runtime/lib;${dest}/lib" \
  -DBUILD_TESTING=OFF -DTAGGER_ENABLE_STANDALONE_TENSORRT=OFF \
  -DTAGGER_ENABLE_VIPS_THUMBNAILS=OFF -DONNXRUNTIME_ROOT_DIR="${ort_root}"
cmake --build build --parallel "${FLATPAK_BUILDER_N_JOBS}" \
  --target alice-gallery tagger_inference_worker
for name in alice-gallery tagger_inference_worker; do
  install -Dm755 "build/${name}" "${tauri_root}/binaries/${name}-${triple}"
  install -Dm755 "build/${name}" "${dest}/bin/${name}"
done
install -Dm755 "${ort_root}/lib/libonnxruntime.so.1" "${runtime}/lib/libonnxruntime.so.1"
install -d "${runtime}/notices/onnxruntime"
install -m644 LICENSE NOTICE WINDOWS-ML-EXCEPTION.txt "${runtime}/notices/"
install -m644 "${ort_root}/LICENSE" "${ort_root}/ThirdPartyNotices.txt" \
  "${ort_root}/VERSION_NUMBER" "${runtime}/notices/onnxruntime/"
python3 scripts/stage_frontend_notices.py "${runtime}/notices/frontend.txt"

CARGO_BUILD_JOBS="${FLATPAK_BUILDER_N_JOBS}" npm --prefix apps/desktop run tauri -- \
  build --no-bundle --ci -- --locked
install -Dm755 "${tauri_root}/target/release/alice-desktop" "${dest}/bin/alice-desktop"
install -d "${dest}/lib/ALICE/runtime"
cp -a "${runtime}/." "${dest}/lib/ALICE/runtime/"
app=io.github.tagger.desktop
install -Dm644 "packaging/flatpak/${app}.desktop" "${dest}/share/applications/${app}.desktop"
install -Dm644 "packaging/flatpak/${app}.metainfo.xml" "${dest}/share/metainfo/${app}.metainfo.xml"
for size in 32x32 128x128; do
  install -Dm644 "${tauri_root}/icons/${size}.png" "${dest}/share/icons/hicolor/${size}/apps/${app}.png"
done
install -Dm644 "${tauri_root}/icons/128x128@2x.png" "${dest}/share/icons/hicolor/256x256/apps/${app}.png"
