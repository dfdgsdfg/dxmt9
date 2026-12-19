---- MODULE TbdrPassReorderAndSubpassFusion ----
EXTENDS Naturals, TLC

\* Formal safety model for Stages 2B & 3B TBDR pass optimization invariants:
\*  1) Shadow-map pass hoisting (`src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp`,
\*     `planShadowPassHoist`): a shadow pass may hoist ahead of an earlier pass
\*     only when RAW, WAR, and WAW hazards between them are all absent.
\*  2) Metal 4 1:1 TBDR subpass fusion (`src/dxmt9/metal/dxmt9_tbdr_subpass_fusion.hpp`,
\*     `planMultiSubpassTbdrFusion`): fusing producer->consumer with
\*     `MTLStoreActionDontCare` + `setColorAttachmentMap:` + `[[color(k)]]` is
\*     permitted only when the consumer reads strictly 1:1 pixel-aligned AND the
\*     intermediate producer RT is dead after the consumer (`~liveAfterConsumer`).
\*  3) Exact stencil write classification (`src/dxmt9/metal/dxmt9_chunk_pass_dag.hpp`,
\*     `drawWritesStencil`): a depth-stencil pass may be classified as read-only
\*     DS (`hazardDsReadId`, omitting WAW barrier) only when `stencilWriteMask = 0`
\*     or all enabled front/back stencil ops are `Keep`.

CONSTANTS
  EnforceHazardFreeHoist,
  EnforceSubpassFusionPreconditions,
  EnforceExactStencilWriteMask

ASSUME EnforceHazardFreeHoist \in BOOLEAN
ASSUME EnforceSubpassFusionPreconditions \in BOOLEAN
ASSUME EnforceExactStencilWriteMask \in BOOLEAN

MaxStep == 6

VARIABLES
  \* Shadow hoist scenario state
  hasHazardBetweenPasses,
  hoisted,
  \* Subpass fusion scenario state
  pixelAligned1To1,
  liveAfterConsumer,
  fusedWithDontCare,
  \* Stencil read-only DS hazard state
  stencilWriteMaskNonZero,
  stencilOpMutates,
  classifiedReadOnlyDs,
  stepCount,
  hoistHazardFault,
  unsafeSubpassFusionFault,
  stencilWriteMisclassificationFault

vars == <<
  hasHazardBetweenPasses, hoisted,
  pixelAligned1To1, liveAfterConsumer, fusedWithDontCare,
  stencilWriteMaskNonZero, stencilOpMutates, classifiedReadOnlyDs,
  stepCount,
  hoistHazardFault, unsafeSubpassFusionFault, stencilWriteMisclassificationFault
>>

Init ==
  /\ hasHazardBetweenPasses \in BOOLEAN
  /\ hoisted = FALSE
  /\ pixelAligned1To1 \in BOOLEAN
  /\ liveAfterConsumer \in BOOLEAN
  /\ fusedWithDontCare = FALSE
  /\ stencilWriteMaskNonZero \in BOOLEAN
  /\ stencilOpMutates \in BOOLEAN
  /\ classifiedReadOnlyDs = FALSE
  /\ stepCount = 0
  /\ hoistHazardFault = FALSE
  /\ unsafeSubpassFusionFault = FALSE
  /\ stencilWriteMisclassificationFault = FALSE

TypeOK ==
  /\ hasHazardBetweenPasses \in BOOLEAN
  /\ hoisted \in BOOLEAN
  /\ pixelAligned1To1 \in BOOLEAN
  /\ liveAfterConsumer \in BOOLEAN
  /\ fusedWithDontCare \in BOOLEAN
  /\ stencilWriteMaskNonZero \in BOOLEAN
  /\ stencilOpMutates \in BOOLEAN
  /\ classifiedReadOnlyDs \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ hoistHazardFault \in BOOLEAN
  /\ unsafeSubpassFusionFault \in BOOLEAN
  /\ stencilWriteMisclassificationFault \in BOOLEAN

\* Attempt to hoist shadow pass ahead of earlier pass.
AttemptShadowHoist ==
  /\ stepCount < MaxStep
  /\ ~hoisted
  /\ LET allow == IF EnforceHazardFreeHoist THEN ~hasHazardBetweenPasses ELSE TRUE
         bad == allow /\ hasHazardBetweenPasses
     IN
     /\ hoisted' = allow
     /\ hoistHazardFault' = (hoistHazardFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hasHazardBetweenPasses,
                    pixelAligned1To1, liveAfterConsumer, fusedWithDontCare,
                    stencilWriteMaskNonZero, stencilOpMutates, classifiedReadOnlyDs,
                    unsafeSubpassFusionFault, stencilWriteMisclassificationFault>>

\* Attempt to fuse consecutive producer->consumer passes via Metal 4 colorAttachmentMap.
AttemptSubpassFusion ==
  /\ stepCount < MaxStep
  /\ ~fusedWithDontCare
  /\ LET safe == pixelAligned1To1 /\ ~liveAfterConsumer
         allow == IF EnforceSubpassFusionPreconditions THEN safe ELSE TRUE
         bad == allow /\ ~safe
     IN
     /\ fusedWithDontCare' = allow
     /\ unsafeSubpassFusionFault' = (unsafeSubpassFusionFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hasHazardBetweenPasses, hoisted,
                    pixelAligned1To1, liveAfterConsumer,
                    stencilWriteMaskNonZero, stencilOpMutates, classifiedReadOnlyDs,
                    hoistHazardFault, stencilWriteMisclassificationFault>>

\* Classify DS pass hazard role (read-only vs write).
ClassifyStencilPass ==
  /\ stepCount < MaxStep
  /\ ~classifiedReadOnlyDs
  /\ LET actuallyWrites == stencilWriteMaskNonZero /\ stencilOpMutates
         markReadOnly == IF EnforceExactStencilWriteMask THEN ~actuallyWrites ELSE TRUE
         bad == markReadOnly /\ actuallyWrites
     IN
     /\ classifiedReadOnlyDs' = markReadOnly
     /\ stencilWriteMisclassificationFault' = (stencilWriteMisclassificationFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<hasHazardBetweenPasses, hoisted,
                    pixelAligned1To1, liveAfterConsumer, fusedWithDontCare,
                    stencilWriteMaskNonZero, stencilOpMutates,
                    hoistHazardFault, unsafeSubpassFusionFault>>

Done ==
  /\ (stepCount = MaxStep \/ (hoisted /\ fusedWithDontCare /\ classifiedReadOnlyDs))
  /\ UNCHANGED vars

Next ==
  \/ AttemptShadowHoist
  \/ AttemptSubpassFusion
  \/ ClassifyStencilPass
  \/ Done

Spec == Init /\ [][Next]_vars

NoHoistHazardFault == ~hoistHazardFault
NoUnsafeSubpassFusionFault == ~unsafeSubpassFusionFault
NoStencilWriteMisclassificationFault == ~stencilWriteMisclassificationFault

====
