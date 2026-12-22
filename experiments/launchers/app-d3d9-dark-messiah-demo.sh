#!/usr/bin/env bash
set -euo pipefail

# Dark Messiah of Might and Magic Official Demo (Arkane / Ubisoft, 2006).
# Valve Source Engine 2006 Direct3D 9 (shaderapidx9.dll + stdshader_hdr_dx9.dll).
#
# Env knobs:
#   DXMT9_DM_MAP      menu | l00 | e3_l06_l09  (default: menu -> loads menu_3d.bsp;
#                                               l00 = prologue, e3_l06_l09 = campaign island)
#   DXMT9_DM_DXLEVEL  90 | 95                  (default: 95, full SM3 + HDR)
#   DXMT9_DM_HDR      0 | 1 | 2                (default: 2, full HDR)
#   DXMT9_DM_RES_X    width in px              (default: 1280)
#   DXMT9_DM_RES_Y    height in px             (default: 720)
#   DXMT9_DM_EXTRA    extra engine args        (optional)
#   DXCA_ROOT         path to dxca checkout    (default: ../sg/dxca from dxmt9)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

map_mode=${DXMT9_DM_MAP:-menu}
dxlevel=${DXMT9_DM_DXLEVEL:-95}
hdr_level=${DXMT9_DM_HDR:-2}
res_x=${DXMT9_DM_RES_X:-1280}
res_y=${DXMT9_DM_RES_Y:-720}

if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[dark-messiah] DXMT9_DM_RES_X and DXMT9_DM_RES_Y must be positive integers" >&2
  exit 2
fi

exp_stage_dxmt9

if [[ "${DXMT9_DM_USE_DXCA:-1}" == "1" ]]; then
  exp_stage_dxca
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"
# Source Engine 2006 (MSVC 2003/2005) relies heavily on legacy x87 FPU math in
# engine.dll/vphysics.dll/shaderapidx9.dll; FEX's default 80-bit software x87
# emulation caps gameplay to ~4-8 fps, whereas 64-bit reduced-precision x87
# raises gameplay above 60+ fps with identical visuals.
export FEX_X87REDUCEDPRECISION="${FEX_X87REDUCEDPRECISION:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-dark-messiah-demo"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

args=(
  -game mm
  -windowed
  -noborder
  -w "$res_x"
  -h "$res_y"
  -novid
  -dxlevel "$dxlevel"
  +mat_hdr_level "$hdr_level"
  +mat_vsync 0
  +cl_showfps 1
)
if [[ "${DXMT9_DM_CONSOLE:-0}" == "1" ]]; then
  args+=(-console)
fi

case "$map_mode" in
  menu) ;;
  l00|e3_l06_l09|menu_3d)
    args+=(+map "$map_mode")
    ;;
  *)
    args+=(+map "$map_mode")
    ;;
esac

if [[ -n "${DXMT9_DM_EXTRA:-}" ]]; then
  # shellcheck disable=SC2206
  extra_arr=($DXMT9_DM_EXTRA)
  args+=("${extra_arr[@]}")
fi

echo "[dark-messiah] map=$map_mode dxlevel=$dxlevel hdr=$hdr_level resolution=${res_x}x${res_y} workdir=$app_root"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${args[@]}"
