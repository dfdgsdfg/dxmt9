/-!
# TBDR Validator Shared Trace Types (`Dxmt9TbdrValidator.TbdrLang`)

Pure Lean 4 data types for certified verification of:
1. `ChunkPassDag` backward liveness hints (`DAG_TRACE_V1`)
2. `PassReorderPlan` shadow/depth-only hoisting (`REORDER_TRACE_V1`)
3. `MultiSubpassFusionPlan` Metal 4 subpass fusion (`FUSION_TRACE_V1`)
4. `PsSamplerTileCoordProof` static PS affine coord proofs (`PS_COORD_TRACE_V1`)
-/

namespace Dxmt9TbdrValidator

inductive DagEventKind where
  | pass
  | clear
  | barrier
  | present
  | surfaceOp
  | pendingClearFlush
  deriving Repr, DecidableEq, Inhabited

structure TrackedSurfaceTrace where
  handle : Nat := 0
  owningId : Nat := 0
  crossFrameDiscardMask : Nat := 0
  deriving Repr, DecidableEq, Inhabited

structure DagEventTrace where
  kind : DagEventKind := .barrier
  rtHandles : List Nat := [0, 0, 0, 0]
  boundRtHandles : List Nat := [0, 0, 0, 0]
  rtOwningTex : List Nat := [0, 0, 0, 0]
  dsHandle : Nat := 0
  dsOwningTex : Nat := 0
  presentSourceOwningTex : Nat := 0
  presentSourceHandle : Nat := 0
  autoDsHandle : Nat := 0
  surfSrcOwningTex : Nat := 0
  surfDstOwningTex : Nat := 0
  surfDstHandle : Nat := 0
  surfDstFullOverwrite : Bool := false
  surfSrcIsMsaaResolve : Bool := false
  presentSourceIsMsaa : Bool := false
  discardDepthStencilOnPresent : Bool := false
  discardBackbufferOnPresent : Bool := true
  sampledTexIds : List Nat := []
  pendingClearAspects : Nat := 0
  colorWrittenMask : Nat := 0
  clearFullCoverageMask : Nat := 0
  clearPartialReadMask : Nat := 0
  usesDepth : Bool := false
  usesStencil : Bool := false
  writesDepth : Bool := false
  writesStencil : Bool := false
  splitByPerN : Bool := false
  hitQuery : Bool := false
  hasInPassClear : Bool := false
  readsAllTextures : Bool := false
  hasVertexSampledTex : Bool := false
  openAtChunkEnd : Bool := false
  srgbWriteEnable : Bool := false
  isLookahead : Bool := false
  continuesInLookahead : Bool := false
  continuesAfterQuery : Bool := false
  fullOverwriteColorMask : Nat := 0
  fullOverwriteDepth : Bool := false
  -- Claimed outputs produced by C++ ChunkPassDag
  claimedValid : Bool := false
  claimedColorDiscardMask : Nat := 0
  claimedDeferColorStoreMask : Nat := 0
  claimedDsDiscardMask : Nat := 0
  claimedDeferDsStore : Bool := false
  claimedPostEventLiveColorBitset : Nat := 0
  claimedFlushLiveAspects : Nat := 0x7
  claimedFlushLiveColorMask : Nat := 0xf
  deriving Repr, DecidableEq, Inhabited

structure DagTrace where
  tracked : List TrackedSurfaceTrace := []
  events : List DagEventTrace := []
  deriving Repr, DecidableEq, Inhabited

structure CoalescedGroupTrace where
  gBegin : Nat := 0
  gEnd : Nat := 0
  claimedValid : Bool := false
  claimedColorWrittenMask : Nat := 0
  claimedUsesDepth : Bool := false
  claimedUsesStencil : Bool := false
  claimedWritesDepth : Bool := false
  claimedWritesStencil : Bool := false
  claimedReadsAll : Bool := false
  claimedHasVertexSampled : Bool := false
  claimedColorDiscardMask : Nat := 0
  claimedDsDiscardMask : Nat := 0
  claimedDeferColorStoreMask : Nat := 0
  claimedDeferDsStore : Bool := false
  claimedOpenAtChunkEnd : Bool := false
  claimedSampledTexIds : List Nat := []
  deriving Repr, DecidableEq, Inhabited

structure ReorderTrace where
  events : List DagEventTrace := []
  order : List Nat := []
  groups : List CoalescedGroupTrace := []
  deriving Repr, DecidableEq, Inhabited

structure SubpassSurfaceMetaTrace where
  handle : Nat := 0
  owningTex : Nat := 0
  width : Nat := 0
  height : Nat := 0
  sampleCount : Nat := 1
  liveAfterConsumer : Bool := true
  deriving Repr, DecidableEq, Inhabited

structure FusionStageTrace where
  pass : DagEventTrace := {}
  rts : List SubpassSurfaceMetaTrace := []
  tileReadOwningIds : List Nat := []
  clearAspects : Nat := 0
  readsOnlyPixelAligned1To1 : Bool := false
  usesVertexSampleOnFused : Bool := false
  deriving Repr, DecidableEq, Inhabited

structure FusionPlanTrace where
  eligible : Bool := false
  rejectedByWarAlias : Bool := false
  stageCount : Nat := 0
  physicalColorCount : Nat := 0
  physicalRtHandles : List Nat := []
  physicalOwningIds : List Nat := []
  physicalLiveAfterChain : List Bool := []
  logicalToPhysical : List (List Nat) := []
  tileReadLogicalSlot : List (List Nat) := []
  tileReadCount : List Nat := []
  consumedViaTilePhysicalMask : Nat := 0
  elidedStorePhysicalMask : Nat := 0
  deriving Repr, DecidableEq, Inhabited

structure FusionTrace where
  stages : List FusionStageTrace := []
  plan : FusionPlanTrace := {}
  deriving Repr, DecidableEq, Inhabited

/-- Exact rational number representing finite IEEE-754 floats (via dyadic `frexp`). -/
structure PsRat where
  num : Int := 0
  den : Nat := 1
  deriving Repr, DecidableEq, Inhabited

inductive PsConstKind where
  | invalid
  | literal
  | hostConst
  deriving Repr, DecidableEq, Inhabited

structure PsAffineConstTrace where
  kind : PsConstKind := .invalid
  constReg : Nat := 0
  constLane : Nat := 0
  val : PsRat := { num := 0, den := 1 }
  deriving Repr, DecidableEq, Inhabited

inductive PsProofKind where
  | disqualified
  | texcoordXY
  | texcoordZW
  | vpos
  deriving Repr, DecidableEq, Inhabited

structure PsSamplerProofTrace where
  kind : PsProofKind := .disqualified
  tcIndex : Nat := 0
  requiresProjWOne : Bool := false
  scaleU : PsAffineConstTrace := { kind := .literal, val := { num := 1, den := 1 } }
  biasU : PsAffineConstTrace := { kind := .literal, val := { num := 0, den := 1 } }
  scaleV : PsAffineConstTrace := { kind := .literal, val := { num := 1, den := 1 } }
  biasV : PsAffineConstTrace := { kind := .literal, val := { num := 0, den := 1 } }
  projW : PsAffineConstTrace := { kind := .literal, val := { num := 1, den := 1 } }
  deriving Repr, DecidableEq, Inhabited

structure PsOperandTrace where
  regType : Nat := 0
  regIdx : Nat := 0
  swz0 : Nat := 0
  swz1 : Nat := 1
  swz2 : Nat := 2
  swz3 : Nat := 3
  srcMod : Nat := 0
  hasRel : Bool := false
  deriving Repr, DecidableEq, Inhabited

structure PsInstTrace where
  opcode : Nat := 0
  controls : Nat := 0
  predicated : Bool := false
  writesFirstOp : Bool := false
  isTexSample : Bool := false
  samplerIndex : Nat := 0
  dstWriteMask : Nat := 0
  dstMod : Nat := 0
  dclSamplerIs2D : Bool := false
  dclIsTexcoordInput : Bool := false
  dclTexcoordIdx : Nat := 0
  defVals : List PsRat := []
  operands : List PsOperandTrace := []
  deriving Repr, DecidableEq, Inhabited

structure PsCoordTrace where
  isPixelShader : Bool := true
  major : Nat := 2
  insts : List PsInstTrace := []
  claimed : List PsSamplerProofTrace := []
  deriving Repr, DecidableEq, Inhabited

def getNatAt (xs : List Nat) (i : Nat) (d : Nat := 0) : Nat :=
  match xs.drop i with
  | x :: _ => x
  | [] => d

def getBoolAt (xs : List Bool) (i : Nat) (d : Bool := false) : Bool :=
  match xs.drop i with
  | x :: _ => x
  | [] => d

def hasBit (mask bit : Nat) : Bool :=
  (mask &&& (1 <<< bit)) != 0

def setBit (mask bit : Nat) : Nat :=
  mask ||| (1 <<< bit)

def maskAll64 : Nat := (1 <<< 64) - 1

end Dxmt9TbdrValidator
