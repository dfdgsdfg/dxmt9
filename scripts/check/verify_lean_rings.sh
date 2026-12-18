#!/usr/bin/env bash
# Verify the pure Lean 4 ring proof package (R-VERIF-10.2..10.8):
#  1. Exits 77 (Meson SKIP) when `lake` is not installed on the host.
#  2. Builds all five ring proof modules with `-DwarningAsError=true`.
#  3. Builds the executable differential oracle `dxmt9-ring-lean-oracle`.
#  4. Audits `#print axioms` output for zero `sorryAx` and core-only axioms
#     (`propext`, `Classical.choice`, `Quot.sound`).
#  5. Smoke-tests the executable oracle protocol.

set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
lean_dir="$repo_root/specs/verification/lean"

if ! command -v lake >/dev/null 2>&1; then
  if [[ -x "${HOME:-}/.elan/bin/lake" ]]; then
    export PATH="${HOME}/.elan/bin:${PATH}"
  else
    echo "verify_lean_rings: lake/lean4 toolchain not installed; skipping (exit 77)" >&2
    exit 77
  fi
fi

required_files=(
  "lean-toolchain"
  "lakefile.lean"
  "Dxmt9Rings.lean"
  "Dxmt9Rings/CommandRing.lean"
  "Dxmt9Rings/UploadRing.lean"
  "Dxmt9Rings/UmaConstRing.lean"
  "Dxmt9Rings/BumpRingPolicy.lean"
  "Dxmt9Rings/RenameRing.lean"
  "Dxmt9Rings/AxiomAudit.lean"
  "Dxmt9Rings/OracleMain.lean"
)
for rel in "${required_files[@]}"; do
  if [[ ! -f "$lean_dir/$rel" ]]; then
    echo "verify_lean_rings: missing required Lean file: $lean_dir/$rel" >&2
    exit 1
  fi
done

# Reject any literal `sorry`, `admit`, or custom `axiom` declaration in proof modules.
for mod in CommandRing UploadRing UmaConstRing BumpRingPolicy RenameRing; do
  mod_path="$lean_dir/Dxmt9Rings/${mod}.lean"
  if grep -En '(^|[^[:alnum:]_])(sorry|admit)([^[:alnum:]_]|$)' "$mod_path" >/dev/null 2>&1; then
    echo "verify_lean_rings: forbidden sorry/admit token in $mod_path" >&2
    exit 1
  fi
  if grep -En '^[[:space:]]*axiom[[:space:]]+' "$mod_path" >/dev/null 2>&1; then
    echo "verify_lean_rings: forbidden custom axiom declaration in $mod_path" >&2
    exit 1
  fi
done

pushd "$lean_dir" >/dev/null
lake build
lake build dxmt9-ring-lean-oracle
audit_output="$(lake env lean Dxmt9Rings/AxiomAudit.lean 2>&1)"
popd >/dev/null

# Parse `#print axioms` lines (joining multi-line bracket lists first).
"$repo_root/scripts/run_python.sh" - "$audit_output" <<'PY'
import re
import sys

text = sys.argv[1]
allowed = {"propext", "Classical.choice", "Quot.sound"}

# Collapse line wraps inside `[...]` lists emitted by `#print axioms`.
collapsed = re.sub(r",\n\s+", ", ", text)
lines = [ln.strip() for ln in collapsed.splitlines() if ln.strip()]

theorem_count = 0
for ln in lines:
    if "does not depend on any axioms" in ln:
        theorem_count += 1
        continue
    m = re.match(r"^'([^']+)' depends on axioms: \[([^\]]*)\]$", ln)
    if not m:
        print(f"verify_lean_rings: unexpected AxiomAudit line: {ln}", file=sys.stderr)
        sys.exit(1)
    thm = m.group(1)
    axioms = [a.strip() for a in m.group(2).split(",") if a.strip()]
    bad = [a for a in axioms if a not in allowed]
    if bad:
        print(f"verify_lean_rings: theorem {thm} depends on forbidden axioms: {bad}", file=sys.stderr)
        sys.exit(1)
    theorem_count += 1

if theorem_count < 40:
    print(f"verify_lean_rings: expected >= 40 audited theorems, found {theorem_count}", file=sys.stderr)
    sys.exit(1)

print(f"verify_lean_rings: {theorem_count} theorems audited (core-only axioms, zero sorryAx)")
PY

oracle_bin="$lean_dir/.lake/build/bin/dxmt9-ring-lean-oracle"
if [[ ! -x "$oracle_bin" ]]; then
  echo "verify_lean_rings: oracle binary missing at $oracle_bin" >&2
  exit 1
fi

smoke_out="$(printf 'ping\ncmd_init 4\ncmd_pub\nquit\n' | "$oracle_bin")"
expected_smoke="$(printf 'pong\nok 0 0 0 0 0 0\nok 1 0 0 0 0 0')"
if [[ "$smoke_out" != "$expected_smoke" ]]; then
  echo "verify_lean_rings: oracle smoke mismatch" >&2
  echo "expected:" >&2
  printf '%s\n' "$expected_smoke" >&2
  echo "actual:" >&2
  printf '%s\n' "$smoke_out" >&2
  exit 1
fi

echo "verify_lean_rings: PASS (5 ring modules + oracle smoke)"
