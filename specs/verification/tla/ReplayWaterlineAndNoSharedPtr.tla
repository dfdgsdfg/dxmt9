---- MODULE ReplayWaterlineAndNoSharedPtr ----
EXTENDS Naturals, Sequences, FiniteSets

\* Formal safety model for lock-free monotonic `ReplayWaterlineTracker` replacing
\* per-snapshot `std::shared_ptr<void>` (`BufferRenameRingEntry::replayResidency`):
\*   1) Out-of-order token retirement: retiring token `t` must NEVER advance
\*      `replayWaterline` past any earlier still-active token `t' < t`.
\*   2) Zero-gap handoff from capture to GPU watermark: encode worker MUST stamp
\*      `slotLastUsed[s] = gpuSeq` BEFORE releasing `token`, so a captured slot
\*      cannot be overwritten or trimmed in the gap between replay and GPU run.
\*   3) Destroy/reclaim protection: `markBufferDestroyAndGc` / `reclaimCompleted`
\*      MUST wait until BOTH `lastUsed <= completedGpuSeq` AND
\*      `recordLastReplay <= replayWaterline` before freeing the record.

CONSTANTS
  MaxTokens,
  MaxGpuSeq,
  MaxSteps,
  FaultOutOfOrderOvertake,
  FaultReleaseBeforeMark,
  FaultReclaimDuringReplay

ASSUME MaxTokens \in Nat /\ MaxTokens >= 2
ASSUME MaxGpuSeq \in Nat /\ MaxGpuSeq >= 2
ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultOutOfOrderOvertake \in BOOLEAN
ASSUME FaultReleaseBeforeMark \in BOOLEAN
ASSUME FaultReclaimDuringReplay \in BOOLEAN

Slots == {0, 1}
Vals == 1..2

VARIABLES
  nextToken,         \* 0..MaxTokens
  retiredTokens,     \* SUBSET (1..MaxTokens)
  replayWaterline,   \* 0..MaxTokens
  gpuSeq,            \* 0..MaxGpuSeq
  completedGpuSeq,   \* 0..MaxGpuSeq
  slotVal,           \* [Slots -> Vals]
  slotLastUsed,      \* [Slots -> 0..MaxGpuSeq]
  slotLastReplay,    \* [Slots -> 0..MaxTokens]
  recordLastReplay,  \* 0..MaxTokens
  recordDestroyPend, \* BOOLEAN
  recordFreed,       \* BOOLEAN
  \* Queued admissions awaiting encode: [token |-> t, slot |-> s, expected |-> v]
  queuedReplays,
  \* GPU in-flight draws after encode: [seq |-> q, slot |-> s, expected |-> v]
  gpuInFlight,
  replayFault,
  reclaimFault,
  stepCount

vars == <<nextToken, retiredTokens, replayWaterline, gpuSeq, completedGpuSeq,
          slotVal, slotLastUsed, slotLastReplay, recordLastReplay,
          recordDestroyPend, recordFreed, queuedReplays, gpuInFlight,
          replayFault, reclaimFault, stepCount>>

Max2(a, b) == IF a >= b THEN a ELSE b

\* Contiguous retired prefix above `cur` (models 64-bit sliding bitmask).
ContiguousWaterline(cur, retired) ==
  IF cur = nextToken THEN cur
  ELSE LET unretired == {t \in (cur + 1)..nextToken : t \notin retired}
       IN IF unretired = {} THEN nextToken
          ELSE (CHOOSE m \in unretired : \A x \in unretired : m <= x) - 1

TypeInvariant ==
  /\ nextToken \in 0..MaxTokens
  /\ retiredTokens \subseteq (1..MaxTokens)
  /\ replayWaterline \in 0..MaxTokens
  /\ replayWaterline <= nextToken
  /\ gpuSeq \in 0..MaxGpuSeq
  /\ completedGpuSeq \in 0..MaxGpuSeq
  /\ completedGpuSeq <= gpuSeq
  /\ slotVal \in [Slots -> Vals]
  /\ slotLastUsed \in [Slots -> 0..MaxGpuSeq]
  /\ slotLastReplay \in [Slots -> 0..MaxTokens]
  /\ recordLastReplay \in 0..MaxTokens
  /\ recordDestroyPend \in BOOLEAN
  /\ recordFreed \in BOOLEAN
  /\ replayFault \in BOOLEAN
  /\ reclaimFault \in BOOLEAN
  /\ stepCount \in 0..MaxSteps

Init ==
  /\ nextToken = 0
  /\ retiredTokens = {}
  /\ replayWaterline = 0
  /\ gpuSeq = 0
  /\ completedGpuSeq = 0
  /\ slotVal = [s \in Slots |-> 1]
  /\ slotLastUsed = [s \in Slots |-> 0]
  /\ slotLastReplay = [s \in Slots |-> 0]
  /\ recordLastReplay = 0
  /\ recordDestroyPend = FALSE
  /\ recordFreed = FALSE
  /\ queuedReplays = {}
  /\ gpuInFlight = {}
  /\ replayFault = FALSE
  /\ reclaimFault = FALSE
  /\ stepCount = 0

\* Producer captures a slot and acquires a monotonic replay token.
CaptureAdmission(s) ==
  /\ stepCount < MaxSteps
  /\ ~recordFreed
  /\ ~recordDestroyPend
  /\ nextToken < MaxTokens
  /\ LET tok == nextToken + 1
     IN /\ nextToken' = tok
        /\ slotLastReplay' = [slotLastReplay EXCEPT ![s] = Max2(@, tok)]
        /\ recordLastReplay' = Max2(recordLastReplay, tok)
        /\ queuedReplays' = queuedReplays \union
             {[token |-> tok, slot |-> s, expected |-> slotVal[s]]}
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<retiredTokens, replayWaterline, gpuSeq, completedGpuSeq,
                       slotVal, slotLastUsed, recordDestroyPend, recordFreed,
                       gpuInFlight, replayFault, reclaimFault>>

\* Ingress aborts an admitted chunk before enqueue: RAII guard retires token.
AbortAdmission ==
  /\ stepCount < MaxSteps
  /\ queuedReplays # {}
  /\ \E q \in queuedReplays :
       LET newRetired == retiredTokens \union {q.token}
           newWl == IF FaultOutOfOrderOvertake
                    THEN Max2(replayWaterline, q.token)
                    ELSE ContiguousWaterline(replayWaterline, newRetired)
       IN /\ queuedReplays' = queuedReplays \ {q}
          /\ retiredTokens' = newRetired
          /\ replayWaterline' = newWl
          /\ stepCount' = stepCount + 1
          /\ UNCHANGED <<nextToken, gpuSeq, completedGpuSeq, slotVal, slotLastUsed,
                         slotLastReplay, recordLastReplay, recordDestroyPend,
                         recordFreed, gpuInFlight, replayFault, reclaimFault>>

\* Encode worker encodes a queued replay:
\* Normal: stamps `slotLastUsed[s] = nextSeq` BEFORE retiring `q.token`.
\* FaultReleaseBeforeMark: retires `q.token` WITHOUT stamping `slotLastUsed[s]`,
\* leaving an unprotected gap while the draw enters `gpuInFlight`.
EncodeQueuedReplay ==
  /\ stepCount < MaxSteps
  /\ queuedReplays # {}
  /\ gpuSeq < MaxGpuSeq
  /\ \E q \in queuedReplays :
       LET nextSeq == gpuSeq + 1
           newRetired == retiredTokens \union {q.token}
           newWl == IF FaultOutOfOrderOvertake
                    THEN Max2(replayWaterline, q.token)
                    ELSE ContiguousWaterline(replayWaterline, newRetired)
           corrupt == (slotVal[q.slot] # q.expected) \/ recordFreed
       IN /\ gpuSeq' = nextSeq
          /\ slotLastUsed' = IF FaultReleaseBeforeMark
                             THEN slotLastUsed
                             ELSE [slotLastUsed EXCEPT ![q.slot] = Max2(@, nextSeq)]
          /\ queuedReplays' = queuedReplays \ {q}
          /\ gpuInFlight' = gpuInFlight \union
               {[seq |-> nextSeq, slot |-> q.slot, expected |-> q.expected]}
          /\ retiredTokens' = newRetired
          /\ replayWaterline' = newWl
          /\ replayFault' = (replayFault \/ corrupt)
          /\ stepCount' = stepCount + 1
          /\ UNCHANGED <<nextToken, completedGpuSeq, slotVal, slotLastReplay,
                         recordLastReplay, recordDestroyPend, recordFreed, reclaimFault>>

\* Producer overwrites a slot it considers idle (`lastUsed <= completedGpuSeq /\ lastReplay <= replayWaterline`).
OverwriteIdleSlot(s, v) ==
  /\ stepCount < MaxSteps
  /\ ~recordFreed
  /\ slotLastUsed[s] <= completedGpuSeq
  /\ slotLastReplay[s] <= replayWaterline
  /\ LET corrupt ==
           (\E q \in queuedReplays : q.slot = s /\ q.expected # v) \/
           (\E g \in gpuInFlight : g.slot = s /\ g.expected # v)
     IN /\ slotVal' = [slotVal EXCEPT ![s] = v]
        /\ replayFault' = (replayFault \/ corrupt)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<nextToken, retiredTokens, replayWaterline, gpuSeq,
                       completedGpuSeq, slotLastUsed, slotLastReplay,
                       recordLastReplay, recordDestroyPend, recordFreed,
                       queuedReplays, gpuInFlight, reclaimFault>>

GpuComplete ==
  /\ stepCount < MaxSteps
  /\ completedGpuSeq < gpuSeq
  /\ LET nextDone == completedGpuSeq + 1
         retiring == {g \in gpuInFlight : g.seq <= nextDone}
         corrupt == (\E g \in retiring : slotVal[g.slot] # g.expected) \/
                    (retiring # {} /\ recordFreed)
     IN /\ completedGpuSeq' = nextDone
        /\ gpuInFlight' = gpuInFlight \ retiring
        /\ replayFault' = (replayFault \/ corrupt)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<nextToken, retiredTokens, replayWaterline, gpuSeq,
                       slotVal, slotLastUsed, slotLastReplay, recordLastReplay,
                       recordDestroyPend, recordFreed, queuedReplays, reclaimFault>>

MarkDestroy ==
  /\ stepCount < MaxSteps
  /\ ~recordDestroyPend
  /\ ~recordFreed
  /\ recordDestroyPend' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<nextToken, retiredTokens, replayWaterline, gpuSeq,
                 completedGpuSeq, slotVal, slotLastUsed, slotLastReplay,
                 recordLastReplay, recordFreed, queuedReplays, gpuInFlight,
                 replayFault, reclaimFault>>

ReclaimDestroyedRecord ==
  /\ stepCount < MaxSteps
  /\ recordDestroyPend
  /\ ~recordFreed
  /\ (\A s \in Slots : slotLastUsed[s] <= completedGpuSeq)
  /\ (FaultReclaimDuringReplay \/ recordLastReplay <= replayWaterline)
  /\ LET live == (queuedReplays # {}) \/ (gpuInFlight # {})
     IN /\ recordFreed' = TRUE
        /\ reclaimFault' = (reclaimFault \/ live)
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<nextToken, retiredTokens, replayWaterline, gpuSeq,
                       completedGpuSeq, slotVal, slotLastUsed, slotLastReplay,
                       recordLastReplay, recordDestroyPend, queuedReplays,
                       gpuInFlight, replayFault>>

Done ==
  /\ (stepCount = MaxSteps \/ recordFreed)
  /\ UNCHANGED vars

Next ==
  \/ \E s \in Slots : CaptureAdmission(s)
  \/ AbortAdmission
  \/ EncodeQueuedReplay
  \/ \E s \in Slots, v \in Vals : OverwriteIdleSlot(s, v)
  \/ GpuComplete
  \/ MarkDestroy
  \/ ReclaimDestroyedRecord
  \/ Done

Spec == Init /\ [][Next]_vars

NoReplayOverwrite == ~replayFault
NoReclaimDuringReplay == ~reclaimFault

====
