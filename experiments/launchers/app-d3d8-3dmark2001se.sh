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

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

d3d8_mode=${DXMT9_D3D8_MODE:-dxmt9}
case "$d3d8_mode" in
  dxmt9|wined3d|dxwrapper) ;;
  *) echo "[3dmark2001se-d3d8] DXMT9_D3D8_MODE must be dxmt9|wined3d|dxwrapper" >&2; exit 2 ;;
esac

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

if [[ "$d3d8_mode" == dxmt9 ]]; then
  for stale in d3d8.dll dxwrapper.ini dxwrapper.dll; do
    if [[ -f "$app_root/$stale" ]]; then
      echo "[3dmark2001se-d3d8] error: $app_root/$stale would shadow dxmt9 d3d8.dll; remove it or set DXMT9_D3D8_MODE=dxwrapper" >&2
      exit 2
    fi
  done
  pe_dir=${DXMT9_D3D8_PE_BUILD_DIR:-"$exp_repo_root/build-win32-x86-builtin"}
  d3d8_dll="$pe_dir/src/d3d8/d3d8.dll"
  if [[ ! -f "$d3d8_dll" ]]; then
    echo "[3dmark2001se-d3d8] error: missing $d3d8_dll (src/d3d8/ is not built yet; build build-win32-x86-builtin or use DXMT9_D3D8_MODE=wined3d)" >&2
    exit 2
  fi
  exp_stage_dxmt9
  if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
    mkdir -p "$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64"
    staged_d3d8="$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64/d3d8.dll"
    cp -f "$d3d8_dll" "$staged_d3d8"
    # Clear the 32-byte Wine builtin marker at DOS stub offset 0x40..0x60 so
    # d3d8=n loads dxmt9's PE shim cleanly without touching build outputs.
    bash "$exp_repo_root/scripts/run_python.sh" -c '
import pathlib, sys
p = pathlib.Path(sys.argv[1])
data = bytearray(p.read_bytes())
if len(data) >= 0x60 and data[0x40:0x50] == b"Wine builtin DLL":
    data[0x40:0x60] = b"\x00" * 32
    p.write_bytes(data)
' "$staged_d3d8"
  fi
  export DXMT9_EXPERIMENT_WINE_DLLOVERRIDES="d3d8=n;d3d9,winemetal_dxmt9=n,b;quartz=d;mscoree,mshtml,winemenubuilder.exe="
elif [[ "$d3d8_mode" == wined3d ]]; then
  export DXMT9_EXPERIMENT_WINE_DLLOVERRIDES="d3d8=b;d3d9=b;quartz=d;mscoree,mshtml,winemenubuilder.exe="
else
  exp_stage_dxmt9
  export DXMT9_EXPERIMENT_WINE_DLLOVERRIDES="d3d9,winemetal_dxmt9=n,b;d3d8=n,b;quartz=d;mscoree,mshtml,winemenubuilder.exe="
fi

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

echo "[3dmark2001se-d3d8] d3d8_mode=$d3d8_mode mode=$mode args=${bench_args[*]:-<none>}"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${bench_args[@]}"
