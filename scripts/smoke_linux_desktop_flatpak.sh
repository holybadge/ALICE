#!/usr/bin/env bash
# Run against the installed release bundle, using disposable app-private data.
set -euo pipefail
app=io.github.tagger.desktop
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
app_data="${HOME}/.var/app/${app}/data"
mkdir -p "${app_data}"
root="$(mktemp -d "${app_data}/release-smoke.XXXXXX")"
trap 'rm -rf -- "${root}"' EXIT
mkdir -p "${root}/desktop" "${root}/sidecar"

if ! xvfb-run -a timeout --kill-after=5s 55s flatpak run \
  --env=GDK_BACKEND=x11 --env=WAYLAND_DISPLAY= \
  --env=ALICE_PORTABLE_DIR="${root}/desktop" \
  --env=TAGGER_MODEL_ROOT="${root}/desktop/models" \
  --env=TAGGER_REQUIRE_ISOLATED_INFERENCE_WORKER=1 \
  "${app}" --check-backend >"${root}/desktop.log" 2>&1 ||
  ! grep -Fxq 'ALICE desktop backend check passed' "${root}/desktop.log"; then
  echo 'Installed Flatpak desktop did not verify its sidecar.' >&2
  tail -n 100 "${root}/desktop.log" >&2
  exit 1
fi

timeout --kill-after=5s 75s python3 "${script_dir}/smoke_sidecar_cpu.py" "${root}/sidecar" \
  flatpak run --command=alice-gallery \
  --env=TAGGER_MODEL_ROOT="${root}/sidecar/models" \
  --env=TAGGER_REQUIRE_ISOLATED_INFERENCE_WORKER=1 "${app}"
echo 'Installed Flatpak desktop, CLI, CPU runtime and worker passed.'
