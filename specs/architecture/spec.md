---
type: "Spec"
title: "Architecture Spec"
description: "Project-wide DirectWireEncode over Shared-Ring Flat Opcode Stream architecture, memory layout, stream-ordered lifecycle, conditional doorbell, and verification mapping."
tags: [specs, architecture, shared-ring, spec]
---

# Architecture Spec

This document defines the project-wide architecture that satisfies
[`requirements.md`](requirements.md) (`R-ARCH-1.*`–`R-ARCH-8.*`). Prior art
from VMware SVGA3D, Mesa Venus, Android gfxstream ASG, and Chromium GPU Command
Buffer is documented in
[`docs/research/shared-ring-flat-opcode-stream.md`](../../docs/research/shared-ring-flat-opcode-stream.md);
native ARM64 / ARM64EC Metal execution prior art and codebase readiness are
documented in
[`docs/research/arm64-metal-execution-paths.md`](../../docs/research/arm64-metal-execution-paths.md).
Backend-level opcode details and state-machine rules live in
[`specs/backend/direct-wire-encode/spec.md`](../backend/direct-wire-encode/spec.md).

---

## 1. Ownership Map

```mermaid
flowchart TD
    subgraph API["Wine-visible API layers"]
        D7["d3d7 / ddraw shim"]
        D8["d3d8 shim"]
        D9["d3d9 PE frontend: COM ABI + DeviceState"]
    end

    subgraph PE["PE side"]
        VALID["Windows D3D validation: HRESULTs, caps, state blocks, MT entry serialize"]
        DELTA["Dirty-delta state shadow & SPSC SharedCommandRing writer"]
        UMA["SharedUploadRing and SharedConstRing writer, SharedQueryTable reader"]
    end

    subgraph Bridge["winemetal bridge"]
        ABI["Control-plane C ABI: negotiation, conditional doorbell, sync drains"]
    end

    subgraph Shared["Shared low-4GB memory (128B cache-line isolated)"]
        CTRL["D9CSharedQueueProgress (completedSeqId, failStopOrLost, ring descriptors)"]
        RING["SharedCommandRing (16 slots, SPSC consumerSeq/producerSeq)"]
        POOL["SharedUploadRing + SharedConstRing + SharedQueryTable"]
    end

    subgraph Unix["Unix provider"]
        ENCODE["Encode thread: copy-once validate -> DenseDeviceSlotTable -> DirectEncodeState -> Conservative/TBDR -> DirectMetalEncoder"]
        FINISH["Completion / Finish: MTL4CommitFeedback -> completedSeqId & presentCompletedSeqId"]
        PRESENT["Presenter: CAMetalLayer + drawable tokens"]
    end

    subgraph Metal["Metal 4 / Apple Silicon GPU"]
        PSO["MTL4Compiler / MTL4Archive / DSS / Sampler cache"]
        CB["MTL4CommandAllocator + MTL4CommandBuffer (1..N sub-CBs) + MTL4ArgumentTable + MTLResidencySet"]
        GPU["Apple Silicon TBDR GPU"]
    end

    D7 --> D9
    D8 --> D9
    D9 --> VALID --> DELTA --> RING
    DELTA --> UMA --> POOL
    DELTA --> CTRL
    DELTA -.->|"conditional wine_unix_call wake"| ABI --> ENCODE
    CTRL --> ENCODE
    RING -->|"copy-once read + consumerSeq reclaim"| ENCODE
    POOL -->|"zero-copy gpuAddress + offset / blit"| ENCODE
    ENCODE --> PSO --> CB --> GPU --> FINISH
    ENCODE --> PRESENT --> CB
    FINISH -->|"completedSeqId + UMA/allocator/residency/handle reclaim"| CTRL
```

Ownership remains DXMT-shaped: PE owns D3D9 semantics and dirty-delta
filtering; unix owns all Metal/Objective-C state and execution. Wine requires
pointer-free POD layouts across the PE/unix boundary and low-4GB mappings for
32-bit WoW64 guests (`build-win32-x86-builtin`).

---

## 2. Shared-Ring Memory Layout & WoW64 Low-4GB Discipline

To support 32-bit WoW64 prefixes without exhausting sub-4GB virtual address
space (`include/dxmt9/core_low4gb_backing.hpp`), shared PE-visible memory is
strictly bounded and partitioned into three lock-free SPSC regions
(`R-BACK-45.15`, `R-BACK-48.2`–`48.3`):

| Region | Size & Placement | Cache-Line / Access Rules | Reclamation Authority |
|---|---|---|---|
| **Progress Region (`D9CSharedQueueProgress`)** | Fixed low-4GB, `vm_page_size`-aligned | Unix-published `completedSeqId`, `encodedOrdinal`, `lastAdmittedOrdinal`, `deviceEpoch`, `failStopOrLost`, and ring addresses/capacities. | Device teardown. |
| **`SharedCommandRing` (`D9CSharedCommandRingHeader`)** | Fixed low-4GB (16 slots) | 128B cache-line split across immutable header, PE `producerSeq`/`producerPresentOrdinal`, Unix `consumerSleeping`/`consumerSeq`, and GPU `completedPresentOrdinal`/`completedProducerSeq`. Copy-once TOCTOU validated. | **Decode-time (`consumerSeq` advance)** immediately after Encode copies the slot into private scratch. |
| **`SharedUploadRing` (`D9CSharedUploadRingHeader`)** | Bounded low-4GB `MTLStorageModeShared` UMA buffer | Staged and direct dynamic/managed updates and texture subresource uploads. | In-order consumption after CPU copy or GPU completion for deferred reads. |
| **`SharedConstRing` (`D9CSharedConstRingHeader`)** | Bounded GPU-readable low-4GB arena | Float banks and admitted single-copy UP geometry use 256-byte aligned, contiguous slices. | GPU-completed byte cursor constrained by live bank references. |
| **`SharedQueryTable` (`D9CSharedQuerySlot`)** | Fixed low-4GB slot array | Per-slot `activeToken`, `readyGen`, `endSeqId`, `resultValue`, `epoch`, `failed`. Lock-free PE polling against `completedSeqId`. | Query destruction after GPU completion. |
| **Oversized Spill / Fallback** | Bounded dynamic fallback / synchronous call | Payloads exceeding `SharedUploadRing` contiguous capacity spill cleanly so low-4GB pools stay bounded. | Immediate / GPU waterline. |

---

## 3. Flat Opcode Stream & Minimal-Copy Ownership Refinement

Every hot-path command traverses one linear ownership refinement (`R-ARCH-7.8`):

```mermaid
flowchart LR
    S1["PeWriting"] -->|"release seq/offset"| S2["RingPublished"]
    S2 -->|"copy-once to worker scratch + validate"| S3["ConsumerCopiedLocal"]
    S3 -->|"consumerSeq.store(release) reclaims command slot"| S4["Encoding (Metal 4 CB)"]
    S4 -->|"CB commit"| S5["GPUInFlight"]
    S5 -->|"tail CB completion advances completedSeqId"| S6["Completed"]
    S6 -->|"retire UMA slices, allocators, residency & handles"| S7["Reclaimed"]
```

- PE state shadows (`src/d3d9/pe/d3d9_pe_state_shadow.hpp`,
  `src/d3d9/pe/d3d9_pe_const_shadow.hpp`) filter unchanged state before emitting
  packets into the persistent `SharedCommandRing`.

---

## 4. Stream-Ordered Lifecycle (`R-ARCH-6.25`)

To remove synchronous game-thread handle locks and buffer-snapshot captures from
the hot draw path:

1. **Deferred `Release()` (`OP_RELEASE_OBJECT`):** Dropping the last PE COM ref
   emits `OP_RELEASE_OBJECT` (or records `publishedTail`); unix `WireObjectRegistry`
   retains the backend object until `head >= publishedTail` and
   `completedSeqId >= object.lastUsedSeqId`.
2. **Inline `Lock(DISCARD)` (`OP_BUFFER_REBIND`):** Rotating a dynamic VB/IB to a
   new backing emits `OP_BUFFER_REBIND(objectId, generation, backingId, offset, size)`
   directly into the ring so draws before and after the lock observe their exact
   backing in FIFO order without game-thread snapshot capture.
3. **Targeted `Texture`/`Surface` `Lock` drains:** PE records
   `lastReferencedTail` per mutable resource and drains unix only through that
   tail when CPU access depends on prior draws.
4. **Lock-free `Query->GetData()`:** PE stamps `OP_QUERY_ISSUE` with
   `(querySeqId, ringTail)` and reads `D9CSharedQueueProgress::completedSeqId`
   in shared memory without a `wine_unix_call` unless `D3DGETDATA_FLUSH` needs
   to wake an idle consumer or push past `ringTail`.

---

## 5. Concurrency Model, Conditional Doorbell & TOCTOU Defense

### 5.1 Agent Matrix (`R-ARCH-6.1`)

| Agent | Owns | Concurrent With | Must Never |
|---|---|---|---|
| **PE Producer Thread** | D3D9 COM state, `DeviceState`, `SharedCommandRing` write (`producerSeq`), `SharedUploadRing` and `SharedConstRing` writes, conditional wake | Encode thread, Finish path | Mutate already-published ring bytes, write `consumerSeq`, or call Metal. |
| **Unix Encode Thread** | Copy-once decode, `DirectEncodeState`, `DirectMetalEncoder`, `consumerSeq`, `consumerSleeping` | PE producer, Finish path | Trust uncopied command bytes across two reads, allocate on warm heap, or read PE COM memory. |
| **Finish / GPU Completion** | `completedSeqId`, `presentCompletedSeqId`, `D9CSharedQueueProgress`, UMA/allocator/residency/handle retirement | PE producer, Encode thread | Retire `SharedUploadRing` slices, allocators, residency, or deferred handles before `lastUsedSeqId <= completedSeqId`. |
| **Presenter** | `CAMetalLayer` drawable acquisition and tail `Present` | PE producer (latency-capped) | Acquire drawables on non-final sub-CBs. |

### 5.2 Conditional Doorbell & Copy-Once Validation (`R-ARCH-6.24`, `R-BACK-45.17`–`45.18`)

- **Doorbell elision:** Encode consumes while `head < tail`, runs an adaptive
  spin/relax window (default 50–200 µs) when empty, publishes
  `consumerState = SLEEPING` (`seq_cst`), and re-loads `tail` before sleeping.
  PE publishes `tail` (`release` + `seq_cst` fence) and calls
  `wine_unix_call(RING_WAKE)` only when `consumerState == SLEEPING` or at hard
  sync fences (`Present` latency cap, ring-full wait, `Lock` readback, `Reset`,
  teardown).
- **TOCTOU copy-once:** Encode copies `RingPacketHeader` and variable payload
  bytes **once** from shared memory into worker-private scratch before checking
  alignment, arithmetic overflow, `tail - head` / `ringSize - offset` bounds,
  and `kRecordRules`. Any violation enters `DirectEncodeQueue::enterFailStop()`
  and sets `D9CSharedQueueProgress::failStopOrLost = 1`.

---

## 6. Independent Pacing Axes & Bottleneck Classification

```mermaid
flowchart LR
    subgraph CPU["CPU / Boundary Signals"]
        C1["doorbell wakes vs elided wakes"]
        C2["ring occupancy (tail - head) & ring-full waits"]
        C3["SharedUploadRing occupancy, zero-copy hits & spill fallbacks"]
        C4["copy-once decode / encode CPU time"]
    end

    subgraph GPU["GPU / Present Signals"]
        G1["completedSeqId advance"]
        G2["presentCompletedSeqId frame-token spread"]
        G3["encoder splits & PSO/DSS misses"]
        G4["readback & drawable waits"]
    end

    C1 -->|"B2 bridge isolation"| OPT["Boundary Benchmarks"]
    C2 -->|"B1/B3 queue isolation"| OPT
    C3 -->|"WoW64 Low4GBBackingBudget"| OPT
    C4 -->|"DirectMetalEncoder counters"| OPT
    G1 -->|"Query / Reclaim"| OPT
    G2 -->|"Frame latency pacing"| OPT
```

Wait on `presentCompletedSeqId` must never block `head` or `completedSeqId`
progress beyond `presentCompletedSeqId <= completedSeqId` (`R-ARCH-6.8`).

---

## 7. Reference And License Flow

```mermaid
flowchart TD
    DXMT["DXMT / Wine"] --> DXMT_OK["May reference/adapt under LGPL-2.1-or-later provenance"]
    WINE["Wine D3D9 tests (LGPL)"] --> WINE_ORACLE["Behavioral oracle only; no Wine code copy"]
    EXT["SVGA3D / Mesa Venus / gfxstream / Chromium / DXVK"] --> EXT_REF["Architecture & security-model reference only"]
    CLASSIFY{"License check"}
    DXMT_OK --> CLASSIFY
    WINE_ORACLE --> CLASSIFY
    EXT_REF --> CLASSIFY
    CLASSIFY -->|"Behavior"| SPEC["Requirement / test oracle"]
    CLASSIFY -->|"Architecture"| DESIGN["Design rationale"]
    CLASSIFY -->|"Source import"| REJECT["Forbidden unless LGPL-2.1-compatible & reviewed"]
```

---

## 8. Next-Generation Native ARM64 / ARM64EC Architecture (`R-ARCH-8.*`)

dxmt9's currently qualified production baseline runs under Rosetta 2 on
`x86_64` Wine (`agents/rules/test_wild.rules.md`). Anticipating the next-generation
macOS Wine ecosystem transition to native `arm64` hosts using ARM64EC and FEX
(Wine 12 / CrossOver 27+), lower-level transport, ABI, concurrency, and memory
structures are specified under `R-ARCH-8.1`–`R-ARCH-8.7` so migrating to
ARM64EC Wine requires build and runtime qualification rather than a wire or
backend redesign.

```mermaid
flowchart LR
    subgraph App64["64-bit x86_64 App on ARM64EC Wine"]
        X64APP["x86_64 Game + libarm64ecfex.dll"] -->|"ARM64EC thunk"| ECPE["arm64ec PE d3d9.dll + winemetal_dxmt9.dll"]
    end

    subgraph App32["32-bit x86 App on ARM64 WoW64 Wine"]
        X86APP["i386 Game + libwow64fex.dll"] -->|"32-bit PE ABI"| X86PE["i386 PE d3d9.dll + winemetal_dxmt9.dll"]
    end

    subgraph SharedMem["Shared Low-4 GiB POD Rings (Explicit Atomics)"]
        RING64["D9CSharedQueueProgress + SharedCommandRing + SharedUploadRing + SharedConstRing + SharedQueryTable"]
    end

    subgraph UnixARM64["Native arm64 Unix Host"]
        UX["aarch64-unix/winemetal_dxmt9.so"]
        MTL["Native arm64 Metal.framework + AGXMetal + winemac.so"]
    end

    ECPE -->|"__wine_unix_call_funcs"| UX
    X86PE -->|"__wine_unix_call_wow64_funcs"| UX
    ECPE --> RING64
    X86PE --> RING64
    RING64 -->|"acquire/release + seq_cst"| UX
    UX --> MTL
```

### Lower-Level Structural Invariants

| Layer | Design Rule | Owning Surface |
|---|---|---|
| **Memory ordering (`R-ARCH-8.2`)** | Use explicit C11/C++20 `acquire`/`release`/`seq_cst` atomics across shared rings and progress signals; never rely on x86 TSO ordering guarantees. | `include/dxmt9/device_c.h` (`D9CSharedQueueProgress`, `D9CSharedCommandRingHeader`, `D9CSharedUploadRingHeader`, `D9CSharedQuerySlot`), `DirectEncodeQueue` |
| **Preprocessor & intrinsics (`R-ARCH-8.3`)** | Guard x86-only intrinsics and spin-wait pause hints with `!defined(__arm64ec__) && !defined(_M_ARM64EC)` and provide a native ARM64 `yield` fallback. | `src/d3d9/pe/d3d9_pe_device_recorder.cpp` (`D3D9DeviceImpl::TryAcquireStagedDynamicForChild`), shared PE/unix headers |
| **Wire & control-bridge ABI (`R-ARCH-8.4`)** | Keep fixed-width, little-endian, pointer-free POD layouts and one uniform `DXMT9_WINEMETAL_CALL_ABI_HASH` across `x86_64`, `i386`, `arm64ec`, and `arm64`. | `include/dxmt9/device_c.h`, `src/winemetal/winemetal_thunks.hpp`, `scripts/codegen/gen_wine_bridge.py` |
| **Page size & granularity (`R-ARCH-8.6`)** | Align macOS host mappings to `max(16 KiB, vm_page_size)` and Windows-shared pools to `64 KiB` granularity (`max(4 KiB, hostPageSize)` backing for the 4 KiB Control Page). | `src/dxmt9/resources/dxmt9_resource_pool.mm` (`allocateDirectDynamicBuffer`), `src/d3d9/provider/device_c_low4gb_pool.hpp` (`Low4GBBlockPool`) |
| **WoW64 continuity (`R-ARCH-8.5`)** | Export lockstep `__wine_unix_call_funcs` and `__wine_unix_call_wow64_funcs` on `aarch64-unix` and enforce strict sub-4 GiB shared buffers (`Low4GBBackingBudget`). | `src/winemetal/unix/winemetal_unix.cpp`, `include/dxmt9/core_low4gb_backing.hpp` |
| **WSI & Metal ownership (`R-ARCH-8.1`, `R-ARCH-8.7`)** | Keep WSI surface acquisition (`specs/winemetal/spec.md`) and Metal 4 encoding host-architecture neutral; Rosetta-only out-of-process sidecars remain non-default absent `xctrace` bottleneck proof. | `specs/winemetal/spec.md`, `DirectMetalEncoder`, `CommandQueue` |

---

## 9. Source Tree Boundary And Domain Layout

Directory layout must mirror binary ownership and domain boundaries
(`R-ARCH-9.1`–`R-ARCH-9.6`) rather than relying solely on filename prefixes in
large flat directories. `src/winemetal/unix/`, `src/dxmt9/tracing/`, and
`src/dxmt9/observations/` already follow this pattern; the remaining flat trees
under `src/d3d9/` and `src/dxmt9/` converge incrementally toward the acyclic
structure below.

```mermaid
flowchart TD
    UTIL["src/util/ (Bottom-Layer Foundation)"]
    INC["include/dxmt9/ (Public C ABI and Shared Wire Contracts)"]
    D3D9_WIRE["src/d3d9/wire/ (Shared POD Schemas and Format Tables)"]
    D3D9_PE["src/d3d9/pe/ (d3d9.dll Windows PE Frontend)"]
    WIN32["src/win32/ (d3d9.dll PE Entry)"]
    WM_PE["src/winemetal/ (PE Bridge and Marshalling)"]
    D3D9_CORE["src/d3d9/core/ (D3D9 Domain Model)"]
    D3D9_PROV["src/d3d9/provider/ (Unix Provider Ingress)"]
    SHADER["src/dxmt9/shader/ (Pure C++ Shader IR, AIR, MSL, FFP)"]
    RT["src/dxmt9/{encode,resource,pipeline,wsi,runtime,perf,tracing,observations}/"]
    WM_UX["src/winemetal/unix/ (winemetal_dxmt9.so Unixlib)"]

    D3D9_WIRE --> INC
    D3D9_WIRE --> UTIL
    D3D9_PE --> D3D9_WIRE
    D3D9_PE --> INC
    D3D9_PE --> UTIL
    WIN32 --> D3D9_PE
    WM_PE --> INC
    WM_PE --> UTIL
    D3D9_CORE --> INC
    D3D9_CORE --> UTIL
    D3D9_PROV --> D3D9_WIRE
    D3D9_PROV --> D3D9_CORE
    D3D9_PROV --> RT
    SHADER --> INC
    SHADER --> UTIL
    RT --> SHADER
    RT --> D3D9_CORE
    RT --> INC
    RT --> UTIL
    WM_UX --> D3D9_PROV
    WM_UX --> RT
    WM_UX --> SHADER
```

### Target Directory Ownership

| Directory | Owning Binary | Allowed Dependencies | Requirements |
|---|---|---|---|
| `include/dxmt9/` | Shared contract surface | `<stdint.h>` / pure C ABI + explicit cross-boundary POD contracts only; no private `src/dxmt9/` namespace collision | `R-ARCH-9.3` |
| `src/util/` | Shared static foundation | Standard library / OS primitives only; zero upward includes of `core.hpp`, `device_c.h`, or Metal headers | `R-ARCH-9.4` |
| `src/d3d9/pe/` | `d3d9.dll` (PE) | `include/dxmt9/`, `src/d3d9/wire/`, `src/util/`, Win32 PE SDK; never Metal/ObjC or provider internals | `R-ARCH-9.1`, `R-ARCH-9.2` |
| `src/d3d9/wire/` | `d3d9.dll` + `winemetal_dxmt9.so` | `include/dxmt9/`, `src/util/`; pure POD schemas, format tables, and trace records only | `R-ARCH-9.1`, `R-ARCH-9.2` |
| `src/d3d9/provider/` | `winemetal_dxmt9.so` (Unix) | `include/dxmt9/`, `src/d3d9/wire/`, `src/d3d9/core/`, `src/dxmt9/`, `src/util/`; never PE COM wrappers | `R-ARCH-9.1`, `R-ARCH-9.2` |
| `src/d3d9/core/` | `winemetal_dxmt9.so` / native tests | `include/dxmt9/`, `src/util/` (and narrow runtime interfaces); pure D3D9 state/resource semantics | `R-ARCH-9.2`, `R-ARCH-9.3` |
| `src/dxmt9/shader/` | `winemetal_dxmt9.so` / host shader tests | `include/dxmt9/`, `src/util/`; pure C++ only, zero `.mm` or Metal/Apple framework includes | `R-ARCH-9.2`, `R-ARCH-9.5` |
| `src/dxmt9/{encode,resource,pipeline,wsi,runtime,perf,tracing,observations}/` | `winemetal_dxmt9.so` (Unix) | Domain-scoped runtime subsystems plus `src/dxmt9/shader/`, `include/dxmt9/`, `src/util/` | `R-ARCH-9.2`, `R-ARCH-9.3` |
| `src/winemetal/` & `src/winemetal/unix/` | `winemetal_dxmt9.dll` (PE) / `winemetal_dxmt9.so` (Unix) | `src/winemetal/` owns PE bridge & marshalling; `src/winemetal/unix/` owns Wine unixlib dispatch and macOS private API glue | `R-ARCH-9.1`, `R-ARCH-9.4` |
| `src/win32/` | `d3d9.dll` (PE) | `src/d3d9/pe/`, `include/dxmt9/` | `R-ARCH-9.1` |

### Non-`src/` Top-Level Directory Ownership (`R-ARCH-9.7`)

| Directory | Owns | Allowed Dependencies & Constraints |
|---|---|---|
| `tests/` | `native/` (1:1 with `src/` domains + `smoke/`, `support/`), `ephyra/`, `shader_runner/`, `conformance/`, `integration/`, `scripts/`, `fixtures/` | Depends downward on `include/`, `src/`, `benchmarks/` (`dxmt9_benchmarks_inc`); never included by `src/` or `benchmarks/`; zero relative `../` includes; all native `*_spec` and `test_*.py` registered in `tests/**/meson.build` |
| `benchmarks/` | `dxmt9-bench`, `seeds/`, `seed_loader.*`, `direct_wire_reference.hpp` | Depends downward on `include/`, `src/` internal headers via Meson; exports `dxmt9_benchmarks_inc` to `tests/`; zero `../tests/` reverse includes |
| `tools/` | Standalone developer probes (`dxmt9_thread_cpu.cpp`, `dump_winemetal_shader.cpp`, `caps_dump.c`) | No test suites and no per-game compatibility shims |
| `experiments/` | `CATALOGUE.toml`, `apps/` (incl. `tool-*` Win32 helpers), `launchers/`, `shims/`, `analysis/`, `references/` | Invokes `scripts/`; never included via relative `../../../experiments/` paths from `tests/` or `src/` |
| `scripts/` | `codegen/`, `check/`, `build_apps/`, `run_apps/`, `run_suites/`, `perf/`, `tracing/`, `wine/`, `install/`, `tools/`, plus root `run_python.sh` & `bench_compare.sh` | No `test_*.py` files inside `scripts/` (all script tests live in `tests/scripts/`) |

### Completed Source-Tree Migration

Directory reorganization proceeded one cohesive domain at a time so Meson
targets, PE ABI/codegen audits (`scripts/check/audit_d3d9_pe_abi_codegen.py`),
style audits (`scripts/check/audit_code_style.py`), and TLA+ checks stayed green
at every step (`R-ARCH-9.6`):

1. Removed upward includes from `src/util/` (`util_unixcall_marshal.hpp` to the
   winemetal bridge; `util_bmp.hpp` and `util_hash.cpp` decoupled from
   `include/dxmt9/core.hpp`).
2. Extracted pure-C++ shader compilation into `src/dxmt9/shader/` and isolated
   it from `.mm` / Metal headers.
3. Split flat `src/d3d9/` into `pe/`, `wire/`, `provider/`, and `core/` with
   narrow Meson `include_directories`.
4. Partitioned remaining `src/dxmt9/` domains (`metal_base/`, `metal/`,
   `resources/`, `shader/`, `pipeline/`, `present/`, `perf/`, `tracing/`,
   `observations/`) and eliminated the `src/` include-path collision with
   `include/dxmt9/`.

---

## 10. Verification Mapping

| Requirement area | Evidence |
|---|---|
| `R-ARCH-1.*` DXMT ownership | `specs/backend/direct-wire-encode/spec.md`, native ingress/queue tests |
| `R-ARCH-2.*` Shared memory layout | `D9CSharedCommandRingHeader` / `D9CSharedUploadRingHeader` / `D9CSharedConstRingHeader` / `D9CSharedQuerySlot` layout tests, `Low4GBBackingBudget` tests, warm-path zero-alloc tests |
| `R-ARCH-3.*` TOCTOU & fail-stop | Copy-once concurrent-mutation tests, fuzz suite, `DirectEncodeQueue::enterFailStop` tests |
| `R-ARCH-4.*` Provenance | Conformance manifest provenance, `docs/research/shared-ring-flat-opcode-stream.md` license boundary |
| `R-ARCH-5.*`–`6.*` Concurrency & pacing | `SharedCommandRing.tla`, `SharedCommandRingDoorbell.tla`, `SharedUploadRing.tla`, `SharedQueryTable.tla`, `ZeroCopyUmaRingAndRename.tla`, `DenseResourceIdAndSpscQueue.tla`, `Metal4CommandAllocatorAndSync.tla`, `DirectWireEncodeLifecycle.tla`, `ConcurrentProgressSignals.tla`, `PresentFrameLatency.tla`, `ResourceLifetime.tla` (`R-VERIF-2.26`) |
| `R-ARCH-7.*` Minimal-copy & promotion | Boundary-isolated B1–B3 benchmarks (`docs/research/boundary-benchmarks.md`), deterministic GPU oracles, supervised wild Wine gates |
| `R-ARCH-8.*` ARM64 / ARM64EC readiness | Cross-arch POD layout/`DXMT9_WINEMETAL_CALL_ABI_HASH` parity checks, preprocessor/intrinsic hygiene checks, TLA+ weak-ordering/doorbell verification, page-size alignment tests, and future ARM64EC + WoW64 FEX runtime smoke (tracked in [`gap.md`](gap.md)) |
| `R-ARCH-9.*` Source tree & non-`src/` boundaries | Narrow Meson `include_directories` / target ownership (`dxmt9_benchmarks_inc`), `scripts/check/audit_code_style.py` (`audit_file`, `audit_src_meson_files`, `audit_test_boundaries`, `audit_test_registration`), and domain migration tracking in [`gap.md`](gap.md) |
