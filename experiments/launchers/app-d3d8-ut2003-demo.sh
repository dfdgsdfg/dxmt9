#!/usr/bin/env bash
set -euo pipefail

# Unreal Tournament 2003 Demo v2206 native Direct3D 8.1 harness.
# Runs the official Benchmark/ flyby and botmatch lanes with CWD=Benchmark/.
#
# Env knobs:
#   DXMT9_D3D8_MODE          dxmt9 | wined3d | dxwrapper   (default dxmt9)
#   DXMT9_UT2003_LANE        flyby-antalus | flyby-asbestos | flyby-citadel |
#                            botmatch-antalus | botmatch-anubis | botmatch-asbestos | botmatch-citadel
#                            (default flyby-antalus)
#   DXMT9_UT2003_SECONDS     positive integer overriding lane default seconds
#   DXMT9_UT2003_DETAIL      default | max | min           (default default)
#   DXMT9_UT2003_ARGS        optional raw CLI override
#   DXMT9_D3D8_PE_BUILD_DIR  override x86 PE build dir holding src/d3d8/d3d8.dll
#   DXMT9_D3D8_DRY_RUN       1 to print resolved plan and exit without staging/launching

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"
source "$script_dir/d3d8_common.sh"

d3d8_mode=${DXMT9_D3D8_MODE:-dxmt9}
exp_validate_d3d8_mode "ut2003-demo-d3d8" "$d3d8_mode"

lane=${DXMT9_UT2003_LANE:-flyby-antalus}
detail=${DXMT9_UT2003_DETAIL:-default}

bench_args=()
if [[ -n "${DXMT9_UT2003_ARGS:-}" ]]; then
  read -r -a bench_args <<< "$DXMT9_UT2003_ARGS"
else
  kind=flyby
  default_seconds=77
  case "$lane" in
    flyby-antalus)     map='dm-antalus?game=engine.gameinfo'; default_seconds=77 ;;
    flyby-asbestos)    map='dm-asbestos?game=engine.gameinfo'; default_seconds=71 ;;
    flyby-citadel)     map='ctf-citadel?game=engine.gameinfo'; default_seconds=77 ;;
    botmatch-antalus)  kind=botmatch; map='dm-antalus?spectatoronly=true?numbots=12?quickstart=true?attractcam=true' ;;
    botmatch-anubis)   kind=botmatch; map='br-anubis?spectatoronly=true?numbots=12?quickstart=true?attractcam=true' ;;
    botmatch-asbestos) kind=botmatch; map='dm-asbestos?spectatoronly=true?numbots=12?quickstart=true?attractcam=true' ;;
    botmatch-citadel)  kind=botmatch; map='ctf-citadel?spectatoronly=true?numbots=12?quickstart=true?attractcam=true' ;;
    *)
      echo "[ut2003-demo-d3d8] invalid DXMT9_UT2003_LANE: $lane" >&2
      exit 2
      ;;
  esac

  seconds=${DXMT9_UT2003_SECONDS:-$default_seconds}
  if [[ ! "$seconds" =~ ^[1-9][0-9]*$ ]]; then
    echo "[ut2003-demo-d3d8] DXMT9_UT2003_SECONDS must be a positive integer" >&2
    exit 2
  fi

  if [[ "$kind" == flyby ]]; then
    bench_args=("$map" 'exec=..\Benchmark\Stuff\flybyexec.txt' -benchmark "-seconds=$seconds" -nosound)
  else
    bench_args=("$map" -benchmark "-seconds=$seconds" '-exec=..\Benchmark\Stuff\botmatchexec.txt')
  fi

  case "$detail" in
    default) ;;
    max) bench_args+=('INI=..\Benchmark\Stuff\MaxDetail.ini' 'USERINI=..\Benchmark\Stuff\MaxDetailUser.ini') ;;
    min) bench_args+=('INI=..\Benchmark\Stuff\MinDetail.ini' 'USERINI=..\Benchmark\Stuff\MinDetailUser.ini') ;;
    *)
      echo "[ut2003-demo-d3d8] DXMT9_UT2003_DETAIL must be default|max|min" >&2
      exit 2
      ;;
  esac
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d8-ut2003-demo"
export DXMT9_EXPERIMENT_WORKDIR="$app_root/Benchmark"

if [[ "${DXMT9_D3D8_DRY_RUN:-0}" == "1" ]]; then
  echo "[ut2003-demo-d3d8] d3d8_mode=$d3d8_mode lane=$lane detail=$detail workdir=$DXMT9_EXPERIMENT_WORKDIR args=${bench_args[*]:-<none>}"
  exit 0
fi

exp_stage_d3d8_runtime "ut2003-demo-d3d8" "$d3d8_mode" "mscoree,mshtml,winemenubuilder.exe=" "$app_root" "$app_root/System"
exp_stage_d3d8_dsound_if_missing

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

collected=0
collect_results() {
  local rc=$?
  if [[ "$collected" == "1" ]]; then
    return "$rc"
  fi
  collected=1
  if [[ -f "$app_root/Benchmark/Results/benchmark.log" ]]; then
    exp_copy_d3d8_result_artifact "ut2003-demo-d3d8" "$app_root/Benchmark/Results/benchmark.log" "benchmark.log" || true
    while IFS= read -r line; do
      [[ -n "$line" ]] && echo "[ut2003-demo-d3d8] score: $line"
    done < <(tail -n 5 "$app_root/Benchmark/Results/benchmark.log" | tr -d '\r')
  fi
  local csv
  shopt -s nullglob
  for csv in "$app_root/Benchmark/CSVs/"*.csv; do
    exp_copy_d3d8_result_artifact "ut2003-demo-d3d8" "$csv" "$(basename -- "$csv")" || true
  done
  shopt -u nullglob
  if [[ -f "$app_root/System/UT2003.log" ]]; then
    exp_copy_d3d8_result_artifact "ut2003-demo-d3d8" "$app_root/System/UT2003.log" "UT2003.log" || true
  fi
  return "$rc"
}
trap collect_results EXIT

echo "[ut2003-demo-d3d8] d3d8_mode=$d3d8_mode lane=$lane detail=$detail args=${bench_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" ${bench_args[@]+"${bench_args[@]}"}
