#!/usr/bin/env bash
set -euo pipefail

# X2: The Threat Rolling Demo native Direct3D 8.1 harness.
#
# Env knobs:
#   DXMT9_D3D8_MODE          dxmt9 | wined3d | dxwrapper   (default dxmt9)
#   DXMT9_X2_MODE            benchmark | demo | gui        (default benchmark)
#   DXMT9_X2_RES             WIDTHxHEIGHT                  (default 1024x768)
#   DXMT9_X2_DISPLAY         fullscreen | window           (default fullscreen)
#   DXMT9_X2_ARGS            optional raw CLI override
#   DXMT9_D3D8_PE_BUILD_DIR  override x86 PE build dir holding src/d3d8/d3d8.dll
#   DXMT9_D3D8_DRY_RUN       1 to print resolved plan and exit without staging/launching

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"
source "$script_dir/d3d8_common.sh"

d3d8_mode=${DXMT9_D3D8_MODE:-dxmt9}
exp_validate_d3d8_mode "x2-rolling-demo-d3d8" "$d3d8_mode"

mode=${DXMT9_X2_MODE:-benchmark}
res=${DXMT9_X2_RES:-1024x768}
if [[ ! "$res" =~ ^[1-9][0-9]*x[1-9][0-9]*$ ]]; then
  echo "[x2-rolling-demo-d3d8] DXMT9_X2_RES must match WIDTHxHEIGHT" >&2
  exit 2
fi
res_w=${res%x*}
res_h=${res#*x}

display=${DXMT9_X2_DISPLAY:-fullscreen}
case "$display" in
  fullscreen) disp_flag=-fullscreen ;;
  window)     disp_flag=-window ;;
  *)
    echo "[x2-rolling-demo-d3d8] DXMT9_X2_DISPLAY must be fullscreen|window" >&2
    exit 2
    ;;
esac

bench_args=()
if [[ -n "${DXMT9_X2_ARGS:-}" ]]; then
  read -r -a bench_args <<< "$DXMT9_X2_ARGS"
else
  case "$mode" in
    benchmark) bench_args=(-noabout -profi -x "$res_w" -y "$res_h" -z 32 "$disp_flag") ;;
    demo)      bench_args=(-noabout -x "$res_w" -y "$res_h" -z 32 "$disp_flag") ;;
    gui)       bench_args=() ;;
    *)
      echo "[x2-rolling-demo-d3d8] DXMT9_X2_MODE must be benchmark|demo|gui" >&2
      exit 2
      ;;
  esac
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d8-x2-rolling-demo"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

if [[ "${DXMT9_D3D8_DRY_RUN:-0}" == "1" ]]; then
  echo "[x2-rolling-demo-d3d8] d3d8_mode=$d3d8_mode mode=$mode res=$res display=$display workdir=$app_root args=${bench_args[*]:-<none>}"
  exit 0
fi

exp_stage_d3d8_runtime "x2-rolling-demo-d3d8" "$d3d8_mode" "mscoree,mshtml,winemenubuilder.exe=" "$app_root"
exp_stage_d3d8_dsound_if_missing

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

collected=0
collect_results() {
  local rc=$?
  if [[ "$collected" == "1" ]]; then
    return "$rc"
  fi
  collected=1
  if [[ -f "$app_root/xperf.txt" ]]; then
    exp_copy_d3d8_result_artifact "x2-rolling-demo-d3d8" "$app_root/xperf.txt" "xperf.txt" || true
    while IFS= read -r line; do
      [[ -n "$line" ]] && echo "[x2-rolling-demo-d3d8] score: $line"
    done < <(grep -i 'Overall average framerate' "$app_root/xperf.txt" | tr -d '\r' || true)
  fi
  return "$rc"
}
trap collect_results EXIT

echo "[x2-rolling-demo-d3d8] d3d8_mode=$d3d8_mode mode=$mode res=$res display=$display args=${bench_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" ${bench_args[@]+"${bench_args[@]}"}
