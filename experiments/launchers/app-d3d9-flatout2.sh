#!/usr/bin/env bash
set -euo pipefail

# FlatOut 2 (Bugbear Entertainment / Bugbear Engine, 2006, GOG 1207660523).
# Direct3D 9 (real-time vehicle cubemap reflections, SM2/SM3, d3dx9_30.dll).
#
# Env knobs:
#   DXMT9_FLATOUT2_SETUP     1 to pass "setup" (opens device configuration dialog)
#   DXMT9_FLATOUT2_USE_DXCA  1 (default) to stage dxca DirectSound/winedxca audio
#   DXMT9_FLATOUT2_EXTRA     extra command-line args (optional)
#   DXCA_ROOT                path to dxca checkout (default: ../sg/dxca from dxmt9)
#
# Note: On first launch without Savegame/device.cfg, FlatOut 2 opens its device
# setup dialog automatically. No synthetic binary device.cfg is generated here.

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

exp_stage_dxmt9

prefix_dir=${DXMT9_EXPERIMENT_PREFIX:-${WINEPREFIX:-}}

use_dxca=${DXMT9_FLATOUT2_USE_DXCA:-1}
if [[ "$use_dxca" == "1" ]]; then
  exp_stage_dxca
fi

# Stage native Microsoft d3dx9_30.dll from sibling redist cache when present.
d3dx_src="$exp_repo_root/experiments/apps_3rd/app-d3d9-stkcop-bench/redist/d3dx9_30.dll"
if [[ -n "$prefix_dir" && -f "$d3dx_src" ]]; then
  mkdir -p "$prefix_dir/drive_c/windows/syswow64"
  cp -f "$d3dx_src" "$prefix_dir/drive_c/windows/syswow64/d3dx9_30.dll"
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-flatout2"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

# Seed GOG Install Path registry keys once if missing.
if [[ -n "$prefix_dir" ]]; then
  reg_stamp="$prefix_dir/.flatout2_reg_seeded"
  if [[ ! -f "$reg_stamp" && -n "${DXMT9_EXPERIMENT_WINE_BIN:-}" ]]; then
    WINEPREFIX="$prefix_dir" WINEDEBUG=-all "$DXMT9_EXPERIMENT_WINE_BIN" reg add \
      'HKLM\Software\Strategy First\Flatout 2' /v 'Install Path' /t REG_SZ /d 'D:\' /f >/dev/null 2>&1 || true
    WINEPREFIX="$prefix_dir" WINEDEBUG=-all "$DXMT9_EXPERIMENT_WINE_BIN" reg add \
      'HKLM\Software\Wow6432Node\Strategy First\Flatout 2' /v 'Install Path' /t REG_SZ /d 'D:\' /f >/dev/null 2>&1 || true
    touch "$reg_stamp"
  fi
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"
export FEX_X87REDUCEDPRECISION="${FEX_X87REDUCEDPRECISION:-1}"

args=()
if [[ "${DXMT9_FLATOUT2_SETUP:-0}" == "1" ]]; then
  args+=(setup)
fi
if [[ -n "${DXMT9_FLATOUT2_EXTRA:-}" ]]; then
  # shellcheck disable=SC2206
  extra_arr=($DXMT9_FLATOUT2_EXTRA)
  args+=("${extra_arr[@]}")
fi

echo "[flatout2] workdir=$app_root dxca=$use_dxca"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${args[@]}"
