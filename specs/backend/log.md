---
type: "Spec Log"
title: "Backend Log"
description: "Domain-level maintenance history for Backend specs."
tags: [specs, log, backend]
---

# Backend Log

Domain-level maintenance history for `backend/` specs. Keep current implementation and evidence status in [gap](gap.md).

## 2026-12-12

- Formalized the dual-mode `Conservative` / `TBDR` render-pass lowering contract over the single Metal 4 backend in `specs/backend/pass-lowering/` (`R-BACK-46.1`–`46.9`).
- Unified the backend on Metal 4 DirectWireEncode over the persistent Shared-Ring architecture (`SharedCommandRing`, `SharedUploadRing`, `SharedQueryTable`, zero-copy UMA rings, dense device-local resource IDs, `MTL4CounterHeap` tracing, and Direct AIR + MSL dual shader backends). Removed all pre-DirectWire core draw, compat, and Metal 3 tracing paths.

## 2026-12-09

- Migrated `specs/backend/` and `specs/backend/direct-wire-encode/` to **DirectWireEncode over Shared-Ring Flat Opcode Stream** (`R-BACK-45.15`–`45.18`).

## 2026-07-08

- Added this domain log as the maintenance history companion for the domain specs.
