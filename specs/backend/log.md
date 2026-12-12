---
type: "Spec Log"
title: "Backend Log"
description: "Domain-level maintenance history for Backend specs."
tags: [specs, log, backend]
---

# Backend Log

Domain-level maintenance history for `backend/` specs. Keep current implementation and evidence status in [gap](gap.md).

## 2026-12-12

- Completed 4-track legacy purge and architecture alignment: bypassed `com::IDirect3D*` in `src/d3d9/provider/` and evicted `com.cpp`/`core_ffp_keys.cpp`/test helpers from `winemetal_dxmt9.so` (`47f48d87`); consolidated PE single-pass draw serialization and removed dead bridge ops (`1e657435`); eliminated hot-path `ingestCallbackMutex_`/`warmPinCache` mutexes and downgraded `Pool::mark*Use*` to atomic `shared_lock` watermarks (`ac1202ee`); slimmed `Presenter` Sync path and implemented unified `PassLoweringMode` (`Conservative` vs `TBDR`, `DXMT9_PASS_LOWERING`) with 6-scene Apple Silicon Metal 4 differential GPU oracle (`62d1dc31`).
- Formalized Metal 4 runtime (`specs/backend/metal4/`, `R-BACK-47.1`–`47.9`) and Zero-Copy UMA, Dynamic Rename & Lock-Free Lifetime (`specs/backend/memory-lifetime/`, `R-BACK-48.1`–`48.9`), upgraded `direct-wire-encode` to the 3-ring SPSC contract (`SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`), and purged legacy Intel/AMD discrete storage, `MTLBinaryArchive`, `MTLRenderCommandEncoder`, `Bulk Transfer Pool`, and shadow-copy clauses across `specs/backend/` and `specs/architecture/`.
- Formalized the dual-mode `Conservative` / `TBDR` render-pass lowering contract over the single Metal 4 backend in `specs/backend/pass-lowering/` (`R-BACK-46.1`–`46.9`).
- Unified the backend on Metal 4 DirectWireEncode over the persistent Shared-Ring architecture (`SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`, zero-copy UMA rings, dense device-local resource IDs, `MTL4CounterHeap` tracing, and Direct AIR + MSL dual shader backends). Removed all pre-DirectWire core draw, compat, and Metal 3 tracing paths.

## 2026-12-09

- Migrated `specs/backend/` and `specs/backend/direct-wire-encode/` to **DirectWireEncode over Shared-Ring Flat Opcode Stream** (`R-BACK-45.15`–`45.18`).

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
