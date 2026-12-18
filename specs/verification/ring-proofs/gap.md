---
type: "Spec Gap"
title: "Ring Proofs Verification Gaps"
description: "Active implementation and evidence gaps for unbounded Lean 4 ring proofs, executable differential binding, and Ephyra ring fuzzing."
tags: [specs, verification, ring-proofs, gap]
---

# Ring Proofs Verification Gaps

Active implementation and evidence gaps against [requirements.md](requirements.md)
(`R-VERIF-10.1`–`10.9`) and [spec.md](spec.md).

## Active Gaps

| Area | Status | Remaining obligations / resolution condition | Requirements |
|---|---|---|---|
| TLA+ ring inventory alignment | partial | Existing ring `.tla` configs are audited separately under `dxmt9-verify-tla`; verify full TLC run on hosts with `TLA2TOOLS_JAR` after future ring-protocol updates. | `R-VERIF-10.1`, `R-VERIF-10.3`–`10.7` |
| Weak-memory & multi-thread hardware ordering | partial (excluded from Lean layer) | Pure Lean 4 proofs cover sequential/parametric ring state machines (`47` core-only theorems, zero `sorryAx`) and are bound via `dxmt9-ring-lean-differential-spec` and Ephyra `ring-proof`; ARM64/x86 atomic ordering and live multi-thread contention continue to rely on TLA+ (`SharedCommandRingDoorbell`, `SharedUploadRingConsumerTracker`) and TSan/runtime tests. | `R-VERIF-10.8`, `R-VERIF-10.9` |
