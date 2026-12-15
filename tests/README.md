# tests

Native unit/property suites, GPU shader corpus, end-to-end integration probes,
Python script harnesses/audits, and Wine PE D3D9 conformance. All native and
script suites run via `meson test`; conformance cross-builds PE executables that
Wine runs on macOS.

Use the [risk matrix](../specs/tests/spec.md#evidence-selection) to choose
observations and [test rules](../agents/rules/test.rules.md) for replay and
reduction. The [opt-in seeded drivers](ephyra/README.md) support discovery.
See [temporal evidence](../specs/verification/spec.md#temporal-evidence)
for protocol checks and [cost-guided search](../specs/verification/spec.md#cost-guided-search)
for investigating work amplification.

## Directory layout

| Directory | Domain / Role | Meson-wired |
|-----------|---------------|-------------|
| `native/smoke/` | Bootstrap smoke (`dxmt9-smoke`) | yes |
| `native/pe/` | PE COM wrappers, StateBlock shadow, retainer, fault matrix (`src/d3d9/pe/`) | yes |
| `native/bridge/` | Wine PE/unix wire chunk, provider/pool, Low4GB, semantic owner (`src/d3d9/{wire,provider}/`) | yes |
| `native/core/` | Core D3D9 frontend device, format caps, FFP keys, RESZ (`src/d3d9/core/`) | yes |
| `native/shader/` | D3DBC decoder, SSA IR, MSL/AIR translator, uniform/bank layout, AGX gates (`src/dxmt9/shader/`) | yes |
| `native/resources/` | Pool, MTLHeap pooling, hazard/lifetime FSM, upload rings, mipmaps (`src/dxmt9/resources/`) | yes |
| `native/pipeline/` | PSO keys/cache, archive prewarm, async prefetch, blend, compile profiles (`src/dxmt9/pipeline/`) | yes |
| `native/present/` | Present acquire, boundary policy, vsync, CB split (`src/dxmt9/present/`) | yes |
| `native/metal/` | Metal 4 backend, DirectWire encoder/DAG, pass lowering, GPU oracles (`src/dxmt9/metal/`) | yes |
| `native/observability/` | Perfetto tracing, observation sinks, query observers, perf counters (`src/dxmt9/{tracing,observations,perf}/`) | yes |
| `native/support/` | Shared native test fixtures (`dxmt9_native_test_support`, no `main()`) | yes |
| `scripts/` | Python tool unit specs (`test_*.py`) and `tests/scripts/meson.build` (scripts + audits) | yes |
| `shader_runner/` | GPU-visible `.shader_test` corpus runner (`dxmt9-shader-corpus-*`) | yes |
| `conformance/d3d9/` | Wine PE D3D9 conformance (`dxmt9-d3d9-conformance.exe` + per-test x64 exes) | yes (PE cross-builds) |
| `integration/` | Standalone Wine/WSI/Tracing integration fixtures | partial |
| `ephyra/` | Opt-in Rust PBT FFI adapters (`-Ddxmt9_ephyra=true`) | opt-in |
| `fixtures/` | Shared static fixture inputs | no |

## Running

Every registered Meson test declares a two-axis `suite:` (`[<domain>, <tier>]`):

```sh
# Deterministic CPU specs only (no Metal GPU dispatch)
meson test -C build --suite cpu

# Fast style, format, manifest, and spec hygiene audits
meson test -C build --suite audits

# All Python harness tests + audits
meson test -C build --suite scripts

# Single domain
meson test -C build --suite pe
meson test -C build --suite observability

# Everything except GPU-bound tests (or excluding shader corpus)
meson test -C build --no-suite gpu
meson test -C build --no-suite shader-corpus
```

## Conventions

- File suffixes: `<topic>_spec.cpp` (CPU unit/contract), `<topic>_prop_spec.cpp`
  (CPU PBT), `<topic>_gpu_spec.mm` / `<topic>_prop_gpu_spec.mm` (Metal GPU),
  `<domain>_fixtures.hpp` / `<topic>_helper.{hpp,cpp,mm}` (helpers, no `_spec`),
  `tests/scripts/test_<subject>.py` (Python harness). Legacy `wmt_*` prefixes
  are retired.
- Boundaries (`scripts/check/audit_code_style.py`):
  - Do not place `.mm`/Apple framework imports in `pe/`, `bridge/`, `core/`,
    `support/`, or any `.cpp` test.
  - Keep domain `*_internal.hpp` includes scoped to their matching test domain.
  - Do not use `../` relative includes in Meson-built tests (define downward
    `include_directories()` in `tests/meson.build` only when shared).
- Register new native specs in their matching `tests/native/<domain>/meson.build`
  (or Python tests/audits in `tests/scripts/meson.build`) with `[<domain>, <tier>]`.
