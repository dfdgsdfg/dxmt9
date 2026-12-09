---- MODULE PresentCbSplit ----
(*
 * Safety model for DXMT9 Wave 1: Present CB / nextDrawable Decoupling with
 * Multi-Prefix Error Latch (`chunkPrefixFailed_`).
 *
 * Models a Present chunk that may emit 0..MaxPrefixes intermediate prefix CBs
 * before encountering the trailing PRESENT record:
 *  - All offscreen render/upload work accumulated in `activeCommandBuffer_`
 *    is committed (`CommitOffscreenBeforePresent`) BEFORE calling
 *    `[CAMetalLayer nextDrawable]` (`AcquireDrawable`).
 *  - A separate lightweight tail Present CB is encoded and committed to run
 *    after all prefix CBs on the single FIFO MTLCommandQueue.
 *  - Any earlier prefix CB failure sets the shared `chunkPrefixFailed_` atomic
 *    latch so the trailing CB never reports `completeDirectWireChunk(..., TRUE)`
 *    even when the immediately-preceding prefix CB succeeded.
 *  - Staging/visibility resources stay retained by each owning CB until that
 *    CB's completion handler runs.
 *
 * Counterexamples:
 *  - FaultCompleteBeforeOffscreen = TRUE: lets tail Present CB complete before
 *    an offscreen prefix CB finishes -> `CompleteOnlyAfterAllPrefixAndPresent`
 *    violated.
 *  - FaultDropPrefixError = TRUE: ignores `chunkPrefixFailed_` and only inspects
 *    the last prefix CB -> `NoDroppedPrefixError` violated.
 *)
EXTENDS Naturals, Sequences

CONSTANTS
  MaxPrefixes,
  FaultCompleteBeforeOffscreen,
  FaultDropPrefixError

ASSUME MaxPrefixes \in Nat /\ MaxPrefixes >= 2
ASSUME FaultCompleteBeforeOffscreen \in BOOLEAN
ASSUME FaultDropPrefixError \in BOOLEAN

VARIABLES
  phase,
  prefixCbs,
  prefixRetained,
  presentCb,
  presentRetained,
  drawableAcquired,
  prefixFailedLatch,
  completionReported,
  reportedOk

vars == <<phase, prefixCbs, prefixRetained, presentCb, presentRetained,
          drawableAcquired, prefixFailedLatch, completionReported, reportedOk>>

AllPrefixesDone(cbs) ==
  \A i \in 1..Len(cbs) : cbs[i] \in {"Succeeded", "Failed"}

AllPrefixesSucceeded(cbs) ==
  \A i \in 1..Len(cbs) : cbs[i] = "Succeeded"

LastPrefixSucceeded(cbs) ==
  Len(cbs) = 0 \/ cbs[Len(cbs)] = "Succeeded"

TypeInvariant ==
  /\ phase \in {"Encoding", "OffscreenCommitted", "DrawableAcquired", "PresentCommitted", "Done"}
  /\ Len(prefixCbs) <= MaxPrefixes
  /\ Len(prefixRetained) = Len(prefixCbs)
  /\ \A i \in 1..Len(prefixCbs) :
       /\ prefixCbs[i] \in {"Pending", "Succeeded", "Failed"}
       /\ prefixRetained[i] \in {"Held", "Released"}
  /\ presentCb \in {"None", "Pending", "Succeeded", "Failed"}
  /\ presentRetained \in {"None", "Held", "Released"}
  /\ drawableAcquired \in BOOLEAN
  /\ prefixFailedLatch \in BOOLEAN
  /\ completionReported \in BOOLEAN
  /\ reportedOk \in BOOLEAN

Init ==
  /\ phase = "Encoding"
  /\ prefixCbs = <<>>
  /\ prefixRetained = <<>>
  /\ presentCb = "None"
  /\ presentRetained = "None"
  /\ drawableAcquired = FALSE
  /\ prefixFailedLatch = FALSE
  /\ completionReported = FALSE
  /\ reportedOk = FALSE

CommitPrefixCb ==
  /\ phase = "Encoding"
  /\ Len(prefixCbs) + 1 < MaxPrefixes
  /\ prefixCbs' = Append(prefixCbs, "Pending")
  /\ prefixRetained' = Append(prefixRetained, "Held")
  /\ UNCHANGED <<phase, presentCb, presentRetained, drawableAcquired,
                 prefixFailedLatch, completionReported, reportedOk>>

CommitOffscreenBeforePresent ==
  /\ phase = "Encoding"
  /\ Len(prefixCbs) < MaxPrefixes
  /\ prefixCbs' = Append(prefixCbs, "Pending")
  /\ prefixRetained' = Append(prefixRetained, "Held")
  /\ phase' = "OffscreenCommitted"
  /\ UNCHANGED <<presentCb, presentRetained, drawableAcquired,
                 prefixFailedLatch, completionReported, reportedOk>>

AcquireDrawable ==
  /\ phase = "OffscreenCommitted"
  /\ drawableAcquired' = TRUE
  /\ phase' = "DrawableAcquired"
  /\ UNCHANGED <<prefixCbs, prefixRetained, presentCb, presentRetained,
                 prefixFailedLatch, completionReported, reportedOk>>

CommitPresentCb ==
  /\ phase = "DrawableAcquired"
  /\ presentCb' = "Pending"
  /\ presentRetained' = "Held"
  /\ phase' = "PresentCommitted"
  /\ UNCHANGED <<prefixCbs, prefixRetained, drawableAcquired,
                 prefixFailedLatch, completionReported, reportedOk>>

GpuCompleteNextPrefix(ok) ==
  /\ ok \in BOOLEAN
  /\ \E i \in 1..Len(prefixCbs) : prefixCbs[i] = "Pending"
  /\ LET idx == CHOOSE i \in 1..Len(prefixCbs) :
                  /\ prefixCbs[i] = "Pending"
                  /\ \A j \in 1..(i - 1) : prefixCbs[j] # "Pending"
         newStatus == IF ok THEN "Succeeded" ELSE "Failed" IN
     /\ prefixCbs' = [prefixCbs EXCEPT ![idx] = newStatus]
     /\ prefixRetained' = [prefixRetained EXCEPT ![idx] = "Released"]
     /\ prefixFailedLatch' = (prefixFailedLatch \/ (~ok))
  /\ UNCHANGED <<phase, presentCb, presentRetained, drawableAcquired,
                 completionReported, reportedOk>>

GpuCompletePresentCb(ok) ==
  /\ ok \in BOOLEAN
  /\ presentCb = "Pending"
  /\ (AllPrefixesDone(prefixCbs) \/ FaultCompleteBeforeOffscreen)
  /\ LET finalPresent == IF ok THEN "Succeeded" ELSE "Failed"
         latchOk == IF FaultDropPrefixError
                      THEN LastPrefixSucceeded(prefixCbs)
                      ELSE (~prefixFailedLatch /\ LastPrefixSucceeded(prefixCbs)) IN
     /\ presentCb' = finalPresent
     /\ presentRetained' = "Released"
     /\ completionReported' = TRUE
     /\ reportedOk' = (ok /\ latchOk)
     /\ phase' = "Done"
  /\ UNCHANGED <<prefixCbs, prefixRetained, drawableAcquired, prefixFailedLatch>>

DoneStutter ==
  /\ phase = "Done"
  /\ AllPrefixesDone(prefixCbs)
  /\ UNCHANGED vars

Next ==
  \/ CommitPrefixCb
  \/ CommitOffscreenBeforePresent
  \/ AcquireDrawable
  \/ CommitPresentCb
  \/ \E ok \in BOOLEAN : GpuCompleteNextPrefix(ok)
  \/ \E ok \in BOOLEAN : GpuCompletePresentCb(ok)
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

OffscreenCommittedBeforeDrawableAcquire ==
  drawableAcquired => (phase \in {"DrawableAcquired", "PresentCommitted", "Done"} /\ Len(prefixCbs) >= 1)

CompleteOnlyAfterAllPrefixAndPresent ==
  completionReported => (AllPrefixesDone(prefixCbs) /\ presentCb \in {"Succeeded", "Failed"})

NoDroppedPrefixError ==
  (completionReported /\ reportedOk) => (AllPrefixesSucceeded(prefixCbs) /\ presentCb = "Succeeded")

StagingAndVisibilityRetainedUntilOwningCbCompletes ==
  /\ (\A i \in 1..Len(prefixCbs) : prefixCbs[i] = "Pending" => prefixRetained[i] = "Held")
  /\ (presentCb = "Pending" => presentRetained = "Held")
====
