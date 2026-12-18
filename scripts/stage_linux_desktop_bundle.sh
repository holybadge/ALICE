#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${TAGGER_LINUX_RELEASE_BUILD_DIR:-${repo_root}/build-linux-release}"
ort_root="${TAGGER_LINUX_ORT_ROOT:-${ONNXRUNTIME_ROOT_DIR:-${ORT_ROOT:-}}}"
if [[ -z "${ort_root}" ]]; then
  if [[ -f "${HOME}/.local/share/ALICE-deps/onnxruntime-1.22.0/lib/libonnxruntime.so.1" ]]; then
    ort_root="${HOME}/.local/share/ALICE-deps/onnxruntime-1.22.0"
  else
    ort_root="/opt/onnxruntime"
  fi
fi
tauri_root="${repo_root}/apps/desktop/src-tauri"
sidecar_target="${tauri_root}/binaries/alice-gallery-x86_64-unknown-linux-gnu"
worker_target="${tauri_root}/binaries/tagger_inference_worker-x86_64-unknown-linux-gnu"
runtime_target="${tauri_root}/resources/linux/runtime/lib"

for tool in cmake patchelf strip readelf ldd; do
  command -v "${tool}" >/dev/null || {
    echo "required tool is unavailable: ${tool}" >&2
    exit 1
  }
done
test -f "${ort_root}/lib/libonnxruntime.so.1" || {
  echo "CPU ONNX Runtime is unavailable under ${ort_root}" >&2
  exit 1
}

# Pin every SDK path: package discovery or an old CMake cache may otherwise
# select a system ORT that differs from the runtime copied into the bundle.
cmake -S "${repo_root}" -B "${build_dir}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF \
  -DTAGGER_ENABLE_STANDALONE_TENSORRT=OFF \
  -DTAGGER_ENABLE_VIPS_THUMBNAILS=OFF \
  -DONNXRUNTIME_ROOT_DIR="${ort_root}" \
  -DONNXRUNTIME_INCLUDE_DIRS:PATH="${ort_root}/include" \
  -DONNXRUNTIME_LIB_DIR:PATH="${ort_root}/lib" \
  -DONNXRUNTIME_LIBRARY:FILEPATH="${ort_root}/lib/libonnxruntime.so.1"
cmake --build "${build_dir}" --target alice-gallery tagger_inference_worker

mkdir -p "$(dirname "${sidecar_target}")" "${runtime_target}"
install -m 0755 "${build_dir}/alice-gallery" "${sidecar_target}"
strip --strip-unneeded "${sidecar_target}"
# The installed CLI also loads the bundled CPU runtime without Tauri's
# LD_LIBRARY_PATH. DEB and Flatpak both install this relative layout.
patchelf --set-rpath '$ORIGIN/../lib/ALICE/runtime/lib' "${sidecar_target}"
install -m 0755 "${build_dir}/tagger_inference_worker" "${worker_target}"
strip --strip-unneeded "${worker_target}"
patchelf --remove-rpath "${worker_target}"
install -m 0755 -T "${ort_root}/lib/libonnxruntime.so.1" \
  "${runtime_target}/libonnxruntime.so.1"

notices="${runtime_target%/lib}/notices"
mkdir -p "${notices}/onnxruntime"
install -m 0644 "${repo_root}/LICENSE" "${repo_root}/NOTICE" "${repo_root}/WINDOWS-ML-EXCEPTION.txt" "${notices}/"
install -m 0644 "${ort_root}/LICENSE" "${ort_root}/ThirdPartyNotices.txt" \
  "${ort_root}/VERSION_NUMBER" "${notices}/onnxruntime/"

python3 "${repo_root}/scripts/stage_frontend_notices.py" "${notices}/frontend.txt"

"${repo_root}/scripts/linux_bundle_audit.py" \
  --sidecar "${sidecar_target}" \
  --inference-worker "${worker_target}" \
  --runtime-dir "${runtime_target}" \
  --manifest "${runtime_target}/manifest.json"

echo "Linux desktop release runtime staged and audited."
echo "sidecar: ${sidecar_target}"
echo "inference worker: ${worker_target}"
echo "runtime: ${runtime_target}"
