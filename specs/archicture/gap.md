---
type: "Spec Gap"
title: "Architecture Gap"
description: "Implementation and evidence gaps for DirectWireEncode over Shared-Ring Flat Opcode Stream architecture."
tags: [specs, gap, archicture, shared-ring]
---

# Architecture Gap

Domain-owned implementation and evidence gap tracker for
[`requirements.md`](requirements.md) and [`spec.md`](spec.md). Use the
[root gap index](../gap.md) for cross-domain rollup.

## Closed Foundation

- **PE device hot/cold decomposition (`R-ARCH-1.*`, `R-ARCH-5.*`) — ✅:**
  `d3d9_pe_device.cpp` owns the hot COM surface, cold owners live in separate
  subsystem TUs, and `scripts/check/audit_d3d9_pe_abi_codegen.py` enforces the
  x64/x86 PE codegen boundary against `pe_device_abi_manifest.toml`.
- **PE type-level safety (`R-ARCH-1.*`) — ⚠️ (hot path closed):** Typed slot
  keys guard the six `d3d9_pe_state_shadow.hpp` index spaces with zero hot
  instruction regression; remaining recorder transition-predicate extraction
  lives in `specs/d3d9/recorder/gap.md`.

## Active Shared-Ring Architecture Gaps

| Area | Status | Current evidence | Missing work | Requirements |
|---|---|---|---|---|
| Shared-ring Control Page, Hot Ring & WoW64 Bulk Pool | not started | `D9CCommandChunkNegotiation`, `D9CSharedQueueProgress`, and `Low4GBBackingBudget` exist as baseline primitives; `SegmentedTransportV1` is the active baseline | Implement `SharedRingV1` transport negotiation, 4 KiB cache-line-isolated Control Page, 2–4 MiB low-4GB Hot Opcode Ring (`OP_WRAP`), 8–16 MiB Bulk Transfer Pool, and oversized sync fallback | `R-ARCH-1.1`–`1.2`, `R-ARCH-2.1`–`2.3`, `R-ARCH-6.5`–`6.6`, `R-ARCH-7.3`–`7.4` |
| Conditional doorbell & TLA+ verification (`SharedRingTransport.tla`) | not started | `ConcurrentProgressSignals.tla` and `DirectWireEncodeLifecycle.tla` pass on the `SegmentedTransportV1` baseline | Model and TLC-verify `ACTIVE`/`SLEEPING` conditional wakeups (lost-wakeup freedom), monotonic `head`/`tail`, `OP_WRAP`, dual reclamation, and `failStopOrLost` + negative controls | `R-ARCH-5.1`–`5.2`, `R-ARCH-6.7`, `R-ARCH-6.24`, `R-VERIF-2.26` |
| Stream-ordered lifecycle (`OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`, lock-free `GetData`) | not started | Baseline synchronous ingress capture (`device_c_direct_wire_ingress.cpp`) covers `SegmentedTransportV1` | Remove hot-path `resolveAndRetain` / snapshot capture locks; emit inline `OP_BUFFER_REBIND` and deferred `OP_RELEASE_OBJECT`; drain `Texture`/`Surface` `Lock` via `lastReferencedTail`; poll `D9CSharedQueueProgress::completedSeqId` in `GetData()` | `R-ARCH-3.1`, `R-ARCH-6.4`, `R-ARCH-6.25` |
| Copy-once TOCTOU validation & fail-stop | not started | `kRecordRules` schema validation and `DirectEncodeQueue::enterFailStop` exist | Enforce copy-once decode into private worker scratch on the shared-ring reader; add concurrent ring-mutation, overflow, `OP_WRAP`, and fuzz tests in `tests/native/` | `R-ARCH-2.4`, `R-ARCH-3.3`–`3.4`, `R-ARCH-7.1`, `R-ARCH-7.8` |
| Boundary-isolated B1–B3, GPU oracle & Wine promotion gates | not started | `SegmentedTransportV1` baseline differential harness exists | Differential `SegmentedTransportV1` vs `SharedRingV1` equivalence, deterministic GPU readback, supervised Wine wild correctness, and matched observer-off B1/B2/B3 + FPS gains | `R-ARCH-2.6`–`2.7`, `R-ARCH-6.8`–`6.9`, `R-ARCH-7.6`–`7.10` |
| Next-generation ARM64 / ARM64EC target readiness | partial | `src/winemetal/unix/meson.build` (`aarch64-unix`), `src/winemetal/meson.build` (`aarch64-windows`), pointer-free POD thunks + `__wine_unix_call_wow64_funcs`, `Low4GBBlockPool::kMinBucketBytes` (`64 KiB`), `allocateDirectDynamicBuffer` (`vm_page_size` alignment), and prior art in `docs/research/arm64-metal-execution-paths.md` | Fix `__arm64ec__` guard around `__builtin_ia32_pause()` in `src/d3d9/d3d9_pe_device_recorder.cpp` (`D3D9DeviceImpl::TryAcquireStagedDynamicForChild`), add `cross/arm64ec-windows.ini` and cross-arch ABI/hash layout parity tests, audit host page-size (`4096`) assumptions on shared-ring mappings, and qualify an ARM64EC + FEX Wine runtime | `R-ARCH-8.1`–`8.7` |
| Source tree boundary & domain layout | partial | `src/winemetal/unix/`, `src/dxmt9/tracing/`, `src/dxmt9/observations/`, `tests/native/*`, and `scripts/check/audit_code_style.py` (PE→Apple/Metal & unix `WMTMemoryPointer` checks) | Remove `src/util/` upward includes (`unixcall_marshal.hpp` → `device_c.h`, `util_bmp.hpp` / `util_hash.cpp` → `core.hpp`); split flat `src/d3d9/` into `pe/`, `wire/`, `provider/`, `core/`; partition flat `src/dxmt9/` into domain subdirectories starting with pure-C++ `shader/`; eliminate `include/dxmt9/` vs. `src/dxmt9/` include-path collision (`include_directories('..')`); add mechanical include-graph boundary audit | `R-ARCH-9.1`–`9.6` |
