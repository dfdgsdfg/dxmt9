---- MODULE PeConstCutAndEventStallKick ----
EXTENDS Naturals, FiniteSets

\* Formal safety model for Phase 1 PE optimizations:
\*  1) Shader `maxConstF` partial-range constant cut (`ConstShadow::dirtyRangeBelow`
\*     + `clearDirtyRange`): emitting only dirty registers `< boundLimit` while
\*     preserving dirty bits `>= boundLimit` for subsequent higher-limit shaders.
\*  2) Matrix opcode span accounting (`M4x4`/`M3x4` -> 4 regs, `M4x3`/`M3x3` -> 3,
\*     `M3x2` -> 2): `analyzeD3dbcConstMeta` must cover the full register span.
\*  3) Adaptive `D3DQUERYTYPE_EVENT` stall-kick (`PeEventStallTracker`): once
\*     stalls hit threshold, `Issue(END)` eagerly flushes the pending chunk.

CONSTANTS
  MaxSteps,
  FaultCutDropsHighDirty,
  FaultMatrixOpcodeUndercut

ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultCutDropsHighDirty \in BOOLEAN
ASSUME FaultMatrixOpcodeUndercut \in BOOLEAN

Regs == 0..3
Values == 0..2
Limits == {0, 2, 4}

VARIABLES
  peLive,
  unixServer,
  dirty,
  boundLimit,
  shaderReads,
  stallCount,
  eventPendingChunk,
  drawObservedFault,
  stepCount

vars == <<peLive, unixServer, dirty, boundLimit, shaderReads,
          stallCount, eventPendingChunk, drawObservedFault, stepCount>>

TypeInvariant ==
  /\ peLive \in [Regs -> Values]
  /\ unixServer \in [Regs -> Values]
  /\ dirty \subseteq Regs
  /\ boundLimit \in Limits
  /\ shaderReads \subseteq Regs
  /\ stallCount \in 0..2
  /\ eventPendingChunk \in BOOLEAN
  /\ drawObservedFault \in BOOLEAN
  /\ stepCount \in 0..MaxSteps

Init ==
  /\ peLive = [r \in Regs |-> 0]
  /\ unixServer = [r \in Regs |-> 0]
  /\ dirty = {}
  /\ boundLimit = 0
  /\ shaderReads = {}
  /\ stallCount = 0
  /\ eventPendingChunk = FALSE
  /\ drawObservedFault = FALSE
  /\ stepCount = 0

\* Application writes a float constant register on PE.
SetConst(r, v) ==
  /\ stepCount < MaxSteps
  /\ peLive' = [peLive EXCEPT ![r] = v]
  /\ dirty' = IF v /= peLive[r] THEN dirty \union {r} ELSE dirty
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<unixServer, boundLimit, shaderReads, stallCount,
                 eventPendingChunk, drawObservedFault>>

\* Application binds a shader with analyzed maxConstF limit (or matrix opcode).
BindShader(limit, isMatrix) ==
  /\ stepCount < MaxSteps
  /\ LET actualReads == IF isMatrix THEN Regs ELSE {r \in Regs : r < limit}
         analyzedLimit == IF isMatrix /\ FaultMatrixOpcodeUndercut THEN 2
                          ELSE IF isMatrix THEN 4
                          ELSE limit
     IN
     /\ boundLimit' = analyzedLimit
     /\ shaderReads' = actualReads
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<peLive, unixServer, dirty, stallCount,
                    eventPendingChunk, drawObservedFault>>

\* Draw emits dirty registers strictly below `boundLimit` and clears only them.
Draw ==
  /\ stepCount < MaxSteps
  /\ LET emitted == {r \in dirty : r < boundLimit}
         nextServer == [r \in Regs |-> IF r \in emitted THEN peLive[r] ELSE unixServer[r]]
         nextDirty == IF FaultCutDropsHighDirty THEN {} ELSE dirty \ emitted
         badRead == \E r \in shaderReads : nextServer[r] /= peLive[r]
     IN
     /\ unixServer' = nextServer
     /\ dirty' = nextDirty
     /\ drawObservedFault' = (drawObservedFault \/ badRead)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<peLive, boundLimit, shaderReads, stallCount, eventPendingChunk>>

\* Chunk barrier / StateBlock flush emits ALL dirty registers regardless of limit.
BarrierFlush ==
  /\ stepCount < MaxSteps
  /\ dirty /= {}
  /\ unixServer' = [r \in Regs |-> IF r \in dirty THEN peLive[r] ELSE unixServer[r]]
  /\ dirty' = {}
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<peLive, boundLimit, shaderReads, stallCount,
                 eventPendingChunk, drawObservedFault>>

\* Adaptive EVENT query Issue(END) + GetData(FLUSH) stall tracking.
EventIssueEnd ==
  /\ stepCount < MaxSteps
  /\ IF stallCount = 2 THEN
       \* Eagerly flushes chunk on Issue(END).
       eventPendingChunk' = FALSE
     ELSE
       eventPendingChunk' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<peLive, unixServer, dirty, boundLimit, shaderReads,
                 stallCount, drawObservedFault>>

EventGetDataFlushStall ==
  /\ stepCount < MaxSteps
  /\ eventPendingChunk = TRUE
  /\ eventPendingChunk' = FALSE
  /\ stallCount' = IF stallCount < 2 THEN stallCount + 1 ELSE 2
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<peLive, unixServer, dirty, boundLimit, shaderReads,
                 drawObservedFault>>

DoneStutter ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

Next ==
  \/ \E r \in Regs, v \in Values : SetConst(r, v)
  \/ \E lim \in Limits : BindShader(lim, FALSE)
  \/ BindShader(4, TRUE)
  \/ Draw
  \/ BarrierFlush
  \/ EventIssueEnd
  \/ EventGetDataFlushStall
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

\* Inductive invariant: every register where PE live != Unix server must stay dirty.
DirtyCoversDiff ==
  \A r \in Regs : peLive[r] /= unixServer[r] => r \in dirty

\* Safety invariant: no draw ever observes a stale constant register.
NoStaleReadOnDraw == ~drawObservedFault

====
