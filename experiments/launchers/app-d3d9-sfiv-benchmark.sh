#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

launch=${DXMT9_SFIV_LAUNCH:-auto}
case "$launch" in
  direct|menu) ;;
  auto)
    winctl=$(exp_winctl_binary)
    if [[ ! -f "$winctl" || "$winctl" -ot "${winctl%/*}/tool_winctl.cpp" ]]; then
      echo "[sfiv] build the menu helper with scripts/build_apps/build_tool-winctl.sh" >&2
      exit 2
    fi
    ;;
  *) echo "[sfiv] DXMT9_SFIV_LAUNCH must be direct, menu or auto" >&2; exit 2 ;;
esac
echo "[sfiv] launch=$launch"
sfiv_args=(-nojit)
if [[ "$launch" == direct ]]; then
  sfiv_args+=(-benchmark)
fi
echo "[sfiv] args=${sfiv_args[*]}"

exp_stage_dxmt9

# Default to VSync OFF so SFIV benchmark runs reflect uncapped throughput;
# callers can still opt back in with DXMT9_DISABLE_VSYNC=0.
export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

# The Wine account can differ from the host account and from older CX prefixes.
"$exp_repo_root/scripts/run_python.sh" "$exp_repo_root/scripts/run_apps/sfiv_config.py"

# Set the working directory to the physical install location so relative
# resource lookups inside the game see the correct files.  The harness
# bootstraps a dosdevices/d: symlink that points here, so D:\... paths
# inside Wine resolve to this directory.
export DXMT9_EXPERIMENT_WORKDIR
DXMT9_EXPERIMENT_WORKDIR="$exp_repo_root/experiments/apps_3rd/app-d3d9-sfiv-benchmark"

if [[ "$launch" == direct ]]; then
  exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${sfiv_args[@]}"
  exit
fi

if [[ "$launch" == auto ]]; then
  # Let the normal boot initialize the result UI. Only send one Enter to
  # the game in this prefix, after the title animation has settled.
  (
    export WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all
    title="STREET FIGHTER IV Benchmark"
    "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" wait --window "$title" --timeout-ms 30000
    sleep 14
    "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" enter --window "$title" --exe StreetFighterIV_Benchmark.exe
    echo "[sfiv] menu-enter=sent"
  ) &
  helper=$!
  trap 'kill "$helper" 2>/dev/null || true' EXIT
fi
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${sfiv_args[@]}"
