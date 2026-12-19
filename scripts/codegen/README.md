# scripts/codegen

Build-time Wine bridge C ABI code generators consumed by Meson
`custom_target`s. Outputs are written into the build tree, not committed.

- `extract_device_c_schema.py` — parses `include/dxmt9/device_c.h` and emits
  the unix-side schema header used by the bridge generator.
- `gen_wine_bridge.py` — generates `dxmt9_bridge_ops.generated.h`,
  client/server bridge `.cpp`, and the Wine unix-call entry table from the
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

## Formal Generators (Relocated)

Formal-to-code and transitional C++-to-TLA+ generators now live under
`formal/generator/` (`R-VERIF-41.3`), driven by `formal/MANIFEST.toml`:

- `formal/generator/generate.py` — unified `--check` / `--write` driver for
  Lean→C++23 `constexpr` headers (`src/{d3d9/wire,dxmt9/metal_base,dxmt9/shader}/generated/`)
  and transitional C++→TLA+ helper tables (`formal/tla/generated/`).
- `formal/generator/gen_lean_semantics_tables.sh` — shell wrapper for the Lean
  codegen binary (`dxmt9-semantics-codegen`).
- `formal/generator/gen_pe_*.py` — transitional PE transition-table extractors
  emitting into `formal/tla/generated/`.
