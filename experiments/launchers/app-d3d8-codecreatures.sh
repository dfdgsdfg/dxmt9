#!/usr/bin/env bash
set -euo pipefail

# Codecreatures Benchmark Pro native Direct3D 8.1 harness.
# Launches the engine executable content/_x.xyz directly with StartConfig.txt
# generated from env knobs so no GUI launcher click is required.
#
# Env knobs:
#   DXMT9_D3D8_MODE                  dxmt9 | wined3d | dxwrapper   (default dxmt9)
#   DXMT9_CODECREATURES_RES          WIDTHxHEIGHT                  (default 1024x768)
#   DXMT9_CODECREATURES_AA           positive integer              (default 1)
#   DXMT9_CODECREATURES_LDSCREEN     non-negative integer          (default 0)
#   DXMT9_CODECREATURES_DISABLE_MUSIC 1 | 0                        (default 1)
#   DXMT9_CODECREATURES_NO_CREDITS   1 | 0                         (default 1)
#   DXMT9_CODECREATURES_ARGS         optional raw CLI override
#   DXMT9_D3D8_PE_BUILD_DIR          override x86 PE build dir holding src/d3d8/d3d8.dll
#   DXMT9_D3D8_DRY_RUN               1 to print resolved plan and exit without staging/launching

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"
source "$script_dir/d3d8_common.sh"

d3d8_mode=${DXMT9_D3D8_MODE:-dxmt9}
exp_validate_d3d8_mode "codecreatures-d3d8" "$d3d8_mode"

res=${DXMT9_CODECREATURES_RES:-1024x768}
if [[ ! "$res" =~ ^[1-9][0-9]*x[1-9][0-9]*$ ]]; then
  echo "[codecreatures-d3d8] DXMT9_CODECREATURES_RES must match WIDTHxHEIGHT" >&2
  exit 2
fi
res_w=${res%x*}
res_h=${res#*x}

aa=${DXMT9_CODECREATURES_AA:-1}
if [[ ! "$aa" =~ ^[1-9][0-9]*$ ]]; then
  echo "[codecreatures-d3d8] DXMT9_CODECREATURES_AA must be a positive integer" >&2
  exit 2
fi

ldscreen=${DXMT9_CODECREATURES_LDSCREEN:-0}
if [[ ! "$ldscreen" =~ ^[0-9]+$ ]]; then
  echo "[codecreatures-d3d8] DXMT9_CODECREATURES_LDSCREEN must be a non-negative integer" >&2
  exit 2
fi

case "${DXMT9_CODECREATURES_DISABLE_MUSIC:-1}" in
  1) disable_music=true ;;
  0) disable_music=false ;;
  *)
    echo "[codecreatures-d3d8] DXMT9_CODECREATURES_DISABLE_MUSIC must be 1|0" >&2
    exit 2
    ;;
esac

case "${DXMT9_CODECREATURES_NO_CREDITS:-1}" in
  1) no_credits=true ;;
  0) no_credits=false ;;
  *)
    echo "[codecreatures-d3d8] DXMT9_CODECREATURES_NO_CREDITS must be 1|0" >&2
    exit 2
    ;;
esac

bench_args=()
if [[ -n "${DXMT9_CODECREATURES_ARGS:-}" ]]; then
  read -r -a bench_args <<< "$DXMT9_CODECREATURES_ARGS"
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d8-codecreatures"
content_dir="$app_root/content"
export DXMT9_EXPERIMENT_WORKDIR="$content_dir"

if [[ "${DXMT9_D3D8_DRY_RUN:-0}" == "1" ]]; then
  echo "[codecreatures-d3d8] d3d8_mode=$d3d8_mode res=$res aa=$aa ldscreen=$ldscreen disable_music=$disable_music no_credits=$no_credits workdir=$content_dir args=${bench_args[*]:-<none>}"
  exit 0
fi

exp_stage_d3d8_runtime "codecreatures-d3d8" "$d3d8_mode" "mscoree,mshtml,winemenubuilder.exe=" "$app_root" "$content_dir"
exp_stage_d3d8_dsound_if_missing

mkdir -p "$content_dir"
printf '[Start]\r\nLDScreen=%s\r\nScreenWidth=%s\r\nScreenHeight=%s\r\nAntiAliasing=%s\r\nDisableMusic=%s\r\nNoCredits=%s\r\n' \
  "$ldscreen" "$res_w" "$res_h" "$aa" "$disable_music" "$no_credits" \
  > "$content_dir/StartConfig.txt"

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

collected=0
collect_results() {
  local rc=$?
  if [[ "$collected" == "1" ]]; then
    return "$rc"
  fi
  collected=1
  if [[ -f "$content_dir/usb.ccb" ]]; then
    exp_copy_d3d8_result_artifact "codecreatures-d3d8" "$content_dir/usb.ccb" "usb.ccb" || true
    while IFS= read -r line; do
      [[ -n "$line" ]] && echo "[codecreatures-d3d8] usb.ccb: $line"
    done < <(tr -d '\r' < "$content_dir/usb.ccb")
  fi
  return "$rc"
}
trap collect_results EXIT

echo "[codecreatures-d3d8] d3d8_mode=$d3d8_mode res=$res aa=$aa ldscreen=$ldscreen args=${bench_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" ${bench_args[@]+"${bench_args[@]}"}
