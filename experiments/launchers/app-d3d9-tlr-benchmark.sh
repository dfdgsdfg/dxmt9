#!/usr/bin/env bash
set -euo pipefail

# The Last Remnant Benchmark (Unreal Engine 3, D3D9).
# Accepts the initial Win32 RichEdit EULA dialog (button ID 1012 / Agree) via
# tool-winctl, then activates the UE3 viewport and clicks "Start" on the title
# menu. The benchmark plays one full battle pass (~220s) and stops on the
# official average FPS result screen.
#
# Env knobs:
#   DXMT9_TLR_LAUNCH   auto | menu   (default auto)
#   DXMT9_TLR_RES_X    width in px   (default 1280)
#   DXMT9_TLR_RES_Y    height in px  (default 720)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

launch=${DXMT9_TLR_LAUNCH:-auto}
res_x=${DXMT9_TLR_RES_X:-1280}
res_y=${DXMT9_TLR_RES_Y:-720}
case "$launch" in
  auto|menu) ;;
  *) echo "[tlr] DXMT9_TLR_LAUNCH must be auto or menu" >&2; exit 2 ;;
esac
if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[tlr] DXMT9_TLR_RES_X and DXMT9_TLR_RES_Y must be positive integers" >&2
  exit 2
fi

winctl=$(exp_winctl_binary)
if [[ ! -f "$winctl" || "$winctl" -ot "${winctl%/*}/tool_winctl.cpp" ]]; then
  echo "[tlr] build the GUI helper with scripts/build_apps/build_tool-winctl.sh" >&2
  exit 2
fi

tlr_args=(-nojit -WINDOWED "ResX=${res_x}" "ResY=${res_y}")
echo "[tlr] launch=$launch resolution=${res_x}x${res_y}"
echo "[tlr] args=${tlr_args[*]}"

exp_stage_dxmt9

# Default to VSync OFF so benchmark runs reflect uncapped throughput;
# callers can still opt back in with DXMT9_DISABLE_VSYNC=0.
export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-tlr-benchmark"
export DXMT9_EXPERIMENT_WORKDIR="$app_root/Binaries"

(
  export WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all
  # 1) Wait for and accept the Win32 EULA dialog ("The Last Remnant", ID 1012 = Agree).
  if "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" wait --window "The Last Remnant" --timeout-ms 30000 >/dev/null; then
    "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" command --window "The Last Remnant" --id 1012 >/dev/null || true
    echo "[tlr] eula=accepted"
  fi
  if [[ "$launch" == auto ]]; then
    # 2) Wait until the UE3 main window (LaunchUnrealUWindowsClient) appears.
    for _ in $(seq 1 60); do
      if "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" dump --window "The Last Remnant" 2>/dev/null \
          | grep -q 'class="LaunchUnrealUWindowsClient"'; then
        break
      fi
      sleep 0.5
    done
    # 3) Wait for the SQEX/UE3 startup movie (~12-15s) to finish and the title menu to settle.
    sleep 20
    # 4) Activate UE3 viewport, move cursor onto "Start", and click.
    start_x=$((res_x * 150 / 1280))
    start_y=$((res_y * 350 / 720))
    if "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" clickxy --window "The Last Remnant" \
        --x "$start_x" --y "$start_y" --activate --move --hold-ms 120; then
      echo "[tlr] menu-start=sent xy=${start_x},${start_y}"
    else
      echo "[tlr] menu-start=failed"
    fi
  fi
) &
helper=$!
trap 'kill "$helper" 2>/dev/null || true' EXIT

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${tlr_args[@]}"
