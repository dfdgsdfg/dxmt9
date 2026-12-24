---- MODULE MemorylessResidencyPromotion ----
EXTENDS Naturals, TLC

\* Formal safety model for Track 5: Memoryless -> Private promotion and
\* MTLResidencySet / sRGB texture-view hard Metal 4 constraints
\* (`src/dxmt9/resources/dxmt9_resource_pool_texture.mm`).

CONSTANTS
  RegisterMemorylessResidency,
  ViewOnMemoryless,
  SkipResidencyOnPromote

ASSUME RegisterMemorylessResidency \in BOOLEAN
ASSUME ViewOnMemoryless \in BOOLEAN
ASSUME SkipResidencyOnPromote \in BOOLEAN

VARIABLES
  isMemoryless,      \* BOOLEAN
  inResidency,       \* BOOLEAN
  hasTextureView,    \* BOOLEAN
  promoted,          \* BOOLEAN
  retireSeq,         \* 0..2
  lastUsedSeq,       \* 0..2
  residencyFault,    \* BOOLEAN
  viewFault,         \* BOOLEAN
  promoteMissFault   \* BOOLEAN

vars ==
  << isMemoryless, inResidency, hasTextureView, promoted,
     retireSeq, lastUsedSeq, residencyFault, viewFault, promoteMissFault >>

Init ==
  /\ isMemoryless = TRUE
  /\ inResidency = FALSE
  /\ hasTextureView = FALSE
  /\ promoted = FALSE
  /\ retireSeq = 0
  /\ lastUsedSeq = 1
  /\ residencyFault = FALSE
  /\ viewFault = FALSE
  /\ promoteMissFault = FALSE

AttemptResidencyAdd ==
  /\ isMemoryless
  /\ IF RegisterMemorylessResidency
     THEN /\ inResidency' = TRUE
          /\ residencyFault' = TRUE
     ELSE /\ inResidency' = FALSE
          /\ residencyFault' = residencyFault
  /\ UNCHANGED << isMemoryless, hasTextureView, promoted,
                  retireSeq, lastUsedSeq, viewFault, promoteMissFault >>

AttemptViewCreate ==
  /\ isMemoryless
  /\ IF ViewOnMemoryless
     THEN /\ hasTextureView' = TRUE
          /\ viewFault' = TRUE
     ELSE /\ hasTextureView' = FALSE
          /\ viewFault' = viewFault
  /\ UNCHANGED << isMemoryless, inResidency, promoted,
                  retireSeq, lastUsedSeq, residencyFault, promoteMissFault >>

PromoteToPrivate ==
  /\ isMemoryless
  /\ isMemoryless' = FALSE
  /\ promoted' = TRUE
  /\ retireSeq' = lastUsedSeq
  /\ IF SkipResidencyOnPromote
     THEN /\ inResidency' = FALSE
          /\ promoteMissFault' = TRUE
     ELSE /\ inResidency' = TRUE
          /\ promoteMissFault' = promoteMissFault
  /\ hasTextureView' = TRUE
  /\ UNCHANGED << lastUsedSeq, residencyFault, viewFault >>

\* A repeated promotion of an already Private surface returns without changes.
\* Only a completed promotion may idle in this one-surface model.
TerminalIdle ==
  /\ promoted /\ ~isMemoryless
  /\ inResidency /\ retireSeq >= lastUsedSeq
  /\ UNCHANGED vars

Next ==
  \/ AttemptResidencyAdd
  \/ AttemptViewCreate
  \/ PromoteToPrivate
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ isMemoryless \in BOOLEAN
  /\ inResidency \in BOOLEAN
  /\ hasTextureView \in BOOLEAN
  /\ promoted \in BOOLEAN
  /\ retireSeq \in 0..2
  /\ lastUsedSeq \in 0..2
  /\ residencyFault \in BOOLEAN
  /\ viewFault \in BOOLEAN
  /\ promoteMissFault \in BOOLEAN

MemorylessNeverInResidency == isMemoryless => ~inResidency
NoTextureViewOnMemoryless == isMemoryless => ~hasTextureView
PromotedPrivateInResidency == (promoted /\ ~isMemoryless) => inResidency

====
