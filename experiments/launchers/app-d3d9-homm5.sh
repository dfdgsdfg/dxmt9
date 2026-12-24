#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

exp_stage_dxmt9
exp_stage_dxca

# GOG ships the base game in bin and Hammers of Fate in bina1.
# The expansion imports D3DX9_25.
redist="$exp_repo_root/experiments/apps_3rd/app-d3d9-stkcop-bench/redist/d3dx9_25.dll"
if [[ -f "$redist" ]]; then
  cp -f "$redist" "$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64/"
fi

export DXMT9_EXPERIMENT_WORKDIR
DXMT9_EXPERIMENT_WORKDIR=$(dirname -- "$DXMT9_EXPERIMENT_BINARY")
exp_run_wine_binary
