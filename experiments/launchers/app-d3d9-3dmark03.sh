#!/usr/bin/env bash
set -euo pipefail

# 3DMark03 v3.6.0 (Futuremark, Direct3D 9 — FFP, vs_1_1, ps_1_1..1_4, Stencil
# Shadow Volumes, ps_2_0 water + ClipPlane).
#
# Env knobs:
#   DXMT9_3DMARK03_LANE          gt1 | gt2 | gt3 | gt4 | graphics | cpu1 | cpu2 | cpu | score | feature | all (default gt1)
#   DXMT9_3DMARK03_ARGS          raw CLI override
#   DXMT9_3DMARK03_RESULT_FILE   optional .3dr output filename
#   DXMT9_3DMARK03_PRO_KEY       Pro registration key (defaults to UL Solutions public legacy key)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"
source "$script_dir/3dmark_lane_presets.sh"

dxmt_resolve_3dmark_lane \
  03 "${DXMT9_3DMARK03_LANE:-gt1}" "${DXMT9_3DMARK03_ARGS:-}"
dxmt_ensure_3dmark_nojit

exp_stage_dxmt9

export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"
export DXMT9_EXPERIMENT_WORKDIR="${DXMT9_3DMARK03_WORKDIR:-$(dirname -- "$DXMT9_EXPERIMENT_BINARY")}"

# Seed UL Solutions' official free legacy 3DMark03 Pro key into the prefix
# registry so CLI lane flags (-gt1..-gt4, -nosplash, -nosysteminfo) are enabled.
pro_key=${DXMT9_3DMARK03_PRO_KEY:-N4LWE-T6HUX-8U4JB-28YLV}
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
if [[ -n "$pro_key" && -n "${DXMT9_EXPERIMENT_PREFIX:-}" && -x "${DXMT9_EXPERIMENT_WINE_BIN:-}" ]]; then
  WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all \
    "$DXMT9_EXPERIMENT_WINE_BIN" reg add 'HKLM\Software\Futuremark\3DMark03' /v KeyCode /t REG_SZ /d "$pro_key" /f >/dev/null 2>&1 || true
  WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all \
    "$DXMT9_EXPERIMENT_WINE_BIN" reg add 'HKLM\Software\Wow6432Node\Futuremark\3DMark03' /v KeyCode /t REG_SZ /d "$pro_key" /f >/dev/null 2>&1 || true
  WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all \
    "$DXMT9_EXPERIMENT_WINE_BIN" reg add 'HKCU\Software\Futuremark\3DMark03' /v KeyCode /t REG_SZ /d "$pro_key" /f >/dev/null 2>&1 || true
fi

read -r -a dxmt_3dmark03_args <<< "$DXMT9_3DMARK_RESOLVED_ARGS"
result_file=${DXMT9_3DMARK03_RESULT_FILE:-}
if [[ -z "$result_file" && -z "${DXMT9_3DMARK03_ARGS:-}" ]]; then
  if [[ -n "${DXMT9_EXPERIMENT_OUTPUT_DIR:-}" ]]; then
    mkdir -p "$DXMT9_EXPERIMENT_OUTPUT_DIR"
    result_file="Z:${DXMT9_EXPERIMENT_OUTPUT_DIR//\//\\}\\3dmark03_${DXMT9_3DMARK_RESOLVED_LANE}.3dr"
  else
    result_file="dxmt9_3dmark03_${DXMT9_3DMARK_RESOLVED_LANE}.3dr"
  fi
fi
if [[ -n "$result_file" ]]; then
  dxmt_3dmark03_args+=("$result_file")
fi

# Dismiss the one-time FMOD sound-driver warning dialog ("FMOD error in
# FSOUND_GetDriverCaps", IDOK=1) when Wine has no DirectSound driver.
winctl=$(exp_winctl_binary)
helper=""
if [[ -f "$winctl" ]]; then
  (
    export WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all
    for _ in $(seq 1 60); do
      if dump=$("$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" dump --window "3DMark03" 2>/dev/null); then
        if printf '%s\n' "$dump" | grep -q 'FMOD error'; then
          "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" command --window "3DMark03" --id 1 >/dev/null 2>&1 || true
          echo "[3dmark03] fmod-dialog=dismissed"
          break
        fi
      fi
      sleep 0.5
    done
  ) &
  helper=$!
  trap 'kill "$helper" 2>/dev/null || true' EXIT
fi

dxmt_print_3dmark_lane_identity 03
echo "[3dmark03] args=${dxmt_3dmark03_args[*]}"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${dxmt_3dmark03_args[@]}"
