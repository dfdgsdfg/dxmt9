---
type: "Spec Log"
title: "Backend Log"
description: "Domain-level maintenance history for Backend specs."
tags: [specs, log, backend]
---

# Backend Log

Domain-level maintenance history for `backend/` specs. Keep current implementation and evidence status in [gap](gap.md), and use this log for structural edits, migrations, and older detail that should not stay in the current overview.

## 2026-12-09

- Migrated `specs/backend/` and `specs/backend/direct-wire-encode/` to
  **DirectWireEncode over Shared-Ring Flat Opcode Stream**
  (`R-BACK-45.15`–`45.18`), incorporating stream-ordered lifecycle
  (`OP_BUFFER_REBIND`, `OP_RELEASE_OBJECT`, targeted `Texture`/`Surface` lock
  drains, lock-free `Query->GetData`), cache-line isolated Control Page +
  low-4GB 2–4 MiB Hot Opcode Ring + 8–16 MiB WoW64 Bulk Transfer Pool +
  oversized sync fallback, 8-byte aligned `RingPacketHeader` with forward-only
  `OP_WRAP`, conditional doorbell elision (`ACTIVE`/`SLEEPING` + adaptive relax),
  and copy-once TOCTOU validation with `failStopOrLost` fail-stop.
- Retired `R-BACK-2.14` (synchronous per-chunk borrowed-span ingress) and
  `R-BACK-2.18` (four-section per-chunk wire envelope) for the target lane;
  `D9CCommandChunkSegmentedTransportV1` remains only as a temporary negotiated
  migration baseline under `D9CCommandChunkNegotiation`.

## 2026-08-11

- Reclassified tile-FFP from "correct; performance pending" to a
  correctness-blocked candidate. The 2026-05-25 two-stage base-colour plus tile
  dispatch fixed the black full-screen draw and passed its single-draw equality
  fixture, but a partial-rectangle readback later proved that the
  attachment-wide dispatch modifies uncovered clear pixels and cannot recover
  pre-draw colour after alpha rejection.
- Added `R-BACK-13.7` as the coverage/prior-colour contract. Non-diagnostic
  `DXMT9_TILE_FFP=auto` now resolves to portable; `force` is retained only for
  diagnostic fixtures. Current status stays in [gap](gap.md) and
  [DirectWireEncode gap](direct-wire-encode/gap.md).

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
