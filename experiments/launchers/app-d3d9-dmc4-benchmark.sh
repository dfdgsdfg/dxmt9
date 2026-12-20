#!/usr/bin/env bash
set -euo pipefail

# Devil May Cry 4 Benchmark (Capcom MT Framework 1.3, Direct3D 9).
# Launches DevilMayCry4_Benchmark_DX9.exe directly (bypassing
# DMC4Launcher_Benchmark.exe) and seeds windowed 1280x720 / VSync-off defaults
# into the Wine user profile's config.ini.
#
# Env knobs:
#   DXMT9_DMC4_LAUNCH  menu | auto   (default menu; DMC4 menu reads DirectInput)
#   DXMT9_DMC4_RES_X   width in px   (default 1280)
#   DXMT9_DMC4_RES_Y   height in px  (default 720)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

launch=${DXMT9_DMC4_LAUNCH:-menu}
case "$launch" in
  auto|menu) ;;
  *) echo "[dmc4] DXMT9_DMC4_LAUNCH must be auto or menu" >&2; exit 2 ;;
esac
res_x=${DXMT9_DMC4_RES_X:-1280}
res_y=${DXMT9_DMC4_RES_Y:-720}
if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[dmc4] DXMT9_DMC4_RES_X and DXMT9_DMC4_RES_Y must be positive integers" >&2
  exit 2
fi

exp_stage_dxmt9

# Hadron 0.4.1 omits 32-bit dsound.dll from i386-windows; stage it into syswow64
# from the sibling Wine distribution if missing so DevilMayCry4_Benchmark_DX9.exe's
# static DSOUND.dll import resolves on fresh prefixes.
prefix_dir=${DXMT9_EXPERIMENT_PREFIX:-${WINEPREFIX:-}}
if [[ -n "$prefix_dir" && ! -f "$prefix_dir/drive_c/windows/syswow64/dsound.dll" ]]; then
  dsound_src="$exp_repo_root/experiments/wine/hadron-0.4.1-mtld3d-v0.19.1/dist/lib/wine/i386-windows/dsound.dll"
  if [[ -f "$dsound_src" ]]; then
    mkdir -p "$prefix_dir/drive_c/windows/syswow64"
    cp -f "$dsound_src" "$prefix_dir/drive_c/windows/syswow64/dsound.dll"
  fi
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-dmc4-benchmark"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

# Seed windowed 1280x720 config.ini so the benchmark runs cleanly in a window.
if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
  wine_user=${USER:-dididi}
  for rel in \
    "AppData/Local/CAPCOM/DEVILMAYCRY4_BENCHMARK" \
    "Documents/CAPCOM/DEVILMAYCRY4_BENCHMARK"; do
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
MSAA=NONE
TextureFilter=ANISOTROPIC4X
TextureResolution=HIGH
Quality=HIGH
ShadowQuality=HIGH
EOF
    fi
  done
fi

echo "[dmc4] launch=$launch resolution=${res_x}x${res_y} workdir=$app_root"
if [[ "$launch" == auto ]]; then
  winctl=$(exp_winctl_binary)
  if [[ -f "$winctl" ]]; then
    (
      export WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all
      title="DEVIL MAY CRY 4 BENCHMARK"
      "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" wait --window "$title" --timeout-ms 30000
      sleep 12
      "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" enter --window "$title" --exe DevilMayCry4_Benchmark_DX9.exe
      sleep 4
      "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" enter --window "$title" --exe DevilMayCry4_Benchmark_DX9.exe
      sleep 4
      "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" enter --window "$title" --exe DevilMayCry4_Benchmark_DX9.exe
      echo "[dmc4] menu-enter=sent"
    ) &
    helper=$!
    trap 'kill "$helper" 2>/dev/null || true' EXIT
  fi
fi
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" -nojit
