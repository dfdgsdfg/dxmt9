---- MODULE TbdrDeferredHazardAndAlias ----
EXTENDS Naturals, TLC

\* Formal safety model for TBDR Stage 1 kernels:
\*  1) Deferred texture hazard 5-bitmask FSM (`dxmt9_direct_metal_draw.mm`,
\*     `dxmt9_direct_metal_pass.mm`): unsampled writable or unwaited-write
\*     texture slots enter `deferredHazardMask` and MUST be waited on the
\*     first draw whose `sampledMask` consumes them; pass transitions MUST
\*     re-dirty `suppressedAliasMask | boundWritableMask`.
\*  2) `depthAliasGroupId` equivalence class (`dxmt9_direct_metal_pass.mm`):
\*     distinct surface/texture handles sharing a physical depth alias backing
\*     MUST collapse to the same owning hazard ID.
\*  3) `CbHazardTracker` visibility separation (`dxmt9_tbdr_barrier_tracker.hpp`):
\*     an execution-only WAR barrier MUST NOT advance `waitedDeviceVis`.

CONSTANTS
  SkipDeferredWait,
  SkipPassRevalidate,
  IgnoreDepthAliasGroup,
  WarAdvancesDeviceVis

ASSUME SkipDeferredWait \in BOOLEAN
ASSUME SkipPassRevalidate \in BOOLEAN
ASSUME IgnoreDepthAliasGroup \in BOOLEAN
ASSUME WarAdvancesDeviceVis \in BOOLEAN

VARIABLES
  texWriteEpoch,        \* 0..2: latest write epoch on the aliased depth group
  waitedExec,           \* 0..2: execution barrier watermark
  waitedDeviceVis,      \* 0..2: device-visibility barrier watermark
  slotDeferred,         \* BOOLEAN: bit set in passDeferredTexHazardMask_
  slotSuppressed,       \* BOOLEAN: bit set in suppressedAliasTexMask_
  slotWritable,         \* BOOLEAN: bit set in boundWritableTexMask_
  slotDirtyOnPassOpen,  \* BOOLEAN: bit queued in passTexRevalidateMask_
  activeAliasBound,     \* BOOLEAN: active render attachment shares backing with slot
  lastDrawSampledEpoch, \* 0..2: latest epoch sampled by ConsumeDeferredOnDraw
  devVisAuthorizedEpoch,\* 0..2: latest epoch authorized by device-visibility wait
  passRevalidateRequired,\* BOOLEAN: set unconditionally to slotSuppressed on PassTransition
  aliasOwner1,          \* owning hazard ID observed for aliased depth handle 1
  aliasOwner2           \* owning hazard ID observed for aliased depth handle 2

vars ==
  << texWriteEpoch, waitedExec, waitedDeviceVis,
     slotDeferred, slotSuppressed, slotWritable, slotDirtyOnPassOpen,
     activeAliasBound, lastDrawSampledEpoch, devVisAuthorizedEpoch, passRevalidateRequired,
     aliasOwner1, aliasOwner2 >>

OwningId(handle, group) ==
  IF IgnoreDepthAliasGroup THEN handle ELSE group

Init ==
  /\ texWriteEpoch = 0
  /\ waitedExec = 0
  /\ waitedDeviceVis = 0
  /\ slotDeferred = FALSE
  /\ slotSuppressed = FALSE
  /\ slotWritable = TRUE
  /\ slotDirtyOnPassOpen = FALSE
  /\ activeAliasBound = TRUE
  /\ lastDrawSampledEpoch = 0
  /\ devVisAuthorizedEpoch = 0
  /\ passRevalidateRequired = FALSE
  /\ aliasOwner1 = 99
  /\ aliasOwner2 = 99

WriteAliasedSurface ==
  /\ texWriteEpoch < 2
  /\ texWriteEpoch' = texWriteEpoch + 1
  /\ aliasOwner1' = OwningId(1, 99)
  /\ aliasOwner2' = OwningId(2, 99)
  /\ UNCHANGED << waitedExec, waitedDeviceVis,
                  slotDeferred, slotSuppressed, slotWritable, slotDirtyOnPassOpen,
                  activeAliasBound, lastDrawSampledEpoch, devVisAuthorizedEpoch, passRevalidateRequired >>

BindUnsampledWritable ==
  /\ ~slotDeferred
  /\ slotDeferred' = TRUE
  /\ slotSuppressed' = activeAliasBound
  /\ slotWritable' = TRUE
  /\ UNCHANGED << texWriteEpoch, waitedExec, waitedDeviceVis,
                  slotDirtyOnPassOpen, activeAliasBound,
                  lastDrawSampledEpoch, devVisAuthorizedEpoch, passRevalidateRequired,
                  aliasOwner1, aliasOwner2 >>

ConsumeDeferredOnDraw ==
  /\ slotDeferred
  /\ texWriteEpoch > waitedDeviceVis
  /\ slotDeferred' = FALSE
  /\ lastDrawSampledEpoch' = texWriteEpoch
  /\ IF SkipDeferredWait
     THEN /\ UNCHANGED << waitedExec, waitedDeviceVis, devVisAuthorizedEpoch >>
     ELSE /\ waitedExec' = texWriteEpoch
          /\ waitedDeviceVis' = texWriteEpoch
          /\ devVisAuthorizedEpoch' = texWriteEpoch
  /\ UNCHANGED << texWriteEpoch, slotSuppressed, slotWritable, slotDirtyOnPassOpen,
                  activeAliasBound, passRevalidateRequired, aliasOwner1, aliasOwner2 >>

WarBarrierOnly ==
  /\ texWriteEpoch > waitedExec
  /\ waitedExec' = texWriteEpoch
  /\ IF WarAdvancesDeviceVis
     THEN waitedDeviceVis' = texWriteEpoch
     ELSE UNCHANGED waitedDeviceVis
  /\ UNCHANGED << texWriteEpoch, slotDeferred, slotSuppressed, slotWritable,
                  slotDirtyOnPassOpen, activeAliasBound,
                  lastDrawSampledEpoch, devVisAuthorizedEpoch, passRevalidateRequired,
                  aliasOwner1, aliasOwner2 >>

PassTransition ==
  /\ slotSuppressed \/ slotWritable
  /\ activeAliasBound' = ~activeAliasBound
  /\ slotDeferred' = FALSE
  /\ passRevalidateRequired' = slotSuppressed
  /\ IF SkipPassRevalidate
     THEN slotDirtyOnPassOpen' = FALSE
     ELSE slotDirtyOnPassOpen' = TRUE
  /\ UNCHANGED << texWriteEpoch, waitedExec, waitedDeviceVis,
                  slotSuppressed, slotWritable,
                  lastDrawSampledEpoch, devVisAuthorizedEpoch, aliasOwner1, aliasOwner2 >>

Next ==
  \/ WriteAliasedSurface
  \/ BindUnsampledWritable
  \/ ConsumeDeferredOnDraw
  \/ WarBarrierOnly
  \/ PassTransition

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ texWriteEpoch \in 0..2
  /\ waitedExec \in 0..2
  /\ waitedDeviceVis \in 0..2
  /\ slotDeferred \in BOOLEAN
  /\ slotSuppressed \in BOOLEAN
  /\ slotWritable \in BOOLEAN
  /\ slotDirtyOnPassOpen \in BOOLEAN
  /\ activeAliasBound \in BOOLEAN
  /\ lastDrawSampledEpoch \in 0..2
  /\ devVisAuthorizedEpoch \in 0..2
  /\ passRevalidateRequired \in BOOLEAN
  /\ aliasOwner1 \in {1, 99}
  /\ aliasOwner2 \in {2, 99}

NoMissedDeferredRawHazard == lastDrawSampledEpoch <= waitedDeviceVis
NoActiveAttachmentTextureAlias == passRevalidateRequired => slotDirtyOnPassOpen
DepthAliasEquivalenceSound == (texWriteEpoch > 0) => (aliasOwner1 = aliasOwner2)
WarNeverSatisfiesDeviceVis == waitedDeviceVis <= devVisAuthorizedEpoch

====
