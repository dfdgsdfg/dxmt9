---- MODULE DirectWireWarmPinCache ----
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS
  AllowEarlySweep,
  SkipResetDrain

ObjIds == {1, 2}
MaxSeq == 4

VARIABLES
  objAlive,
  objPinCount,
  inWarmCache,
  warmLastUsedSeq,
  chunkUses,
  nextSeqId,
  encodedSeq,
  completedSeqId,
  resetRequested,
  resetCompleted,
  useAfterRelease

vars == <<
  objAlive, objPinCount, inWarmCache, warmLastUsedSeq,
  chunkUses, nextSeqId, encodedSeq, completedSeqId,
  resetRequested, resetCompleted, useAfterRelease
>>

Init ==
  /\ objAlive = [o \in ObjIds |-> TRUE]
  /\ objPinCount = [o \in ObjIds |-> 0]
  /\ inWarmCache = [o \in ObjIds |-> FALSE]
  /\ warmLastUsedSeq = [o \in ObjIds |-> 0]
  /\ chunkUses = [s \in 1..MaxSeq |-> {}]
  /\ nextSeqId = 1
  /\ encodedSeq = 0
  /\ completedSeqId = 0
  /\ resetRequested = FALSE
  /\ resetCompleted = FALSE
  /\ useAfterRelease = FALSE

AppReleaseObj ==
  \E o \in ObjIds :
    /\ objAlive[o]
    /\ objAlive' = [objAlive EXCEPT ![o] = FALSE]
    /\ UNCHANGED <<objPinCount, inWarmCache, warmLastUsedSeq, chunkUses,
                   nextSeqId, encodedSeq, completedSeqId, resetRequested, resetCompleted,
                   useAfterRelease>>

CaptureChunk ==
  /\ ~resetRequested
  /\ nextSeqId <= MaxSeq
  /\ \E uses \in ((SUBSET ObjIds) \ {{}}) :
       /\ \A o \in uses : objAlive[o] \/ inWarmCache[o]
       /\ LET added == {o \in uses : ~inWarmCache[o]}
          IN /\ inWarmCache' = [o \in ObjIds |-> inWarmCache[o] \/ (o \in added)]
             /\ objPinCount' = [o \in ObjIds |-> IF o \in added THEN objPinCount[o] + 1 ELSE objPinCount[o]]
             /\ warmLastUsedSeq' = [o \in ObjIds |-> IF o \in uses THEN nextSeqId ELSE warmLastUsedSeq[o]]
       /\ chunkUses' = [chunkUses EXCEPT ![nextSeqId] = uses]
       /\ nextSeqId' = nextSeqId + 1
  /\ UNCHANGED <<objAlive, encodedSeq, completedSeqId, resetRequested, resetCompleted, useAfterRelease>>

EncodeAndUseChunk ==
  LET s == encodedSeq + 1
  IN /\ s < nextSeqId
     /\ IF \E o \in chunkUses[s] : (~objAlive[o] /\ objPinCount[o] = 0)
        THEN useAfterRelease' = TRUE
        ELSE UNCHANGED useAfterRelease
     /\ encodedSeq' = s
     /\ UNCHANGED <<objAlive, objPinCount, inWarmCache, warmLastUsedSeq,
                    chunkUses, nextSeqId, completedSeqId, resetRequested, resetCompleted>>

GpuCompleteNext ==
  /\ completedSeqId < encodedSeq
  /\ completedSeqId' = completedSeqId + 1
  /\ UNCHANGED <<objAlive, objPinCount, inWarmCache, warmLastUsedSeq,
                 chunkUses, nextSeqId, encodedSeq, resetRequested, resetCompleted, useAfterRelease>>

SweepWarmCache ==
  \E o \in ObjIds :
    /\ inWarmCache[o]
    /\ (AllowEarlySweep \/ warmLastUsedSeq[o] <= completedSeqId)
    /\ inWarmCache' = [inWarmCache EXCEPT ![o] = FALSE]
    /\ objPinCount' = [objPinCount EXCEPT ![o] = @ - 1]
    /\ UNCHANGED <<objAlive, warmLastUsedSeq, chunkUses, nextSeqId, encodedSeq,
                   completedSeqId, resetRequested, resetCompleted, useAfterRelease>>

RequestReset ==
  /\ ~resetRequested
  /\ resetRequested' = TRUE
  /\ UNCHANGED <<objAlive, objPinCount, inWarmCache, warmLastUsedSeq,
                 chunkUses, nextSeqId, encodedSeq, completedSeqId, resetCompleted, useAfterRelease>>

WaitIdleAndDrainReset ==
  /\ resetRequested
  /\ ~resetCompleted
  /\ completedSeqId = nextSeqId - 1
  /\ resetCompleted' = TRUE
  /\ IF SkipResetDrain
     THEN UNCHANGED <<inWarmCache, objPinCount>>
     ELSE /\ inWarmCache' = [o \in ObjIds |-> FALSE]
          /\ objPinCount' = [o \in ObjIds |-> 0]
  /\ UNCHANGED <<objAlive, warmLastUsedSeq, chunkUses, nextSeqId, encodedSeq,
                 completedSeqId, resetRequested, useAfterRelease>>

Next ==
  \/ AppReleaseObj
  \/ CaptureChunk
  \/ EncodeAndUseChunk
  \/ GpuCompleteNext
  \/ SweepWarmCache
  \/ RequestReset
  \/ WaitIdleAndDrainReset

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ \A o \in ObjIds : objPinCount[o] \in 0..2
  /\ encodedSeq < nextSeqId
  /\ completedSeqId <= encodedSeq

NoUseAfterRelease ==
  ~useAfterRelease

AtMostOnePinPerObject ==
  \A o \in ObjIds : objPinCount[o] <= 1

NoPinLeakAfterResetDrain ==
  resetCompleted => \A o \in ObjIds : objPinCount[o] = 0 /\ ~inWarmCache[o]

====
