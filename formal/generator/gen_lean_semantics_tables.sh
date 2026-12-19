#!/usr/bin/env bash
# Regenerate or drift-check Lean-first C++23 constexpr reflection headers
# (R-VERIF-22) directly from `dxmt9-semantics-codegen`.
#
# Usage:
#   scripts/codegen/gen_lean_semantics_tables.sh           # regenerate in place
#   scripts/codegen/gen_lean_semantics_tables.sh --check   # fail if any header drifted

set -euo pipefail

mode="write"
if [[ "${1:-}" == "--check" ]]; then
  mode="check"
elif [[ -n "${1:-}" ]]; then
  echo "usage: $0 [--check]" >&2
  exit 2
fi

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
lean_dir="$repo_root/formal/lean"

if ! command -v lake >/dev/null 2>&1; then
  if [[ -x "${HOME:-}/.elan/bin/lake" ]]; then
    export PATH="${HOME}/.elan/bin:${PATH}"
  else
    echo "gen_lean_semantics_tables: lake/lean4 toolchain not installed" >&2
    exit 77
  fi
fi

pushd "$lean_dir" >/dev/null
lake build dxmt9-semantics-codegen >/dev/null
popd >/dev/null

codegen_bin="$lean_dir/.lake/build/bin/dxmt9-semantics-codegen"

targets=(
  "lock_flags:src/d3d9/wire/generated/d3d9_lock_flags_tables.generated.hpp"
  "resource_copy:src/d3d9/wire/generated/d3d9_resource_copy_tables.generated.hpp"
  "stateblock_tables:src/d3d9/wire/generated/d3d9_stateblock_tables.generated.hpp"
  "fvf_topology:src/d3d9/wire/generated/d3d9_fvf_topology_tables.generated.hpp"
  "format_layout:src/d3d9/wire/generated/d3d9_format_layout_tables.generated.hpp"
  "present_params:src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp"
  "state_tables:src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp"
  "sm3_varying:src/dxmt9/shader/generated/dxmt9_sm3_varying_tables.generated.hpp"
  "shader_semantics:src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp"
  "opt_tables:src/dxmt9/shader/generated/dxmt9_opt_tables.generated.hpp"
)

if [[ "$mode" == "write" ]]; then
  for entry in "${targets[@]}"; do
    key="${entry%%:*}"
    rel="${entry#*:}"
    out="$repo_root/$rel"
    tmp="$(mktemp "${TMPDIR:-/tmp}/dxmt9_codegen_${key}.XXXXXX")"
    "$codegen_bin" "$key" >"$tmp"
    mv "$tmp" "$out"
    echo "generated: $rel"
  done
  exit 0
fi

# --check mode
tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/dxmt9_codegen_check.XXXXXX")"
trap 'rm -rf "$tmp_dir"' EXIT

drifted=0
for entry in "${targets[@]}"; do
  key="${entry%%:*}"
  rel="${entry#*:}"
  out="$repo_root/$rel"
  expected="$tmp_dir/${key}.generated.hpp"
  "$codegen_bin" "$key" >"$expected"
  if [[ ! -f "$out" ]]; then
    echo "gen_lean_semantics_tables: missing generated header: $rel" >&2
    drifted=1
  elif ! diff -u "$out" "$expected"; then
    echo "gen_lean_semantics_tables: DRIFT detected in $rel" >&2
    drifted=1
  fi
done

if [[ "$drifted" -ne 0 ]]; then
  echo "Run: scripts/codegen/gen_lean_semantics_tables.sh" >&2
  exit 1
fi

echo "gen_lean_semantics_tables: zero drift across ${#targets[@]} generated headers"
