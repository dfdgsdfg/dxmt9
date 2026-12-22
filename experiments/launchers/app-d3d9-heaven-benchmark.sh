#!/usr/bin/env bash
set -euo pipefail

# Unigine Heaven Benchmark 4.0 (Unigine Engine, Direct3D 9 mode).
# Launches Heaven.exe directly (bypassing the Qt browser launcher) with
# `-video_app direct3d9` and `-extern_define PHORONIX,...` in auto mode so the
# 26-scene benchmark starts automatically without GUI clicks.
#
# Env knobs:
#   DXMT9_HEAVEN_LAUNCH     auto | demo                  (default auto)
#   DXMT9_HEAVEN_QUALITY    low | medium | high | ultra  (default high)
#   DXMT9_HEAVEN_RES_X      width in px                  (default 1280)
#   DXMT9_HEAVEN_RES_Y      height in px                 (default 720)
#   DXMT9_HEAVEN_SOUND_APP  null | openal | xaudio2      (default null)
#   DXMT9_HEAVEN_USE_DXCA   0 | 1                        (default 1)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

launch=${DXMT9_HEAVEN_LAUNCH:-auto}
quality=${DXMT9_HEAVEN_QUALITY:-high}
res_x=${DXMT9_HEAVEN_RES_X:-1280}
res_y=${DXMT9_HEAVEN_RES_Y:-720}
sound_app=${DXMT9_HEAVEN_SOUND_APP:-null}

case "$launch" in
  auto|demo) ;;
  *) echo "[heaven] DXMT9_HEAVEN_LAUNCH must be auto or demo" >&2; exit 2 ;;
esac
case "$sound_app" in
  null|openal|xaudio2) ;;
  *) echo "[heaven] DXMT9_HEAVEN_SOUND_APP must be null, openal or xaudio2" >&2; exit 2 ;;
esac
case "$quality" in
  low)    quality_define=QUALITY_LOW ;;
  medium) quality_define=QUALITY_MEDIUM ;;
  high)   quality_define=QUALITY_HIGH ;;
  ultra)  quality_define=QUALITY_ULTRA ;;
  *) echo "[heaven] DXMT9_HEAVEN_QUALITY must be low|medium|high|ultra" >&2; exit 2 ;;
esac
if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[heaven] DXMT9_HEAVEN_RES_X and DXMT9_HEAVEN_RES_Y must be positive integers" >&2
  exit 2
fi

defines="RELEASE,${quality_define},LANGUAGE_EN"
if [[ "$launch" == auto ]]; then
  defines="PHORONIX,${defines}"
fi

heaven_args=(
  -nojit
  -project_name Heaven
  -data_path ../
  -engine_config ../data/heaven_4.0.cfg
  -system_script heaven/unigine.cpp
  -sound_app "$sound_app"
  -video_app direct3d9
  -video_mode -1
  -video_width "$res_x"
  -video_height "$res_y"
  -video_fullscreen 0
  -video_multisample 0
  -extern_define "$defines"
)

echo "[heaven] launch=$launch quality=$quality resolution=${res_x}x${res_y}"
echo "[heaven] args=${heaven_args[*]}"

exp_stage_dxmt9
if [[ "$sound_app" != null && "${DXMT9_HEAVEN_USE_DXCA:-1}" == "1" ]]; then
  exp_stage_dxca --include-xaudio2
fi

# Default to VSync OFF so benchmark runs reflect uncapped throughput;
# callers can still opt back in with DXMT9_DISABLE_VSYNC=0.
export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-heaven-benchmark"
export DXMT9_EXPERIMENT_WORKDIR="$app_root/bin"

find_heaven_log() {
  local prefix=${DXMT9_EXPERIMENT_PREFIX:-}
  [[ -n "$prefix" ]] || return 1
  local candidate
  for candidate in "$prefix"/drive_c/users/*/Heaven/log.html; do
    if [[ -f "$candidate" ]]; then
      printf '%s\n' "$candidate"
      return 0
    fi
  done
  return 1
}

# Remove stale log.html from any prior run so the watcher only reacts to this launch.
if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
  rm -f "$DXMT9_EXPERIMENT_PREFIX"/drive_c/users/*/Heaven/log.html 2>/dev/null || true
fi

watcher=""
if [[ "$launch" == auto ]]; then
  (
    for _ in $(seq 1 180); do
      if hlog=$(find_heaven_log); then
        if grep -q "Phoronix running" "$hlog" 2>/dev/null; then
          echo "[heaven] phoronix=running"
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
    if hlog=$(find_heaven_log); then
      mkdir -p "$DXMT9_EXPERIMENT_OUTPUT_DIR"
      cp "$hlog" "$DXMT9_EXPERIMENT_OUTPUT_DIR/heaven_log.html" 2>/dev/null || true
    fi
  fi
}
trap cleanup EXIT

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${heaven_args[@]}"
