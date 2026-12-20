#!/usr/bin/env bash
set -euo pipefail

# Resident Evil 5 Benchmark Version (Capcom MT Framework 1.4, Direct3D 9).
# Launches RE5DX9.EXE directly (bypassing launcher.exe) and seeds windowed
# 1280x720 / VSync-off defaults into the Wine user profile's
# Documents/CAPCOM/RESIDENT EVIL 5 Benchmark Version/config.ini.
#
# Env knobs:
#   DXMT9_RE5_RES_X   width in px   (default 1280)
#   DXMT9_RE5_RES_Y   height in px  (default 720)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

res_x=${DXMT9_RE5_RES_X:-1280}
res_y=${DXMT9_RE5_RES_Y:-720}
if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[re5] DXMT9_RE5_RES_X and DXMT9_RE5_RES_Y must be positive integers" >&2
  exit 2
fi

exp_stage_dxmt9

# Hadron 0.4.1 omits 32-bit dsound.dll from i386-windows; stage it into syswow64
# from the sibling Wine distribution if missing so RE5DX9.EXE's static
# DSOUND.dll import resolves on fresh prefixes.
prefix_dir=${DXMT9_EXPERIMENT_PREFIX:-${WINEPREFIX:-}}
if [[ -n "$prefix_dir" && ! -f "$prefix_dir/drive_c/windows/syswow64/dsound.dll" ]]; then
  dsound_src="$exp_repo_root/experiments/wine/hadron-0.4.1-mtld3d-v0.19.1/dist/lib/wine/i386-windows/dsound.dll"
  if [[ -f "$dsound_src" ]]; then
    mkdir -p "$prefix_dir/drive_c/windows/syswow64"
    cp -f "$dsound_src" "$prefix_dir/drive_c/windows/syswow64/dsound.dll"
  fi
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-re5-benchmark"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

# Seed windowed 1280x720 config.ini so the benchmark runs cleanly in a window.
if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
  wine_user=${USER:-dididi}
  for rel in \
    "Documents/CAPCOM/RESIDENT EVIL 5 Benchmark Version" \
    "My Documents/CAPCOM/RESIDENT EVIL 5 Benchmark Version"; do
    cfg_dir="$DXMT9_EXPERIMENT_PREFIX/drive_c/users/$wine_user/$rel"
    mkdir -p "$cfg_dir"
    if [[ ! -f "$cfg_dir/config.ini" ]]; then
      cat >"$cfg_dir/config.ini" <<EOF
[DISPLAY]
Resolution=${res_x}x${res_y}
RefreshRate=60Hz
FullScreen=OFF
VSYNC=OFF
AdjustAspect=OFF
FrameRate=VARIABLE
[GRAPHICS]
SLI=OFF
Stereo=OFF
HDR=HIGH
MSAA=NONE
TextureFilter=ANISOTROPIC4X
TextureDetail=HIGH
MotionBlur=ON
ShadowDetail=HIGH
OverallQuality=HIGH
RenderingQuality=HIGH
EOF
    fi
  done
fi

echo "[re5] resolution=${res_x}x${res_y} workdir=$app_root"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" -nojit
