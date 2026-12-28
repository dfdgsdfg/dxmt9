#!/usr/bin/env bash
set -euo pipefail

# FINAL FANTASY XI Official Benchmark 3 native Direct3D 8.1 harness.
# Shares experiments/apps_3rd/app-d3d9-ffxi-bench3/FFXiWinBench.exe without
# requiring dxwrapper D3d8to9 when running in dxmt9 or wined3d mode.
#
# Env knobs:
#   DXMT9_D3D8_MODE          dxmt9 | wined3d | dxwrapper   (default dxmt9)
#   DXMT9_FFXI_BENCH_MODE    high | low                    (default high: 1024x768)
#   DXMT9_FFXI_BENCH_ARGS    optional raw CLI override
#   DXMT9_D3D8_PE_BUILD_DIR  override x86 PE build dir holding src/d3d8/d3d8.dll
#   DXMT9_D3D8_DRY_RUN       1 to print resolved plan and exit without staging/launching

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"
source "$script_dir/d3d8_common.sh"

d3d8_mode=${DXMT9_D3D8_MODE:-dxmt9}
exp_validate_d3d8_mode "ffxi-bench3-d3d8" "$d3d8_mode"

mode=${DXMT9_FFXI_BENCH_MODE:-high}
bench_args=()
if [[ -n "${DXMT9_FFXI_BENCH_ARGS:-}" ]]; then
  read -r -a bench_args <<< "$DXMT9_FFXI_BENCH_ARGS"
else
  case "$mode" in
    high) bench_args=(-filemode 1 -bench1 -kb -intel -fbuf 1 -bbuf 1 -mipmap 2) ;;
    low)  bench_args=(-filemode 1 -bench0 -kb -intel -fbuf 0 -bbuf 0) ;;
    *)
      echo "[ffxi-bench3-d3d8] DXMT9_FFXI_BENCH_MODE must be high or low" >&2
      exit 2
      ;;
  esac
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-ffxi-bench3"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

if [[ "${DXMT9_D3D8_DRY_RUN:-0}" == "1" ]]; then
  echo "[ffxi-bench3-d3d8] d3d8_mode=$d3d8_mode mode=$mode workdir=$app_root args=${bench_args[*]:-<none>}"
  exit 0
fi

exp_stage_d3d8_runtime "ffxi-bench3-d3d8" "$d3d8_mode" "mscoree,mshtml,winemenubuilder.exe=" "$app_root"
exp_stage_d3d8_dsound_if_missing

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

echo "[ffxi-bench3-d3d8] d3d8_mode=$d3d8_mode mode=$mode args=${bench_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" ${bench_args[@]+"${bench_args[@]}"}
