#!/usr/bin/env bash
set -euo pipefail

# 3DMark2001 SE (Futuremark / MadOnion MAX-FX) native Direct3D 8.1 harness.
# Reuses experiments/apps_3rd/app-d3d9-3dmark2001se/3DMark2001SE.exe without
# bundling dxwrapper D3d8to9 when running in dxmt9 or wined3d mode.
#
# Env knobs:
#   DXMT9_D3D8_MODE           dxmt9 | wined3d | dxwrapper   (default dxmt9)
#   DXMT9_3DMARK2001_MODE     benchmark | demo | gui        (default benchmark)
#   DXMT9_3DMARK2001_ARGS     optional raw CLI override
#   DXMT9_3DMARK2001_PRO_KEY  Pro registration key (defaults to UL Solutions public legacy key)
#   DXMT9_D3D8_PE_BUILD_DIR   override x86 PE build dir holding src/d3d8/d3d8.dll
#   DXMT9_D3D8_DRY_RUN        1 to print resolved plan and exit without staging/launching

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"
source "$script_dir/d3d8_common.sh"

d3d8_mode=${DXMT9_D3D8_MODE:-dxmt9}
exp_validate_d3d8_mode "3dmark2001se-d3d8" "$d3d8_mode"

mode=${DXMT9_3DMARK2001_MODE:-benchmark}
bench_args=()
if [[ -n "${DXMT9_3DMARK2001_ARGS:-}" ]]; then
  read -r -a bench_args <<< "$DXMT9_3DMARK2001_ARGS"
else
  case "$mode" in
    benchmark) bench_args=(/benchmark) ;;
    demo)      bench_args=(/demo) ;;
    gui)       bench_args=() ;;
    *) echo "[3dmark2001se-d3d8] DXMT9_3DMARK2001_MODE must be benchmark|demo|gui" >&2; exit 2 ;;
  esac
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-3dmark2001se"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

if [[ "${DXMT9_D3D8_DRY_RUN:-0}" == "1" ]]; then
  echo "[3dmark2001se-d3d8] d3d8_mode=$d3d8_mode mode=$mode workdir=$app_root args=${bench_args[*]:-<none>}"
  exit 0
fi

exp_stage_d3d8_runtime "3dmark2001se-d3d8" "$d3d8_mode" "quartz=d;mscoree,mshtml,winemenubuilder.exe=" "$app_root"
exp_stage_d3d8_dsound_if_missing

# Seed UL Solutions' official free legacy 3DMark2001 SE Pro key.
pro_key=${DXMT9_3DMARK2001_PRO_KEY:-7QMF2-TSLJR-ESRDD-L3FJF}
if [[ -n "$pro_key" && -n "${DXMT9_EXPERIMENT_PREFIX:-}" && -x "${DXMT9_EXPERIMENT_WINE_BIN:-}" ]]; then
  for reg_path in \
    'HKLM\Software\MadOnion.com\Registration2001' \
    'HKLM\Software\Wow6432Node\MadOnion.com\Registration2001' \
    'HKCU\Software\MadOnion.com\Registration2001'; do
    WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all \
      "$DXMT9_EXPERIMENT_WINE_BIN" reg add "$reg_path" /v 3DMarkRegKey /t REG_SZ /d "$pro_key" /f >/dev/null 2>&1 || true
    WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all \
      "$DXMT9_EXPERIMENT_WINE_BIN" reg add "$reg_path" /v 3DMarkRegName /t REG_SZ /d "dxmt9" /f >/dev/null 2>&1 || true
  done
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

echo "[3dmark2001se-d3d8] d3d8_mode=$d3d8_mode mode=$mode args=${bench_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" ${bench_args[@]+"${bench_args[@]}"}
