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
| Lean 4 ring proof package (`specs/verification/lean/`) | open | Create `lakefile.lean`, prove `CommandRing`, `UploadRing`, `UmaConstRing`, `BumpRingPolicy`, and `RenameRing` with zero `sorry`/non-core axioms, and wire `dxmt9-verify-lean-rings` into Meson. | `R-VERIF-10.1`–`10.7` |
| Executable Lean oracle and C++ differential binding | open | Implement `OracleMain.lean` (`dxmt9-ring-lean-oracle`) and `dxmt9-ring-lean-differential-spec` verifying step-by-step parity with production C++ ring headers across boundary and seeded traces. | `R-VERIF-10.8` |
| Ephyra exploratory ring falsification adapter | open | Add `tests/ephyra/ring_proof_abi.{h,cpp}`, register in `tests/ephyra/MANIFEST.toml`, and run seeded exploratory campaigns covering wrap, full-ring, deferred-reclaim, fail-stop, and span collisions. | `R-VERIF-10.1`, `R-VERIF-10.8` |
| TLA+ ring inventory alignment | partial | Audit existing ring `.tla` configs against Lean 4 state vocabulary (`completedProducerSeq`, `requestedFlushProducerSeq`, adaptive bump-ring buckets) and verify full `verify_tla.sh` green run. | `R-VERIF-10.1`, `R-VERIF-10.3`–`10.7` |
