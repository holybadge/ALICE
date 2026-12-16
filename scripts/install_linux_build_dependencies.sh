#!/usr/bin/env bash
set -euo pipefail

cpp_only=0
assume_yes=0
for arg in "$@"; do
  case "${arg}" in
    --cpp-only) cpp_only=1 ;;
    -y|--yes) assume_yes=1 ;;
    -h|--help)
      echo "Usage: sudo $0 [--cpp-only] [--yes]"
      exit 0
      ;;
    *)
      echo "Unknown option: ${arg}" >&2
      exit 1
      ;;
  esac
done

if [[ "${EUID}" -ne 0 ]]; then
  echo "Run with sudo: sudo $0" >&2
  exit 1
fi

if [[ ! -r /etc/os-release ]]; then
  echo "Cannot identify the operating system (/etc/os-release missing)." >&2
  exit 1
fi
# shellcheck disable=SC1091
source /etc/os-release
if [[ "${ID:-}" != ubuntu && "${ID:-}" != debian ]]; then
  echo "This script supports Ubuntu and Debian only (detected: ${PRETTY_NAME:-unknown})." >&2
  exit 1
fi

packages=(
  build-essential
  cmake
  ninja-build
  pkg-config
  git
  libssl-dev
  libjsoncpp-dev
  libsqlite3-dev
  libopencv-dev
  ca-certificates
  curl
  tar
  zstd
  python3
)

if [[ "${cpp_only}" -eq 0 ]]; then
  packages+=(
    libwebkit2gtk-4.1-dev
    libappindicator3-dev
    librsvg2-dev
    dpkg-dev
    patchelf
  )
fi

cat <<EOF
This will install Ubuntu/Debian system packages:
  ${packages[*]}

It will not install or change Python packages, NVIDIA drivers, CUDA,
cuDNN, TensorRT, ONNX Runtime, models, or repository files.
EOF
if [[ "${assume_yes}" -eq 0 ]]; then
  read -r -p "Continue with apt installation? [y/N] " answer
  case "${answer}" in
    y|Y|yes|YES) ;;
    *) echo "Cancelled."; exit 1 ;;
  esac
fi

export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends "${packages[@]}"

printf '\nInstalled tool versions:\n'
cmake --version | head -n 1
ninja --version
g++ --version | head -n 1
pkg-config --modversion opencv4 jsoncpp sqlite3 openssl
printf '\nNext: export ONNXRUNTIME_ROOT_DIR=<sdk-root> (or install under /opt/onnxruntime), then run: npm run doctor && npm run dev\n'
