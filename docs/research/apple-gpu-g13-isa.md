# Apple G13 GPU ISA and Metal Lowering Research Notes

Sources: Dougall Johnson's reverse-engineered Apple G13 GPU Architecture
Reference (`https://github.com/dougallj/applegpu`,
`https://dougallj.github.io/applegpu/docs.html` — `genhtml.py`, `applegpu.py`,
`compiler_explorer.py`, `disassemble.py`), paired with dxmt9's measured shader
codegen findings.

Sibling research notes:
[shader-translation-asahi-agx.md](shader-translation-asahi-agx.md) (Asahi Mesa
compiler pipeline, shader prologs/epilogs, and varying layout) and
[metal-api.md](metal-api.md) (public Metal API and TBDR model).

---

## Scope

This note captures the Apple G13 (M1 / A14) hardware execution model and ISA
documented by `dougallj/applegpu` — vendored solely for native macOS dev/test
disassembly verification under `subprojects/applegpu/` (BSD-3-Clause, pinned in
`subprojects/applegpu/PINNED.md` and never linked into PE or unix runtime
binaries) — and maps those mechanics directly to dxmt9's D3D9-to-MSL
translation choices.

The ownership boundary remains strict:

- dxmt9 emits **MSL source** (`src/dxmt9/dxmt9_shader_metal_ir.cpp`,
  `src/dxmt9/shader/dxmt9_ffp_shaders.cpp`, `src/dxmt9/shader/dxmt9_shader_sources.cpp`) and
  does not emit or patch native AGX machine binaries.
- G13 ISA behavior is therefore an analytical cost model and offline compiler
  inspection aid, not a public Metal ABI guarantee across Apple GPU
  generations.
- Promotion of dxmt9 shader optimizations still requires source/IR tests,
  Xcode GPU encoder counter gates, and multi-axis correctness oracles
  (`specs/d3d9/shader/spec.md`).

---

## Execution Model and Register Architecture

In `dougallj/applegpu` terminology (aligned with Metal Shading Language):

- A CPU *SIMD-lane* corresponds to a Metal **thread**.
- A CPU *thread* corresponds to a Metal **SIMD-group** (**32 threads per
  SIMD-group**).

Each SIMD-group maintains:

- `pc` (program counter),
- `sp` (per-thread stack pointer backed by device memory),
- 32-bit `exec_mask` (one active bit per thread in the SIMD-group),
- Up to **128 general-purpose 32-bit registers** (`r0`..`r127`) per thread,
- Access to **256 uniform 32-bit registers** (`u0`..`u255`) shared across all
  32 threads in the SIMD-group.

```mermaid
flowchart LR
    MSL["dxmt9 emitted MSL\n(vsConsts / psConsts + main)"] --> MC["Apple Metal Compiler\n(xcrun metal / metal-tt)"]
    MC --> PRO["Prolog: _agc.main.constant_program\n(uniform_store -> u0..u255)"]
    MC --> MAIN["Main Shader: _agc.main\n(32-thread SIMD-group)"]
    PRO --> URF["Uniform File\nu0..u255 / u*l, u*h"]
    URF --> MAIN
    MAIN --> GPR["GPR File (r0..r127 / r*l, r*h)\n+ Register Cache (.cache / .discard)"]
    MAIN --> STACK["sp -> Device-Memory Stack\n(stack_store / stack_load + wait)"]
    MAIN --> MEM["Async Memory & Texture\n(device_load / texture_sample -> wait)"]
    MAIN --> OUT["Stage Outputs\n(sample_mask / zs_emit / image_write_block)"]
```

### General-Purpose Registers (`r0`..`r127`) and Occupancy

- Each GPR holds one 32-bit value per thread (`r0`..`r127`) and is also
  addressable as low/high 16-bit halves (`r0l`..`r127l`, `r0h`..`r127h`).
- Contiguous pairs represent 64-bit values (for example, 64-bit device pointers),
  and memory instructions address up to four contiguous 16-bit or 32-bit
  registers encoded by the base register.
- Early registers carry fixed hardware roles: `r0l` tracks the execution mask
  stack and `r1` acts as the link register.
- The hardware allocates a contiguous physical register window `r0..r(N-1)`
  per SIMD-group. Smaller `N` (through scalarized temporaries, narrower live
  ranges, or 16-bit `half` packing when retained by Apple's compiler) allows
  more SIMD-groups to reside in the physical register file simultaneously,
  increasing **occupancy**.

---

## Prolog (`_agc.main.constant_program`) and Uniform Registers (`u0`..`u255`)

Apple's Metal compiler splits compiled shader binaries into a constant prolog
(`_agc.main.constant_program`) and the main program (`_agc.main`):

- The prolog runs uniform setup once for the dispatch/draw and populates shared
  32-bit uniform registers (`u0`..`u255`, also `u0l`..`u255h`) using
  `uniform_store`.
- Uniform registers hold values invariant across all 32 threads in the
  SIMD-group: buffer base addresses, `threads_per_grid`, argument-buffer
  pointers, and promoted constant-buffer slices.
- **dxmt9 implication:** Keeping `vsConsts` / `psConsts` read-only via
  `constant` pointers/references (rather than copying into mutable per-thread
  local arrays) allows Apple's compiler to keep buffer addresses and static
  constant reads in uniform space instead of duplicating 4 KiB per thread in
  private memory.

---

## Stack Pointer (`sp`) and Device-Memory Stack Spills

G13 supports per-thread stack memory in device memory via `stack_adjust`
(`TODO.stack_adjust` in `applegpu.py`), `stack_get_ptr`, `stack_load`, and
`stack_store`.

When a shader exceeds the physical GPR budget or materializes a local array
that cannot be scalarized into registers (such as a dynamically indexed array),
the Metal compiler lowers the array onto the `sp` stack:

- Every write emits `stack_store` to device memory; every indexed read emits
  `stack_load` followed by `wait` scoreboard stalls, plus integer address
  arithmetic.
- **Confirmed dxmt9 incidents:**
  - **SFIV H226 (`agents/rules/codebase_shader.rules.md`):** Materializing
    `float4 cFloat[137]` per fragment invocation caused 5.6 GB/frame of fragment
    buffer writes, ~90% integer ALU, and `Sync Wait Memory` stalls. Moving to
    in-place `psConsts.psFloatConst` reads and hoisted `DEF` locals cut SFIV CB
    GPU p50 from `73 ms` to `2.4 ms`.
  - **3DMark05 GT1 / GT2 H54 & H55
    ([shader-codegen-defselect.01](../performance/shader-codegen/shader-codegen-defselect.01.md),
    [shader-codegen-defselect.02](../performance/shader-codegen/shader-codegen-defselect.02.md)):**
    Shaders combining relative constant addressing (`c[a0.x + k]`) with a
    `DEF` literal previously copied `float4 cFloat[256]` (4,096 B/thread) to
    private stack. Replacing the copy with read-only `constant` aliases and
    nested ternary `DEF` selects eliminated `VS Buffer Device Memory Bytes
    Written` completely (`1,593,314,944 -> 0` on GT1, frame GPU time
    `31.414 -> 4.044 ms` / `-87.13%`; `7,371,414,784 -> 0` on GT2, doubling
    scene FPS `8.84 -> 18.58`).
  - **VS scratch scalarization:** `collectVertexScratchUsage`
    (`src/dxmt9/dxmt9_shader_metal_ir.cpp`) emits scalar registers (`r0`,
    `outTexcoord0`, ...) whenever a vertex shader does not dynamically index
    `r[]` or `outTexcoord[]`, preventing unnecessary stack/array materialization
    and lowering register pressure.

---

## Conditional Execution (`r0l`, `exec_mask`) and Register Cache

### Execution Mask Stack

- Inactive threads preserve their register contents while masked off by
  `exec_mask`.
- `r0l` encodes the per-thread nesting depth (`0` = active; `N > 0` = `N`
  `pop_exec` steps needed to re-enable).
- Control flow updates `r0l` and `exec_mask` via `if_icmp`, `if_fcmp`,
  `else_icmp`, `else_fcmp`, `while_icmp`, `while_fcmp`, and `pop_exec`.
- Whole-SIMD-group branches skip inactive blocks via `jmp_exec_none` and loop
  via `jmp_exec_any`; `break` lowers by writing a stack-depth count to `r0l`
  and executing `pop_exec`.

### Register Cache (`cache` and `discard` Operand Hints)

- G13 places a **register cache** in front of the main GPR file.
- Instruction operands encode `.cache` (retain value in register cache for
  near-term reuse) and `.discard` (invalidate the cached entry after all
  operands are read without writing back to the register file).
- `dougallj/applegpu` documents an important hazard: `.discard` invalidates
  without writeback, so it is generally avoided inside conditional execution
  where inactive threads may still hold un-written-back values in the register
  cache.
- **dxmt9 implication:** Simple conditional assignments (`CMP`, `CND`,
  `DEF`-overlay selects) should remain branchless MSL ternaries / `select()`,
  which lower to `fcmpsel` / `icmpsel` without manipulating `r0l`/`exec_mask` or
  hindering register-cache `.discard` reuse.

---

## Memory Pipeline, Scoreboard (`wait`), and Fragment Writeout ISA

- **Variable-length encoding:** G13 instructions are 2 to 12 bytes in 2-byte
  increments, often using a length bit `L` to omit trailing zero bytes.
- **Asynchronous memory and scoreboard `wait`:** `device_load`, `device_store`,
  `async_load`, `async_store`, `threadgroup_load`, `threadgroup_store`,
  `texture_sample`, `texture_load`, and `image_write_block` execute
  asynchronously and synchronize through explicit `wait` instructions. Long
  `Sync Wait Memory` intervals in Xcode traces indicate shaders stalled at
  `wait` on `device_load` / `stack_load` / `texture_sample`.
- **Special registers (`get_sr`):** System inputs such as
  `thread_position_in_grid` (`sr80`) are read through `get_sr`.
- **Fragment boundary instructions (`sample_mask`, `zs_emit`):**
  - `sample_mask` commits per-sample coverage/discard (MSL `[[sample_mask]]`
    or `discard_fragment`).
  - `zs_emit` writes programmatic depth/stencil (MSL `[[depth(any)]]`).
  - Emitting either output unnecessarily forces late-Z / disables Early-Z and
    Hidden Surface Removal (HSR). Keeping `[[sample_mask]]` and
    `[[depth(any)]]` gated strictly on draw states that actually require
    alpha-test, nontrivial `RS_MULTISAMPLE_MASK`, or shader `oDepth` preserves
    hardware Early-Z/HSR.

---

## ALU, SFU, and FP16 Mapping to D3D9 Lowering

| G13 ISA Mechanism | Representative Mnemonics | D3D9 / MSL Lowering Relevance |
|---|---|---|
| Native output saturation | `.sat` modifier on `fmadd32`/`fadd32`/`fmul32`/unary/int ops | D3D9 `_sat` modifier and SM 1.x `[0, 1]` clamp (`R-CORE-SHADER-2.11`) fuse via MSL `saturate(...)` instead of separate `clamp(x, 0, 1)` chains. |
| Dedicated 16-bit FP pipeline | `fmadd16`, `fadd16`, `fmul16` on `r*l` / `r*h` | Target lowering for D3D9 `_pp` / `specs/d3d9/shader/requirements.md` §3 precision inference; reduces GPR footprint if Apple's compiler preserves `half`. |
| Scalar Special Function Unit (SFU) | `rcp`, `rsqrt`, `rsqrt_special`, `sin_pt_1`, `sin_pt_2`, `log2`, `exp2`, `dfdx`, `dfdy` | D3D9 `RCP`, `RSQ`, `SINCOS` (via `sincos()`), `LOG`, `EXP`, `POW`, `DSX`, `DSY` (`R-CORE-SHADER-2.12`..`2.14`). Scalar SFU on replicated swizzles avoids duplicate per-lane SFU work. |
| Branchless compare-select | `fcmpsel`, `icmpsel` | D3D9 `CMP` / `CND` and `DEF`-overlay relative-read ternary selects without `exec_mask` divergence. |
| 3-input LUT & bitfield ops | `bitop` (truth table), `bfi`, `bfeil`, `extr`, `bitrev`, `popcount`, `intl` | Compact lowering for multi-operand boolean/mask expressions and packed color/attribute math. |
| Multi-register vector memory I/O | `device_load` / `device_store` (`xyzw`) | Contiguous 4-component constant/vertex loads vs scalarized ALU execution. |
| SIMD / quad group & matrix ops | `icmp_ballot`, `fcmp_ballot`, `simd_shuffle*`, `simd_matrix_fmadd16`/`32` | Reference for wave-level operations if ever needed in compute/blit kernels. |

---

## Offline Metal-to-AGX Disassembly Workflow (`subprojects/applegpu/`)

Unlike black-box profiling alone, Apple's Metal framework (`MTLBinaryArchive`)
combined with the pinned `subprojects/applegpu/` disassembler
(`compiler_explorer_tools/metal-archive-extractor.cpp`, `disassemble.py`) lets
dxmt9 inspect the actual AGX machine code emitted for translated and FFP MSL
shaders before running a full `.gputrace` capture.

### Automated Manifest Audit (`meson test`)

The repository wires a manifest-driven AGX verification suite on Apple Silicon
hosts (see `specs/verification/spec.md` and `tests/native/shader/agx/MANIFEST.toml`):

```sh
# Pure-Python upstream pin & manifest parity checks (run anywhere):
meson test -C build dxmt9-applegpu-pin dxmt9-shader-agx-manifest-check dxmt9-test-check-shader-agx-manifest

# Full Metal -> MTLBinaryArchive -> AGX disassembly audit + JSON provenance receipt:
meson test -C build dxmt9-shader-agx-audit
```

### Ad-Hoc Inspection of Dumped MSL or Saved Archives

`xcrun metal-tt` is absent from current default macOS Xcode toolchains, so the
primary M1/Metal 4 workflow compiles MSL to an `MTLBinaryArchive` via Metal API
(`tests/native/shader/agx_archive_compile.mm`) and extracts/disassembles it via
`scripts/check/audit_shader_agx.py`:

```sh
scripts/run_python.sh scripts/check/audit_shader_agx.py \
  --extractor build/subprojects/applegpu/dxmt9-applegpu-archive-extractor \
  --compiler build/tests/native/shader/dxmt9-agx-archive-compile \
  --vs vs_shader.metal --fs fs_shader.metal --dump-asm
```

Saved `.bin` `MTLBinaryArchive` files can also be inspected directly with
`--archive shader.bin --dump-asm`. On Apple Silicon M1 / Metal 4 hosts, the
pinned `28dd80468d4a6c94fa4dac34ed488196f5fedc5f` disassembler decodes all
instructions across dxmt9's smoke/audit shaders with zero `TODO.` / unknown
opcodes.

### What to Check in Disassembly

1. **Zero stack spills:** Confirm the absence of `stack_load`, `stack_store`,
   and stack adjustments (`TODO.stack_adjust` / `stack_get_ptr`) in hot VS/PS
   bodies.
2. **Uniform prolog promotion:** Confirm `vsConsts` / `psConsts` addresses and
   static constant loads land in `_agc.main.constant_program` (`uniform_store`
   into `u*`) rather than per-thread `device_load` loops.
3. **FP16 retention vs widening:** Check whether MSL `half` variables and
   varyings compile to `r*l`/`r*h` with `fmadd16`/`fadd16`/`fmul16` or are
   widened to 32-bit `r*` / `fmadd32`.
4. **Saturate, SFU, and select lowering:** Confirm `saturate()` folds into
   `.sat`, `sincos()` shares range reduction (`sin_pt_1` / `sin_pt_2`), and
   branchless ternaries emit `fcmpsel`/`icmpsel`.
5. **Early-Z / HSR preservation:** Confirm `sample_mask` and `zs_emit` are
   absent from opaque fragment shaders that do not use alpha-test, nontrivial
   `RS_MULTISAMPLE_MASK`, or `oDepth`.

### Caveats

- `dougallj/applegpu` targets G13 (M1) instruction encodings; newer Apple GPU
  families (`G14`/`G15`/`G16`) may introduce encoding differences or extensions
  not covered by G13 tables.
- Disassembly proves **compiler-emitted instruction shape**, not dynamic cache,
  tiling, or memory-bandwidth behavior. Xcode GPU encoder counters and the
  multi-axis correctness oracle in `specs/d3d9/shader/spec.md` remain mandatory
  promotion gates.

---

## References

| Source | Location | Notes |
|---|---|---|
| Apple G13 GPU Architecture Reference (external) | https://dougallj.github.io/applegpu/docs.html | Reverse-engineered M1/G13 ISA reference (`genhtml.py` / `applegpu.py`). |
| `dougallj/applegpu` repository / pinned subproject | https://github.com/dougallj/applegpu (`subprojects/applegpu/PINNED.md`) | Pinned dev/test disassembler (`disassemble.py`, `metal-archive-extractor.cpp`, `metal-compile-tool.m`). |
| Asahi AGX shader research | [shader-translation-asahi-agx.md](shader-translation-asahi-agx.md) | Mesa NIR→AGX compiler pipeline, prologs/epilogs, UVS/varying layout. |
| Shader IR and Translator Spec | [../../specs/d3d9/shader/spec.md](../../specs/d3d9/shader/spec.md) | D3D9→MSL translator contract, perf log, and verification gates. |
| Shader implementation rules | [../../agents/rules/codebase_shader.rules.md](../../agents/rules/codebase_shader.rules.md) | Spill-prevention, Early-Z/HSR, and AGX lowering rules. |
| DEF-overlay copy removal proof | [../performance/shader-codegen/shader-codegen-defselect.01.md](../performance/shader-codegen/shader-codegen-defselect.01.md) | GT1 `VS Buffer Device Memory Bytes Written` `1.59 GiB -> 0` stack-spill proof. |
