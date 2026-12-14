---
type: "Spec Requirements"
title: "Architecture Requirements"
description: "Project-wide DirectWireEncode over Shared-Ring Flat Opcode Stream architecture requirements and compatibility contracts."
tags: [specs, architecture, shared-ring, requirements]
---

# Architecture Requirements

This document defines project-wide architecture contracts for dxmt9 under
**DirectWireEncode over Shared-Ring Flat Opcode Stream**
(`docs/research/shared-ring-flat-opcode-stream.md`). Subsystem specs may add
narrower requirements, but they must not contradict these rules. Retired
requirement IDs (`R-ARCH-6.10`–`6.21`, `R-ARCH-7.11`–`7.28`) are listed
explicitly and never reassigned.

---

## 1. DXMT-Shaped Ownership

**R-ARCH-1.1** dxmt9 must preserve the DXMT-shaped ownership split across the
PE/unix boundary:

- PE D3D9 layer owns COM ABI, Windows-visible validation, state shadowing,
  getters, state blocks, and HRESULT policy.
- PE shared-ring writer owns `D3DCREATE_MULTITHREADED` entry serialization,
  dirty-delta filtering, flat 8-byte aligned POD command emission into
  `SharedCommandRing`, zero-copy UMA writes into `SharedUploadRing`, lock-free
  `SharedQueryTable` polling, cursor publication, and conditional doorbell
  wakes (`R-BACK-45.15`–`45.17`, `R-BACK-48.2`).
- `winemetal` bridge owns ABI marshalling only (negotiation, conditional
  doorbell wakes, oversized synchronous fallback, hard sync drains, and WSI
  control).
- Dedicated unix Encode thread owns copy-once TOCTOU validation, lock-free
  dense ID lookup (`DenseDeviceSlotTable`), persistent `DirectEncodeState`,
  `Conservative`/`TBDR` pass lowering (`R-BACK-46.*`), and Metal 4 command
  encoding (`R-BACK-47.*`).
- `CommandQueue` / Finish path owns sequence IDs (`completedSeqId`,
  `presentCompletedSeqId`), GPU-waterline retirement of `SharedUploadRing` UMA
  slices, rename slabs, `MTL4CommandAllocator` slots, deferred
  `MTLResidencySet` removals, and deferred handles (`R-BACK-48.8`), and
  fail-stop broadcast.
- `Presenter` owns drawable acquisition and tail `Present` encoding.

**R-ARCH-1.2** Hot-path D3D9 traffic must preserve deferred execution through
the shared ring. `Set*`, `Draw*`, ordinary `Clear`, and ordinary surface
operations must emit flat opcode packets into shared memory rather than issuing
one Wine PE/unix `wine_unix_call` per D3D9 operation or per chunk.

**R-ARCH-1.3** Intentional divergence from upstream DXMT must be justified by
Wine PE/unix boundary constraints, 32-bit WoW64 address-space limits, ABI
stability, D3D9-specific semantics, or Metal/macOS host constraints, and
documented in [`spec.md`](spec.md).

**R-ARCH-1.4** D3D7 and D3D8 compatibility layers must lower into the D3D9
frontend model before work enters the shared-ring backend architecture. They
must not create a second backend execution architecture.

---

## 2. Data-Oriented Design

**R-ARCH-2.1** Hot-path communication must be expressed as flat, pointer-free
POD command records in `SharedCommandRing`, paired with zero-copy UMA payloads
in `SharedUploadRing`, lock-free query slots in `SharedQueryTable`, and
fixed-capacity worker-owned flat state (`DirectEncodeState`) on the Encode
thread (`R-BACK-45.15`, `R-BACK-48.2`).

**R-ARCH-2.2** Every PE/unix wire packet, progress header, and shared-ring
descriptor must be little-endian, versioned, fixed-layout, bounds-checked, and
pointer-free. Wire payloads must not contain COM pointers, Objective-C object
pointers, unix object pointers, vtables, lambdas, `std::function`,
allocator-owned containers, or process-local pointers.

**R-ARCH-2.3** Hot command traffic must stay compact and separated from
variable upload payloads: state deltas, draw packets, small inline constants,
and lifecycle records flow through `SharedCommandRing`, while `Draw*UP`
geometry, dynamic/managed updates, large constants, and texture subresource
uploads write zero-copy into the GPU-visible UMA `SharedUploadRing` (with
bounded spill/synchronous fallback only above ring capacity, `R-BACK-48.2`–`48.3`).

**R-ARCH-2.4** Shared command bytes written by PE remain writable in the PE
address domain; the unix Encode consumer must copy each command packet once
into consumer-private storage before validation and execution and must never
retain pointers into unvalidated command-ring memory.

**R-ARCH-2.5** Warm-path CPU byte copies are allowed only to write contiguous
POD packets into `SharedCommandRing`, write user-provided D3D9 memory directly
once into `SharedUploadRing` / UMA rename slabs (`R-BACK-48.2`–`48.4`), or
perform the single TOCTOU-safe copy-once read on the Encode thread. Warm-path
per-draw system-heap allocation is forbidden.

**R-ARCH-2.6** Architecture-sensitive performance regressions must be measured by
logical D3D9 operation count, doorbell wake vs. elided-wake counts, ring-full
stalls, `SharedUploadRing` zero-copy hits vs. spill fallbacks, warm-path heap
allocation count, payload bytes, and frame or boundary-isolated CPU timing.

**R-ARCH-2.7** The architecture design must keep an end-to-end render flow from
D3D9 API call through GPU completion and must classify bottlenecks across PE
recording/ring-write, doorbell/wake boundary, copy-once decode/encode, PSO/cache,
GPU execution, presentation, or synchronous readback, with observable counters
for each class.

---

## 3. Boundary Contracts

**R-ARCH-3.1** The PE frontend must expose D3D9-compatible public behavior while
keeping backend execution independent of PE COM object lifetime. Ring packets
must reference objects via generation-qualified `{kind, objectId, generation}`
identities, never COM or unix pointers.

**R-ARCH-3.2** Control-plane `winemetal` bridge calls and shared-memory layouts
(Control Page, `RingPacketHeader`, `D9CCommandChunkNegotiation`,
`D9CSharedQueueProgress`) must remain fixed-width C ABI POD with explicit sizes,
offsets, alignments, and ABI-hash verification.

**R-ARCH-3.3** The unix Encode consumer must reject malformed packet headers,
arithmetic overflows, invalid `OP_WRAP` cursors, out-of-bounds payloads, and
stale object generations before issuing any Metal effect, transitioning to
`DirectEncodeQueue::enterFailStop()` and setting `failStopOrLost = 1`.

**R-ARCH-3.4** Encode code must consume only its single-read local packet copy
and worker-owned `DirectEncodeState` (updated in stream order by state deltas
and `OP_BUFFER_REBIND`). It must never reach back into PE `DeviceState` or PE
COM objects.

**R-ARCH-3.5** GPU-visible execution must preserve D3D9 ordering requirements
while still allowing DXMT-style batching: lazy render-pass open, pending clear
fusion, O(1) active-pass RAW hazard splits, pipeline/depth/sampler cache reuse,
sub-CB chaining, and asynchronous command-buffer completion.

---

## 4. Reference And Provenance Policy

**R-ARCH-4.1** dxmt9 must remain compatible with MIT licensing for project-owned
code. MIT-licensed DXMT code or material may be used only with required MIT
copyright and permission notices preserved.

**R-ARCH-4.2** Wine D3D9 tests may be used as behavioral oracles for Windows D3D9
and Wine runtime compatibility. dxmt9 must not copy Wine implementation code,
wined3d structure, or LGPL-covered source into MIT project code.

**R-ARCH-4.3** External architectures (including DXVK, D9VK, VMware SVGA3D,
Mesa Venus, Android gfxstream ASG, and Chromium GPU Command Buffer) may be
inspected as structural or algorithmic references only. Incompatible source code
must not be copied into dxmt9 unless a separate license review explicitly
approves a compatible import.

**R-ARCH-4.4** Reference-derived findings must be recorded as behavior,
architecture, tests, or benchmarks. Specs must distinguish "behavioral oracle",
"structure reference", and "implementation source".

**R-ARCH-4.5** Conformance tests, shader corpora, expected images, or generated
fixtures imported from external projects must carry provenance and license
metadata before they are committed.

---

## 5. Verification And Merge Readiness

**R-ARCH-5.1** Architecture conformance must be evidenced by native unit/fuzz
tests, Wine PE conformance tests, `shader_runner_dxmt9` readback tests, TLA+
models, boundary-isolated benchmarks, and gap tracking. Runtime readback alone
is not enough for packet, TOCTOU, or state-transform correctness.

**R-ARCH-5.2** The architecture must keep deterministic observer points to prove
conditional doorbell elision, ring occupancy, handle retention, sequence ID
monotonicity, encoder lifecycle, present frame latency, and dual reclamation
without relying on sleeps or wall-clock timing.

**R-ARCH-5.3** DXMT merge compatibility must be reviewed as ownership and
execution-shape compatibility, not source identity. Equivalent dxmt9 modules use
POD flat ring storage and C ABI layouts dictated by the Wine PE/unix boundary
and 32-bit WoW64 limits.

**R-ARCH-5.4** Any architecture requirement that is not implemented or not
evidenced must be tracked in `specs/architecture/gap.md` with the owning
`R-ARCH-*` IDs.

---

## 6. Concurrency Model

**R-ARCH-6.1** The architecture identifies five concurrent agents: the
application/Wine PE producer thread (recording + shared-ring write), the
`winemetal` control/doorbell path, the dedicated unix Encode thread (copy-once
decode + Metal command encoding), the GPU/Finish completion path, and `Presenter`
(plus optional sidecar workers such as asynchronous PSO compilation). Intermediate
Replay workers and parallel partition workers are retired.

**R-ARCH-6.2** Ordinary hot-path submission must be fire-and-forget. `Set*`,
ordinary `Draw*`, ordinary `Clear`, `OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`,
and ordinary queued copy/present work must not wait for GPU completion unless a
ring-full back-pressure limit or D3D9-visible synchronization rule applies.

**R-ARCH-6.3** Explicit synchronization boundaries must be named in the owning
design: `Lock` readbacks, `Texture`/`Surface` `Lock` targeted drains,
`GetData(..., D3DGETDATA_FLUSH)` when Encode has not yet passed the query,
`WaitForVBlank`, present frame-latency gates, shared-ring back-pressure,
reset or lost-device drains, and shutdown.

**R-ARCH-6.4** CPU/GPU lifetime safety must enforce dual reclamation
(`R-BACK-48.8`): `SharedCommandRing` slots (`consumerSeq`) reclaim immediately
upon Encode copy-once decode, while `SharedUploadRing` UMA slices, dynamic
rename slabs, `MTL4CommandAllocator` slots, deferred `MTLResidencySet`
removals, and deferred object releases reclaim only after GPU
`completedSeqId >= lastUsedSeqId`.

**R-ARCH-6.5** All shared rings must be bounded inside WoW64-safe low-4GB
budgets (`Low4GBBackingBudget`): `SharedCommandRing`, `SharedUploadRing`,
`SharedQueryTable`, and bounded present-frame-latency tokens provide
deterministic back-pressure without unbounded memory growth.

**R-ARCH-6.6** Cross-thread shared state must have one writer per 128-byte
Apple Silicon cache line or an explicit atomic/condvar protocol. Producer,
consumer, and GPU-completion atomics in `D9CSharedCommandRingHeader` and
`D9CSharedUploadRingHeader` must reside on distinct 128-byte cache lines.

**R-ARCH-6.7** Concurrency guarantees must be evidenced with TLA+ models,
debug-mode assertions, deterministic observer/TOCTOU tests, or benchmark
counters. Sleeps, wall-clock timing assumptions, and GPU timing alone are not
sufficient proof of ordering, progress, or lifetime safety.

**R-ARCH-6.8** Pacing axes must remain independent across three separately
advancing progress signals:

- `head` — monotonic Hot Opcode Ring byte cursor advanced by the Encode thread
  immediately after copy-once decode; consumed by producer ring-space
  back-pressure;
- `completedSeqId` — advanced by GPU command-buffer tail completion in
  `D9CSharedQueueProgress`; consumed by lock-free `SharedQueryTable` polling,
  readback waits, `SharedUploadRing` slice reclamation, and deferred resource /
  allocator / residency retirement;
- `presentCompletedSeqId` (frame token) — advanced only by present-bearing
  tail command-buffer completion; consumed by `SetMaximumFrameLatency` gates.

Waiting on one signal must not block progress on the others beyond the formal
invariant `presentCompletedSeqId <= completedSeqId`.

**R-ARCH-6.9** Pacing independence must be observable via counters for ring
occupancy, `completedSeqId - presentCompletedSeqId` spread, `SharedUploadRing`
occupancy and zero-copy hits, doorbell wakes vs. elided wakes, and wait time
attributed to each signal separately.

*Retired:* `R-ARCH-6.10` through `R-ARCH-6.21` (retired pre-DirectWire replay
and parallel partition contracts).

**R-ARCH-6.22** Application-thread submission work must stay minimal: state-shadow
delta compression, flat POD packet emission into `SharedCommandRing`, zero-copy
payload write into `SharedUploadRing`, monotonic cursor publication, and
conditional doorbell wake only when `consumerSleeping != 0` or a hard sync
fence requires it.

**R-ARCH-6.23** Each semantic fact (dirty state delta, draw parameters, shader
constants, stream-ordered backing change) must be produced once by PE and
consumed directly by the Encode thread without intermediate re-serialization,
while keeping mandatory unix copy-once TOCTOU validation and Metal lowering
intact.

**R-ARCH-6.24** *(Conditional doorbell and lost-wakeup freedom.)* The producer
and Encode consumer must use an adaptive relax window + `SLEEPING` state flag
with store-then-load (`seq_cst` / release-acquire) barriers so `wine_unix_call`
doorbells are elided whenever the consumer is active and a wake transition can
never miss an incoming `tail` update, proven in TLA+ (`R-VERIF-2.26`).

**R-ARCH-6.25** *(Stream-ordered lifecycle.)* Hot-path draws must not take
synchronous handle-retention locks or capture per-chunk buffer-binding
snapshots on the game thread. Object `Release()` (`OP_RELEASE_OBJECT`), dynamic
`Lock(DISCARD)` backing rotation (`OP_BUFFER_REBIND`), resource `Lock` drains,
and `Query->GetData()` polling must order strictly against ring `tail` and GPU
`completedSeqId`.

---

## 7. Minimal-Copy Policy

This section states the warm-path materialization floor: each unique command
payload reaches `SharedCommandRing` once from PE and private decode storage
once on the Encode thread, while upload data writes zero-copy once into the
GPU-visible `SharedUploadRing` (`R-BACK-48.2`).

**R-ARCH-7.1** A CPU byte copy on the warm draw path is permitted only to: (a)
write contiguous POD packets into `SharedCommandRing`, (b) write user-provided
D3D9 memory directly once into `SharedUploadRing` / UMA dynamic rename slabs,
or (c) perform the single TOCTOU-safe copy-once read on the Encode thread. Any
other per-draw byte copy after warm-up is a regression (`R-ARCH-2.5`).

**R-ARCH-7.2** PE state shadowing (`src/d3d9/pe/d3d9_pe_state_shadow.hpp`) must
filter redundant unchanged state before writing to `SharedCommandRing`;
unchanged state must not be re-emitted unless an explicit full-snapshot
diagnostic flag is set.

**R-ARCH-7.3** Large draw and upload payloads (`Draw*UP` geometry, large
constant blocks, dynamic/managed updates, texture subresource uploads) must
write directly into the GPU-visible UMA `SharedUploadRing` (`R-BACK-48.2`) and
be referenced from `SharedCommandRing` via compact offset/length descriptors.

**R-ARCH-7.4** PE must write flat packets directly into `SharedCommandRing` and
`SharedUploadRing` without assembling intermediate multi-vector chunk blobs.

**R-ARCH-7.5** On unified-memory Apple Silicon devices, Metal 4 transient
uploads written by PE (`SharedUploadRing`, dynamic rename slabs) or by the
Encode thread (constant rings, `TriangleFan` index decomposition) must write
directly into `MTLStorageModeShared | MTLResourceHazardTrackingModeUntracked`
ring allocations gated by `completedSeqId`.

**R-ARCH-7.6** Conformance to this section must be evidenced by per-class copy
and byte counters, `SharedUploadRing` zero-copy hit counters, doorbell wake vs.
elided-wake counts, and warm-path heap-allocation counters (`R-ARCH-2.6`).

**R-ARCH-7.7** Copy/materialization ledger classes must distinguish PE command
ring writes, zero-copy `SharedUploadRing` writes, Encode copy-once validation
reads, and Metal 4 transient uploads, with zero clock or allocation overhead
when disabled.

**R-ARCH-7.8** Encoder-visible work follows the abstract ownership refinement:
`PeWriting -> RingPublished -> ConsumerCopiedLocal -> Encoding -> GPUInFlight ->
Completed -> Reclaimed`. `SharedCommandRing` slots transition to reclaimed
immediately upon `ConsumerCopiedLocal`; `SharedUploadRing` UMA slices, dynamic
rename slabs, `MTL4CommandAllocator` slots, deferred `MTLResidencySet`
removals, and deferred resource releases remain live until
`Completed -> Reclaimed` (`completedSeqId >= lastUsedSeqId`).

**R-ARCH-7.9** The three-ring shared-memory transport must preserve the
pointer-free ABI, effective D3D9 command order, generation-checked dense ID
validation (`R-BACK-48.7`), fail-stop semantics, and completion waterlines.

**R-ARCH-7.10** Qualification of the three-ring Metal 4 UMA baseline requires,
in order: bounded TLA+ proof (`SharedCommandRing.tla`,
`SharedCommandRingDoorbell.tla`, `SharedUploadRing.tla`, `SharedQueryTable.tla`,
`ZeroCopyUmaRingAndRename.tla`, `DenseResourceIdAndSpscQueue.tla`,
`Metal4CommandAllocatorAndSync.tla`), native model/code + wraparound +
concurrent TOCTOU-mutation/fuzz tests, deterministic Metal 4 GPU readback
oracles, supervised wild Wine correctness, and matched observer-off A/B
performance evidence without displaced waits or WoW64 memory regressions.

*Retired:* `R-ARCH-7.11` through `R-ARCH-7.28` (retired pre-shared-ring
materialization contracts).

---

## 8. Next-Generation Native ARM64 / ARM64EC Target Readiness

This section defines lower-level structural contracts so dxmt9 can transition to
next-generation native Apple Silicon Wine runtimes (`ARM64EC` + FEX) without
redesigning the shared-ring transport, bridge ABI, concurrency primitives, or
memory allocators, while keeping Rosetta 2 `x86_64` Wine as the active baseline.

**R-ARCH-8.1** *(PE-ABI and unix-host orthogonality.)* Lower-level transport,
shared-memory layouts, and bridge schemas must treat PE ABI (`x86_64`, `i386`
WoW64, `arm64ec`) and macOS unix host architecture (`x86_64` Rosetta 2, native
`arm64`) as orthogonal axes. Neither PE recording nor unix encoding may assume
host unix architecture equals PE architecture or that host execution runs under
Rosetta 2 x86 TSO.

**R-ARCH-8.2** *(Explicit weak-memory-order discipline.)* Every cross-boundary
shared-memory protocol—including the Control Page (`head`, `tail`,
`consumerState`), conditional doorbell Dekker handshake (`R-ARCH-6.24`),
`D9CSharedQueueProgress`, `D9CSharedQuerySlot`, `D9CSharedUploadRingHeader`,
`D9CSharedCommandRingHeader`, and lock-free epoch/handle caches—must use
explicit C11/C++20 atomic memory orders (`acquire`, `release`, `acq_rel`,
`seq_cst`) and must not rely on implicit x86 TSO store-store or load-load
ordering, so concurrency invariants hold unchanged on weakly ordered native
ARM64 (`arm64ec` PE and `arm64` unix).

**R-ARCH-8.3** *(ARM64EC preprocessor and intrinsic hygiene.)* PE-side and
shared-header code must not treat `defined(__x86_64__)` or `defined(_M_X64)`
alone as proof of an x86 CPU target or x86 intrinsic availability. Because
ARM64EC toolchains define `__x86_64__` / `_M_X64` alongside `__arm64ec__` /
`_M_ARM64EC`, any x86-specific intrinsic, inline assembly, or spin-wait pause
hint (such as `__builtin_ia32_pause()` or `_mm_pause()`) must exclude
`!defined(__arm64ec__) && !defined(_M_ARM64EC)` and provide a native ARM64
(`yield`) or portable fallback.

**R-ARCH-8.4** *(Architecture-invariant wire and bridge ABI.)* Shared-memory
headers (`RingPacketHeader`, Control Page, `D9CShared*`,
`D9CCommandChunkNegotiation`) and generated `dxmt9c_*` control-bridge parameter
structs must remain fixed-width, explicitly aligned, little-endian, pointer-free
POD whose binary layout and `DXMT9_WINEMETAL_CALL_ABI_HASH` are identical across
`x86_64`, `i386`, and `arm64ec` PE builds and `x86_64` and `arm64` unix builds.
Variable-width C types (`long`, `size_t`, raw `void*`, `uintptr_t`) and
compiler-dependent bitfield layouts must not cross the bridge or shared-memory
ABI.

**R-ARCH-8.5** *(32-bit WoW64 continuity under native ARM64 host.)* Transitioning
the unix provider from `x86_64-unix` to native `aarch64-unix` must preserve
first-class 32-bit `i386` WoW64 execution (the majority of D3D9 titles,
executing under `libwow64fex.dll` on ARM64 Wine).
`aarch64-unix/winemetal_dxmt9.so` must export and lockstep-verify both
`__wine_unix_call_funcs` (64-bit / `arm64ec` PE) and
`__wine_unix_call_wow64_funcs` (32-bit `i386` PE), and PE-visible shared regions
must retain strict sub-4 GiB virtual-address budgets (`Low4GBBackingBudget`).

**R-ARCH-8.6** *(Host page-size and allocation-granularity independence.)*
Lower-level shared-memory allocations, ring mappings, UMA direct-mapped dynamic
buffers (`allocateDirectDynamicBuffer`), and low-4 GiB pools (`Low4GBBlockPool`)
must derive macOS host alignment from the runtime host page size (`vm_page_size`
/ `sysconf(_SC_PAGESIZE)`, `16 KiB` on Apple Silicon ARM64) and remain compatible
with Windows `64 KiB` allocation granularity rather than hardcoding `4096` for
macOS host mappings. Logical structures such as the 4 KiB
cache-line-partitioned Control Page must reserve at least
`max(4 KiB, hostPageSize)`.

**R-ARCH-8.7** *(Host-neutral optimization portability.)* Core architectural
optimizations (Shared-Ring flat opcode transport, zero-copy UMA upload rings,
TBDR pass/barrier scheduling, shader IR/PSO compilation, and the Metal 4 native
backend) must remain host-architecture-neutral so they deliver gains on current
Rosetta 2 `x86_64` Wine and carry over without redesign to native ARM64EC Wine.
Rosetta-only out-of-process workarounds (such as an out-of-process ARM64 Metal
sidecar) are non-default and must not reshape core transport contracts unless
`xctrace` evidence (`agents/rules/trace_xctrace.rules.md`) proves
Rosetta-specific encoder/driver overhead is a dominant critical-path
bottleneck.

---

## 9. Source Tree Boundary And Domain Organization

**R-ARCH-9.1** *(Execution-boundary directory separation.)* Source files
compiled into distinct runtime binaries—Windows PE (`d3d9.dll`,
`winemetal_dxmt9.dll`) vs. macOS unix provider (`winemetal_dxmt9.so`)—must
reside in distinct directory subtrees rather than sharing a single flat
directory distinguished only by filename prefixes. Shared pure-POD wire schemas,
format tables, or trace record definitions consumed by both sides must live in
an explicit shared/wire subtree with zero dependency on PE COM or unix/Metal
runtime types.

**R-ARCH-9.2** *(Domain-aligned module subdirectories.)* Major internal domains
with independent ownership or build reuse—the D3D9 frontend (`pe`, `wire`,
`provider`, `core`), the pure-C++ shader compiler stack (`shader`), Metal
command encoding (`encode`), resource/memory management (`resource`),
pipeline/archive caching (`pipeline`), WSI/presenter (`wsi`), runtime/queue
orchestration (`runtime`), and observability (`perf`, `tracing`,
`observations`)—must be organized into domain subdirectories whose ownership
maps cleanly to Meson target definitions rather than accumulating flat
top-level files.

**R-ARCH-9.3** *(Public ABI vs. private implementation include namespace
isolation.)* Public and cross-boundary contract headers under `include/dxmt9/`
must not collide in include-path namespace with private runtime implementation
headers under `src/dxmt9/`. Internal targets must not add `src/` to
`include_directories` to include private `src/dxmt9/` headers via `"dxmt9/..."`
paths; only public ABI and explicit cross-boundary contract headers may be
exposed under `include/dxmt9/`.

**R-ARCH-9.4** *(Acyclic bottom-layer utility boundary.)* `src/util/` must
remain a bottom-layer foundation with zero upward `#include` dependencies on
D3D9 domain headers (`include/dxmt9/core.hpp`), C ABI bridge schemas
(`include/dxmt9/device_c.h`), or Metal runtime headers. Bridge marshalling
helpers belong under the winemetal/bridge boundary, and D3D9-typed helpers
belong under the D3D9 domain.

**R-ARCH-9.5** *(Pure-C++ vs. Objective-C++ surface isolation.)* Pure C++
domains—especially the shader decoder, SSA IR, AIR/MSL emitters, and FFP shader
generators (`src/dxmt9/shader/`)—must remain isolated from Objective-C++/Metal
framework headers (`.mm`, `#import <Metal/...>`) so they compile independently
in host unit builds and unix shader-service targets without pulling in the GPU
runtime.

**R-ARCH-9.6** *(Build- and audit-enforced boundary verification.)* Directory
and include-boundary contracts (`R-ARCH-9.1`–`R-ARCH-9.5`) must be enforced
mechanically by narrow Meson `include_directories` / target ownership and
deterministic repository audits (`scripts/check/audit_code_style.py` and
follow-on include-graph audits), not solely by manual code review. Incremental
directory migrations must move one cohesive domain at a time while preserving
existing PE ABI/codegen, TLA+, and conformance audits.

**R-ARCH-9.7** *(Non-`src/` top-level directory ownership and dependency
boundaries.)* The six non-`src/` top-level code/automation trees (`tests/`,
`benchmarks/`, `tools/`, `experiments/`, `scripts/`, `packaging/`) must preserve acyclic
ownership and clear boundary separation enforced by Meson and
`scripts/check/audit_code_style.py`:

- `tests/` owns isolated unit/contract/PBT/GPU specs (`tests/native/` mirroring
  `src/` domains 1:1), the shader-runner corpus (`tests/shader_runner/`), PE
  conformance (`tests/conformance/`), Wine integration (`tests/integration/`),
  and Python harness tests (`tests/scripts/`). Production `src/` and
  `benchmarks/` must never depend on or `#include` from `tests/`; every native
  `*_spec` and `tests/scripts/test_*.py` must stay registered in
  `tests/**/meson.build`.
- `benchmarks/` owns release/O3 microbenchmarks (`dxmt9-bench`), frozen V2
  stress seeds, and the shared wire-oracle header (`direct_wire_reference.hpp`)
  exported downward via `dxmt9_benchmarks_inc`; it may depend downward on
  `include/` and `src/` internal headers via Meson, never via reverse
  `../tests/` includes.
- `tools/` owns standalone developer utilities and probes built across Darwin and
  Windows toolchains (`dxmt9_thread_cpu.cpp`, `dump_winemetal_shader.cpp`,
  `caps_dump.c`); it must never contain test suites or per-game compatibility
  shims.
- `experiments/` owns the wild-run app catalogue (`CATALOGUE.toml`), fixtures
  (`apps/`, including experiment-local Win32 automation helpers `tool-*`),
  launchers (`launchers/`), per-game compatibility shims (`shims/`), and offline
  analysis queries (`analysis/`); `src/` and `tests/` must not hardcode relative
  `../../../experiments/` includes.
- `scripts/` owns domain-partitioned automation (`codegen/`, `check/`,
  `build_apps/`, `run_apps/`, `run_suites/`, `perf/`, `tracing/`, `wine/`,
  `install/`, `tools/`, plus root wrappers `run_python.sh` and
  `bench_compare.sh`); Python unit tests (`test_*.py`) belong in
  `tests/scripts/`, never under `scripts/`.
- `packaging/` owns release distribution and user-facing deployment assets
  (`install.sh`, `dxmt9.conf`, `README.txt`); it must never be `#include`d by
  `src/` or compiled into runtime binaries, and installer behavior is verified
  by `tests/scripts/test_install_sh.py`.
