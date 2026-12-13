#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

exp_stage_dxmt9

# Default to VSync OFF so SFIV benchmark runs reflect uncapped throughput;
# callers can still opt back in with DXMT9_DISABLE_VSYNC=0.
export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

# Keep the game's own config.ini VSync setting OFF when the prefix config exists
# and DXMT9_DISABLE_VSYNC is enabled.
if [[ "$DXMT9_DISABLE_VSYNC" != "0" && -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
  sfiv_cfg="$DXMT9_EXPERIMENT_PREFIX/drive_c/users/crossover/AppData/Local/CAPCOM/STREETFIGHTERIVBENCHMARK/config.ini"
  if [[ -f "$sfiv_cfg" ]]; then
    sed -i '' 's/^VSync=.*/VSync=OFF/' "$sfiv_cfg" 2>/dev/null || true
  fi
fi

# Set the working directory to the physical install location so relative
# resource lookups inside the game see the correct files.  The harness
# bootstraps a dosdevices/d: symlink that points here, so D:\... paths
# inside Wine resolve to this directory.
export DXMT9_EXPERIMENT_WORKDIR
DXMT9_EXPERIMENT_WORKDIR="$exp_repo_root/experiments/apps_3rd/app-d3d9-sfiv-benchmark"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" -benchmark
