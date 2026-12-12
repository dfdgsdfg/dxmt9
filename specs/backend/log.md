---
type: "Spec Log"
title: "Backend Log"
description: "Domain-level maintenance history for Backend specs."
tags: [specs, log, backend]
---

# Backend Log

Domain-level maintenance history for `backend/` specs. Keep current implementation and evidence status in [gap](gap.md).

## 2026-12-12

- Completed Metal 4 TBDR Subpass Fusion end-to-end and finished all remaining non-Tile-FFP TBDR pass elements: upgraded multi-tile-read shader & PSO lowering to 4 `[[color(k)]]` inputs across logical slots `0..7` (`dxmt9_draw_shader.hpp`, `dxmt9_shader_runtime_abi.cpp`, `dxmt9_shader_runtime_msl.cpp`, `dxmt9_pipeline_cache.*`), added static PS/VS + pure 1:1 fullscreen geometry proofs (`isPositionTQuadPixelAligned1To1`, `isNdcPassThroughQuadPixelAligned1To1`), wired live `openFusedSubpassRenderPass` / `advanceFusedSubpass` / `inspectSubpassDrawFusion` into `DirectMetalEncoder` with hoist-then-fuse composition and reusable scratch states, added MSAA `STRETCH_RECT` resolve liveness (`surfSrcIsMsaaResolve`) + deferred `MTLStoreActionMultisampleResolve` resolution, replaced `CrossFrameTransientLedger` with a zero-allocation flat open-addressed table, extended `LiveSubpassTileRewriteAndHoistExecution.tla` (276/276 TLA+ configs green), and expanded `dxmt9-pass-lowering-differential-oracle-spec` to 11 bit-exact Apple Silicon Metal 4 GPU scenes under `MTL_DEBUG_LAYER=1` plus matched S.T.A.L.K.E.R. CoP Day `TBDR` vs `Conservative` runs.
- Completed third-wave hot-path hardening, low-risk legacy purge, and unwired architecture completion: fixed `Pool::retiredTextures_` P0 data race, switched `SurfaceRecord::undefinedAspectMask` to lock-free `AtomicAspectMask`, added lock-free `Metal4Context::completedSeqLockFree()`, dropped unnecessary `CommandQueue::mutex_` from `DeviceImpl::uploadBufferData`/`rotateManagedBufferForMutation`, and fixed `encodeInlineTextureUpload` Fast Path A for brand-new idle Shared UMA textures (`f66b6a15`); deleted `src/d3d9/bridge/` (826 LOC + `dxmt9_frontend_bridge_lib`) and dead PE↔Unix Shader Service RPC (`winemetal_thunks.cpp`, `dxmt9_provider_shader_handlers.*`, slots 0–3 → `DXMT9_WINEMETAL_BRIDGE_OP_BASE=1`) (`cd4a45ac`); made `core::Device::state_` lazy test-only (saving 32 KB/device), evicted `core_state.cpp`/dead `core::Device` ops from `winemetal_dxmt9.so`, and purged 7 duplicate bridge ops (`105 → 98`) (`f90d9304`); purged dead `Pool::mark*Resources`, fixed Present PSO archive snapshot and sync archive delta leak (`f93e7dc2`); wired Metal 4 commit-feedback GPU tracing (`attach_metal_device` + `record_gpu_command_buffer_sample`) and added the Dual Shader Backend ADT (`CompiledDrawShaderArtifact`) with `DXMT9_SHADER_AIR_BACKEND=1` archive eligibility (`2b88088b`).
- Completed second-wave 4-chunk remaining legacy purge: embedded `DirectMetalDrawAdapter`/`QueryAdapter`/`PresentAdapter`/occlusion-scope directly on `CommandQueue` to eliminate global `adapterMutex` + 4 global `unordered_map`s, purged dead `CommandQueue` drawable-token plumbing and 11 orphaned perf snapshot structs (`35c2d9b1`); moved D3D9 state getters/cold-setters locally into PE, purged 9 dead state-mirror bridge ops (`114 → 105`), 9 dead `BridgeDetail` enumerators, and duplicate `D9CDevice::directWireSlabPool` (`86e72c3a`); deleted pass-through `device_c_bridge_factory.cpp`, deduplicated `core::Device::backend_` into `upperDevice_`, and evicted test-only `NullBackendDevice`/`StubDxmt9Device`/state-mirror/legacy-clear code out of `winemetal_dxmt9.so` into `dxmt9_frontend_core_test_lib` (`dce223fb`); renamed `WMT::BinaryArchive` → `WMT::Archive` and pruned dead `SwapDesc::pacedByPresentOrdinal` / stale Metal 2/3 comments.
- Completed 4-track legacy purge and architecture alignment: bypassed `com::IDirect3D*` in `src/d3d9/provider/` and evicted `com.cpp`/`core_ffp_keys.cpp`/test helpers from `winemetal_dxmt9.so` (`47f48d87`); consolidated PE single-pass draw serialization and removed dead bridge ops (`1e657435`); eliminated hot-path `ingestCallbackMutex_`/`warmPinCache` mutexes and downgraded `Pool::mark*Use*` to atomic `shared_lock` watermarks (`ac1202ee`); slimmed `Presenter` Sync path and implemented unified `PassLoweringMode` (`Conservative` vs `TBDR`, `DXMT9_PASS_LOWERING`) with 6-scene Apple Silicon Metal 4 differential GPU oracle (`62d1dc31`).
- Formalized Metal 4 runtime (`specs/backend/metal4/`, `R-BACK-47.1`–`47.9`) and Zero-Copy UMA, Dynamic Rename & Lock-Free Lifetime (`specs/backend/memory-lifetime/`, `R-BACK-48.1`–`48.9`), upgraded `direct-wire-encode` to the 3-ring SPSC contract (`SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`), and purged legacy Intel/AMD discrete storage, `MTLBinaryArchive`, `MTLRenderCommandEncoder`, `Bulk Transfer Pool`, and shadow-copy clauses across `specs/backend/` and `specs/architecture/`.
- Formalized the dual-mode `Conservative` / `TBDR` render-pass lowering contract over the single Metal 4 backend in `specs/backend/pass-lowering/` (`R-BACK-46.1`–`46.9`).
- Unified the backend on Metal 4 DirectWireEncode over the persistent Shared-Ring architecture (`SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`, zero-copy UMA rings, dense device-local resource IDs, `MTL4CounterHeap` tracing, and Direct AIR + MSL dual shader backends). Removed all pre-DirectWire core draw, compat, and Metal 3 tracing paths.

## 2026-12-09

- Migrated `specs/backend/` and `specs/backend/direct-wire-encode/` to **DirectWireEncode over Shared-Ring Flat Opcode Stream** (`R-BACK-45.15`–`45.18`).

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
