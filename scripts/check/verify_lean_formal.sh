#!/usr/bin/env bash
# Verify the pure Lean 4 Tier 1-3 formal proof package (R-VERIF-11..17):
#  1. Exits 77 (Meson SKIP) when `lake` is not installed on the host.
#  2. Static-scans all Tier 1-3 proof modules for forbidden `sorry`/`admit`/`axiom`.
#  3. Builds `Dxmt9State`, `Dxmt9Formal`, `dxmt9-state-lean-oracle`, and
#     `dxmt9-formal-lean-oracle` with `-DwarningAsError=true`.
#  4. Audits `#print axioms` output across `Dxmt9State/AxiomAudit.lean` (17 theorems)
#     and `Dxmt9Formal/AxiomAudit.lean` (32 theorems) for zero `sorryAx` and
#     core-only axioms (`propext`, `Classical.choice`, `Quot.sound`).
#  5. Smoke-tests both executable differential oracles.

set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
lean_dir="$repo_root/specs/verification/lean"

if ! command -v lake >/dev/null 2>&1; then
  if [[ -x "${HOME:-}/.elan/bin/lake" ]]; then
    export PATH="${HOME}/.elan/bin:${PATH}"
  else
    echo "verify_lean_formal: lake/lean4 toolchain not installed; skipping (exit 77)" >&2
    exit 77
  fi
fi

required_files=(
  "lean-toolchain"
  "lakefile.lean"
  "Dxmt9State.lean"
  "Dxmt9State/BindingShadow.lean"
  "Dxmt9State/PsoMemo.lean"
  "Dxmt9State/ConstDirty.lean"
  "Dxmt9State/AxiomAudit.lean"
  "Dxmt9State/OracleMain.lean"
  "Dxmt9Pass/PassAndBarrier.lean"
  "Dxmt9Lifetime/Lifetime.lean"
  "Dxmt9Query/ReplayReceipt.lean"
  "Dxmt9Wire/ChunkValidateV2.lean"
  "Dxmt9ShaderPolicy/ShaderPolicy.lean"
  "Dxmt9Reduction/TraceReduction.lean"
  "Dxmt9Reduction/PassReduction.lean"
  "Dxmt9Reduction/Shrinker.lean"
  "Dxmt9Reduction/FiniteBounds.lean"
  "Dxmt9Formal.lean"
  "Dxmt9Formal/AxiomAudit.lean"
  "Dxmt9Formal/OracleMain.lean"
)
for rel in "${required_files[@]}"; do
  if [[ ! -f "$lean_dir/$rel" ]]; then
    echo "verify_lean_formal: missing required Lean file: $lean_dir/$rel" >&2
    exit 1
  fi
done

proof_modules=(
  "Dxmt9State/BindingShadow.lean"
  "Dxmt9State/PsoMemo.lean"
  "Dxmt9State/ConstDirty.lean"
  "Dxmt9Pass/PassAndBarrier.lean"
  "Dxmt9Lifetime/Lifetime.lean"
  "Dxmt9Query/ReplayReceipt.lean"
  "Dxmt9Wire/ChunkValidateV2.lean"
  "Dxmt9ShaderPolicy/ShaderPolicy.lean"
  "Dxmt9Reduction/TraceReduction.lean"
  "Dxmt9Reduction/PassReduction.lean"
  "Dxmt9Reduction/Shrinker.lean"
  "Dxmt9Reduction/FiniteBounds.lean"
)
for rel in "${proof_modules[@]}"; do
  mod_path="$lean_dir/$rel"
  if grep -En '(^|[^[:alnum:]_])(sorry|admit)([^[:alnum:]_]|$)' "$mod_path" >/dev/null 2>&1; then
    echo "verify_lean_formal: forbidden sorry/admit token in $mod_path" >&2
    exit 1
  fi
  if grep -En '^[[:space:]]*axiom[[:space:]]+' "$mod_path" >/dev/null 2>&1; then
    echo "verify_lean_formal: forbidden custom axiom declaration in $mod_path" >&2
    exit 1
  fi
done

pushd "$lean_dir" >/dev/null
lake build Dxmt9State Dxmt9Reduction Dxmt9Formal
lake build dxmt9-state-lean-oracle dxmt9-formal-lean-oracle
state_audit_output="$(lake env lean Dxmt9State/AxiomAudit.lean 2>&1)"
formal_audit_output="$(lake env lean Dxmt9Formal/AxiomAudit.lean 2>&1)"
popd >/dev/null

"$repo_root/scripts/run_python.sh" - "$state_audit_output" "$formal_audit_output" <<'PY'
import re
import sys

allowed = {"propext", "Classical.choice", "Quot.sound"}


def audit(label: str, text: str, min_theorems: int) -> int:
    collapsed = re.sub(r",\n\s+", ", ", text)
    lines = [ln.strip() for ln in collapsed.splitlines() if ln.strip()]
    count = 0
    for ln in lines:
        if "does not depend on any axioms" in ln:
            count += 1
            continue
        m = re.match(r"^'([^']+)' depends on axioms: \[([^\]]*)\]$", ln)
        if not m:
            print(f"verify_lean_formal({label}): unexpected AxiomAudit line: {ln}", file=sys.stderr)
            sys.exit(1)
        thm = m.group(1)
        axioms = [a.strip() for a in m.group(2).split(",") if a.strip()]
        bad = [a for a in axioms if a not in allowed]
        if bad:
            print(
                f"verify_lean_formal({label}): theorem {thm} depends on forbidden axioms: {bad}",
                file=sys.stderr,
            )
            sys.exit(1)
        count += 1
    if count < min_theorems:
        print(
            f"verify_lean_formal({label}): expected >= {min_theorems} audited theorems, found {count}",
            file=sys.stderr,
        )
        sys.exit(1)
    return count


n_state = audit("Dxmt9State", sys.argv[1], 17)
n_formal = audit("Dxmt9Formal", sys.argv[2], 59)
print(
    f"verify_lean_formal: {n_state + n_formal} theorems audited "
    f"({n_state} Tier 1a + {n_formal} Tier 1b-3 & safe reductions; core-only axioms, zero sorryAx)"
)
PY

state_oracle="$lean_dir/.lake/build/bin/dxmt9-state-lean-oracle"
formal_oracle="$lean_dir/.lake/build/bin/dxmt9-formal-lean-oracle"
for bin in "$state_oracle" "$formal_oracle"; do
  if [[ ! -x "$bin" ]]; then
    echo "verify_lean_formal: oracle binary missing at $bin" >&2
    exit 1
  fi
done

state_smoke="$(printf 'ping\nsh_reset\nsh_pso 42\nsh_pso 42\nquit\n' | "$state_oracle")"
state_expected="$(printf 'pong\nok\n1\n0')"
if [[ "$state_smoke" != "$state_expected" ]]; then
  echo "verify_lean_formal: state oracle smoke mismatch" >&2
  printf 'expected:\n%s\nactual:\n%s\n' "$state_expected" "$state_smoke" >&2
  exit 1
fi

formal_smoke="$(printf 'ping\ntbdr_subres 0 0\nwl_reset\nwl_begin\nwl_end 1\nqry_receipt 5 5 5 0\nvs_bank_reg 0\npass_reduce 1 777 C 0 5 R 0 0 0 1 99 C 0 9\nconst_coalesce 0 11 1 22 0 33\nshrink_witness 4 2 2 0 2 0 2 1 2\nquit\n' | "$formal_oracle")"
formal_expected="$(printf 'pong\n1\n0\n1 0\n1\n1\n0 0 8 0 21\n2 1 1 9 20 30 40\n2 1 33 22 0 0 0 0 0 0\n3 1 1 1')"
if [[ "$formal_smoke" != "$formal_expected" ]]; then
  echo "verify_lean_formal: formal oracle smoke mismatch" >&2
  printf 'expected:\n%s\nactual:\n%s\n' "$formal_expected" "$formal_smoke" >&2
  exit 1
fi

echo "verify_lean_formal: PASS (Tier 1a + Tier 1b-3 modules + both oracle smokes)"
