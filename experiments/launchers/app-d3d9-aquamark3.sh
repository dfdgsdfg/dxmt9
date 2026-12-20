#!/usr/bin/env bash
set -euo pipefail

# AquaMark 3 (Massive Development Krass Engine, Direct3D 9.0 — FFP + VS 1.1 +
# PS 1.4 / PS 2.0, volumetric fog, particles, massive overdraw).
#
# Env knobs:
#   DXMT9_AQUAMARK3_ARGS   optional CLI args (e.g. -bench <cfg> or -grabframe ...)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

exp_stage_dxmt9

# Hadron 0.4.1 omits 32-bit dsound.dll from i386-windows; stage it into
# syswow64 from the sibling Wine distribution if missing so fmod.dll resolves.
if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
  syswow64_dsound="$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64/dsound.dll"
  if [[ ! -f "$syswow64_dsound" ]]; then
    for cand in \
      "$exp_repo_root/experiments/wine/hadron-0.4.1/dist/lib/wine/i386-windows/dsound.dll" \
      "$exp_repo_root/experiments/wine/hadron-0.4.1-mtld3d-v0.19.1/dist/lib/wine/i386-windows/dsound.dll"; do
      if [[ -f "$cand" ]]; then
        mkdir -p "$(dirname -- "$syswow64_dsound")"
        cp "$cand" "$syswow64_dsound"
        break
      fi
    done
  fi
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-aquamark3"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

aquamark_args=()
if [[ -n "${DXMT9_AQUAMARK3_ARGS:-}" ]]; then
  read -r -a aquamark_args <<< "$DXMT9_AQUAMARK3_ARGS"
fi

echo "[aquamark3] args=${aquamark_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${aquamark_args[@]}"
