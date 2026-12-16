# Aurora Silicon (`mesa` AGX3B/Borealis & `gpubench`) Research Notes

Snapshot date: `2026-12-14`

Sources:
- [`aurora-silicon/mesa`](https://github.com/aurora-silicon/mesa) (branch `aurora-wip`: `src/asahi/compiler`, `src/asahi/vulkan` Borealis, `src/kosmickrisp`)
- [`aurora-silicon/gpubench`](https://github.com/aurora-silicon/gpubench) (`suite/FAIRNESS.md`, `suite/README.md`, `suite/plan-metal-refs.txt`, `suite/plan-rebind.txt`, `suite/metal/`, `records/`)

Sibling research notes:
- [apple-gpu-g13-isa.md](apple-gpu-g13-isa.md) (Apple G13 ISA model and offline Metal disassembly)
- [shader-translation-asahi-agx.md](shader-translation-asahi-agx.md) (Asahi Mesa compiler pipeline and UVS/varying layout)
- [metal-render-pass-lifecycle.md](metal-render-pass-lifecycle.md) (Metal TBDR render-pass lifecycle and split causes)
- [boundary-benchmarks.md](boundary-benchmarks.md) (dxmt9 boundary-isolated benchmarking B1–B6)

---

## Scope, Ownership, and License Boundary

Aurora Silicon builds native Linux and Windows 11 ARM64 bring-up stacks directly on Apple Silicon hardware (`m1n1`/`aura` EL2 hypervisor, custom `linux` DRM/kernel drivers, `Glass` WDDM drivers, and Mesa's `asahi`/Borealis user-mode drivers). By contrast, `dxmt9` runs inside Wine on macOS on top of Apple's Metal 4 runtime and `MTL4Compiler`, where Apple's kernel driver, firmware, and GPU compiler backend are opaque.

No driver or kernel code from `aurora-silicon` can be dropped into `dxmt9`. Its value is strictly analytical and methodological:

| Repository / Component | License | Role in `aurora-silicon` | Value for `dxmt9` | Reuse Policy |
|---|---|---|---|---|
| `mesa` (`aurora-wip`: `src/asahi/compiler`, `src/asahi/vulkan` Borealis) | MIT (Mesa / Asahi) | M1–M5 (AGX2/AGX3B, G13–G18) shader compiler & Vulkan driver | **High (analytical)**: exposes M3/M4/M5 occupancy cliffs, fragment preamble caps, control-flow sinking, cross-CB render-pass packing, and barrier narrowing patterns | Architecture/heuristic study only; `dxmt9` emits MSL & Direct AIR, not AGX machine code |
| `mesa` (`src/kosmickrisp`) | MIT (Mesa) | Vulkan-on-Metal portability driver | **Low in this fork**: recent commits (`1416e2a5`, `a3828c34`, `f8069bb2`, `674c54fd`) mirror upstream Mesa `main` | Reference upstream Mesa directly for KosmicKrisp patterns |
| `gpubench` (`suite/metal/`, `records/`) | **GPL-2.0** | Cross-API Vulkan / Metal / GL / D3D11 / D3D12 GPU microbenchmark suite & hardware records (`m1-max`, `m4-max`, `m5-pro`, `neo`) | **High (methodology)**: unbiased Metal vs Vulkan timing discipline, depth-normalized queue tests, TBDR/barrier micro-workloads, and M4/M5 reference records | **Clean-room only (`GPL-2.0`)**: never copy code or shaders into `dxmt9`; adopt methodology and workload design ideas only |
| `Glass`, `linux`, `aura`, `mu`, `speakerguardd`, `vane`, `mil-hwx-compiler` | Mixed (`MIT`, `GPL-2.0`, `Apache-2.0`, etc.) | Windows WDDM KMD/UMD, Linux kernel/DRM, EL2 bootloader, UEFI, speaker safety, ANE compiler | **Out of scope** | Not applicable to macOS Metal translation |

---

## Part 1 — `aurora-silicon/mesa` (`aurora-wip`): M3–M5 AGX3B Compiler & Borealis Insights

Upstream Asahi research in [shader-translation-asahi-agx.md](shader-translation-asahi-agx.md) primarily explains G13 (M1) behavior. Active work on `aurora-silicon/mesa` targets M3/M4/M5 (`AGX3B` / `G15`–`G18`) and highlights several non-obvious hardware sensitivities that still affect `dxmt9` indirectly through `MTL4Compiler` codegen and Metal render-pass encoding.

### 1.1 AGX3B Register Occupancy Cliffs, Split/Remat, and Unhoist (`deb8604b`, `26c697a4`, `ace01b10`)

- **Hardware finding:** On AGX3B (Dynamic Caching GPUs), shader occupancy drops at discrete half-register thresholds (`104`, `112`, `128`, `136`, `144`, `160`, `184` half-registers). Shaders landing just `1..8` half-registers above `<= 144` thresholds (or `1..16` above `> 144`) suffer a sharp occupancy cliff without necessarily spilling.
- **Compiler strategy:** Borealis/Asahi keeps clean low-register and tier-interior shaders untouched (zero compile overhead), and triggers bounded rematerialization / extract-pair splitting (`agx3b_should_try_gfx_split_remat()`) or unhoisted scheduling (`hoist_window = 0` for looping shaders in `105..112` and `129..136`) only inside cliff bands, gated strictly on higher occupancy (`cand_threads > threads`), non-regressing spills/scratch, matching `device_loads`/`shared_loads`, and `<= 3%` instruction growth.
- **`dxmt9` mapping:** While `dxmt9` does not allocate physical AGX registers, `MTL4Compiler` must allocate registers for whatever SSA/AIR or MSL `dxmt9` feeds it. Avoiding unnecessary live-across-branch vectors, narrowing dead components early in `optimizeSsaIr` / `computeIrDemandedLaneMasks` (`src/dxmt9/shader/dxmt9_shader_ssa_opt.cpp`), and keeping Direct AIR emissions compact (`src/dxmt9/shader/dxmt9_shader_air_emitter.cpp`, verified via `scripts/check/audit_shader_agx.py`) reduce the risk of pushing heavy D3D9 SM3.0 shaders across an occupancy cliff.

### 1.2 Fragment Constant-Program Preamble Cap (`ca6ed6bd`)

- **Hardware finding:** AGX3 fragment constant preambles (`cprog`, surfaced in Metal as prolog uniform promotion) require headroom below hardware uniform limits (`500` out of `512` general uniform halves on G17P) to reserve space for spill-heap pointers and blend tail constants (`8` halves). When constant promotion fills `506..512` halves, preamble allocation fails and falls back to an **unpromoted main shader body with register spills**.
- **`dxmt9` mapping:** `dxmt9` already cuts per-invocation `float4 cFloat[256]` stack spills via banked constant uploads (`src/dxmt9/shader/dxmt9_vs_const_banks.hpp` with `ConstBankSliceCache`) and tight runtime ABI lowering (`src/dxmt9/shader/dxmt9_shader_runtime_abi.cpp`). When evaluating future constant-buffer promotion or aggressive uniform preloading on PS 3.0 shaders, reserve constant-register headroom rather than stuffing all 224/256 constant vectors or blend/volatile tails indiscriminately into promoted uniforms.

### 1.3 Bounded Control-Flow ALU Sinking (`974eb77f`)

- **Compiler strategy:** When pure ALU trees depend only on values already live at disjoint branch targets, sinking those expressions past the branch reduces peak live half-registers across control flow (stopping at loop preheaders and preserving operation order and float controls).
- **`dxmt9` mapping:** Directly applicable pattern inside `optimizeSsaIr` (`src/dxmt9/shader/dxmt9_shader_ssa_opt.cpp`): SM3.0 D3D9 bytecode routinely hoists address/specular/fog prep ahead of `if` blocks even when only one arm consumes the result. Sinking single-use pure ops closer to branch consumers reduces peak live temporaries before `MTL4Compiler` runs.

### 1.4 Cross-CB Render-Pass Packing & Barrier Narrowing (`e7b86662`, `9d646f9d`, `f75e6b85`, `c03b07a6`)

- **Empty / barrier-only CB bridging (`e7b86662`):** Borealis's submit-time render-pass packer (`hk_render_pack_runs()`) previously broke render-pass merging whenever an empty or barrier-only command buffer sat between compatible G-buffer passes. Folding head barrier/sync metadata across empty bridges on M5 Pro lifted RDR2 `2560x1440` (`57.5 -> 49.6` full-res passes/frame, `58.18 -> 59.85` FPS).
- **Pure-WAR barrier narrowing (`9d646f9d`):** Write-after-read hazards inside compute streams do not require cache flushes (`hk_dependency_needs_cache_flush()` / `HK_CDM_WAR_EXEC_ONLY`), only execution ordering.
- **Demand-gated pre-raster `SHADER_READ` sync (`f75e6b85`, `c03b07a6`):** Pre-raster vertex memory invalidation is skipped unless shaders actually read external memory (`reads_external_memory`).
- **`dxmt9` mapping:** `dxmt9` encounters analogous pass-splitting risks across DirectWire chunk seams, clear/state-only command chunks, and conservative `CbHazardTracker` (`CbBarrierPlan` / `CbFenceWait`) barriers. Key modules to audit against these invariants:
  - `src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp` (`ChunkPassDag`, `PassDagHints`)
  - `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker`, `CbBarrierPlan`)
  - `src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp` (`MultiSubpassFusionRequest`, `MultiSubpassFusionPlan`)
  - `src/dxmt9/metal/dxmt9_pass_store_elision.hpp` (`predictEagerDsDiscardWithStatus`, `EagerDsElisionPrediction`)

---

## Part 2 — `aurora-silicon/gpubench`: Metal Microbenchmarking Methodology

`gpubench` pairs matching Metal (`suite/metal/main.m`) and Vulkan/GL/D3D workloads across Apple Silicon Macs (`records/m1-max/`, `records/m4-max/`, `records/m5-pro/`, `records/neo/`) to isolate driver submission, TBDR pass splitting, and synchronization costs. **Because `gpubench` is GPL-2.0, `dxmt9` may adopt only its experimental protocol and workload structure—never its source files or shaders.**

### 2.1 Fairness & Measurement Discipline (`suite/FAIRNESS.md`, `suite/README.md`)

1. **Untimed vs. GPU-timestamp passes:** Run throughput timing (`us_per_submit`) in an uninstrumented pass and GPU timestamp collection (`us_per_submit_timed`) in a separate pass, because timestamp capture alters driver scheduling and publication latency.
2. **Equalized total in-flight depth (`N`):**
   - `mode=queue`: 1 `MTLCommandQueue` with a ring of `N` in-flight command buffers (waiting before submitting slot `k - N`).
   - `mode=queues`: `N` independent queues on `N` threads, each keeping 1 submission in flight, isolating multi-queue contention from single-queue depth.
3. **Explicit non-comparable pairs (`suite/plan-metal-refs.txt`):** Avoid comparing API counters when the underlying API semantics diverge (e.g., Metal binary-archive PSO specialization vs D3D draw+compile vs GLSL parse/link; `MTLBlitCommandEncoder generateMipmaps` vs D3D12 multi-pass mip generation).
4. **Poison-before-verify:** Target outputs are poisoned before dispatch/draw and checked against a CPU reference so optimizations cannot hide skipped work or stale contents.

### 2.2 Workloads Relevant to `dxmt9` B4 / B5 Probes

Extending `dxmt9`'s isolated benchmark surface in [boundary-benchmarks.md](boundary-benchmarks.md), these three `gpubench` patterns directly exercise Metal TBDR failure modes relevant to D3D9 workloads (3DMark05/06, SFIV, S.T.A.L.K.E.R. CoP):

| `gpubench` Case | Workload Shape | Hardware / Driver Behavior Isolated | Corresponding `dxmt9` Surface |
|---|---|---|---|
| `render.gbuf_opaque` | 4-MRT + `D32_SFLOAT` across `1..16` consecutive `LOAD_OP_LOAD` passes, masked `textureGrad` `.rg`/`.r`/`.rgb` reads, branch + post-branch repeated op | Multi-pass G-buffer pass-split penalty (`us_per_pass`), narrow texture return unpacking, cross-branch expression cost | DirectWire pass merging + `dxmt9_shader_ssa_opt.cpp` (`optimizeSsaIr`, `computeIrDemandedLaneMasks`) |
| `render.depth_clear_load` | `1..12` `D32F`/`D16` targets cleared to `1.0`, followed by depth-only `LOAD_OP_LOAD` quadrant draws (`same_cb`, `multi_cb`, `clear_op` baseline) | Driver tracked depth clear-value load elision (`z_load=0`) inside one CB vs across separate CBs | `dxmt9_pass_store_elision.hpp`, `dxmt9_chunk_pass_dag.hpp`, `dxmt9_direct_metal_pass.mm` |
| `render.disjoint_att_barriers` | `4..32` consecutive passes on disjoint `RGBA8` attachments separated by color barriers (`disjoint`, `disjoint_uab`, `cdm_feed`) | False-positive barrier stalls across disjoint targets and unnecessary USC/cache invalidations | `dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker`) & `dxmt9_metal4_backend.mm` |

---

## Candidate Follow-Ups for `dxmt9`

| Focus Area | Concrete Question / Experiment | Relevant `dxmt9` Files / Symbols | Verification Gate |
|---|---|---|---|
| Control-flow ALU sinking | Does sinking pure single-arm ALU expressions in `optimizeSsaIr` cut register count/spill in heavy SFIV / CoP SM3.0 fragment shaders (`X86_64` / M3+)? | `src/dxmt9/shader/dxmt9_shader_ssa_opt.cpp` (`optimizeSsaIr`) | `dxmt9-shader-ir-opt-prop-spec`, `dxmt9-shader-air-runtime-abi-spec`, Xcode Metal Debugger counters |
| Bridge-seam & empty-chunk packing | Do empty/state-only DirectWire chunks or conservative `CbHazardTracker` WAR barriers split Metal render passes unnecessarily during multi-chunk frames? | `src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp` (`ChunkPassDag`), `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp` (`CbHazardTracker`), `src/dxmt9/metal/dxmt9_pass_store_elision.hpp` | `dxmt9-direct-wire-metal-oracle-spec`, `dxmt9-stage123-v2-fundamental-opt-prop-spec`, `specs/verification/` TLA+ |
| Untimed B4/B5 probes | Add native clean-room B4/B5 micro-probes modeled on disjoint-attachment pass sequences and `LOAD_OP_LOAD` depth reuse (keeping timing passes separate from GPU timestamps). | `docs/research/boundary-benchmarks.md`, `tests/native/metal/` | Matched ABBA native microbench + Instruments/Perfetto trace validation |
