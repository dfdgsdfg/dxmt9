---
type: "Spec Gap"
title: "PE Recorder Gap"
description: "Implementation and evidence gaps against the PE recorder state and transaction contract."
tags: [specs, gap, d3d9, recorder, pe]
---

# PE Recorder Gap

Domain-owned gap tracker for [requirements.md](requirements.md). Rollup: [D3D9 gap](../gap.md); formal suite status: [verification gap](../../verification/gap.md). All core ring, StateBlock, FVF transaction, settlement, ABI hash, and hot/cold decomposition contracts are implemented natively; remaining items below are runtime fault-injection and Wine breadth.

## Active PE Recorder Gaps

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| Command stream qualification | partial | Models, properties and public x86/x64 tests cover ordinary transitions. No [measured workload](../../../docs/performance/baselines/baselines-command-stream-gt1-sfiv-20261216.md) changed the slab layout or count. Native tests cover rejected mappings, stale revisions and failed overflow allocation. Qualify real WoW64 low-address exhaustion, allocation failure during Unlock and the workload effect of each path. | `R-CORE-REC-7.68`–`7.72` |
| Wine foreign-wrapper & internal COM instrumentation | partial | Native StateBlock/typed-slot/kind-identity specs and TLA+ models pass; broader Wine foreign-wrapper runtime conformance remains open. | `R-CORE-REC-1.2`, `4.*`, `5.1.1` |
| Allocation & bridge fault injection | partial | Exact-once cleanup and entered-bridge fail-stop pass native specs and `PeRecorderSettlement.tla`; Wine allocation/bridge fault injection on cold failure/SWVP/pending-delta paths remains open. | `R-CORE-REC-2.3`, `3.1`–`3.6`, `7.1` |
| Mixed-binary bridge ABI skew negative runtime test | partial | Build-time `DXMT9_WINEMETAL_CALL_ABI_HASH` and `dxmt9-bridge-codegen-abi-spec` pass; live mixed-binary Wine handshake negative test remains open. | `R-CORE-REC-7.*` |
| Model/manifest maintenance obligation | ongoing | Keep TLA+ model/code binding and `pe_device_abi_manifest.toml` in sync on any recorder, ring, or hot COM method edits. | `R-CORE-REC-5.*`, `7.*` |
| Formal F8b/F11b: `DrawSnapshotCache` & UP Reset Isolation | planned | Prove `DrawSnapshotCache` constant-identity non-interference (`R-CORE-11.19`) and public-vs-internal UP post-draw stream0/IB reset & StateBlock isolation (`R-CORE-REC-7.72`) in Lean 4. | `F-REC-1.1`–`1.2` |
