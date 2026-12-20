#!/usr/bin/env bash
set -euo pipefail

# Unigine Tropics Demo v1.3 (Unigine Engine, Direct3D 9 mode).
# Launches Tropics.exe directly (bypassing the IE/HTML launcher) with
# `-video_app direct3d9` and `-extern_define PHORONIX,RELEASE` in auto mode so
# the benchmark runs automatically and exits cleanly upon completion.
#
# Env knobs:
#   DXMT9_TROPICS_LAUNCH   auto | demo   (default auto)
#   DXMT9_TROPICS_RES_X    width in px   (default 1280)
#   DXMT9_TROPICS_RES_Y    height in px  (default 720)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

launch=${DXMT9_TROPICS_LAUNCH:-auto}
res_x=${DXMT9_TROPICS_RES_X:-1280}
res_y=${DXMT9_TROPICS_RES_Y:-720}

case "$launch" in
  auto|demo) ;;
  *) echo "[tropics] DXMT9_TROPICS_LAUNCH must be auto or demo" >&2; exit 2 ;;
esac
if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[tropics] DXMT9_TROPICS_RES_X and DXMT9_TROPICS_RES_Y must be positive integers" >&2
  exit 2
fi

defines="RELEASE"
if [[ "$launch" == auto ]]; then
  defines="PHORONIX,${defines}"
fi

tropics_args=(
  -nojit
  -data_path ./
  -engine_config data/unigine.cfg
  -system_script tropics/unigine.cpp
  -sound_app null
  -video_app direct3d9
  -video_mode -1
  -video_width "$res_x"
  -video_height "$res_y"
  -video_fullscreen 0
  -video_multisample 0
  -extern_define "$defines"
)

echo "[tropics] launch=$launch resolution=${res_x}x${res_y}"
echo "[tropics] args=${tropics_args[*]}"

exp_stage_dxmt9

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-tropics-benchmark"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

find_tropics_log() {
  if [[ -f "$app_root/log.html" ]]; then
    printf '%s\n' "$app_root/log.html"
    return 0
  fi
  local prefix=${DXMT9_EXPERIMENT_PREFIX:-}
  [[ -n "$prefix" ]] || return 1
  local candidate
  for candidate in \
    "$prefix"/drive_c/users/*/"Unigine Tropics"/log.html \
    "$prefix"/drive_c/users/*/Tropics/log.html; do
    if [[ -f "$candidate" ]]; then
      printf '%s\n' "$candidate"
      return 0
    fi
  done
  return 1
}

rm -f "$app_root/log.html" 2>/dev/null || true
if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
  rm -f \
    "$DXMT9_EXPERIMENT_PREFIX"/drive_c/users/*/"Unigine Tropics"/log.html \
    "$DXMT9_EXPERIMENT_PREFIX"/drive_c/users/*/Tropics/log.html 2>/dev/null || true
fi

watcher=""
if [[ "$launch" == auto ]]; then
  (
    for _ in $(seq 1 180); do
      if tlog=$(find_tropics_log); then
        if grep -q "Phoronix running" "$tlog" 2>/dev/null; then
          echo "[tropics] phoronix=running"
          break
        fi
      fi
      sleep 0.5
    done
  ) &
  watcher=$!
fi

cleanup() {
  if [[ -n "$watcher" ]]; then
    kill "$watcher" 2>/dev/null || true
  fi
  if [[ -n "${DXMT9_EXPERIMENT_OUTPUT_DIR:-}" ]]; then
    if tlog=$(find_tropics_log); then
      mkdir -p "$DXMT9_EXPERIMENT_OUTPUT_DIR"
      cp "$tlog" "$DXMT9_EXPERIMENT_OUTPUT_DIR/tropics_log.html" 2>/dev/null || true
    fi
  fi
}
trap cleanup EXIT

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${tropics_args[@]}"
