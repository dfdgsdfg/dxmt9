#!/usr/bin/env bash
set -euo pipefail

# Supreme Commander: Forged Alliance (Gas Powered Games / Moho Engine, 2007, GOG 1444785261).
# Direct3D 9 (high draw-call RTS, dynamic VB/IB DISCARD/NOOVERWRITE, water reflections,
# d3dx9_35.dll + d3dx9_31.dll, DirectSound + X3DAudio1_1/1_2).
#
# Env knobs:
#   DXMT9_SUPCOM_FA_USE_DXCA   1 (default) to stage dxca DirectSound/winedxca audio
#   DXMT9_SUPCOM_FA_NOMOVIE    1 (default) to pass /nomovie
#   DXMT9_SUPCOM_FA_NOSOUND    1 to pass /nosound
#   DXMT9_SUPCOM_FA_SHOWLOG    1 to pass /showlog
#   DXMT9_SUPCOM_FA_EXTRA      extra command-line args (optional)
#   DXCA_ROOT                  path to dxca checkout (default: /Users/dididi/workspaces/sg/dxca)
#
# Note: GOG ships Forged Alliance as bin/SupremeCommander.exe with workingDir=bin.
# Video mode/windowed settings live in Game.prefs under LocalAppData\Gas Powered Games\...

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

exp_stage_dxmt9

wine_root=${DXMT9_EXPERIMENT_WINE_ROOT:-}
prefix_dir=${DXMT9_EXPERIMENT_PREFIX:-${WINEPREFIX:-}}

use_dxca=${DXMT9_SUPCOM_FA_USE_DXCA:-1}
dxca_root=${DXCA_ROOT:-/Users/dididi/workspaces/sg/dxca}
if [[ "$use_dxca" == "1" && -d "$dxca_root" && -n "$wine_root" ]]; then
  if [[ "$(exp_wine_unix_dir)" == */aarch64-unix ]]; then
    dxca_unix_src="$dxca_root/build-arm64-builtin/src/winedxca/unix/winedxca.so"
    dxca_unix_dst="$wine_root/lib/wine/aarch64-unix/winedxca.so"
  else
    dxca_unix_src="$dxca_root/build-x86_64-builtin/src/winedxca/unix/winedxca.so"
    dxca_unix_dst="$wine_root/lib/wine/x86_64-unix/winedxca.so"
  fi
  if [[ -f "$dxca_unix_src" ]]; then
    mkdir -p "$(dirname "$dxca_unix_dst")"
    cp -f "$dxca_unix_src" "$dxca_unix_dst"
    if [[ "$(exp_wine_unix_dir)" == */aarch64-unix ]]; then
      codesign --force --sign - "$dxca_unix_dst" >/dev/null 2>&1 || true
    fi
  fi
  dxca_pe_x86="$dxca_root/build-win32-x86-builtin/src"
  if [[ -d "$dxca_pe_x86" ]]; then
    for pair in \
      "winedxca/pe/winedxca.dll:winedxca.dll" \
      "dsound/dsound.dll:dsound.dll" \
      "dsound/dsdmo.dll:dsdmo.dll" \
      "avrt/avrt.dll:avrt.dll"; do
      src_rel=${pair%%:*}
      dst_name=${pair##*:}
      if [[ -f "$dxca_pe_x86/$src_rel" ]]; then
        if [[ -d "$wine_root/lib/wine/i386-windows" ]]; then
          cp -f "$dxca_pe_x86/$src_rel" "$wine_root/lib/wine/i386-windows/$dst_name"
        fi
        if [[ -n "$prefix_dir" ]]; then
          mkdir -p "$prefix_dir/drive_c/windows/syswow64"
          cp -f "$dxca_pe_x86/$src_rel" "$prefix_dir/drive_c/windows/syswow64/$dst_name"
        fi
      fi
    done
    echo "[supcom-fa] staged dxca audio (dsound + winedxca) from $dxca_root"
  fi
fi

# Stage native Microsoft d3dx9_31.dll / d3dx9_35.dll from sibling redist cache when present.
if [[ -n "$prefix_dir" ]]; then
  mkdir -p "$prefix_dir/drive_c/windows/syswow64"
  for dll in d3dx9_31.dll d3dx9_35.dll; do
    d3dx_src="$exp_repo_root/experiments/apps_3rd/app-d3d9-stkcop-bench/redist/$dll"
    if [[ -f "$d3dx_src" ]]; then
      cp -f "$d3dx_src" "$prefix_dir/drive_c/windows/syswow64/$dll"
    fi
  done
  wine_user=${USER:-dididi}
  mkdir -p "$prefix_dir/drive_c/users/$wine_user/AppData/Local/Gas Powered Games/Supreme Commander Forged Alliance"
  mkdir -p "$prefix_dir/drive_c/users/$wine_user/Documents/My Games/Gas Powered Games/Supreme Commander Forged Alliance/mods"
  mkdir -p "$prefix_dir/drive_c/users/$wine_user/Documents/My Games/Gas Powered Games/Supreme Commander Forged Alliance/maps"
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-supcom-fa"
export DXMT9_EXPERIMENT_WORKDIR="$app_root/bin"

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"
export FEX_X87REDUCEDPRECISION="${FEX_X87REDUCEDPRECISION:-1}"

args=()
if [[ "${DXMT9_SUPCOM_FA_NOMOVIE:-1}" == "1" ]]; then
  args+=(/nomovie)
fi
if [[ "${DXMT9_SUPCOM_FA_NOSOUND:-0}" == "1" ]]; then
  args+=(/nosound)
fi
if [[ "${DXMT9_SUPCOM_FA_SHOWLOG:-0}" == "1" ]]; then
  args+=(/showlog)
fi
if [[ -n "${DXMT9_SUPCOM_FA_EXTRA:-}" ]]; then
  # shellcheck disable=SC2206
  extra_arr=($DXMT9_SUPCOM_FA_EXTRA)
  args+=("${extra_arr[@]}")
fi

echo "[supcom-fa] workdir=$DXMT9_EXPERIMENT_WORKDIR dxca=$use_dxca args=${args[*]:-none}"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${args[@]}"
