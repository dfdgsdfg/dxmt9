---
type: "Spec Gap"
title: "PE Recorder Gap"
description: "Implementation and evidence gaps against the PE recorder state and transaction contract."
tags: [specs, gap, d3d9, recorder, pe]
---

# PE Recorder Gap

Domain-owned tracker for [requirements.md](requirements.md). The parent rollup
is [d3d9/gap](../gap.md); formal evidence gaps also appear in
[verification/gap](../../verification/gap.md).

## Active PE Recorder Status & Gaps

| Area | Status | Current evidence | Missing work / acceptance |
|---|---|---|---|
| Persistent shared command/upload/query rings (`R-CORE-REC-7.*`) | ✅ implemented | `PeSemanticBatchOwner` emits canonical D9C V2 records directly into the persistent `SharedCommandRing` and stages buffer/surface payloads via `SharedUploadRing` / zero-copy UMA rings. `PeRecorderCommit`, `PeRecorderSettlement`, `PeRecorderTransition`, `SharedCommandRing`, and `SharedUploadRing` pass TLC with all negative controls. | Maintain model/code binding on any recorder or ring changes. |
| Closed StateBlock category/storage surface (`R-CORE-REC-1.2`, `5.1.1`) | ✅ implemented (PE-native) | `PeStateBlockTransactionState` owns Recording/End/Poison lifecycle, monotonic recording epochs, fixed flat tables across all 26 Apply categories, and staged COM transfers. Native `dxmt9-pe-stateblock-category-spec`, `dxmt9-pe-typed-slot-spec`, `PeStateBlockTransaction.tla`, and `PeStateBlockValues.tla` pass. | Broader Wine foreign-wrapper and internal COM instrumentation evidence remains open. |
| Implicit FVF declaration transaction (`R-CORE-7.1`) | ✅ implemented | `createImplicitFvfDeclTransaction` resolves before live shadow/pending mutation with exact-once cleanup; `dxmt9-pe-fvf-transaction-spec` passes. | Wine allocation/bridge fault injection on cold failure edges remains open. |
| Atomic pending-delta consumption & seal/commit settlement (`R-CORE-REC-2.3`, `3.1`–`3.5`) | ✅ implemented | `settleRecorderAppend` and `planRecorderSettlement` enforce all-or-nothing consumption, CapacityPre retry, and entered-bridge fail-stop; `PeRecorderSettlement.tla`, `dxmt9-pe-shadow-native-spec`, and `dxmt9-pe-commit-transition-spec` pass. | Broader Wine generic bridge/allocation fault injection remains open. |
| PE/unix bridge ABI skew fingerprint | ✅ implemented | `gen_wine_bridge.py` hashes declaration-order `BridgeOpcode` ordinals, generated argument-record layouts, source POD declarations, and packing/ABI macro context; `dxmt9-bridge-codegen-abi-spec` passes. | Mixed-binary runtime Wine handshake negative test remains open. |
| Kind-qualified local/wire/COM identity (`R-CORE-REC-4.*`) | ✅ implemented | Validated kind-specific capabilities guard wrapper membership and wire handle emission; public raw/wire extractor surface is closed. | Wine foreign-wrapper runtime conformance remains open. |
| Hot/cold PE decomposition & ABI audit (`R-CORE-REC-5.*`) | ✅ implemented | `src/d3d9/pe/d3d9_pe_device.cpp` owns the hot COM surface and key function `QueryInterface`, cold owners live in separate TUs, and `dxmt9-pe-device-abi-source-spec` enforces the x64/x86 PE codegen boundary. | Keep `pe_device_abi_manifest.toml` updated when hot COM methods change. |
| SWVP draw candidate preparation (`R-CORE-REC-3.6`) | ✅ implemented | All four public SWVP draw entries share one pre-append preparation phase with exception-safe restoration; `dxmt9-pe-public-allocation-spec` passes. | Wine allocator fault injection remains open. |
