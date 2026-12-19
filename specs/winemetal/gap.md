---
type: "Spec Gap"
title: "winemetal Gap"
description: "Implementation and evidence gaps for the Wine Metal surface bridge."
tags: [specs, gap, winemetal, wsi]
---

# winemetal Gap

Active gaps for [`requirements.md`](requirements.md) and [`spec.md`](spec.md). Rollup: [root gap index](../gap.md). Retired `ExtEscape` compatibility, cold adoption, and bounded release are implemented for Sikarugir/legacy `winemac.so`; current upstream Wine (`WINEMAC` hidden visibility, closed MR `!11058` / PR `#166`) remains loader-pass / WSI-fail until either `R-WMB-20` or `R-WMB-19` lands.

## Active winemetal Gaps

| Area | Status | Missing work / evidence | Requirements |
|---|---|---|---|
| Upstream Wine surface Unix-call consumer | not started | Blocked on upstream Wine publishing the cross-process surface Unix-call ABI; implement runtime probe, cold adoption/teardown, `macdrv_client_surface_present()` visibility sync, child-window support, `wine-surface-unixcall-v1` schema/diagnostics, and x64/WoW64/DXMT-coexistence evidence. | `R-WMB-20.1`–`20.6`, `13.3`, `15.1`–`15.6`, `16.4` |
| Unpatched WineHQ owned-layer adapter | not started | Implement audited HWND/host Cocoa association without Wine patches or private exports, cold POD handles, main-thread teardown, `winehq-owned-layer:<runtime-id>` schema selection, and full x64/WoW64/DPI/DXMT-coexistence qualification. | `R-WMB-19.1`–`19.6`, `13.3`, `15.1`–`15.6`, `16.4` |
| Qualified `macdrv_functions` regression & x64/WoW64 rerun | not started | Re-run legacy `macdrv_functions` smoke and x64/WoW64 create/present/reset/destroy on an audited fixture with `winemetal_dxmt9.*` naming (`R-WMB-17.4`), plus Win32 DC/ExtEscape fault injection and distinct-wrapper/same-Cocoa-view host identity. | `R-WMB-17.4`, `R-WMB-*` |
| Negative stock-Wine & loader-pass/WSI-fail composition | partial | `CHW::CreateDevice` fails closed with `D3DERR_NOTAVAILABLE` (`layer_acquisition=unavailable`) on Sikarugir; negative stock-current-Wine composition run remains open. | `R-WMB-*` |
| Upstream DXMT coexistence | not started | Prove independent D3D9/D3D11 initialization with upstream DXMT + `winemetal_dxmt9.*` in sequential and shared-process runs. | `R-DEPLOY-*`, `R-WMB-*` |
| Formal F6: WSI Adapter Selection & Surface Lifecycle FSM | planned | Prove deterministic WSI adapter priority and fail-closed surface rollback in Lean 4 + quiescent exactly-once surface/layer release across Reset/teardown in TLA+. | `F-WSI-1.1`–`1.3` |
