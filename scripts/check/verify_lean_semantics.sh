#!/usr/bin/env bash
# Verify the pure Lean 4 API semantic translation proof package (R-VERIF-18..22):
#  1. Exits 77 (Meson SKIP) when `lake` is not installed on the host.
#  2. Static-scans all Dxmt9Semantics proof modules for forbidden `sorry`/`admit`/`axiom`.
#  3. Builds `Dxmt9Semantics`, `dxmt9-semantics-lean-oracle`, and `dxmt9-semantics-codegen`
#     with `-DwarningAsError=true`.
#  4. Audits `#print axioms` output across `Dxmt9Semantics/AxiomAudit.lean` (>= 50 theorems)
#     for zero `sorryAx` and core-only axioms (`propext`, `Classical.choice`, `Quot.sound`).
#  5. Smoke-tests the executable differential oracle.
#  6. Runs `scripts/codegen/gen_lean_semantics_tables.sh --check` to reject any drift
#     in checked-in `*.generated.hpp` C++23 constexpr reflection headers.

set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
lean_dir="$repo_root/specs/verification/lean"

if ! command -v lake >/dev/null 2>&1; then
  if [[ -x "${HOME:-}/.elan/bin/lake" ]]; then
    export PATH="${HOME}/.elan/bin:${PATH}"
  else
    echo "verify_lean_semantics: lake/lean4 toolchain not installed; skipping (exit 77)" >&2
    exit 77
  fi
fi

required_files=(
  "lean-toolchain"
  "lakefile.lean"
  "Dxmt9Semantics.lean"
  "Dxmt9Semantics/Rat.lean"
  "Dxmt9Semantics/CoordSemantics.lean"
  "Dxmt9Semantics/ShaderSemantics.lean"
  "Dxmt9Semantics/StateFormatSemantics.lean"
  "Dxmt9Semantics/VertexSemantics.lean"
  "Dxmt9Semantics/SamplerSemantics.lean"
  "Dxmt9Semantics/ResourceCopySemantics.lean"
  "Dxmt9Semantics/D3dbcSemantics.lean"
  "Dxmt9Semantics/FfpSemantics.lean"
  "Dxmt9Semantics/OptSemantics.lean"
  "Dxmt9Semantics/StateBlockSemantics.lean"
  "Dxmt9Semantics/FvfTopologySemantics.lean"
  "Dxmt9Semantics/AirCacheFp16Semantics.lean"
  "Dxmt9Semantics/FfpLightingSemantics.lean"
  "Dxmt9Semantics/DepthStencilSemantics.lean"
  "Dxmt9Semantics/FormatLayoutSemantics.lean"
  "Dxmt9Semantics/FormatCapsSemantics.lean"
  "Dxmt9Semantics/ShaderControlFlowSemantics.lean"
  "Dxmt9Semantics/FfpSkinningPointSemantics.lean"
  "Dxmt9Semantics/RectBlitClearSemantics.lean"
  "Dxmt9Semantics/PresentParamsSemantics.lean"
  "Dxmt9Semantics/TransformMatrixSemantics.lean"
  "Dxmt9Semantics/AxiomAudit.lean"
  "Dxmt9Semantics/OracleMain.lean"
  "Dxmt9Semantics/CodegenMain.lean"
)
for rel in "${required_files[@]}"; do
  if [[ ! -f "$lean_dir/$rel" ]]; then
    echo "verify_lean_semantics: missing required Lean file: $lean_dir/$rel" >&2
    exit 1
  fi
done

proof_modules=(
  "Dxmt9Semantics/Rat.lean"
  "Dxmt9Semantics/CoordSemantics.lean"
  "Dxmt9Semantics/ShaderSemantics.lean"
  "Dxmt9Semantics/StateFormatSemantics.lean"
  "Dxmt9Semantics/VertexSemantics.lean"
  "Dxmt9Semantics/SamplerSemantics.lean"
  "Dxmt9Semantics/ResourceCopySemantics.lean"
  "Dxmt9Semantics/D3dbcSemantics.lean"
  "Dxmt9Semantics/FfpSemantics.lean"
  "Dxmt9Semantics/OptSemantics.lean"
  "Dxmt9Semantics/StateBlockSemantics.lean"
  "Dxmt9Semantics/FvfTopologySemantics.lean"
  "Dxmt9Semantics/AirCacheFp16Semantics.lean"
  "Dxmt9Semantics/FfpLightingSemantics.lean"
  "Dxmt9Semantics/DepthStencilSemantics.lean"
  "Dxmt9Semantics/FormatLayoutSemantics.lean"
  "Dxmt9Semantics/FormatCapsSemantics.lean"
  "Dxmt9Semantics/ShaderControlFlowSemantics.lean"
  "Dxmt9Semantics/FfpSkinningPointSemantics.lean"
  "Dxmt9Semantics/RectBlitClearSemantics.lean"
  "Dxmt9Semantics/PresentParamsSemantics.lean"
  "Dxmt9Semantics/TransformMatrixSemantics.lean"
  "Dxmt9Semantics/ShaderAluParitySemantics.lean"
  "Dxmt9Semantics/ResourceCreateSemantics.lean"
  "Dxmt9Semantics/BlendMrtPsoSemantics.lean"
  "Dxmt9Semantics/DrawIndexedBoundsSemantics.lean"
)
for rel in "${proof_modules[@]}"; do
  mod_path="$lean_dir/$rel"
  if grep -En '(^|[^[:alnum:]_])(sorry|admit)([^[:alnum:]_]|$)' "$mod_path" >/dev/null 2>&1; then
    echo "verify_lean_semantics: forbidden sorry/admit token in $mod_path" >&2
    exit 1
  fi
  if grep -En '^[[:space:]]*axiom[[:space:]]+' "$mod_path" >/dev/null 2>&1; then
    echo "verify_lean_semantics: forbidden custom axiom declaration in $mod_path" >&2
    exit 1
  fi
done

pushd "$lean_dir" >/dev/null
lake build Dxmt9Semantics
lake build dxmt9-semantics-lean-oracle
lake build dxmt9-semantics-codegen
sem_audit_output="$(lake env lean Dxmt9Semantics/AxiomAudit.lean 2>&1)"
popd >/dev/null

"$repo_root/scripts/run_python.sh" - "$sem_audit_output" <<'PY'
import re
import sys

allowed = {"propext", "Classical.choice", "Quot.sound"}
text = sys.argv[1]
collapsed = re.sub(r",\n\s+", ", ", text)
lines = [ln.strip() for ln in collapsed.splitlines() if ln.strip()]
count = 0
for ln in lines:
    if "does not depend on any axioms" in ln:
        count += 1
        continue
    m = re.match(r"^'([^']+)' depends on axioms: \[([^\]]+)\]$", ln)
    if not m:
        print(f"verify_lean_semantics: unexpected axiom line: {ln}", file=sys.stderr)
        sys.exit(1)
    thm, raw = m.group(1), m.group(2)
    axioms = {a.strip() for a in raw.split(",") if a.strip()}
    bad = axioms - allowed
    if bad:
        print(f"verify_lean_semantics: forbidden axioms {sorted(bad)} in {thm}", file=sys.stderr)
        sys.exit(1)
    count += 1
if count < 226:
    print(f"verify_lean_semantics: expected >= 226 audited theorems, got {count}", file=sys.stderr)
    sys.exit(1)
print(f"verify_lean_semantics: PASS ({count} core-only theorems)")
PY

oracle_bin="$lean_dir/.lake/build/bin/dxmt9-semantics-lean-oracle"
smoke_out="$("$oracle_bin" <<'EOF'
HPF 1280 720
CULL 2
CULL 3
DBIAS DF24 D32F
DEF_LOAD 17 2 255 19 42
ALPHA_VOL 1 7
FOG_RES 3 1 1 2
FMT X8R8G8B8 0 1 0 1 0
WMASK 1
WMASK 8
LOCK_FLAGS 12288
LOCK_FLAGS 8208
STREAM_STEP 0 1073741828
STREAM_STEP 1 2147483649
SAMPLER 3 2 3 1 4 3 4294967295 32 2 1 0
UPD_TEX_MIP 128 128 1 2 512 512 1 10
TEXKILL_MASK 1 15
TEXKILL_MASK 3 15
OPT_SAMPLE_MASK 0 0 0
OPT_SAMPLE_MASK 0 1 1
OPT_WM_SHADOW 3 7
OPT_WM_SHADOW 5 3
OPT_POW_KIND 4
OPT_POW_KIND 5
SB_RS_SCOPE 168
SB_RS_SCOPE 28
SB_RS_SCOPE 36
SB_CAT_SCOPE 6
SB_DEF_RS 7 1 1115684864
SB_DEF_TSS 0 1
FVF_POS 16386
FVF_STRIDE 16658
PRIM_VCOUNT 5 0
PRIM_VCOUNT 6 4
AIR_HALF_MASK 15 2 4 8 15
AIR_PIXEL_FLAGS 1 0 0 1 0 0 0 0 0 0 0 0
FFP_MAT_SRC 0 1
FFP_FOG_SEL 1 0 3
DS_TWOSIDED 1 2
DS_STENCIL_WRITE 1 255 1 1 1 1 2 1 1 3
FMT_UMA_LAYOUT 827611204 16 16
FMT_DEPTH_TEX 71
SH_LOOP_CLAMP 500
SH_CMP_FCMP 5
SKIN_PLAN 256 1 0 1
SKIN_UPLOAD 256 1
PT_SPRITE 0 1
SCISSOR_CLAMP 1 -5 10 999 50 100 100
PP_VALID 2 1 1 2 0 0
MAT_MULT_XFORM 10 2
ALU_ADDR_ROUND 1
ALU_ADDR_ROUND 2
RES_POOL_USAGE 3 1 1 0
RES_SHARED 3 1 1 2 1
BLEND_KEY 80 1 1 1 2 12 1 2 1 4294967295
MS_MASK_A2C 4 5 1129272385 0
DRAW_BOUNDS 2 0 12 0 0 -4 1073741832
EOF
)"
expected_out="$(cat <<'EOF'
1 1280 -1 720
1
2
16777216
42 42 42
7 7
0 0 1
80 81 2 3 4 1 0 0 1 1
8
1
4096 1 0 512
16 0 0 2048
1
0
1 1 2 2 5 0 2 16 2 1
1 0 2 2
7
15
3
15
1
0
4
0
1
2
3
2
1
4
1 3 0 16 0 0 1
3 36
1 0
1 6
1
514
0
3 1
0
0
1 32 128 0
0
255
14
1 0 1
4
0
0 10 100 40
5
12 10
0
1
0
3
80 1 1 2 5 6 2 1 15
1 1
1 1 1
EOF
)"
if [[ "$smoke_out" != "$expected_out" ]]; then
  echo "verify_lean_semantics: oracle smoke mismatch!" >&2
  echo "--- expected ---" >&2
  printf '%s\n' "$expected_out" >&2
  echo "--- got ---" >&2
  printf '%s\n' "$smoke_out" >&2
  exit 1
fi
echo "verify_lean_semantics: oracle smoke PASS"

bash "$repo_root/scripts/codegen/gen_lean_semantics_tables.sh" --check
echo "verify_lean_semantics: constexpr reflection codegen drift check PASS"
