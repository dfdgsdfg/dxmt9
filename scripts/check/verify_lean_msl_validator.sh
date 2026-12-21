#!/usr/bin/env bash
# Thin compatibility wrapper delegating to formal/prove.py (R-VERIF-41.2, F-SHADER-4).
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
exec bash "$repo_root/scripts/run_python.sh" "$repo_root/formal/prove.py" --lean msl_validator "$@"
