# `tests/verification/`

Cross-cutting formal-bound verification (`R-VERIF-41.4`).

| Pillar | Status | Role |
|---|---|---|
| `property/` | active | Valid-grammar Lean 4 executable oracle ↔ C++ differential specs (`dxmt9-{ring,state,formal,semantics}-lean-differential-spec`). |
| `generators/` | staged | Formal-derived input/schedule/mutation synthesis, shrinkers, `dxmt9-v1` replay, and workload profiles (currently staged across `tests/ephyra/`, `scripts/run_suites/*workloads*.py`, and `agents/skills/workload-hunt/assets/`). |
| `fuzz/` | staged | Malformed/adversarial mutation fuzzing, coverage feedback, `MANIFEST.toml`, and promoted `seeds/` (currently staged at `tests/ephyra/`). |
| `hunt/` | staged | Deterministic cost-guided and temporal schedule search (currently staged at `scripts/run_suites/hunt_{ephyra,temporal}.py`). |

Single-domain unit, PBT (`*_prop_spec.cpp`), and GPU oracle (`*_gpu_spec.mm`)
specs remain under `tests/native/<domain>/` mirroring `src/` 1:1. Production
code generation belongs exclusively in `formal/generator/`.
