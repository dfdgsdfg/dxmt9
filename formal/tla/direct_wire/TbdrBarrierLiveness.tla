---- MODULE TbdrBarrierLiveness ----
EXTENDS Naturals, TLC

\* Formal safety refinement model for `dxmt9::direct_wire::CbHazardTracker`
\* (`src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp`) on single-queue Metal 4.
\*
\* Models the 3x3 (consumerStage x producerStage) barrier epoch matrix across
\* RenderPass (Vertex / Fragment stages), dynamic draw-time sampled textures,
\* Blit encoders, and cross-CB commits without MTLEvent drains.
\*
\* Separates `tracked` state (what CbHazardTracker believes) from `hw` state
\* (actual GPU queue timeline) so bugs like conflating producer stages or
\* resetting epochs on CB commit are caught as hardware hazard violations.

CONSTANTS
  SkipRawWait,
  SkipWarWait,
  ConflateProducerStages,
  ResetOnCommit,
  SkipWatermarkWait

Resources == {1, 2}
Stages == {"B", "V", "F"}
MaxEpoch == 3

VARIABLES
  epoch,
  waited,           \* [c \in Stages |-> [p \in Stages |-> 0..MaxEpoch]] (tracker)
  hwWaited,         \* [c \in Stages |-> [p \in Stages |-> 0..MaxEpoch]] (GPU)
  trkWrite,         \* [r \in Resources |-> 0..MaxEpoch]
  trkWriteStage,    \* [r \in Resources |-> {"None", "B", "F"}]
  trkRead,          \* [r \in Resources |-> 0..MaxEpoch]
  trkReadStage,     \* [r \in Resources |-> {"None", "B", "V", "F"}]
  untrackedWrite,   \* [p \in Stages |-> 0..MaxEpoch] (external/evicted write watermarks)
  untrackedRead,    \* [p \in Stages |-> 0..MaxEpoch] (unknown/evicted read watermarks)
  hwWrite,          \* [r \in Resources |-> 0..MaxEpoch]
  hwWriteStage,     \* [r \in Resources |-> {"None", "B", "F"}]
  hwRead,           \* [r \in Resources |-> 0..MaxEpoch]
  hwReadStage,      \* [r \in Resources |-> {"None", "B", "V", "F"}]
  rawFault,
  warFault,
  wawFault

vars == <<
  epoch, waited, hwWaited,
  trkWrite, trkWriteStage, trkRead, trkReadStage,
  untrackedWrite, untrackedRead,
  hwWrite, hwWriteStage, hwRead, hwReadStage,
  rawFault, warFault, wawFault
>>

ZeroMatrix == [c \in Stages |-> [p \in Stages |-> 0]]
ZeroStageVec == [p \in Stages |-> 0]

Init ==
  /\ epoch = 0
  /\ waited = ZeroMatrix
  /\ hwWaited = ZeroMatrix
  /\ trkWrite = [r \in Resources |-> 0]
  /\ trkWriteStage = [r \in Resources |-> "None"]
  /\ trkRead = [r \in Resources |-> 0]
  /\ trkReadStage = [r \in Resources |-> "None"]
  /\ untrackedWrite = ZeroStageVec
  /\ untrackedRead = ZeroStageVec
  /\ hwWrite = [r \in Resources |-> 0]
  /\ hwWriteStage = [r \in Resources |-> "None"]
  /\ hwRead = [r \in Resources |-> 0]
  /\ hwReadStage = [r \in Resources |-> "None"]
  /\ rawFault = FALSE
  /\ warFault = FALSE
  /\ wawFault = FALSE

\* Advance a 3x3 matrix for consumer set C and producer set P to target epoch e.
AdvanceMatrix(M, C, P, e) ==
  [c \in Stages |->
    [p \in Stages |->
      IF (c \in C) /\ (p \in P) /\ (e > M[c][p]) THEN e ELSE M[c][p]]]

WatermarkProducers(W, M, cons) ==
  IF SkipWatermarkWait THEN {}
  ELSE {p \in Stages : W[p] > 0 /\ W[p] > M[cons][p]}

\* RenderPass writes `w` (Fragment stage) and dynamically samples `s` (either
\* Fragment or Vertex stage when `s /= 0`) after pass-open WAW/WAR planning.
RenderPass(w, s, vertSample) ==
  /\ epoch < MaxEpoch
  /\ w \in Resources
  /\ s \in {0} \cup (Resources \ {w})
  /\ LET \* Step 1: Pass-open WAW/WAR barrier on attachment `w` (consumer = "F").
         wawProd ==
           (IF trkWriteStage[w] /= "None" /\ trkWrite[w] > waited["F"][trkWriteStage[w]]
            THEN {trkWriteStage[w]} ELSE {})
           \cup WatermarkProducers(untrackedWrite, waited, "F")
         warProd ==
           IF SkipWarWait THEN {}
           ELSE (IF trkReadStage[w] /= "None" /\ trkRead[w] > waited["F"][trkReadStage[w]]
                 THEN {trkReadStage[w]} ELSE {})
                \cup WatermarkProducers(untrackedRead, waited, "F")
         openProd == wawProd \cup warProd
         \* Hardware only waits for the exact producer stages passed to the barrier.
         hwAfterOpen ==
           IF openProd /= {} THEN AdvanceMatrix(hwWaited, {"F"}, openProd, epoch) ELSE hwWaited
         \* Buggy tracker (ConflateProducerStages) marks ALL producers as waited for "F".
         trkAfterOpen ==
           IF openProd /= {}
           THEN AdvanceMatrix(waited, {"F"}, IF ConflateProducerStages THEN Stages ELSE openProd, epoch)
           ELSE waited
         \* Step 2: Draw-time RAW guard on sampled texture `s` (consumer = V or F).
         rawCons == IF vertSample THEN "V" ELSE "F"
         rawProd ==
           IF SkipRawWait \/ (s = 0) THEN {}
           ELSE (IF trkWriteStage[s] /= "None" /\
                    trkWrite[s] > trkAfterOpen[rawCons][trkWriteStage[s]]
                 THEN {trkWriteStage[s]} ELSE {})
                \cup WatermarkProducers(untrackedWrite, trkAfterOpen, rawCons)
         hwAfterDraw ==
           IF rawProd /= {} THEN AdvanceMatrix(hwAfterOpen, {rawCons}, rawProd, epoch) ELSE hwAfterOpen
         trkAfterDraw ==
           IF rawProd /= {}
           THEN AdvanceMatrix(trkAfterOpen, {rawCons}, IF ConflateProducerStages THEN Stages ELSE rawProd, epoch)
           ELSE trkAfterOpen
         \* Hardware hazard checks against `hwAfterDraw`:
         rawViolated == (s /= 0) /\ hwWriteStage[s] /= "None" /\ hwWrite[s] > hwAfterDraw[rawCons][hwWriteStage[s]]
         warViolated == hwReadStage[w] /= "None" /\ hwRead[w] > hwAfterDraw["F"][hwReadStage[w]]
         wawViolated == hwWriteStage[w] /= "None" /\ hwWrite[w] > hwAfterDraw["F"][hwWriteStage[w]]
         nextEpoch == epoch + 1
     IN
       /\ rawFault' = (rawFault \/ rawViolated)
       /\ warFault' = (warFault \/ warViolated)
       /\ wawFault' = (wawFault \/ wawViolated)
       /\ waited' = trkAfterDraw
       /\ hwWaited' = hwAfterDraw
       /\ epoch' = nextEpoch
       /\ trkWrite' = [trkWrite EXCEPT ![w] = nextEpoch]
       /\ trkWriteStage' = [trkWriteStage EXCEPT ![w] = "F"]
       /\ hwWrite' = [hwWrite EXCEPT ![w] = nextEpoch]
       /\ hwWriteStage' = [hwWriteStage EXCEPT ![w] = "F"]
       /\ trkRead' = IF s /= 0 THEN [trkRead EXCEPT ![s] = nextEpoch] ELSE trkRead
       /\ trkReadStage' = IF s /= 0 THEN [trkReadStage EXCEPT ![s] = rawCons] ELSE trkReadStage
       /\ hwRead' = IF s /= 0 THEN [hwRead EXCEPT ![s] = nextEpoch] ELSE hwRead
       /\ hwReadStage' = IF s /= 0 THEN [hwReadStage EXCEPT ![s] = rawCons] ELSE hwReadStage
       /\ UNCHANGED <<untrackedWrite, untrackedRead>>

\* Blit copies from `r` (optional) into `w` (stage = "B").
BlitCopy(r, w) ==
  /\ epoch < MaxEpoch
  /\ w \in Resources
  /\ r \in {0} \cup (Resources \ {w})
  /\ LET rawProd ==
           IF SkipRawWait \/ (r = 0) THEN {}
           ELSE (IF trkWriteStage[r] /= "None" /\
                    trkWrite[r] > waited["B"][trkWriteStage[r]]
                 THEN {trkWriteStage[r]} ELSE {})
                \cup WatermarkProducers(untrackedWrite, waited, "B")
         wawProd ==
           (IF trkWriteStage[w] /= "None" /\ trkWrite[w] > waited["B"][trkWriteStage[w]]
            THEN {trkWriteStage[w]} ELSE {})
           \cup WatermarkProducers(untrackedWrite, waited, "B")
         warProd ==
           IF SkipWarWait THEN {}
           ELSE (IF trkReadStage[w] /= "None" /\ trkRead[w] > waited["B"][trkReadStage[w]]
                 THEN {trkReadStage[w]} ELSE {})
                \cup WatermarkProducers(untrackedRead, waited, "B")
         blitProd == rawProd \cup wawProd \cup warProd
         hwAfter ==
           IF blitProd /= {} THEN AdvanceMatrix(hwWaited, {"B"}, blitProd, epoch) ELSE hwWaited
         trkAfter ==
           IF blitProd /= {}
           THEN AdvanceMatrix(waited, {"B"}, IF ConflateProducerStages THEN Stages ELSE blitProd, epoch)
           ELSE waited
         rawViolated == (r /= 0) /\ hwWriteStage[r] /= "None" /\ hwWrite[r] > hwAfter["B"][hwWriteStage[r]]
         warViolated == hwReadStage[w] /= "None" /\ hwRead[w] > hwAfter["B"][hwReadStage[w]]
         wawViolated == hwWriteStage[w] /= "None" /\ hwWrite[w] > hwAfter["B"][hwWriteStage[w]]
         nextEpoch == epoch + 1
     IN
       /\ rawFault' = (rawFault \/ rawViolated)
       /\ warFault' = (warFault \/ warViolated)
       /\ wawFault' = (wawFault \/ wawViolated)
       /\ waited' = trkAfter
       /\ hwWaited' = hwAfter
       /\ epoch' = nextEpoch
       /\ trkWrite' = [trkWrite EXCEPT ![w] = nextEpoch]
       /\ trkWriteStage' = [trkWriteStage EXCEPT ![w] = "B"]
       /\ hwWrite' = [hwWrite EXCEPT ![w] = nextEpoch]
       /\ hwWriteStage' = [hwWriteStage EXCEPT ![w] = "B"]
       /\ trkRead' = IF r /= 0 THEN [trkRead EXCEPT ![r] = nextEpoch] ELSE trkRead
       /\ trkReadStage' = IF r /= 0 THEN [trkReadStage EXCEPT ![r] = "B"] ELSE trkReadStage
       /\ hwRead' = IF r /= 0 THEN [hwRead EXCEPT ![r] = nextEpoch] ELSE hwRead
       /\ hwReadStage' = IF r /= 0 THEN [hwReadStage EXCEPT ![r] = "B"] ELSE hwReadStage
       /\ UNCHANGED <<untrackedWrite, untrackedRead>>

\* Out-of-band external blit (Initializer zero-init/mipgen) writes an arbitrary
\* resource `w` in Blit stage, modeled via `untrackedWrite["B"]` watermark.
ExternalBlit(w) ==
  /\ epoch < MaxEpoch
  /\ w \in Resources
  /\ LET nextEpoch == epoch + 1
     IN
       /\ epoch' = nextEpoch
       /\ untrackedWrite' = [untrackedWrite EXCEPT !["B"] = nextEpoch]
       /\ hwWrite' = [hwWrite EXCEPT ![w] = nextEpoch]
       /\ hwWriteStage' = [hwWriteStage EXCEPT ![w] = "B"]
       /\ UNCHANGED <<waited, hwWaited, trkWrite, trkWriteStage, trkRead, trkReadStage,
                      untrackedRead, hwRead, hwReadStage, rawFault, warFault, wawFault>>

\* Capacity eviction folds a tracked entry's live write/read epochs into the
\* sound per-stage watermarks without dropping hazards or latching global state.
EvictEntry(r) ==
  /\ r \in Resources
  /\ (trkWriteStage[r] /= "None" \/ trkReadStage[r] /= "None")
  /\ untrackedWrite' =
       IF trkWriteStage[r] /= "None" /\ trkWrite[r] > untrackedWrite[trkWriteStage[r]]
       THEN [untrackedWrite EXCEPT ![trkWriteStage[r]] = trkWrite[r]]
       ELSE untrackedWrite
  /\ untrackedRead' =
       IF trkReadStage[r] /= "None" /\ trkRead[r] > untrackedRead[trkReadStage[r]]
       THEN [untrackedRead EXCEPT ![trkReadStage[r]] = trkRead[r]]
       ELSE untrackedRead
  /\ trkWrite' = [trkWrite EXCEPT ![r] = 0]
  /\ trkWriteStage' = [trkWriteStage EXCEPT ![r] = "None"]
  /\ trkRead' = [trkRead EXCEPT ![r] = 0]
  /\ trkReadStage' = [trkReadStage EXCEPT ![r] = "None"]
  /\ UNCHANGED <<epoch, waited, hwWaited, hwWrite, hwWriteStage, hwRead, hwReadStage,
                 rawFault, warFault, wawFault>>

\* Single-queue Metal 4 CB commit: no MTLEvent drain occurs on GPU (`hw*` persists).
\* Production `onCommandBufferCommitted()` compacts only entries already waited by
\* all consumers; buggy `ResetOnCommit` wipes tracked state across CB boundaries.
CommitCb ==
  /\ epoch > 0
  /\ IF ResetOnCommit
     THEN /\ trkWrite' = [r \in Resources |-> 0]
          /\ trkWriteStage' = [r \in Resources |-> "None"]
          /\ trkRead' = [r \in Resources |-> 0]
          /\ trkReadStage' = [r \in Resources |-> "None"]
          /\ untrackedWrite' = ZeroStageVec
          /\ untrackedRead' = ZeroStageVec
          /\ waited' = ZeroMatrix
     ELSE /\ trkWrite' = [r \in Resources |->
              IF trkWriteStage[r] /= "None" /\
                 (\A c \in Stages : waited[c][trkWriteStage[r]] >= trkWrite[r])
              THEN 0 ELSE trkWrite[r]]
          /\ trkWriteStage' = [r \in Resources |->
              IF trkWriteStage[r] /= "None" /\
                 (\A c \in Stages : waited[c][trkWriteStage[r]] >= trkWrite[r])
              THEN "None" ELSE trkWriteStage[r]]
          /\ trkRead' = [r \in Resources |->
              IF trkReadStage[r] /= "None" /\
                 (\A c \in Stages : waited[c][trkReadStage[r]] >= trkRead[r])
              THEN 0 ELSE trkRead[r]]
          /\ trkReadStage' = [r \in Resources |->
              IF trkReadStage[r] /= "None" /\
                 (\A c \in Stages : waited[c][trkReadStage[r]] >= trkRead[r])
              THEN "None" ELSE trkReadStage[r]]
          /\ UNCHANGED <<waited, untrackedWrite, untrackedRead>>
  /\ UNCHANGED <<epoch, hwWaited, hwWrite, hwWriteStage, hwRead, hwReadStage,
                 rawFault, warFault, wawFault>>

Done ==
  /\ epoch = MaxEpoch
  /\ UNCHANGED vars

Next ==
  \/ \E w \in Resources, s \in ({0} \cup Resources), v \in BOOLEAN : RenderPass(w, s, v)
  \/ \E r \in ({0} \cup Resources), w \in Resources : BlitCopy(r, w)
  \/ \E w \in Resources : ExternalBlit(w)
  \/ \E r \in Resources : EvictEntry(r)
  \/ CommitCb
  \/ Done

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ epoch \in 0..MaxEpoch
  /\ rawFault \in BOOLEAN
  /\ warFault \in BOOLEAN
  /\ wawFault \in BOOLEAN
  /\ \A c \in Stages, p \in Stages : waited[c][p] \in 0..MaxEpoch /\ hwWaited[c][p] \in 0..MaxEpoch
  /\ \A p \in Stages : untrackedWrite[p] \in 0..MaxEpoch /\ untrackedRead[p] \in 0..MaxEpoch

NoRawHazardViolation == ~rawFault
NoWarHazardViolation == ~warFault
NoWawHazardViolation == ~wawFault

====
