#!/usr/bin/env bash
# Regenerate or drift-check Lean-first C++23 constexpr reflection headers
# (R-VERIF-22) by delegating to `formal/generator/generate.py --lean`.
#
# Usage:
#   formal/generator/gen_lean_semantics_tables.sh           # regenerate in place
#   formal/generator/gen_lean_semantics_tables.sh --check   # fail if any header drifted

set -euo pipefail

flag="--write"
if [[ "${1:-}" == "--check" ]]; then
  flag="--check"
elif [[ -n "${1:-}" ]]; then
  echo "usage: $0 [--check]" >&2
  exit 2
fi

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
exec bash "$repo_root/scripts/run_python.sh" \
  "$repo_root/formal/generator/generate.py" --lean "$flag"
