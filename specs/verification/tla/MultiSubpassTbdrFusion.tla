---- MODULE MultiSubpassTbdrFusion ----
EXTENDS Naturals, FiniteSets

(*
 * Bounded formal safety model for Stage 3C Multi-RT (up to 4) x Multi-Subpass
 * (up to 4) Metal 4 TBDR subpass fusion (`planMultiSubpassTbdrFusion` in
 * `dxmt9_tbdr_subpass_fusion.hpp`), including Store-Keeping Subpass Fusion
 * (live intermediates stay stored while eliminating DRAM reads) and strict
 * WAR external-sample aliasing prevention.
 *
 * Broken-premise flags (all FALSE in safety cfg):
 *   - AllowElideLiveIntermediate: allow MTLStoreActionDontCare on a live RT.
 *   - AllowPhysicalAttachmentOverflow: allow > MaxPhysicalSlots physical RTs.
 *   - AllowNon1To1TileRead: fuse a subpass whose texture read is not 1:1 pixel-aligned.
 *   - AllowExternalSampleWriteAlias: allow a later subpass to write a physical RT
 *     that an earlier subpass sampled externally (ping-pong WAR alias).
 *)

CONSTANTS
  MaxPhysicalSlots,
  MaxStages,
  AllowElideLiveIntermediate,
  AllowPhysicalAttachmentOverflow,
  AllowNon1To1TileRead,
  AllowExternalSampleWriteAlias

ASSUME
  /\ MaxPhysicalSlots \in 4..4
  /\ MaxStages \in 3..3
  /\ AllowElideLiveIntermediate \in BOOLEAN
  /\ AllowPhysicalAttachmentOverflow \in BOOLEAN
  /\ AllowNon1To1TileRead \in BOOLEAN
  /\ AllowExternalSampleWriteAlias \in BOOLEAN

VARIABLES
  stage,
  physCount,
  liveAfterChain,    \* SUBSET (1..(MaxPhysicalSlots + 1))
  elidedMask,        \* SUBSET (1..(MaxPhysicalSlots + 1))
  fusedNon1To1,      \* BOOLEAN
  fusedOverflow,     \* BOOLEAN
  fusedElidedLive,   \* BOOLEAN
  fusedWarAlias      \* BOOLEAN

vars == <<stage, physCount, liveAfterChain, elidedMask,
          fusedNon1To1, fusedOverflow, fusedElidedLive, fusedWarAlias>>

Init ==
  /\ stage = 0
  /\ physCount = 0
  /\ liveAfterChain \in SUBSET (1..MaxPhysicalSlots)
  /\ elidedMask = {}
  /\ fusedNon1To1 = FALSE
  /\ fusedOverflow = FALSE
  /\ fusedElidedLive = FALSE
  /\ fusedWarAlias = FALSE

\* Add a subpass writing `newRts` fresh physical RTs (1..2), optionally consuming
\* an earlier RT via tile memory with `is1To1`, and optionally writing a texture
\* that an earlier subpass sampled externally (`writesEarlierExternalSample`).
AddSubpass(newRts, consumesEarlier, is1To1, writesEarlierExternalSample) ==
  /\ stage < MaxStages
  /\ newRts \in 1..2
  /\ consumesEarlier \in BOOLEAN
  /\ is1To1 \in BOOLEAN
  /\ writesEarlierExternalSample \in BOOLEAN
  /\ (stage = 0 => ~consumesEarlier /\ ~writesEarlierExternalSample)
  /\ (stage > 0 => consumesEarlier)
  /\ LET nextPhys == physCount + newRts
         overBudget == nextPhys > MaxPhysicalSlots
         allowStage == (~overBudget \/ AllowPhysicalAttachmentOverflow)
                       /\ (~consumesEarlier \/ is1To1 \/ AllowNon1To1TileRead)
                       /\ (~writesEarlierExternalSample \/ AllowExternalSampleWriteAlias)
         targetSlot == IF consumesEarlier /\ physCount >= 1 THEN 1 ELSE 0
         canElide == targetSlot /= 0 /\ (~(targetSlot \in liveAfterChain) \/ AllowElideLiveIntermediate)
         nextElided == IF canElide THEN elidedMask \union {targetSlot} ELSE elidedMask
     IN /\ allowStage
        /\ stage' = stage + 1
        /\ physCount' = nextPhys
        /\ UNCHANGED liveAfterChain
        /\ elidedMask' = nextElided
        /\ fusedNon1To1' = (fusedNon1To1 \/ (consumesEarlier /\ ~is1To1))
        /\ fusedOverflow' = (fusedOverflow \/ overBudget)
        /\ fusedElidedLive' = (fusedElidedLive \/ (nextElided \intersect liveAfterChain /= {}))
        /\ fusedWarAlias' = (fusedWarAlias \/ writesEarlierExternalSample)

FinishChain ==
  /\ stage >= 1
  /\ UNCHANGED vars

Next ==
  \/ (\E nr \in 1..2, ce \in BOOLEAN, p1 \in BOOLEAN, war \in BOOLEAN :
        AddSubpass(nr, ce, p1, war))
  \/ FinishChain

Spec == Init /\ [][Next]_vars

NoUnsafeMultiSubpassFusion ==
  /\ ~fusedNon1To1
  /\ ~fusedOverflow
  /\ ~fusedElidedLive
  /\ ~fusedWarAlias
  /\ physCount <= MaxPhysicalSlots
  /\ (elidedMask \intersect liveAfterChain = {})

====
