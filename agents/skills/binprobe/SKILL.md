---
name: binprobe
description: Inspect target Windows D3D9 PE binaries and rendering DLLs using fast llvm-objdump/Python COM vtable probing or deep REA/Ghidra decompilation to diagnose missing effects, state mismatches, capability/format fallbacks, and support gaps. Use for target-app binary debugging and D3D9 API support audits.
---

# Target binary D3D9 probing and support audits

Start with a concrete behavioral question (a missing effect, wrong blend/shader
output, capability fallback, or D3D9 API support audit) and the owning PE module
from [`experiments/CATALOGUE.toml`](../../../experiments/CATALOGUE.toml).
Run commands from the repository root and Python through `scripts/run_python.sh`.

Use the two-tier workflow below: reach for **Tier 1** first (seconds, zero
decompiler startup) to locate the owning DLL, strings/RTTI, vtables, FourCCs,
and COM call sites; escalate to **Tier 2** (`rea` + Ghidra) only when control
flow, struct layouts, or multi-branch capability checks require decompilation.

## Choose the route

| Question | Route | Read before using |
|---|---|---|
| Is the binary packed, which DLL owns D3D9, and what FourCCs/imports exist? | Tier 1 `preflight` | [Fast probe recipe](references/fast-probe.md) |
| Which D3D9 calls draw a missing or misrendered effect? | Tier 1 `xref` + `vtable` + `disasm` + runtime shader dump | [Fast probe recipe](references/fast-probe.md), [D3D9 vtables](references/d3d9-vtables.md) |
| What COM method or enum does an indirect call offset (`+0x...`) mean? | Tier 1 `decode-slot` / vtable reference | [D3D9 vtables](references/d3d9-vtables.md) |
| Which D3D9 caps, formats, states, or queries does a target title actually rely on vs dxmt9? | Systematic support audit (`preflight` + `scan-d3d9` + runtime correlation) | [Support audit recipe](references/support-audit.md) |
| How does a large multi-branch caps/vendor check or renderer selector work? | Tier 2 `rea` + Ghidra decompilation | [REA rules](../../rules/debug_rea.rules.md) |

## Run and qualify

1. **Identify the owning module.** Do not stop at a thin launcher EXE when a
   separate renderer DLL (for example `xrRender_R2.dll`) owns the D3D9 calls.
   Run `preflight` first to record format, architecture, image base, SHA-256,
   section entropy (packing check), D3D/D3DX imports, and FourCC literals.
2. **Bound the static probe.** Follow string/RTTI/vtable xrefs into the narrow
   VA range that owns the behavior. Remember that indirect COM slot heuristics
   are candidates until confirmed by the receiver object, surrounding pushes,
   and interface type (32-bit x86 `+4*slot` vs 64-bit x64 `+8*slot`).
3. **Correlate statically found paths with runtime evidence.** Static
   reachability never proves a branch executed or how often it ran. Cross-check
   against `DXMT9_DUMP_SHADER_DIR`, `DXMT9_PERF_PSO_CACHE_DIAGNOSTICS=1`,
   `DXMT9_SHADER_AIR_BACKEND=0` A/B, `dxmt9-bridge-perf-opcodes`, screenshots, or
   [gputrace](../gputrace/SKILL.md) / [cputrace](../cputrace/SKILL.md).
4. **Lock findings into dxmt9 tests.** Convert confirmed bugs or missing paths
   into minimal native unit tests or Metal 4 GPU oracle regression tests under
   `tests/native/`. Follow [rendering verification rules](../../rules/verification_rendering.rules.md)
   for stateful rendering changes.
5. **Respect license and provenance boundaries.** Target disassembly and
   decompiled pseudocode are behavioral evidence only — never copy proprietary
   or incompatible-license code into dxmt9 (see [codebase conventions](../../rules/codebase_conventions.rules.md)).
   Keep raw dumps under ignored `experiments/output/rea/` or scratch paths.

## Local inspection helper

- [scripts/probe_pe_d3d9.py](scripts/probe_pe_d3d9.py): zero-dependency PE32/PE32+
  helper supporting `preflight`, `xref`, `vtable`, `disasm`, `scan-d3d9`, and
  `decode-slot`, using `llvm-objdump` (`$LLVM_OBJDUMP` or `llvm-mingw/bin`).
  Unit-tested via `meson test -C build dxmt9-binprobe-pe-d3d9-spec`.
