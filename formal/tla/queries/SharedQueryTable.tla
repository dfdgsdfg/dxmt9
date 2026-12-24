---- MODULE SharedQueryTable ----
(*
 * Refinement & concurrency model for D3D9 Shared Query Result Table
 * (`D9CSharedQuerySlot` + `OcclusionResult::publishToSharedSlot`).
 *
 * Models an occlusion query slot reused across generations 1..MaxGen with:
 *   - Asynchronous prefix + tail Metal command buffer completion handlers
 *   - BEGIN sentinel (+1 on pending) preventing early prefix publish before END
 *   - Monotonic `peEndGen` / `readyGen` + `activeToken` guarding against ABA/stale reads
 *   - `completedSeqId >= slotEndSeqId` GPU completion waterline gate
 *   - Device Reset epoch invalidation
 *)
EXTENDS Naturals

CONSTANT Mode
ASSUME Mode \in {"Normal", "MissingPendingZero", "StaleGenRead", "StaleEpochAfterReset", "MissingResetResync"}

MaxGen == 2
MaxSeq == 6
Contribs == {1, 2}

VARIABLES peEndGen, peInBeginOnly, endPendingUnix,
          activeToken, unixEndGen, unixState, pending, accumSamples,
          prefixAdded, prefixDone, prefixSamples,
          tailAdded, tailDone, tailSamples,
          expectedSamples, endSeq, completedSeqId, curEpoch,
          slotToken, slotReadyGen, slotEndSeqId, slotResultValue, slotEpoch,
          staleReadObserved, mismatchObserved, prematureGpuObserved,
          staleEpochObserved

vars == <<peEndGen, peInBeginOnly, endPendingUnix,
          activeToken, unixEndGen, unixState, pending, accumSamples,
          prefixAdded, prefixDone, prefixSamples,
          tailAdded, tailDone, tailSamples,
          expectedSamples, endSeq, completedSeqId, curEpoch,
          slotToken, slotReadyGen, slotEndSeqId, slotResultValue, slotEpoch,
          staleReadObserved, mismatchObserved, prematureGpuObserved,
          staleEpochObserved>>

Init ==
  /\ peEndGen = 0
  /\ peInBeginOnly = FALSE
  /\ endPendingUnix = FALSE
  /\ activeToken = 0
  /\ unixEndGen = 0
  /\ unixState = "Idle"
  /\ pending = 0
  /\ accumSamples = 0
  /\ prefixAdded = FALSE
  /\ prefixDone = FALSE
  /\ prefixSamples = 0
  /\ tailAdded = FALSE
  /\ tailDone = FALSE
  /\ tailSamples = 0
  /\ expectedSamples = 0
  /\ endSeq = 0
  /\ completedSeqId = 0
  /\ curEpoch = 1
  /\ slotToken = 0
  /\ slotReadyGen = 0
  /\ slotEndSeqId = 0
  /\ slotResultValue = 0
  /\ slotEpoch = 1
  /\ staleReadObserved = FALSE
  /\ mismatchObserved = FALSE
  /\ prematureGpuObserved = FALSE
  /\ staleEpochObserved = FALSE

IssueBegin ==
  /\ peEndGen < MaxGen
  /\ ~peInBeginOnly
  /\ ~endPendingUnix
  /\ unixState \in {"Idle", "Resolved"}
  /\ peInBeginOnly' = TRUE
  /\ activeToken' = activeToken + 2
  /\ slotToken' = activeToken + 2
  /\ IF Mode = "StaleGenRead"
     THEN UNCHANGED slotReadyGen
     ELSE slotReadyGen' = 0
  /\ unixState' = "Begun"
  /\ pending' = 1   (* sentinel keeps pending > 0 until UnixAcceptEnd finishes *)
  /\ accumSamples' = 0
  /\ expectedSamples' = 0
  /\ prefixAdded' = FALSE
  /\ prefixDone' = FALSE
  /\ prefixSamples' = 0
  /\ tailAdded' = FALSE
  /\ tailDone' = FALSE
  /\ tailSamples' = 0
  /\ UNCHANGED <<peEndGen, endPendingUnix, unixEndGen, endSeq, completedSeqId, curEpoch,
                 slotEndSeqId, slotResultValue, slotEpoch,
                 staleReadObserved, mismatchObserved, prematureGpuObserved,
                 staleEpochObserved>>

RecordPrefix(s) ==
  /\ s \in Contribs
  /\ unixState = "Begun"
  /\ ~prefixAdded
  /\ prefixAdded' = TRUE
  /\ prefixSamples' = s
  /\ expectedSamples' = expectedSamples + s
  /\ pending' = pending + 1
  /\ UNCHANGED <<peEndGen, peInBeginOnly, endPendingUnix, activeToken, unixEndGen, unixState,
                 accumSamples, prefixDone, tailAdded, tailDone, tailSamples,
                 endSeq, completedSeqId, curEpoch, slotToken, slotReadyGen,
                 slotEndSeqId, slotResultValue, slotEpoch,
                 staleReadObserved, mismatchObserved, prematureGpuObserved,
                 staleEpochObserved>>

RecordTail(s) ==
  /\ s \in Contribs
  /\ unixState = "Begun"
  /\ prefixAdded   (* prefix CB precedes tail CB within one query *)
  /\ ~tailAdded
  /\ tailAdded' = TRUE
  /\ tailSamples' = s
  /\ expectedSamples' = expectedSamples + s
  /\ pending' = pending + 1
  /\ UNCHANGED <<peEndGen, peInBeginOnly, endPendingUnix, activeToken, unixEndGen, unixState,
                 accumSamples, prefixAdded, prefixDone, prefixSamples,
                 tailDone, endSeq, completedSeqId, curEpoch, slotToken,
                 slotReadyGen, slotEndSeqId, slotResultValue, slotEpoch,
                 staleReadObserved, mismatchObserved, prematureGpuObserved,
                 staleEpochObserved>>

PeIssueEnd ==
  /\ peInBeginOnly
  /\ ~endPendingUnix
  /\ peEndGen < MaxGen
  /\ peInBeginOnly' = FALSE
  /\ peEndGen' = peEndGen + 1
  /\ endPendingUnix' = TRUE
  /\ UNCHANGED <<activeToken, unixEndGen, unixState, pending, accumSamples,
                 prefixAdded, prefixDone, prefixSamples,
                 tailAdded, tailDone, tailSamples, expectedSamples,
                 endSeq, completedSeqId, curEpoch, slotToken, slotReadyGen,
                 slotEndSeqId, slotResultValue, slotEpoch,
                 staleReadObserved, mismatchObserved, prematureGpuObserved,
                 staleEpochObserved>>

UnixAcceptEnd ==
  /\ endPendingUnix
  /\ unixState = "Begun"
  /\ LET nextGen == unixEndGen + 1
         nextSeq == endSeq + 1
     IN /\ nextSeq <= MaxSeq
        /\ endPendingUnix' = FALSE
        /\ unixEndGen' = nextGen
        /\ endSeq' = nextSeq
        /\ LET rem == pending - 1
           IN /\ pending' = rem
              /\ IF rem = 0
                 THEN /\ slotEndSeqId' = nextSeq
                      /\ slotResultValue' = accumSamples
                      /\ slotEpoch' = curEpoch
                      /\ slotReadyGen' = nextGen
                      /\ unixState' = "Resolved"
                 ELSE /\ UNCHANGED <<slotEndSeqId, slotResultValue, slotEpoch, slotReadyGen>>
                      /\ unixState' = "Ended"
  /\ UNCHANGED <<peEndGen, peInBeginOnly, activeToken, accumSamples,
                 prefixAdded, prefixDone, prefixSamples,
                 tailAdded, tailDone, tailSamples, expectedSamples, completedSeqId,
                 curEpoch, slotToken, staleReadObserved, mismatchObserved,
                 prematureGpuObserved, staleEpochObserved>>

CbCompletePrefix ==
  /\ prefixAdded
  /\ ~prefixDone
  /\ prefixDone' = TRUE
  /\ LET nextAccum == accumSamples + prefixSamples
         rem == pending - 1
     IN /\ accumSamples' = nextAccum
        /\ pending' = rem
        /\ IF unixState = "Ended" /\ rem = 0
           THEN /\ slotEndSeqId' = endSeq
                /\ slotResultValue' = nextAccum
                /\ slotEpoch' = curEpoch
                /\ slotReadyGen' = unixEndGen
                /\ unixState' = "Resolved"
           ELSE UNCHANGED <<slotEndSeqId, slotResultValue, slotEpoch, slotReadyGen, unixState>>
  /\ UNCHANGED <<peEndGen, peInBeginOnly, endPendingUnix, activeToken, unixEndGen,
                 prefixAdded, prefixSamples, tailAdded, tailDone, tailSamples,
                 expectedSamples, endSeq, completedSeqId, curEpoch, slotToken,
                 staleReadObserved, mismatchObserved, prematureGpuObserved,
                 staleEpochObserved>>

CbCompleteTail ==
  /\ tailAdded
  /\ ~tailDone
  /\ tailDone' = TRUE
  /\ LET nextAccum == accumSamples + tailSamples
         rem == pending - 1
         publishNow ==
           IF Mode = "MissingPendingZero"
           THEN unixState = "Ended"
           ELSE unixState = "Ended" /\ rem = 0
     IN /\ accumSamples' = nextAccum
        /\ pending' = rem
        /\ IF publishNow
           THEN /\ slotEndSeqId' = endSeq
                /\ slotResultValue' = nextAccum
                /\ slotEpoch' = curEpoch
                /\ slotReadyGen' = unixEndGen
                /\ unixState' = "Resolved"
           ELSE UNCHANGED <<slotEndSeqId, slotResultValue, slotEpoch, slotReadyGen, unixState>>
  /\ UNCHANGED <<peEndGen, peInBeginOnly, endPendingUnix, activeToken, unixEndGen,
                 prefixAdded, prefixDone, prefixSamples, tailAdded, tailSamples,
                 expectedSamples, endSeq, completedSeqId, curEpoch, slotToken,
                 staleReadObserved, mismatchObserved, prematureGpuObserved,
                 staleEpochObserved>>

GpuComplete ==
  /\ completedSeqId < endSeq
  /\ completedSeqId' = endSeq
  /\ UNCHANGED <<peEndGen, peInBeginOnly, endPendingUnix, activeToken, unixEndGen, unixState,
                 pending, accumSamples, prefixAdded, prefixDone, prefixSamples,
                 tailAdded, tailDone, tailSamples, expectedSamples, endSeq, curEpoch,
                 slotToken, slotReadyGen, slotEndSeqId, slotResultValue, slotEpoch,
                 staleReadObserved, mismatchObserved, prematureGpuObserved,
                 staleEpochObserved>>

PeGetData ==
  /\ ~peInBeginOnly
  /\ peEndGen > 0
  /\ LET genMatch ==
           IF Mode = "StaleGenRead" THEN slotReadyGen > 0
           ELSE slotReadyGen = peEndGen
         epochMatch ==
           IF Mode = "StaleEpochAfterReset" THEN TRUE
           ELSE slotEpoch = curEpoch
     IN /\ genMatch
        /\ epochMatch
        /\ completedSeqId >= slotEndSeqId
        /\ staleReadObserved' = (staleReadObserved \/ (slotReadyGen /= peEndGen))
        /\ staleEpochObserved' = (staleEpochObserved \/ (slotEpoch /= curEpoch))
        /\ mismatchObserved' = (mismatchObserved \/ (slotResultValue /= expectedSamples))
        /\ prematureGpuObserved' = (prematureGpuObserved \/ (completedSeqId < endSeq))
  /\ UNCHANGED <<peEndGen, peInBeginOnly, endPendingUnix, activeToken, unixEndGen, unixState,
                 pending, accumSamples, prefixAdded, prefixDone, prefixSamples,
                 tailAdded, tailDone, tailSamples, expectedSamples, endSeq,
                 completedSeqId, curEpoch, slotToken, slotReadyGen,
                 slotEndSeqId, slotResultValue, slotEpoch>>

DeviceReset ==
  /\ curEpoch = 1
  /\ unixState \in {"Idle", "Begun", "Ended", "Resolved"}
  /\ curEpoch' = 2
  /\ IF Mode = "StaleEpochAfterReset"
     THEN /\ UNCHANGED slotReadyGen
          /\ UNCHANGED <<peInBeginOnly, endPendingUnix, peEndGen, unixEndGen, unixState, pending, accumSamples,
                         prefixAdded, prefixDone, tailAdded, tailDone, expectedSamples>>
     ELSE IF Mode = "MissingResetResync"
     THEN /\ slotReadyGen' = 0
          /\ peInBeginOnly' = FALSE
          /\ endPendingUnix' = FALSE
          /\ peEndGen' = 0
          /\ UNCHANGED unixEndGen
          /\ unixState' = "Idle"
          /\ pending' = 0
          /\ accumSamples' = 0
          /\ prefixAdded' = FALSE
          /\ prefixDone' = FALSE
          /\ tailAdded' = FALSE
          /\ tailDone' = FALSE
          /\ expectedSamples' = 0
     ELSE /\ slotReadyGen' = 0
          /\ peInBeginOnly' = FALSE
          /\ endPendingUnix' = FALSE
          /\ peEndGen' = 0
          /\ unixEndGen' = 0
          /\ unixState' = "Idle"
          /\ pending' = 0
          /\ accumSamples' = 0
          /\ prefixAdded' = FALSE
          /\ prefixDone' = FALSE
          /\ tailAdded' = FALSE
          /\ tailDone' = FALSE
          /\ expectedSamples' = 0
  /\ UNCHANGED <<activeToken, prefixSamples, tailSamples, endSeq,
                 completedSeqId, slotToken, slotEndSeqId, slotResultValue,
                 slotEpoch, staleReadObserved, mismatchObserved,
                 prematureGpuObserved, staleEpochObserved>>

Next ==
  \/ IssueBegin
  \/ \E s \in Contribs : RecordPrefix(s)
  \/ \E s \in Contribs : RecordTail(s)
  \/ PeIssueEnd
  \/ UnixAcceptEnd
  \/ CbCompletePrefix
  \/ CbCompleteTail
  \/ GpuComplete
  \/ PeGetData
  \/ DeviceReset

Spec == Init /\ [][Next]_vars
ProgressSpec == Spec /\ WF_vars(UnixAcceptEnd) /\ WF_vars(CbCompletePrefix)
                /\ WF_vars(CbCompleteTail) /\ WF_vars(GpuComplete)

ReadExactSamples == ~mismatchObserved
NoStaleIssueRead == ~staleReadObserved
NoReadBeforeGpu == ~prematureGpuObserved
NoStaleEpochRead == ~staleEpochObserved
ResetInvalidatesReadyGen == (slotReadyGen > 0) => (slotEpoch = curEpoch)
EndGensSynced == (~endPendingUnix) => (unixEndGen = peEndGen)
AcceptedEndEventuallyResolves == (unixState = "Ended") ~> (unixState = "Resolved" \/ curEpoch = 2)
PendingEndEventuallyAccepted == endPendingUnix ~> (~endPendingUnix \/ curEpoch = 2)

Safety ==
  /\ ReadExactSamples
  /\ NoStaleIssueRead
  /\ NoReadBeforeGpu
  /\ NoStaleEpochRead
  /\ ResetInvalidatesReadyGen
  /\ EndGensSynced

====
