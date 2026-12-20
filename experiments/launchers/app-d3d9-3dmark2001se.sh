#!/usr/bin/env bash
set -euo pipefail

# 3DMark2001 SE (Futuremark / MadOnion MAX-FX, Direct3D 8.1 wrapped to Direct3D 9
# via dxwrapper D3d8to9 — FFP Matrix Palette Skinning, VS 1.1, PS 1.1..1.3
# texbem/texm3x3*/texreg2ar, Point Sprites, Dot3/EMBM).
#
# Env knobs:
#   DXMT9_3DMARK2001_MODE     benchmark | demo | gui   (default benchmark)
#   DXMT9_3DMARK2001_ARGS     optional raw CLI override
#   DXMT9_3DMARK2001_PRO_KEY  Pro registration key (defaults to UL Solutions public legacy key)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

mode=${DXMT9_3DMARK2001_MODE:-benchmark}
bench_args=()
if [[ -n "${DXMT9_3DMARK2001_ARGS:-}" ]]; then
  read -r -a bench_args <<< "$DXMT9_3DMARK2001_ARGS"
else
  case "$mode" in
    benchmark) bench_args=(/benchmark) ;;
    demo)      bench_args=(/demo) ;;
    gui)       bench_args=() ;;
    *) echo "[3dmark2001se] DXMT9_3DMARK2001_MODE must be benchmark|demo|gui" >&2; exit 2 ;;
  esac
fi

exp_stage_dxmt9

if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
  syswow64_dsound="$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64/dsound.dll"
  if [[ ! -f "$syswow64_dsound" ]]; then
    for cand in \
      "$exp_repo_root/experiments/wine/hadron-0.4.1/dist/lib/wine/i386-windows/dsound.dll" \
      "$exp_repo_root/experiments/wine/hadron-0.4.1-mtld3d-v0.19.1/dist/lib/wine/i386-windows/dsound.dll"; do
      if [[ -f "$cand" ]]; then
        mkdir -p "$(dirname -- "$syswow64_dsound")"
        cp "$cand" "$syswow64_dsound"
        break
      fi
    done
  fi
fi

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

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-3dmark2001se"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

echo "[3dmark2001se] mode=$mode args=${bench_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${bench_args[@]}"
