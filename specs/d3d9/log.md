---
type: "Spec Log"
title: "D3D9 Log"
description: "Accepted architectural decisions for the D3D9 frontend."
tags: [specs, log, d3d9]
---

# D3D9 Log

Append accepted decisions only. Newest at the bottom. See [gap](gap.md) for active gaps.

## [2026-12-15] decision | Schedule early query submission from PE poll history

- Context: Successful early submissions remove the stalls that trained a rolling EVENT window. Adjacent visibility queries compete for the same submission opportunity, while an isolated query can benefit from an immediate cut.
- Decision: Keep EVENT qualification for the device epoch and suspend early submission during quiet periods. Group adjacent OCCLUSION queries within a writer and allow one optional cut between published Presents. Leave result publication and completion checks with their existing owners.
- Consequences: Applications share one default without game profiles. Grouping can delay an isolated result, so ordinary FLUSH must still make progress without a later draw. Independent overrides allow comparison of the two costs.
- References: [PE query submission](queries/spec.md#31-pe-submission-hints-r-core-115g), CoP Day comparison (local `docs/performance/baselines/baselines-cop-query-submission-20261215.md`)

## [2026-12-15] decision | Let the PE factory own Wine display mode discovery

- Context: A fixed provider table can omit a resolution visible through Wine or advertise one the application cannot select through Win32. Extending that table for one display leaves fullscreen validation dependent on the same assumption.
- Decision: Bind adapter mode discovery and fullscreen membership to a shared PE snapshot from `EnumDisplaySettingsExW`. Query the current desktop separately and keep backend capability checks on Unix.
- Consequences: Base and Ex callers get stable indices without transporting Win32 display objects across the bridge. Changes to the available list require a new factory. Tests need both controlled mode inputs and an independent Wine display query.
- References: [Wine display modes](spec.md#12-wine-display-modes), [factory requirements](requirements.md#1-factory-and-adapter)

## [2026-12-17] decision | Classify legacy non-Metal D3D9 states and formats as explicitly unsupported

- Context: Several legacy D3D9 render/sampler states (`D3DRS_ANTIALIASEDLINEENABLE`, `D3DSAMP_ELEMENTINDEX`, `D3DSAMP_DMAPOFFSET`) and pixel/FOURCC formats (`R3G3B2`, `A8R3G3B2`, `X4R4G4B4`, `A4L4`, `L6V5U5`, `X8L8V8U8`, `A2W10V10U10`, `D15S1`, `D24X4S4`, `S8_LOCKABLE`, `UYVY`, `YUY2`, `RGBG`, `GRGB`, `MET1`, `R2VB`) lack native Metal equivalents and sat as stale `❌` items in the D3D9 API gap inventory alongside `Q16W16V16U16` and `D32_LOCKABLE` (which were already implemented in core format tables).
- Decision: Document those legacy states as accepted shadow-only / unsupported (`D3DCAPS9` capability bits clear) in [D3D9 spec](spec.md#22-explicitly-unsupported-render-and-sampler-states), classify those unimplemented formats as explicitly `Unsupported` (`CheckDeviceFormat` returns `D3DERR_NOTAVAILABLE`) in [Format Mapping Spec](formats/spec.md), and remove all cleared items from [gap_d3d9.md](gap_d3d9.md).
- Consequences: Standard D3D9 capability probing rejects unsupported formats cleanly without misleading open backlog entries, and the inventory matches core format mappings. If a target title later requires one of these formats, CPU/shader emulation can opt it back in behind a targeted format requirement.
- References: [D3D9 spec §2.2](spec.md#22-explicitly-unsupported-render-and-sampler-states), [Format Mapping Spec](formats/spec.md), [D3D9 coverage inventory](gap_d3d9.md)

## [2026-12-21] decision | Add opt-in legacy compatibility knobs for buffer locks, queries, and display-mode capping

- Context: Legacy titles require specific compatibility relaxations that violate strict D3D9 semantics or hurt general titles: Halo 2 out-of-lock-range writes, Source static write-only post-`Unlock` writes, WoW `gxFixLag` `EVENT`/flush serialization, and WoW 1.12's 32-mode enumeration cap.
- Decision: Keep strict D3D9 behavior as default (`False` / `0`) and expose opt-in `d3d9.ignoreLockBounds`, `d3d9.drawTimeUpload`, `d3d9.queryEventImmediate`, `d3d9.queryFlushImmediate`, and `d3d9.maxDisplayResolutions` governed by Lean 4 reflected predicates (`F-CORE-5.1`–`5.3`, `F-QUERY-1.4`).
- Consequences: Zero regression risk for conformant applications; legacy titles activate these via built-in profiles (`R-CFG-1.7`) or explicit `dxmt9.conf` / env overrides.
- References: [requirements](requirements.md) (`R-CORE-1.19`, `R-CORE-3.10`, `R-CORE-3.11`, `R-CORE-8.4`)
