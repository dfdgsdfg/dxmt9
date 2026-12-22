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
  rawHazardFault,       \* BOOLEAN
  aliasFault,           \* BOOLEAN
  depthGroupFault,      \* BOOLEAN
  warVisFault           \* BOOLEAN

vars ==
  << texWriteEpoch, waitedExec, waitedDeviceVis,
     slotDeferred, slotSuppressed, slotWritable, slotDirtyOnPassOpen,
     activeAliasBound, rawHazardFault, aliasFault, depthGroupFault, warVisFault >>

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
  /\ rawHazardFault = FALSE
  /\ aliasFault = FALSE
  /\ depthGroupFault = FALSE
  /\ warVisFault = FALSE

WriteAliasedSurface ==
  /\ texWriteEpoch < 2
  /\ texWriteEpoch' = texWriteEpoch + 1
  /\ depthGroupFault' = (OwningId(1, 99) # OwningId(2, 99))
  /\ UNCHANGED << waitedExec, waitedDeviceVis,
                  slotDeferred, slotSuppressed, slotWritable, slotDirtyOnPassOpen,
                  activeAliasBound, rawHazardFault, aliasFault, warVisFault >>

BindUnsampledWritable ==
  /\ ~slotDeferred
  /\ slotDeferred' = TRUE
  /\ slotSuppressed' = activeAliasBound
  /\ slotWritable' = TRUE
  /\ UNCHANGED << texWriteEpoch, waitedExec, waitedDeviceVis,
                  slotDirtyOnPassOpen, activeAliasBound,
                  rawHazardFault, aliasFault, depthGroupFault, warVisFault >>

ConsumeDeferredOnDraw ==
  /\ slotDeferred
  /\ texWriteEpoch > waitedDeviceVis
  /\ slotDeferred' = FALSE
  /\ IF SkipDeferredWait
     THEN /\ rawHazardFault' = TRUE
          /\ UNCHANGED << waitedExec, waitedDeviceVis >>
     ELSE /\ waitedExec' = texWriteEpoch
          /\ waitedDeviceVis' = texWriteEpoch
          /\ rawHazardFault' = rawHazardFault
  /\ UNCHANGED << texWriteEpoch, slotSuppressed, slotWritable, slotDirtyOnPassOpen,
                  activeAliasBound, aliasFault, depthGroupFault, warVisFault >>

WarBarrierOnly ==
  /\ texWriteEpoch > waitedExec
  /\ waitedExec' = texWriteEpoch
  /\ IF WarAdvancesDeviceVis
     THEN /\ waitedDeviceVis' = texWriteEpoch
          /\ warVisFault' = TRUE
     ELSE /\ waitedDeviceVis' = waitedDeviceVis
          /\ warVisFault' = warVisFault
  /\ UNCHANGED << texWriteEpoch, slotDeferred, slotSuppressed, slotWritable,
                  slotDirtyOnPassOpen, activeAliasBound,
                  rawHazardFault, aliasFault, depthGroupFault >>

PassTransition ==
  /\ slotSuppressed \/ slotWritable
  /\ activeAliasBound' = ~activeAliasBound
  /\ slotDeferred' = FALSE
  /\ IF SkipPassRevalidate
     THEN /\ slotDirtyOnPassOpen' = FALSE
          /\ aliasFault' = slotSuppressed
     ELSE /\ slotDirtyOnPassOpen' = TRUE
          /\ aliasFault' = aliasFault
  /\ UNCHANGED << texWriteEpoch, waitedExec, waitedDeviceVis,
                  slotSuppressed, slotWritable, rawHazardFault, depthGroupFault, warVisFault >>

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
  /\ rawHazardFault \in BOOLEAN
  /\ aliasFault \in BOOLEAN
  /\ depthGroupFault \in BOOLEAN
  /\ warVisFault \in BOOLEAN

NoMissedDeferredRawHazard == ~rawHazardFault
NoActiveAttachmentTextureAlias == ~aliasFault
DepthAliasEquivalenceSound == ~depthGroupFault
WarNeverSatisfiesDeviceVis == ~warVisFault

====
