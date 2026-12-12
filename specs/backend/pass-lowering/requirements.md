---
type: "Spec Requirements"
title: "Backend Pass Lowering Requirements (Conservative / TBDR)"
description: "Dual-mode pass lowering contracts (Conservative reference/fallback vs TBDR Apple Silicon fast path) over the single Metal 4 DirectWireEncode backend (R-BACK-46.x)."
tags: [specs, backend, pass-lowering, conservative, tbdr, metal4, requirements]
---

# Backend Pass Lowering Requirements (`Conservative` / `TBDR`)

`dxmt9` executes over one Metal 4 DirectWireEncode backend (`R-BACK-45.1`).
Rather than forking into separate backend implementations, render-pass
scheduling and attachment optimization are specified as two lowering policies
over a shared pass-graph representation (`ChunkPassDag` and cross-chunk /
cross-frame liveness):

- **`Conservative`**: 1:1 D3D9-to-Metal pass lowering with conservative
  attachment preservation (`MTLStoreActionStore` / `MTLLoadActionLoad`),
  serving as the deterministic GPU differential oracle and per-pass
  fail-closed target.
- **`TBDR`**: Apple Silicon tile-based deferred rendering lowering composing
  load/store elision, `Memoryless` allocation/promotion, hazard-free pass
  hoisting, and Metal 4 on-chip subpass fusion.

Compatibility scope: Windows D3D9 rendering parity (`R-BACK-1.1`–`R-BACK-1.4`),
Apple Silicon Metal 4 TBDR execution (`R-ARCH-8.7`), and bounded formal
refinement (`R-VERIF-1.5`–`1.8`).

---

## 1. Single Backend, Dual Pass-Lowering Architecture

- **R-BACK-46.1 (Single Metal 4 backend with dual pass-lowering policies)**
  `Conservative` and `TBDR` must share the single Metal 4 DirectWireEncode
  encoder, `MTL4ArgumentTable` binding layer, `MTLResidencySet` tracker,
  `CbHazardTracker`, completion waterline, and presenter. The backend must not
  duplicate command-buffer, resource-lifetime, or draw-encoding stacks to
  separate `Conservative` and `TBDR` execution.

- **R-BACK-46.2 (Shared typed pass-graph contract)**
  Pass-lowering decisions must consume an explicit, deterministic pass-graph
  representation (`ChunkPassDag`, per-pass attachment/sample/clear descriptors,
  and cross-frame transient metadata) produced from the single-read local
  packet stream (`R-BACK-2.9`, `R-BACK-45.8`). Lowering policy selection must
  not mutate D3D9 logical state semantics or depend on wallclock timing or
  non-deterministic GPU feedback (`R-BACK-2.31`).

---

## 2. `Conservative` Lowering Contract (Oracle & Fail-Closed Baseline)

- **R-BACK-46.3 (`Conservative` pass semantics)**
  Under `Conservative` lowering, the encode thread must preserve 1:1 D3D9
  render-pass boundaries (retaining lazy render-pass open, eligible full-clear
  load fusion under `R-BACK-45.10`, O(1) active-pass RAW hazard splits under
  `R-BACK-45.11`, and `R-BACK-6.3` post-present discard semantics) while:
  1. defaulting all live render-target and depth-stencil store actions to
     `MTLStoreActionStore` and non-cleared loads to `MTLLoadActionLoad`,
  2. allocating attachments in `Private` (non-`Memoryless`) storage,
  3. emitting passes strictly in D3D9 stream order with no pass hoisting, and
  4. keeping consecutive producer→consumer passes as separate
     `MTL4RenderCommandEncoder` instances with no on-chip subpass fusion.

- **R-BACK-46.4 (Per-pass fail-closed fallback to `Conservative`)**
  Whenever a `TBDR` lowering stage cannot prove all of its safety
  preconditions for a pass, attachment, or pass pair, the backend must fail
  closed to `Conservative` lowering for that affected pass or attachment
  without aborting the frame, corrupting adjacent passes, or leaking partial
  tile/state rewrites.

---

## 3. `TBDR` Lowering Contract (Apple Silicon Fast Path)

- **R-BACK-46.5 (Proven load/store elision and unused-aspect pruning)**
  `TBDR` lowering may relax `MTLStoreActionStore` to `MTLStoreActionDontCare`
  or omit unused depth/stencil aspects (`R-BACK-2.6`, `R-BACK-45.11`) only when
  static intra-chunk (`ChunkPassDag`, `predictEagerDsDiscardWithStatus`),
  cross-chunk, or cross-frame (`CrossFrameTransientLedger`) liveness proves no
  subsequent load, sample, partial clear, surface op, readback, or present can
  observe the discarded tile contents.

- **R-BACK-46.6 (`Memoryless` storage promotion invariant)**
  `TBDR` lowering may back strictly transient attachments with
  `MTLStorageModeMemoryless` only while every access uses `MTLLoadActionClear`
  or `MTLLoadActionDontCare` with `MTLStoreActionDontCare`. Before any pass
  requires `MTLLoadActionLoad`, `MTLStoreActionStore`, sampling, readback, or
  cross-pass persistence, the backend must promote the attachment to `Private`
  storage and register residency before encoding.

- **R-BACK-46.7 (Hazard-free pass hoisting with exact state restoration)**
  `TBDR` lowering may reorder a shadow-map or depth-prepass ahead of an
  earlier pass (`planShadowPassHoist`) only when:
  1. reordered record segments strictly partition the chunk range,
  2. no in-stream upload record sits inside the reordered span,
  3. exact canonical resource analysis proves zero RAW, WAR, and WAW hazards
     across the hoisted boundary (`R-BACK-2.28`), and
  4. post-chunk logical D3D9 `DirectEncodeState` matches stream-order
     execution identically.

- **R-BACK-46.8 (Metal 4 TBDR subpass fusion preconditions)**
  `TBDR` lowering may fuse a producer→consumer pass chain into a single
  `MTL4RenderCommandEncoder` using `MTL4RenderPassDescriptor` color-attachment
  mapping (`supportColorAttachmentMapping`),
  `MTL4LogicalToPhysicalColorAttachmentMappingStateInherited`,
  `setColorAttachmentMap:`, and fragment `[[color(k)]]` tile-input lowering
  only when **all** of the following hold:
  1. the consumer reads the producer's intermediate render target strictly
     1:1 pixel-aligned (no spatial offset, kernel, mip/LOD mismatch, or
     non-identity UV transform),
  2. every elided intermediate render target is proven dead after the
     consuming subpass (`~liveAfterConsumer`),
  3. the total physical color attachment count across the fused chain stays
     within the Metal 4 physical slot budget (`<= 4` logical/physical slots
     for D3D9 MRT), and
  4. the fragment shader backend (`emitSsaIrToMetallib` or `emitRuntimeMsl`)
     successfully lowers the fused sampler slot to on-chip `[[color(k)]]`
     (otherwise failing closed per `R-BACK-46.4`).

---

## 4. Differential Oracle & Qualification

- **R-BACK-46.9 (`Conservative` vs `TBDR` differential parity and observability)**
  Every valid D3D9 workload lowered under `TBDR` must produce rendered output
  equivalent to `Conservative` lowering within `R-BACK-1.1` precision limits.
  Both modes must be selectable deterministically for GPU differential oracle
  testing (`R-VERIF-1.7`) and matched observer-off A/B performance comparisons
  across Apple Silicon generations (`R-BENCH-2.3`–`2.5`, `R-ARCH-8.7`), and
  every active `TBDR` lowering stage must remain backed by a bounded TLA+
  safety model with negative counterexample controls (`R-VERIF-1.5`–`1.6`).
