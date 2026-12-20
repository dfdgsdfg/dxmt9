#!/usr/bin/env bash
set -euo pipefail

# The Elder Scrolls IV: Oblivion GOTY Deluxe (Bethesda / Gamebryo Engine, 2006).
# Direct3D 9 (SM2/SM3 + HDR + water reflections + open-world MANAGED streaming).
#
# Env knobs:
#   DXMT9_OBLIVION_RES_X   width in px     (default: 1280)
#   DXMT9_OBLIVION_RES_Y   height in px    (default: 720)
#   DXMT9_OBLIVION_HDR     0 | 1           (default: 1)
#   DXMT9_OBLIVION_SM3     0 | 1           (default: 1)
#   DXCA_ROOT              dxca checkout   (default: /Users/dididi/workspaces/sg/dxca)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

res_x=${DXMT9_OBLIVION_RES_X:-1280}
res_y=${DXMT9_OBLIVION_RES_Y:-720}
hdr_enable=${DXMT9_OBLIVION_HDR:-1}
sm3_enable=${DXMT9_OBLIVION_SM3:-1}

if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[oblivion] DXMT9_OBLIVION_RES_X and DXMT9_OBLIVION_RES_Y must be positive integers" >&2
  exit 2
fi

exp_stage_dxmt9

wine_root=${DXMT9_EXPERIMENT_WINE_ROOT:-}
prefix_dir=${DXMT9_EXPERIMENT_PREFIX:-${WINEPREFIX:-}}

# Stage dxca DirectSound + unixlib bridge when enabled, otherwise use Wine's dsound.dll.
use_dxca=${DXMT9_OBLIVION_USE_DXCA:-1}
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
    echo "[oblivion] staged dxca audio (dsound + winedxca) from $dxca_root"
  fi
fi

# Stage native Microsoft d3dx9_27.dll if present in sibling redist cache.
d3dx_src="$exp_repo_root/experiments/apps_3rd/app-d3d9-stkcop-bench/redist/d3dx9_27.dll"
if [[ -n "$prefix_dir" && -f "$d3dx_src" ]]; then
  mkdir -p "$prefix_dir/drive_c/windows/syswow64"
  cp -f "$d3dx_src" "$prefix_dir/drive_c/windows/syswow64/d3dx9_27.dll"
fi

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-oblivion"
export DXMT9_EXPERIMENT_WORKDIR="$app_root"

# Seed Oblivion.ini, Plugins.txt, DLCList.txt, and Installed Path registry keys.
if [[ -n "$prefix_dir" ]]; then
  wine_user=${USER:-dididi}
  docs_dir="$prefix_dir/drive_c/users/$wine_user/Documents/My Games/Oblivion"
  local_dir="$prefix_dir/drive_c/users/$wine_user/AppData/Local/Oblivion"
  mkdir -p "$docs_dir" "$local_dir"

  support_root="$app_root/gog-support/1458058109"
  if [[ -f "$support_root/2/Plugins.txt" && ! -f "$local_dir/Plugins.txt" ]]; then
    cp -f "$support_root/2/Plugins.txt" "$local_dir/Plugins.txt"
  fi
  if [[ -f "$support_root/2/DLCList.txt" && ! -f "$local_dir/DLCList.txt" ]]; then
    cp -f "$support_root/2/DLCList.txt" "$local_dir/DLCList.txt"
  fi

  ini_dst="$docs_dir/Oblivion.ini"
  if [[ ! -f "$ini_dst" ]]; then
    if [[ -f "$support_root/1/Oblivion.ini" ]]; then
      cp -f "$support_root/1/Oblivion.ini" "$ini_dst"
    elif [[ -f "$app_root/Oblivion_default.ini" ]]; then
      cp -f "$app_root/Oblivion_default.ini" "$ini_dst"
    fi
  fi
  if [[ -f "$ini_dst" ]]; then
    "$exp_repo_root/scripts/run_python.sh" - "$ini_dst" "$res_x" "$res_y" "$hdr_enable" "$sm3_enable" <<'PY'
import re, sys
from pathlib import Path

ini_path = Path(sys.argv[1])
res_x, res_y, hdr, sm3 = sys.argv[2:6]
text = ini_path.read_text(encoding="latin-1")
replacements = {
    "bFull Screen": "0",
    "iSize W": res_x,
    "iSize H": res_y,
    "iPresentInterval": "0",
    "iMultiSample": "0",
    "bDoHighDynamicRange": hdr,
    "bAllow30Shaders": sm3,
    "bUseWaterReflections": "1",
    "bAllowConsole": "1",
    "SIntroSequence": "",
}
for key, val in replacements.items():
    pat = re.compile(rf"^{re.escape(key)}=.*$", re.MULTILINE)
    if pat.search(text):
        text = pat.sub(f"{key}={val}", text)
ini_path.write_text(text, encoding="latin-1")
PY
  fi

  # Seed Installed Path in registry once if missing.
  reg_stamp="$prefix_dir/.oblivion_reg_seeded"
  if [[ ! -f "$reg_stamp" && -n "${DXMT9_EXPERIMENT_WINE_BIN:-}" ]]; then
    WINEPREFIX="$prefix_dir" WINEDEBUG=-all "$DXMT9_EXPERIMENT_WINE_BIN" reg add \
      'HKLM\Software\Bethesda Softworks\Oblivion' /v 'Installed Path' /t REG_SZ /d 'D:\' /f >/dev/null 2>&1 || true
    WINEPREFIX="$prefix_dir" WINEDEBUG=-all "$DXMT9_EXPERIMENT_WINE_BIN" reg add \
      'HKLM\Software\Wow6432Node\Bethesda Softworks\Oblivion' /v 'Installed Path' /t REG_SZ /d 'D:\' /f >/dev/null 2>&1 || true
    touch "$reg_stamp"
  fi
fi

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"
# Gamebryo 2006 (MSVC 2003) relies heavily on legacy x87 FPU math.
export FEX_X87REDUCEDPRECISION="${FEX_X87REDUCEDPRECISION:-1}"

echo "[oblivion] resolution=${res_x}x${res_y} hdr=$hdr_enable sm3=$sm3_enable workdir=$app_root"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY"
