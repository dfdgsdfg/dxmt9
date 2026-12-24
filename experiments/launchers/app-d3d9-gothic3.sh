#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

exp_stage_dxmt9
exp_stage_dxca

# Engine.dll imports D3DX9_40. Use the native helper when available.
redist="$exp_repo_root/experiments/apps_3rd/app-d3d9-stkcop-bench/redist/d3dx9_40.dll"
if [[ -f "$redist" ]]; then
  cp -f "$redist" "$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64/"
fi

# On first launch the game waits for confirmation before building its shader cache.
winctl=$(exp_winctl_binary)
if [[ -f "$winctl" ]]; then
  (
    export WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all
    export WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe="
    title=eCShaderMaterialAdmin
    if "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" wait --window "$title" --timeout-ms 20000 >/dev/null 2>&1; then
      dialog=$("$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" dump --window "$title")
      if [[ "$dialog" == *"Compile shader material cache"* ]]; then
        "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" command --window "$title" --id 1
      fi
    fi
  ) &
  helper=$!
  trap 'kill "$helper" 2>/dev/null || true' EXIT
fi

export DXMT9_EXPERIMENT_WORKDIR
DXMT9_EXPERIMENT_WORKDIR=$(dirname -- "$DXMT9_EXPERIMENT_BINARY")
exp_run_wine_binary
