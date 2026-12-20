#!/usr/bin/env bash
set -euo pipefail

# FINAL FANTASY XI Official Benchmark 3 (D3D8 wrapped to D3D9 via dxwrapper D3d8to9).
# Launches FFXiWinBench.exe directly with the same arguments FFXiBench3.exe passes
# so the benchmark runs automatically without GUI launcher clicks.
#
# Env knobs:
#   DXMT9_FFXI_BENCH_MODE   high | low   (default high: 1024x768)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

mode=${DXMT9_FFXI_BENCH_MODE:-high}

case "$mode" in
  high)
    bench_args=(-filemode 1 -bench1 -kb -intel -fbuf 1 -bbuf 1 -mipmap 2)
    ;;
  low)
    bench_args=(-filemode 1 -bench0 -kb -intel -fbuf 0 -bbuf 0)
    ;;
  *)
    echo "[ffxi-bench3] DXMT9_FFXI_BENCH_MODE must be high or low" >&2
    exit 2
    ;;
esac

echo "[ffxi-bench3] mode=$mode args=${bench_args[*]}"

exp_stage_dxmt9

# Hadron 0.4.1 omits 32-bit dsound.dll from i386-windows; stage it into syswow64
# from the sibling Wine distribution if missing so FFXiWinBench.exe's static
# DSOUND.dll import resolves on fresh prefixes.
if [[ -n "${WINEPREFIX:-}" && ! -f "$WINEPREFIX/drive_c/windows/syswow64/dsound.dll" ]]; then
  dsound_src="$exp_repo_root/experiments/wine/hadron-0.4.1-mtld3d-v0.19.1/dist/lib/wine/i386-windows/dsound.dll"
  if [[ -f "$dsound_src" ]]; then
    mkdir -p "$WINEPREFIX/drive_c/windows/syswow64"
    cp -f "$dsound_src" "$WINEPREFIX/drive_c/windows/syswow64/dsound.dll"
  fi
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-ffxi-bench3"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${bench_args[@]}"
