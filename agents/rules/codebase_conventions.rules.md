---
description: dxmt9 C++/C/ObjC++ codebase conventions for style, DOD boundaries, Wine bridge safety, Meson, tests, and tooling
paths:
  - "include/**/*"
  - "src/**/*"
  - "tests/**/*"
  - "meson.build"
  - "meson.options"
  - "src/**/meson.build"
  - "tests/**/meson.build"
  - "cross/*.ini"
globs: "{include,src,tests}/**/*.{h,hpp,c,cpp,mm}"
alwaysApply: false
---

# Codebase Convention

These rules describe how to change dxmt9 implementation code. They are
conventions, not feature requirements; durable behavior belongs in `specs/`.

## Current Tooling Baseline

- The build is Meson/Ninja, configured with `c_std=c17` and `cpp_std=c++23` in
  `meson.build` (**Safe C++23 with libc++ Hardening**): both Apple Clang
  (libc++ 22) and `llvm-mingw` Clang (libc++ 22) support C++23
  (`std::expected`, `std::ranges`, `concept`/`requires`) and
  `_LIBCPP_HARDENING_MODE_*`.
- `dxmt9_libcpp_hardening` (`meson.options`, default `auto`):
  - Enables `_LIBCPP_HARDENING_MODE_EXTENSIVE` automatically for `debug` builds
    and native non-cross `debugoptimized` test builds (`build/`), or `_DEBUG`
    when explicitly selected.
  - Release/cross builds default to `none` until `_LIBCPP_HARDENING_MODE_FAST`
    is verified against hot-path performance baselines (`fast` opt-in).
- Do not rely on C++26-only library features that are unavailable across both
  toolchains (such as `std::execution`, `<inplace_vector>`, or
  `__cpp_lib_hardened_preconditions`).
- The baseline uses `warning_level=2` (`-Wall -Wextra`) and
  `-Ddxmt9_werror=true` by default on dxmt9 targets (kept separate from Meson's
  built-in `werror` so third-party subprojects are unaffected). Warnings should
  be treated as compilation errors.
- `.editorconfig`, `.clang-format` (diff-only via `git clang-format --diff` or
  `mise run lint:format-diff`), `.clang-format-ignore`, `.git-blame-ignore-revs`,
  `.clang-tidy` (`mise run lint:tidy`), and `scripts/check/audit_code_style.py`
  (`dxmt9-code-style-audit` / `mise run lint:style`) are configured. Do not
  mass-format existing files; keep formatting edits scoped to changed lines.
- Run focused tests through Meson. For docs/rules only, `git diff --check` is
  enough unless the change affects generated tooling.

## Formatting And Layout

- Use 2-space indentation in C++, C, Objective-C++, Meson, and tests.
- Use spaces, not tabs. Do not introduce tabs in source files.
- Keep line length practical. Long ABI declarations and generated-table comments
  may exceed 100 columns, but ordinary implementation code should be wrapped.
- Separate top-level definitions with a blank line, and use braces for
  multi-line control flow (single-line early `return` is acceptable only when
  matching the surrounding file).
- Headers use `#pragma once`.
- Include order should be local project headers first, then standard/system
  headers, following the surrounding file.
- Do not manually forward-declare internal functions from another namespace
  inside `.cpp` or `.mm` files; declare shared internal helpers in an internal
  header.
- Attach `*` and `&` to the type in new C++ and Objective-C++ code
  (`const T* ptr`, `const T& ref`).
- Null literals by language: `nullptr` for C++ pointers, `nil` for Objective-C
  objects, `NULL` in C17 only, and `NULL_OBJECT_HANDLE` (or explicit `0u`) for
  `obj_handle_t`.
- Prefer `namespace dxmt9::area { ... }` and anonymous namespaces for file-local
  helpers. Keep closing namespace comments.
- Fixed-width integer types by layer:
  - C ABI and wire structs (`include/dxmt9/*.h`, `src/winemetal/*.h`): use
    `<stdint.h>` types (`uint32_t`, `uint64_t`, `int32_t`).
  - Win32 / COM signatures: keep `HRESULT`, `DWORD`, `UINT`, `BOOL` at the COM
    surface only and convert to fixed-width types on entry.
  - Internal C++ / Objective-C++: prefer `constexpr`, `std::array`, `std::span`,
    `std::byte`, and use either `std::uint32_t`/`std::uint64_t` or the module's
    existing `u8`/`u32`/`u64`/`i32`/`f32` aliases consistently within a file
    and function (never mix multiple spellings inside one function).
- Comments should explain non-obvious invariants, ABI constraints, Wine quirks,
  TLA+ bindings, or Metal lifetime rules. Do not add comments that restate the
  code.

### Naming Conventions

| Entity | Convention | Notes / Examples |
|---|---|---|
| **Files** | `snake_case` + subsystem prefix | `dxmt9_*.{hpp,cpp,mm}`, `d3d9_pe_*`, `device_c_*`, `core_*`; tests `*_spec.{cpp,mm}`; textual fragments `*.inc.hpp` |
| **Namespaces** | `lowercase` / `snake_case` | `namespace dxmt9::area`; anonymous namespaces for file-local helpers with closing comments |
| **Types, `enum class`, concepts, template params** | `PascalCase` | `CommandQueue`, `PresentInterval`, `ReadableBuffer`, `typename Value` |
| **`enum class` enumerators** | `PascalCase` | `PresentInterval::Immediate` |
| **Functions, methods, local variables** | `camelCase` | `validateRecordHeader`, `completedSeqId` |
| **Public `struct` fields (POD / value)** | bare `camelCase` | `offset`, `stride` (wire structs in `include/dxmt9/device_c.h` and `src/winemetal/winemetal_unix_schema.h` follow their C ABI layout) |
| **Non-public `class` data members** | `trailing_` | `residencySet_`, `device_` (do not introduce new `m_` prefixes) |
| **`constexpr` constants** | `kPascalCase` | `kDefaultFrameLatency` |
| **File-local statics / globals** | `camelCase` | Prefer function-local `static const` over mutable globals; avoid new `g*` prefixes |
| **C ABI / bridge symbols** | `snake_case` + prefix | Functions `dxmt9c_*` (public C ABI) / `dxmt9p_*` (provider); types/macros `D9C*` / `D9C_*` (`include/dxmt9/device_c.h`) |
| **Preprocessor macros** | `ALL_CAPS` + prefix | `DXMT9_*` (or `D9C_*` in C ABI headers) to avoid global collisions |

- **ABI and platform exceptions:** COM interface overrides (`IDirect3DDevice9Ex::DrawPrimitive`, `SetRenderState`, etc.) and Win32/D3D9 wire constants (`D3DRS_*`, `D3DFMT_*`) keep their Win32 spelling. Metal/Foundation selectors and Wine/C bridge entry points keep Apple/Wine spellings.
- **Tracing & observation domains:** `src/dxmt9/tracing/` and `src/dxmt9/observations/` intentionally use `snake_case` for functions, locals, and event/metric fields so C++ symbols align 1:1 with Perfetto / trace-schema field names; keep new code in those two domains internally consistent in `snake_case`.

## C17 And C ABI Headers

Applies to `.c` sources and dual-language `.h` headers (`include/dxmt9/*.h`,
`src/winemetal/*.h`):

- Strict C17 portability: use `(void)` for zero-argument prototypes (never
  empty `()`); do not introduce C23 or Clang-only extensions (such as
  `enum Foo : uint64_t`) in new C17 headers without guarding for C++.
- Header hygiene: use `#pragma once` (never reserved leading-underscore include
  guards such as `_FOO_H`). Any header included from a `.c` file must use the
  `.h` extension (not `.hpp`) and guard `extern "C"` with `#ifdef __cplusplus`.
- Macro hygiene: parenthesize every macro parameter and wrap multi-statement
  macros in `do { ... } while (0)`. Prefer `static inline` functions over
  function-like macros.
- Alignment and strict aliasing: never cast an unaligned `uint8_t[]` buffer
  directly to a wider struct or union pointer; declare the aligned type or use
  `memcpy`.

## Moving Code Between Translation Units

Both rules below were established by measurement during the 2026-08-22
`d3d9_pe_device.cpp` decomposition, after each one first produced a wrong
answer. They are properties of the language and of this COM-shaped code, so
they bind anyone who moves a definition across a TU boundary again.

**Out-lining one virtual relocates the vtable and every inline virtual with
it.** The Itanium ABI emits the vtable in the TU defining the class's *key
function* — the first non-pure, non-inline virtual in **declaration order**.
While every virtual is defined in-class there is no key function and the vtable
is comdat everywhere; out-line a single one and that TU claims the vtable plus
the out-of-line bodies of all inline virtuals, which is where COM calls from
Wine actually land. Out-lining three diagnostics virtuals moved `DrawPrimitive`
and the vtable into the diagnostics object and inverted the split to
`744 KB diag / 146 KB hot`. So the owner is decidable, not accidental: out-line
the earliest-declared virtual into the TU that should own it, deliberately,
before moving any others.

**"It has call sites in the object" does not prove a function is not inlined.**
The same function can be called at one site and inlined at another. Three
call-scope helpers were classified as free to move because the baseline object
contained calls to them; they were *also* inlined into the hot COM entries and
guarded there, so out-lining them put two unconditional calls on every D3D9
entry point (`BeginScene` 71 → 38 instructions, gaining two calls where it had
none). Never reason about whether a call "should" be inlined — measure whether
it is, per call site, and treat the instruction-level diff as the arbiter:
scoping analysis proposes, the measurement disposes. Run it as an iteration
loop while moving code, not as a final check.

## C++ Design Shape

Use a three-tier Safe C++23 profile so zero-cost safety matches the latency and
ABI constraints of each layer:

| Tier | Scope | Allowed & Preferred Idioms |
|---|---|---|
| **Tier 1 — ABI / Wire / Hot DOD** | `include/dxmt9/*.h`, `src/d3d9/pe/d3d9_pe_device*`, `src/dxmt9/metal/dxmt9_direct_metal_draw.mm`, queues/rings | POD / flat arrays, `std::array`, `std::span`, explicit tag enums, no exceptions, no per-draw heap allocation, simple indexed/span loops (avoid `std::ranges` view pipelines and wide `std::variant` dispatch in hot draw/encode loops). |
| **Tier 2 — Domain / Shader IR / Core / Validation** | `src/dxmt9/shader/dxmt9_shader_*`, `src/d3d9/core/core_*`, validators, state transitions, diagnostics | Rust-inspired zero-cost Safe C++23: `const` by default, non-owning `std::span` / `std::string_view`, owned `std::unique_ptr` + `std::move`, `std::optional`, `std::expected<T, E>` (preferred over exceptions once `cpp_std=c++23` is enabled), `std::variant` + `std::visit` (`Overloaded`) for closed sum types outside wire/hot loops, `concept` / `requires` for template contracts, and shallow `std::ranges` / `std::views` pipelines in cold/IR/test paths. |
| **Tier 3 — Concurrency & TLA+-Verified Pipelines** | `formal/tla/` models and their bound rings, queues, waterlines, and presenter | Preserve direct 1:1 correspondence between TLA+ models and lock-free rings, sequence-ID waterlines, and presenter boundaries; do not replace them with generic async frameworks or `std::execution`. |

### Algebraic Data Types (ADTs)

- **Make illegal states unrepresentable:** model mutually exclusive states,
  outcomes, and phase transitions as **product types** (invariant-preserving
  structs and strong newtypes such as handles, slots, and sequence IDs) and
  **sum types** (`std::variant`, `std::optional`, `std::expected`, closed
  `enum class`) rather than loosely coupled booleans, nullable pointers, or
  sentinel numbers.
- **Prefer sum types over inheritance for closed sets:** in Tier 2 code (shader
  IR, state-block/commit transitions, validation outcomes, resource/present
  lifecycle states), prefer `std::variant<StateA, StateB, ...>` with named tag
  structs (for example `struct Idle {};`) over virtual class hierarchies or
  `std::monostate`.
- **Enforce exhaustiveness at compile time:** dispatch `std::variant` with
  `std::visit(Overloaded{...}, v)` without catch-all `[](const auto&)` arms
  whenever every alternative must be handled; omit `default:` in closed
  `enum class` `switch` statements so `-Wswitch` flags unhandled enumerators.
- **Keep ADTs zero-cost and cache-friendly:**
  - Keep `std::variant` alternatives small and `nothrow`-movable/constructible
    so `valueless_by_exception` cannot occur in practice; in Tier 2, heap-box
    rare oversized cold alternatives (`std::unique_ptr`) rather than inflating
    every value's size.
  - Across Tier 1 C ABI / wire records and ultra-hot DOD loops, preserve the
    same closed-sum discipline using POD tagged layouts (`enum class` tag +
    compact payload or SoA side tables) instead of non-POD `std::variant` or
    wide indirect `std::visit` dispatch.

General C++ rules:

- Preserve data-oriented hot paths. Draw/state/bridge/queue changes should use
  flat records, spans, views, fixed arrays, bitsets, handles, and arenas where
  practical.
- Avoid introducing object-heavy compatibility layers on hot paths. Boundary
  facades are acceptable when they isolate COM, Wine, Metal, or tests.
- Do not store borrowed spans, stack pointers, PE COM pointers, Objective-C
  objects, or unix-side object pointers past the call that received them unless
  the receiver first copies, interns, or translates them into owned storage.
- Avoid per-draw or per-state heap allocation in normal rendering paths. If a
  vector or string is unavoidable, keep it in cold/debug/test code or reuse a
  scratch arena.
- Never call uncached `std::getenv` (or `util::getenv*`) on per-draw, per-pass,
  or per-state hot paths. Cache env-derived flags once at process or
  device/backend initialization (prefer backend/device-local caching when tests
  mutate env vars between fixtures).
- Use `DXMT9_ASSERT` for debug-mode invariants that correspond to TLA+ safety,
  wire-format bounds, handle generation, queue ordering, or DOD storage shape.
- Prefer pure value transforms for shader, state, descriptor, format, barrier,
  and retention decisions. They should be unit-testable without Wine, Metal, or
  GPU timing.
- **Error handling and type safety:**
  - Do not introduce new `throw` sites; never allow C++ exceptions to cross
    `extern "C"` or COM boundaries. Map fallible internal results
    (`std::expected`, `std::optional`, `bool`) to `HRESULT` at the COM/C ABI
    edge.
  - Mark `operator bool()` and single-argument converting constructors `explicit`
    (and `noexcept` where applicable) in new or modified types.
  - Prefer `enum class`, `constexpr`, `static_cast`, and `std::bit_cast` over
    C-style casts and `#define` constants.

### Cohesion, Simplicity & Unidirectional Boundaries

Keep everyday C++ code small, readable, and isolated along one-way boundaries
(aligned with [formal_proven.rules.md](formal_proven.rules.md) and
[test.rules.md](test.rules.md)):

- **Simplicity & reader first:** write the minimum explicit code that satisfies
  the requirement; do not add speculative single-use abstractions or keep dead
  code made unused by your change. Do not optimize without profiling evidence,
  and do not silently swallow errors (propagate via `std::expected`,
  `std::optional`, `HRESULT`, or `DXMT9_ASSERT`).
- **Function cohesion & guard clauses:** keep high-level control flow (*what*)
  separate from low-level manipulation (*how*), and keep pure value/state
  decisions separate from side effects (COM locks, Metal encoder calls, atomic
  stores; route reflected FSMs through `FormalFsm<Model, EffectOps>`). Invert
  checks with early returns / guard clauses to keep nesting shallow (`<= 3`
  levels). Pass a typed POD `struct` with C++23 designated initializers rather
  than `>= 4` positional parameters or boolean flag arguments (`R-VERIF-22.5`).
- **Enum cohesion:** keep one cohesive closed `enum class` per domain concept
  in the shared owning boundary (`src/d3d9/wire/generated/` or
  `src/dxmt9/metal_base/`) rather than duplicating per-module variant enums;
  carry domain-specific context in adjacent struct fields.
- **No barrel headers:** do not add export-only re-export headers that pull
  wide transitive includes into hot TUs or `.mm` files; include only the narrow
  headers directly used.
- **Unidirectional dependency DAG (`src/`):** cross-boundary includes MUST form
  an acyclic graph enforced by `dxmt9-pe-layer-boundaries-audit`,
  `dxmt9-dxmt9-layer-boundaries-audit`, and `dxmt9-code-style-audit`:
  - Shared leaf layer: `include/dxmt9/`, `src/util/`, `src/d3d9/wire/`
    (PE-safe, zero Metal/ObjC++/`<windows.h>`).
  - PE side: `src/d3d9/pe/` + `src/win32/` + `src/winemetal/` (PE) → shared
    leaf layer only (never `src/d3d9/{core,provider}/` or `src/dxmt9/`).
  - Unix side: `src/winemetal/unix/` → `src/d3d9/provider/` → `src/d3d9/core/`
    & `src/dxmt9/` (`metal_base/` → `{resources,shader,pipeline,present,tracing}/`
    → `metal/`); never reverse-include `pe/` or `tests/`.
- **Three refactoring questions (before touching adjacent code):**
  (1) Does this code change often? (2) Has it had recurring bugs? (3) Is the
  diff small and independently verifiable? If not, keep the edit scoped.

## Wine / PE / Unix Boundary

- PE-side code must not call Metal, Objective-C, or macOS framework APIs
  directly. It records D3D9 semantics and uses the `winemetal` bridge.
- Cross-boundary records must be POD, versioned or schema-stable,
  bounds-checkable, and pointer-free.
- `winemetal_dxmt9.dll` is a PE bridge. `winemetal_dxmt9.so` is the Wine unixlib provider.
  Do not collapse this boundary for app-local convenience unless the deployment
  specs are changed first.
- Generated bridge files are produced by scripts from `include/dxmt9/device_c.h`
  and the winemetal unix schema. Do not hand-edit generated outputs in `build/`;
  change the schema or generator.
- App-local and builtin lanes share architecture but differ in discovery and
  loading policy. Keep build and runtime changes explicit about which lane they
  affect.

## Observer Boundary

A diagnostic observes a hot path; it must not become part of it. The disabled
path is the one that ships, so it is the one the design is judged on.

- **Use external profilers first.** When `xcrun xctrace` (`Time Profiler`,
  `System Trace`, `Metal System Trace`), integrated Perfetto (`--trace`), or
  Xcode Metal Debugger (`.gputrace`) is available and can answer a CPU hotspot,
  thread-wait/scheduling, FEX/Wine vs `winemetal_dxmt9.so` attribution, or
  Metal-driver submission question, run the profiler with zero source changes
  before adding in-code timers, TLS scopes, or log lines.
- **Never add one-off diagnostic opcodes to `include/dxmt9/device_c.h`.** Any
  change to `device_c.h` alters `DXMT9_WINEMETAL_CALL_ABI_HASH` and breaks
  PE↔unix binary compatibility; do not churn the bridge ABI for temporary
  clock or profiling probes.
- Diagnostics must not add types, fields, parameters, or return values to a
  hot-path signature. A payload that exists only to be logged belongs in the
  diagnostic's own storage, reached through a register-sized handle or an RAII
  scope — never returned by value across the call the app actually made.
- The disabled path costs at most one cached-bool test. No struct construction,
  no zero-fill, no copy, no unconditional write. An early `return {}` inside the
  helper is not enough: the fat return type is still baked into every call site's
  contract.
- Prefer a pull/sampling observer that reads the hot path from outside over an
  inline scaffold that rides inside it. `DXMT9_PE_THREAD_SAMPLER`
  (`src/d3d9/d3d9_pe_thread_sampler.hpp`, documented in
  [docs/env/bridge.md](../../docs/env/bridge.md))
  is the exemplar: one sampler thread reads the game thread's PC and costs the
  measured path nothing when unset.
- An inline scope that must stay inline documents its measured cost, or hides
  behind an explicit opt-in env var. `DXMT9_PERF_ENCODE_DRAW_PHASE_SPLIT` exists
  because a timer shipped ungated on a cost nobody had measured.

Measured incidents, three shapes of the same mistake:

| Incident | Shape |
|---|---|
| **PE call-token contract** | `D3D9PePresentCallToken`, ~96 bytes of ordinal / timestamps / a 12-entry caller stack, returned **by value** from the entry note at 118 D3D9 call sites (88 device entry points, 30 child wrappers) and named in the child recorder's virtual interface — for logs only `DXMT9_PE_RECORDER_STATS` reads. |
| **Per-draw debug groups** | A string format, a bridged string allocation, and a push/pop per draw (`2.7 ms/present` on GT2); keep per-draw debug groups out of the hot draw encoder. |
| **Ungated `PerfScope` family** | `4.64 ms/present` (`11.5%` of the frame) against the encode stage wall, after an A/B against frame wall had priced it at `0.3%` — see [docs/env/perf.md](../../docs/env/perf.md). |

How to price one of these is a separate question with its own rules:
[debug_xcode_metal.rules.md](debug_xcode_metal.rules.md) and
[docs/env/perf.md](../../docs/env/perf.md). This
section is only about the structural rule — keep diagnostics out of hot-path
type contracts, so the question of cost never reaches the call site.

## Metal / ObjC++ Runtime

- Keep Objective-C++ and Metal ownership inside unix/provider/runtime modules.
- Presenter owns `CAMetalLayer` / drawable interaction. Queue and encoder code
  may request present encoding but should not make PE-visible layer ownership.
- Command encoding consumes queue-owned `MetalCommandView`,
  `FlatDrawStateView`, `DrawParam` spans, payload spans, and queue-local handles.
  It must not read PE `DeviceState`.
- Resource lifetime is sequence-ID based. Do not free or recycle underlying Metal
  resources before the queue completion waterline reaches their last use.
- **Explicit MRC policy:** `.mm` targets compile without `-fobjc-arc` (MRC). Do
  not mix raw `(void*)` casts with ARC `(__bridge ...)` annotations in the same
  file or expression, and do not add unused ARC helper macros; centralize
  ObjC handle bridging and `(__bridge ...)` casts inside
  `src/dxmt9/metal_base/dxmt9_metal_direct.hpp`.
- **RAII over raw `void*`:** do not add raw `void*` members owning retained
  Objective-C objects with manual destructor `release` calls; wrap new ObjC++
  ownership in `dxmt9::metal_base::ObjCRef<Tag>` / `SharedObjC<Tag>`
  (`src/dxmt9/metal_base/dxmt9_objc_handle.hpp`) and use `dxmt9::metal_base`
  value types (`src/dxmt9/metal_base/dxmt9_metal_types.hpp`). Legacy `WMT::*`
  handles and `WMT*` C types are retired and banned across `src/`,
  `include/`, and `tests/`.
- **Thin ObjC++ surface:** avoid defining Objective-C classes
  (`@interface`/`@implementation`) in the runtime; keep pure logic in C++
  translation units.
- **`@autoreleasepool` and `@available`:** scope ObjC object creation,
  enumeration, and entry boundaries in `@autoreleasepool`; guard macOS 26 /
  Metal 4 APIs with `@available(macOS 26.0, *)`.
- **Thread-safe lazy initialization:** use C++ function-local `static const`
  (magic statics) for one-time environment/flag reads, never non-atomic global
  `bool` init flags.
- **Explicit framework `#import`:** `.mm` files that directly call Metal,
  Foundation, or QuartzCore APIs should `#import` the required framework headers
  directly instead of relying on transitive includes.

## Meson And Build Files

- Keep target ownership narrow: util, D3D9 frontend, dxmt9 runtime, winemetal
  bridge, unix provider, tests.
- Prefer Meson target/dependency declarations over ad-hoc shell steps.
- Add new tests to `tests/meson.build` with stable names beginning with
  `dxmt9-` unless they are intentionally external launcher scripts.
- Generated headers/sources should be represented as Meson `custom_target`s with
  explicit inputs, outputs, and `depend_files`.
- Cross-file paths should remain predictable and reviewable. Avoid baking local
  machine paths into new cross files unless the existing file already does so and
  there is no portable alternative.

## Tests And Verification

Use [test.rules.md](test.rules.md) for test selection, replay, temporal
checks and performance investigations. Keep the following layout constraints.

- For normal implementation changes, run the smallest relevant Meson test target:
  for example `dxmt9-core-spec`, `dxmt9-state-draw-transform-spec`,
  `dxmt9-shader-transform-spec`, `dxmt9-chunk-record-validation-spec`, or
  `dxmt9-resource-hazard-spec`.
- For queue, resource lifetime, present latency, encoder lifecycle, or query
  sequencing changes, run `meson test -C build --suite tla` (or `bash scripts/check/verify_tla.sh`; `dxmt9-verify-tla-inventory` checks inventory/tables only).
- For shader translator changes, add source-contract tests before relying on
  runtime pixel probes.
- For bridge/wire-format changes, update layout/import tests before changing
  replay behavior.
- Runtime Wine conformance and experiments are evidence layers, not substitutes
  for deterministic unit or fake-backend tests.

### Test Layout, Boundaries, And Naming

- **Directory topology (`tests/`):** `tests/native/` mirrors `src/` domains 1:1
  — `pe`, `bridge`, `core`, `shader`, `resources`, `pipeline`, `present`,
  `metal`, and `observability` (`tracing` + `observations` + `perf`), alongside
  shared `support/` (no `main()`) and `smoke/` (`dxmt9-smoke`). Python harness
  tests (`tests/scripts/test_*.py`) and static/manifest audits live in
  `tests/scripts/meson.build`; root `tests/meson.build` remains a concise
  router.
- **Domain boundaries (enforced by `audit_code_style.py`):**
  - Do not put `.mm`/`.m` files or Apple/Metal framework imports in
    `tests/native/{pe,bridge,core,support}/`, or Apple/Metal framework imports in
    any `.cpp` test.
  - Keep `tests/native/pe/` free of `src/dxmt9/` and `src/d3d9/{core,provider}/`
    includes, `tests/native/shader/` free of `d3d9/` and `winemetal/` includes,
    `tests/native/{resources,pipeline,present}/` free of PE includes, and
    `tests/native/{pipeline,present}/` (plus `.cpp` files in `observability/`)
    free of `metal/` includes.
  - `*_internal.hpp` headers may only be included from their matching test domain
    (`observability/` may include `tracing/`, `observations/`, and `perf/` internal
    headers; `support/` only `core/` and `perf/`; `bridge/` only `provider/`).
  - Do not use relative `../` includes anywhere in `tests/` or `benchmarks/`
    (define downward `include_directories()` in Meson or `-I` for standalone
    Wine fixtures).
  - Keep a single `README.md` per domain directory (no duplicate `AGENTS.md`
    copies).

### Non-`src/` Top-Level Directory Boundaries

| Directory | Owns | Dependency & Hygiene Contract |
|---|---|---|
| `formal/` (`R-VERIF-41.2`) | Executable Lean 4 (`lean/Dxmt9*` proof/oracle/validator suites + `Dxmt9Semantics/Codegen/`), domain-partitioned TLA+ (`tla/{<domain>/,generated/,MANIFEST.toml}`), `MANIFEST.toml` SSOT, `specs/`, `generator/`, `prove.py`. | Dev/test-only; never linked into runtime DLL/SO binaries. `formal/generator/` emits checked-in `src/{d3d9/{pe,wire},dxmt9/{metal_base,metal,shader,tracing},util/config}/generated/*.generated.hpp` (`d3d9/{pe,wire}/generated/` and `util/config/generated/` stay PE-safe and Metal-free) and `formal/tla/generated/`. |
| `tests/` | Domain unit/PBT/GPU specs (`native/<domain>/`), shader corpus (`shader_runner/`), PE conformance (`conformance/`), Wine smoke (`integration/`), Python harness specs (`scripts/`), and `verification/{seeds,property,fuzz,hunt}/` (`R-VERIF-41.4`). | Never included by `src/` or `benchmarks/` (`src/` must never depend on `tests/`). Every `tests/native/*/*_spec.{cpp,mm}` and `tests/scripts/test_*.py` must be registered in `tests/**/meson.build`. |
| `benchmarks/` | Release/O3 microbenchmarks (`dxmt9-bench`), frozen V2 stress seeds, and shared wire oracle header (`direct_wire_reference.hpp`). | May depend downward on `include/`, `src/` internal headers via Meson, and export `dxmt9_benchmarks_inc` to `tests/`; must never `../tests/`-include into `tests/`. |
| `tools/` | Standalone developer utilities and probes (`dxmt9_thread_cpu.cpp`, `caps_dump.c`, `dump_winemetal_shader.cpp`). | No test harnesses and no game-specific shims/DLL stubs. |
| `experiments/` | Wild-run app catalogue (`CATALOGUE.toml`), existing 8-stage experiment harness (`specs/experiments/harness/`), fixtures (`apps/`), launchers (`launchers/`), app shims (`shims/`), and analysis queries (`analysis/`). | Invokes `scripts/` tooling; `tests/` and `src/` must never hardcode `../../../experiments/` relative includes. |
| `scripts/` | Build/audit/runner/analysis automation grouped by domain (`codegen/` for Wine bridge ABI only, `check/`, `build_apps/`, `run_apps/`, `run_suites/`, `perf/`, `tracing/`, `wine/`, `install/`, `tools/`, plus thin `verify/` facade paired with `.mise.toml` `verify:*` tasks). | Unit tests belong in `tests/scripts/test_*.py`, never inside `scripts/`. Do not introduce a second top-level `harness/` directory (`R-VERIF-41.6`). |
- **Test file naming:**
  - CPU unit/contract specs: `<topic>_spec.cpp`
  - CPU property (PBT) specs: `<topic>_prop_spec.cpp`
  - Metal GPU oracle/execution specs: `<topic>_gpu_spec.mm` / `<topic>_prop_gpu_spec.mm`
    (all `.mm` `_spec` files use the `_gpu_spec.mm` suffix, enforced by `audit_code_style.py`)
  - Shared helpers/fixtures & standalone audit driver binaries: `<domain>_fixtures.hpp` or
    `<topic>_helper.{hpp,cpp,mm}` (never `_spec`; dedicated helper executables under
    `tests/native/shader/` such as `agx_case_emitter.cpp` / `agx_archive_compile.mm` /
    `shader_air_batch_gate*.{cpp,mm}` are documented in `tests/native/shader/README.md`)
  - Python script tests: `tests/scripts/test_<subject>.py`
  - Never introduce `wmt_*` prefixes in test filenames.
- **Meson `suite:` 2-axis tagging & target names:** Every `test()` declares
  `suite: ['<domain>', '<tier>']` where `<domain>` matches the domain directory
  (`smoke`, `pe`, `bridge`, `core`, `shader`, `resources`, `pipeline`, `present`,
  `metal`, `observability`, `ephyra`, `shader-corpus`, `scripts`, `tla`) and
  `<tier>` is `'cpu'`, `'gpu'`, or `'audits'` (audits keep `'scripts'` as well so
  `--suite scripts` remains comprehensive; GPU shader corpus cases keep
  `'shader-corpus'`/`'shader-corpus-direct-wire'`). Preserve existing `dxmt9-*`
  test target names for backwards compatibility.

## License And Reference Policy

- dxmt9 project code is licensed under **GNU LGPL v2.1 or later**
  (`LGPL-2.1-or-later`), aligned with Wine (`COPYING.LIB`).
- Third-party vendored subprojects (`subprojects/applegpu`,
  `subprojects/perfetto`) keep their own upstream `LICENSE` and `NOTICE.dxmt9`
  files intact.
- External reference repositories (Wine, DXVK/D9VK, DXMT) must carry clear
  provenance and compatible license attribution whenever material is adapted;
  do not import GPL-only (non-LGPL) or proprietary code into dxmt9.

## Review Checklist

Before finishing a code change, check:

- Does the change preserve PE/unix/Metal ownership boundaries?
- Does the code respect its C17 / Safe C++23 tier (no exceptions crossing COM/C
  ABI, no `std::ranges` or wide `std::variant` dispatch in Tier 1 hot loops)?
- Are mutually exclusive states and outcomes modeled as ADTs (sum types with
  exhaustive `std::visit` / `-Wswitch` and strong value types) rather than
  loosely coupled booleans or sentinel values?
- Are conversions explicit (`explicit operator bool()`, single-arg ctors),
  tabs absent, and shared internal helpers declared in headers rather than
  ad-hoc forward declarations?
- For ObjC++ changes, are MRC casts consistent, retained ObjC handles wrapped in
  RAII, and lazy env reads thread-safe?
- Did hot-path data stay flat, owned, and bounded?
- Are borrowed spans consumed immediately or copied into owned storage?
- Are sequence IDs, frame tokens, retained handles, and deferred destruction still
  respected?
- Is there focused deterministic test coverage for the changed behavior?
- Did `git diff --check` pass?
