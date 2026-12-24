# AGENTS.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

dxmt9 is a Wine / D3D9-to-Metal translation layer for macOS. It translates
Direct3D 9 calls from apps running under Wine directly into Metal, with no
Vulkan middle layer. See `docs/build.md` for full prerequisites, build, and
install instructions (`README.md` is the user-facing overview); this file is
the orientation layer for agents.

## Read these first

This repo carries detailed, long-lived rules. Consult the relevant one before
touching that surface — they encode hard-won constraints, not suggestions:

| Rule file | When it applies |
|---|---|
| `agents/rules/codebase_conventions.rules.md` (`codebase_shader`) | Any implementation change — PE/unix/Metal boundary, hot-path DOD shape, emitted MSL/AIR/AGX shader hot-path rules, span ownership, formatting. |
| `agents/rules/build.rules.md` | Driving builds — build-dir naming contract, install_name fixup gotcha, ABI lockstep; full guide in `docs/build.md`. |
| `docs/env/index.md` | Any `DXMT*` / `DXMT9*` runtime knob (master list). |
| `agents/rules/debug_xcode_metal.rules.md` | Xcode Metal Debugger: capture-layer, resource, validation and replay-counter constraints. Workflow: `agents/skills/gputrace/SKILL.md`. |
| `agents/rules/experiment_3dmark.rules.md` | Running and qualifying 3DMark05/06 scene, CPU, HDR, and result-artifact lanes. |
| `agents/rules/experiment_sfiv.rules.md` | Running and qualifying the Street Fighter IV benchmark lane. |
| `agents/rules/formal.rules.md` (`formal_proven`, `formal_temporal`) | First-class formal modeling (`R-VERIF-41`): `specs/ -> formal/ -> src/ -> tests/`, `generator` ↔ `generated`, Lean 4 theorem proving/reflection, TLA+/TLC temporal models. |
| `agents/rules/verification.rules.md` (`verification_rendering`, `verification_shader`) | Formal-bound verification (`@formal-binding`, differential oracles, Ephyra fuzzing, cost/temporal hunting), stateful rendering promotion gates, and shader/AGX/AIR verification. |
| `agents/rules/test.rules.md` | Traditional unit, GPU, conformance, integration tests and profiler-first performance triage. |
| `agents/rules/test_wild.rules.md` | Running against real D3D9 binaries under Wine (runtime selection — must use Sikarugir/symbol-exposing `winemac.so`). Workflow: `agents/skills/wine-prefix/SKILL.md`. |
| `agents/rules/debug_rea.rules.md` | Inspecting target app binaries to understand D3D9 usage, control flow, and compatibility assumptions; provider setup and evidence workflow. Workflow: `agents/skills/binprobe/SKILL.md`. |
| `agents/rules/trace_perfetto.rules.md` | Capturing or interpreting Perfetto performance traces; evidence qualification and platform limits. Workflows: `agents/skills/cputrace/SKILL.md` and `agents/skills/gputrace/SKILL.md`. |
| `agents/rules/trace_xctrace.rules.md` | **Profiler-first bottleneck triage**: prefer `xcrun xctrace` (`Time Profiler`/`System Trace`) before adding custom hot-path timers or C-ABI probes; bounded recording and TOC/schema export. |
| `agents/rules/trace_instruments.rules.md` | Measurement interpretation: Time Profiler, Processor Trace support, thread states, symbols and CPU/GPU attribution. |
| `agents/rules/documentation*.rules.md` | Writing docs/specs/rules (English-only for rules/specs; AGENTS.md vs rules vs specs decision flow). |
| `agents/rules/codebase_git.rules.md` | Commit message format and code-level vs `log.md` ADR rationale boundary. |
| `specs/gap.md`, `specs/<domain>/gap.md`, `specs/d3d9/gap_d3d9.md`, `specs/tests/gap_d3d9_wine_test.md` | Implementation status / missing evidence before assuming a feature exists. |
| `docs/performance/overview.md` | Performance model, baselines, and shader-codegen findings. |

## Architecture

dxmt9 is **three runtime binaries** split across the Wine PE/unix boundary. This
split is the central design constraint and is enforced by code review:

| Binary | Kind | Built from | Role |
|---|---|---|---|
| `d3d9.dll` | PE DLL | `src/d3d9/pe/` + `src/win32/` | User-facing D3D9 COM surface. Records D3D9 semantics into POD packets; never calls Metal. |
| `winemetal_dxmt9.dll` | PE DLL | `src/winemetal/` | PE bridge. Dispatches `dxmt9c_*` ops and shader/provider calls across `wine_unix_call` into `winemetal_dxmt9.so`. |
| `winemetal_dxmt9.so` | Wine unixlib (Mach-O) | `src/winemetal/unix/` + `src/d3d9/{core,provider}/` + `src/dxmt9/` | Unix-side provider. Replays packets and owns all Metal 4 / Objective-C++ runtime code. |

**Data flow (per draw/state):** the PE side (`src/d3d9/pe/d3d9_pe_*.cpp`,
`d3d9_pe_recorder.hpp`) records D3D9 calls into bounded, pointer-free,
schema-stable chunk records → bridged via `winemetal_dxmt9.dll` (and persistent
shared command/upload/query rings) → `src/d3d9/provider/device_c_direct_wire_ingress.cpp`
replays them on the unix side → `src/dxmt9/metal/` encodes directly into Metal 4
command buffers.

Key boundaries, all enforced (see `codebase_conventions.rules.md`):
- **PE-side code must not call Metal/Objective-C/macOS APIs.** It only records
  and bridges.
- **Cross-boundary records must be POD, bounds-checkable, pointer-free.**
- **Metal/ObjC++ ownership stays in `src/dxmt9/` + `src/winemetal/unix/`.**
- **Resource lifetime is sequence-ID based.** Never free/recycle Metal
  resources before the queue completion waterline passes their last use. The
  concurrent subsystems are formally verified in TLA+ (`specs/verification/`).

Domain layout:
- `src/d3d9/`: `pe/` (PE COM surface, recorder, semantic owner, PE-native StateBlock),
  `core/` (Unix D3D9 resource/swapchain core; test-only COM/state/mock helpers live in `tests/native/support/`),
  `provider/` (Unix C-ABI `dxmt9c_*` entry points, DirectWire ingress, dense slot tables, `DirectWireWarmPinCache`).
- `src/dxmt9/`: `metal_base/` (thin `WMT::*` handles, format conversion, Metal direct helpers),
  `metal/` (Metal 4 DirectWire pass/draw/queue/TBDR/blit/encoder),
  `resources/` (pool, heap manager, static/transient split `MTLResidencySet`, transient arena, dynamic rings),
  `shader/` (D3D9 bytecode decoder, SSA IR, Direct AIR emitter, MSL translator, FFP),
  `pipeline/` (Dual Shader Backend ADT `MslShaderPair`/`AirShaderPair`, `MTL4Compiler` pipeline cache & rolling `.delta.0..3` `MTL4Archive`),
  `present/` (`CAMetalLayer`, macdrv WSI, present policy),
  `perf/` (perf counters, Metal capture, signposts, wait/queue diagnostics),
  `tracing/` (Perfetto session & Metal 4 commit-feedback GPU timeline tracing), `observations/` (shared observation sinks).

### Generated bridge — do not hand-edit

The PE↔unix dispatch tables are **code-generated** from
`include/dxmt9/device_c.h` (the C ABI header) and
`src/winemetal/winemetal_unix_schema.h`, via `scripts/codegen/gen_wine_bridge.py`
+ `extract_device_c_schema.py`, wired as Meson `custom_target`s in `meson.build`.
To change the bridge ABI, edit the **schema/header/generator**, not the
`*.generated.{h,cpp}` outputs under `build*/`. PE and unix sides build in
lockstep — an ABI-hash handshake (`DXMT9_WINEMETAL_CALL_ABI_HASH`) refuses to
attach if they drift.

## Build & test

Full prerequisites (`llvm-mingw`, `uv`, `WINE_ROOT`, etc.) are in
`docs/build.md`.
Toolchain is **Meson + Ninja, C++23 / C17**. The repo keeps four staging build
dirs (the runner scripts and `test_wild.rules.md` expect these exact names):

Python tooling is one uv-owned locked environment. `.python-version` pins the
exact uv-managed Python, `uv.lock` pins packages, and Meson executes Python only
through `scripts/run_python.sh`. mise is optional: when installed it supplies
the pinned uv and project tasks; otherwise the launcher accepts a compatible
PATH uv. The environment is not activated or added to PATH; do not fall back to
a system or Conda interpreter.

| Dir | Cross/native file | Produces |
|---|---|---|
| `build/` | native host | Native unit/spec tests — no Wine, fastest inner loop. |
| `build-x86_64-builtin/` | `cross/x86_64-macos.ini` | `winemetal_dxmt9.so` unix provider for Rosetta Wine64. |
| `build-win32-x64-builtin/` | `cross/x86_64-windows.ini` | 64-bit PE `d3d9.dll` + `winemetal_dxmt9.dll`. |
| `build-win32-x86-builtin/` | `cross/i686-windows.ini` | 32-bit WoW64 PE `d3d9.dll` + `winemetal_dxmt9.dll`. |

```sh
# Native unit/spec tests (the common inner loop):
meson compile -C build
meson test -C build

# Run a single test target by name:
meson test -C build dxmt9-core-device-coverage-spec

# Setup a fresh native build dir if missing:
meson setup build
```

Test target names are stable and prefixed `dxmt9-` (e.g. `dxmt9-core-device-coverage-spec`,
`dxmt9-shader-transform-spec`, `dxmt9-verify-lean-rings`, `dxmt9-verify-lean-formal`,
`dxmt9-verify-lean-semantics`, `dxmt9-ring-lean-differential-spec`,
`dxmt9-state-lean-differential-spec`, `dxmt9-formal-lean-differential-spec`,
`dxmt9-semantics-lean-differential-spec`, `dxmt9-semantics-metal-gpu-oracle-spec`,
`dxmt9-verify-tla-inventory`, `meson test -C build --suite tla`, `dxmt9-smoke`). Pick the smallest relevant target for the
change. For ring changes (`R-VERIF-10`), run `dxmt9-verify-lean-rings` (or
`bash scripts/check/verify_lean_rings.sh`) and `dxmt9-ring-lean-differential-spec`.
For queue / resource-lifetime / present / encoder / query / stateful-pass /
shader-policy changes (`R-VERIF-1`–`6`, `R-VERIF-11`–`16`), run
`dxmt9-verify-lean-formal` (or `bash scripts/check/verify_lean_formal.sh`),
`dxmt9-state-lean-differential-spec` / `dxmt9-formal-lean-differential-spec`,
and `meson test -C build --suite tla` (or `dxmt9-verify-tla-<domain>`; needs `TLA2TOOLS_JAR` set — see README; `dxmt9-verify-tla-inventory` checks manifest/tables only). For D3D9-to-Metal
coordinate / rasterization / shader-lowering / format-swizzle-state semantic
changes (`R-VERIF-18`–`21`), run `dxmt9-verify-lean-semantics` (or
`bash scripts/check/verify_lean_semantics.sh`),
`dxmt9-semantics-lean-differential-spec`, and
`dxmt9-semantics-metal-gpu-oracle-spec`.

Formatting and static checks use `.clang-format`, `.clang-tidy`,
`.editorconfig`, `scripts/check/audit_code_style.py` (`dxmt9-code-style-audit`),
and `scripts/check/run_clang_tidy_diff.py`; do not mass-format unrelated files.
Keep edits scoped to changed lines, build with `warning_level=2` and
`-Ddxmt9_werror=true` (default), and ensure `dxmt9-code-style-audit` and
`git diff --check` pass.

## Tests layout (`tests/`)

- [Test selection](specs/tests/spec.md#evidence-selection) maps each risk to
  its observable evidence. See [tests/README.md](tests/README.md) for suites.
- `tests/native/` — owner-specific unit, property, fake-backend and Metal GPU
  tests. Keep portable predicates independently testable without Wine or Metal.
- `tests/verification/` — formal-bound verification (`seeds/` workload &
  schedule seed builders + reviewed `profiles/`, `property/` Lean↔C++
  differential specs, `fuzz/` opt-in Ephyra Cargo crate + C ABI adapters +
  `MANIFEST.toml` + promoted `fuzz/seeds/`, `hunt/` cost-guided & temporal
  schedule search). Normal Meson runs audit the registries without running
  Rust/Cargo generators.
  Top-level split: `tests/` = deterministic PASS/FAIL correctness gates;
  `benchmarks/` = uninstrumented `-O3 -DNDEBUG` native microbenchmarks;
  `experiments/` = Wine and third-party wild app/benchmark lab.
- `tests/shader_runner/` — `shader_runner_dxmt9` + manifest-driven
  `.shader_test` corpus.
- `tests/conformance/` — Wine-oracle PE D3D9 conformance (Wine tests are
  behavioral oracles only — never copy Wine/LGPL implementation code into the
  project).
- `tests/integration/` — Wine/WSI end-to-end smoke.

## Scripts (`scripts/`)

Grouped by purpose (`scripts/README.md` has the inventory): `codegen/`
(Meson-wired bridge gen), `check/` (audits run as Meson tests), `build_apps/` /
`run_apps/` / `run_suites/` (D3D9 sample, conformance, experiment, and benchmark
runners), `perf/` (3DMark05/Xcode/xctrace perf probes & analyzers), `tracing/`
(Perfetto normalization, consumer qualification, and trace retention), `wine/`
(Wine toolchain & prefix resolution), `install/` (Wine/Heroic prefix setup), and
`tools/` (corpus, packaging, timeout, prefix cleanup). Wild-run experiment
harnesses live under `experiments/` and read `experiments/CATALOGUE.toml`. Release deployment
templates (`install.sh`, `dxmt9.conf`, `README.txt`) live under `packaging/`.

## Local reference checkouts

Sibling read-only reference repos used during this work: `~/workspaces/{dxmt,
d9vk, dxvk, wine, wine-build, wine-build-wow64}`. dxmt9 is licensed under
**GNU LGPL v2.1 or later** (`LGPL-2.1-or-later`, aligned with the Wine
ecosystem). See `codebase_conventions.rules.md` for reference and provenance
policy.
