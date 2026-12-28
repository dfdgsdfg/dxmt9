import Dxmt9Semantics.PeChunkCommitSemantics
import Dxmt9Semantics.PeEffectPlaneSemantics
import Dxmt9Semantics.PeSyncDispatchSemantics

/-!
  # PE Recorder Semantics Umbrella

  Re-exports the three cohesive PE Lean 4 proof modules under
  `Dxmt9Semantics.PeRecorder`:
  - `PeChunkCommitSemantics`: 5-state chunk commit FSM & x87-free arithmetic
  - `PeEffectPlaneSemantics`: effect semilattice, `.textnv` planes (`F-REC-1.5`, `F-REC-1.7`, `F-REC-1.9`)
  - `PeSyncDispatchSemantics`: ST/MT sync boundary, dual-vtable dispatch, ST epoch pinning (`F-REC-1.4`, `F-REC-1.6`, `F-REC-1.8`)
-/
