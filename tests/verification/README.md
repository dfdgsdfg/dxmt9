# `tests/verification/`

Cross-cutting formal-bound verification (`R-VERIF-41.4`).

| Pillar | Status | Role |
|---|---|---|
| `property/` | active | Valid-grammar Lean 4 executable oracle ↔ C++ differential specs (`dxmt9-{ring,state,formal,semantics}-lean-differential-spec`). |
| `seeds/` | active | Reviewed workload `profiles/` (`PROVENANCE.json`, `BENCHMARKS.json`, app profiles) and seed/schedule builders (`benchmark_workloads.py`, `cop_workloads.py`, `query_profile.py`, `temporal_workloads.py`, `workload_provenance.py`, `workload_shape.py`). |
| `fuzz/` | active | Opt-in Ephyra Cargo crate & C ABI adapters, malformed/adversarial mutation fuzzing, coverage feedback, `MANIFEST.toml`, and `MANIFEST.toml`-bound promoted counterexample/perf seeds (`fuzz/seeds/`). |
| `hunt/` | active | Deterministic cost-guided and temporal schedule search (`hunt_ephyra.py`, `hunt_temporal.py`, `query_monitor.py`, `queued_pass_cost.py`). |

Single-domain unit, PBT (`*_prop_spec.cpp`), and GPU oracle (`*_gpu_spec.mm`)
specs remain under `tests/native/<domain>/` mirroring `src/` 1:1. Production
code generation belongs exclusively in `formal/generator/`.
