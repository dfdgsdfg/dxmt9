---- MODULE TbdrBarrierLiveness ----
EXTENDS Naturals, TLC

\* Formal safety refinement model for `dxmt9::direct_wire::CbHazardTracker`
\* (`src/dxmt9/dxmt9_tbdr_barrier_tracker.hpp`).
\*
\* Models per-resource monotonic barrier epochs across RenderPass (Vertex /
\* Fragment stages) and Blit encoders within one CommandBuffer, proving that
\* eliding blanket MTLFence / MTLStageAll barriers between independent passes
\* never misses a RAW, WAR, or WAW hazard.

CONSTANTS
  SkipRawWait,
  SkipWarWait

Resources == {1, 2}
MaxEpoch == 4

VARIABLES
  epoch,          \* 0..MaxEpoch (number of barrier-producing encoders completed)
  waitedVertex,   \* 0..MaxEpoch
  waitedFragment, \* 0..MaxEpoch
  waitedBlit,     \* 0..MaxEpoch
  lastWrite,      \* [r \in Resources |-> 0..MaxEpoch]
  lastRead,       \* [r \in Resources |-> 0..MaxEpoch]
  rawFault,       \* BOOLEAN
  warFault,       \* BOOLEAN
  wawFault        \* BOOLEAN

vars == <<
  epoch, waitedVertex, waitedFragment, waitedBlit,
  lastWrite, lastRead, rawFault, warFault, wawFault
>>

Init ==
  /\ epoch = 0
  /\ waitedVertex = 0
  /\ waitedFragment = 0
  /\ waitedBlit = 0
  /\ lastWrite = [r \in Resources |-> 0]
  /\ lastRead = [r \in Resources |-> 0]
  /\ rawFault = FALSE
  /\ warFault = FALSE
  /\ wawFault = FALSE

\* RenderPass writes `w` (Fragment/Attachment stage) and samples `s` (either
\* Fragment or Vertex stage when `s /= 0`).
RenderPass(w, s, vertSample) ==
  /\ epoch < MaxEpoch
  /\ w \in Resources
  /\ s \in {0} \cup (Resources \ {w})
  /\ LET needFragForWaw == lastWrite[w] > waitedFragment
         needFragForWar == (~SkipWarWait) /\ (lastRead[w] > waitedFragment)
         needFragForRaw == (~SkipRawWait) /\ (s /= 0) /\ (~vertSample) /\ (lastWrite[s] > waitedFragment)
         needVertForRaw == (~SkipRawWait) /\ (s /= 0) /\ vertSample /\ (lastWrite[s] > waitedVertex)
         newWaitedFrag == IF needFragForWaw \/ needFragForWar \/ needFragForRaw THEN epoch ELSE waitedFragment
         newWaitedVert == IF needVertForRaw THEN epoch ELSE waitedVertex
         rawViolated == (s /= 0) /\ (IF vertSample THEN lastWrite[s] > newWaitedVert ELSE lastWrite[s] > newWaitedFrag)
         warViolated == lastRead[w] > newWaitedFrag
         wawViolated == lastWrite[w] > newWaitedFrag
         nextEpoch == epoch + 1
     IN
       /\ rawFault' = (rawFault \/ rawViolated)
       /\ warFault' = (warFault \/ warViolated)
       /\ wawFault' = (wawFault \/ wawViolated)
       /\ waitedFragment' = newWaitedFrag
       /\ waitedVertex' = newWaitedVert
       /\ waitedBlit' = waitedBlit
       /\ epoch' = nextEpoch
       /\ lastWrite' = [lastWrite EXCEPT ![w] = nextEpoch]
       /\ lastRead' = IF s /= 0 THEN [lastRead EXCEPT ![s] = nextEpoch] ELSE lastRead

\* Blit copies from `r` (optional) into `w`.
BlitCopy(r, w) ==
  /\ epoch < MaxEpoch
  /\ w \in Resources
  /\ r \in {0} \cup (Resources \ {w})
  /\ LET needForRaw == (~SkipRawWait) /\ (r /= 0) /\ (lastWrite[r] > waitedBlit)
         needForWaw == lastWrite[w] > waitedBlit
         needForWar == (~SkipWarWait) /\ (lastRead[w] > waitedBlit)
         newWaitedBlit == IF needForRaw \/ needForWaw \/ needForWar THEN epoch ELSE waitedBlit
         rawViolated == (r /= 0) /\ (lastWrite[r] > newWaitedBlit)
         warViolated == lastRead[w] > newWaitedBlit
         wawViolated == lastWrite[w] > newWaitedBlit
         nextEpoch == epoch + 1
     IN
       /\ rawFault' = (rawFault \/ rawViolated)
       /\ warFault' = (warFault \/ warViolated)
       /\ wawFault' = (wawFault \/ wawViolated)
       /\ waitedBlit' = newWaitedBlit
       /\ waitedVertex' = waitedVertex
       /\ waitedFragment' = waitedFragment
       /\ epoch' = nextEpoch
       /\ lastWrite' = [lastWrite EXCEPT ![w] = nextEpoch]
       /\ lastRead' = IF r /= 0 THEN [lastRead EXCEPT ![r] = nextEpoch] ELSE lastRead

\* CommandBuffer boundary resets all intra-CB hazard epochs (cross-CB event orders them).
CommitCb ==
  /\ epoch > 0
  /\ epoch' = 0
  /\ waitedVertex' = 0
  /\ waitedFragment' = 0
  /\ waitedBlit' = 0
  /\ lastWrite' = [r \in Resources |-> 0]
  /\ lastRead' = [r \in Resources |-> 0]
  /\ UNCHANGED <<rawFault, warFault, wawFault>>

Next ==
  \/ \E w \in Resources, s \in ({0} \cup Resources), v \in BOOLEAN : RenderPass(w, s, v)
  \/ \E r \in ({0} \cup Resources), w \in Resources : BlitCopy(r, w)
  \/ CommitCb

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ epoch \in 0..MaxEpoch
  /\ waitedVertex \in 0..MaxEpoch
  /\ waitedFragment \in 0..MaxEpoch
  /\ waitedBlit \in 0..MaxEpoch
  /\ waitedVertex <= epoch
  /\ waitedFragment <= epoch
  /\ waitedBlit <= epoch
  /\ rawFault \in BOOLEAN
  /\ warFault \in BOOLEAN
  /\ wawFault \in BOOLEAN

NoRawHazardViolation == ~rawFault
NoWarHazardViolation == ~warFault
NoWawHazardViolation == ~wawFault

====
