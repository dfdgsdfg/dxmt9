#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

exp_stage_dxmt9

# Default to VSync OFF so SFIV benchmark runs reflect uncapped throughput;
# callers can still opt back in with DXMT9_DISABLE_VSYNC=0.
export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

# The Wine account can differ from the host account and from older CX prefixes.
"$exp_repo_root/scripts/run_python.sh" "$script_dir/sfiv_config.py"

# Set the working directory to the physical install location so relative
# resource lookups inside the game see the correct files.  The harness
# bootstraps a dosdevices/d: symlink that points here, so D:\... paths
# inside Wine resolve to this directory.
export DXMT9_EXPERIMENT_WORKDIR
DXMT9_EXPERIMENT_WORKDIR="$exp_repo_root/experiments/apps_3rd/app-d3d9-sfiv-benchmark"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" -benchmark
