# scripts/codegen

Build-time code generators consumed by Meson `custom_target`s. Outputs are
written into the build tree, not committed.

- `extract_device_c_schema.py` — parses `include/dxmt9/device_c.h` and emits
  the unix-side schema header used by the bridge generator.
- `gen_wine_bridge.py` — generates the `dxmt9_bridge_ops.generated.h`,
  client/server bridge `.cpp`, and Wine unix-call entry table from the
  device_c schema and the winemetal unix schema.

The generated ABI hash is owned by `gen_wine_bridge.py`: it includes bridge
operation declaration ordinals, generated argument-record fields, and the
pointer-width-independent field schema plus layout-affecting preprocessor
context (including packing directives and ABI macro values) of the POD records
in `device_c.h` and `winemetal_thunks.hpp`. This source schema is the
cross-target canonical layout contract; generated native `Args_*` and WoW64
`Args32_*` records retain separate target-local standard-layout and
trivially-copyable static assertions. Do not fold compiler-specific
`sizeof`/`offsetof` values into the shared hash, since PE32 and unix64 must
agree on it; never edit generated build outputs.

## TLA+ Transition-Table Generators (`verify_tla.sh --check`)

- `gen_pe_transition_table.py` — generates or checks the TLA translation of the
  production PE recorder transition table (`src/d3d9/pe/d3d9_pe_transition_table.inc`).
- `gen_pe_commit_transition_table.py` — generates or checks the PE commit
  transition matrix consumed by `PeHotPathDietAndInlineBind.tla`.
- `gen_pe_stateblock_transition_table.py` — generates or checks the TLA
  translation of `src/d3d9/pe/d3d9_pe_stateblock_transition_table.inc`.
- `gen_pe_semantic_producer_table.py` — generates or checks the PE semantic
  producer transition table for TLC model alignment.
- `gen_pe_composed_tables.py` — generates or checks the TLA translations of the
  production recorder-settlement and StateBlock repeated-value tables.

## Lean 4 Semantic Reflection Generators (`verify_lean_semantics.sh`)

- `gen_lean_semantics_tables.sh` — invokes `dxmt9-semantics-codegen`
  (`specs/verification/lean/Dxmt9Semantics/CodegenMain.lean`) to regenerate or
  drift-check (`--check`) the checked-in C++23 `constexpr` reflection headers
  (`src/d3d9/wire/d3d9_lock_flags_tables.generated.hpp`,
  `src/d3d9/wire/d3d9_resource_copy_tables.generated.hpp`,
  `src/d3d9/wire/d3d9_stateblock_tables.generated.hpp`,
  `src/d3d9/wire/d3d9_fvf_topology_tables.generated.hpp`,
  `src/dxmt9/metal_base/dxmt9_state_tables.generated.hpp`,
  `src/dxmt9/shader/dxmt9_sm3_varying_tables.generated.hpp`,
  `src/dxmt9/shader/dxmt9_shader_semantics_tables.generated.hpp`,
  `src/dxmt9/shader/dxmt9_opt_tables.generated.hpp`).
