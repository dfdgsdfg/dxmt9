---- MODULE PresentCbSplit ----
(*
 * Safety model for DXMT9 Wave 1 + Opt 2: Present CB / nextDrawable Decoupling
 * with Multi-Prefix Error Latch (`chunkPrefixFailed_`), deferred Present CB
 * allocation after `nextDrawable`, and single-CB coalescing when no drawable
 * sync is needed (async latest-frame ring / offscreen output).
 *
 * Models a Present chunk that may emit 0..MaxPrefixes intermediate prefix CBs
 * before encountering the trailing PRESENT record:
 *  - When NeedsDrawableSync = TRUE (sync CAMetalLayer):
 *    * All offscreen render/upload work accumulated in `activeCommandBuffer_`
 *      is committed (`CommitOffscreenBeforePresent`) BEFORE calling
 *      `[CAMetalLayer nextDrawable]` (`AcquireDrawable`).
 *    * No `MTL4CommandBuffer` / allocator is held open during `AcquireDrawable`
 *      (`NoOpenCbDuringDrawableAcquire`).
 *    * A separate lightweight tail Present CB is opened only after acquire and
 *      committed to run after all prefix CBs on the single FIFO MTLCommandQueue.
 *  - When NeedsDrawableSync = FALSE (async latest-frame ring / offscreen):
 *    * Offscreen work and present blit/pass coalesce into a single CB
 *      (`CommitCoalescedPresentCb`) with no drawable acquire stall.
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
 *  - FaultCoalesceWithDrawable = TRUE: coalesces scene + sync drawable acquire
 *    into one open CB -> `NoOpenCbDuringDrawableAcquire` violated.
 *)
EXTENDS Naturals, Sequences

CONSTANTS
  MaxPrefixes,
  NeedsDrawableSync,
  FaultCompleteBeforeOffscreen,
  FaultDropPrefixError,
  FaultCoalesceWithDrawable

ASSUME MaxPrefixes \in Nat /\ MaxPrefixes >= 2
ASSUME NeedsDrawableSync \in BOOLEAN
ASSUME FaultCompleteBeforeOffscreen \in BOOLEAN
ASSUME FaultDropPrefixError \in BOOLEAN
ASSUME FaultCoalesceWithDrawable \in BOOLEAN

VARIABLES
  phase,
  prefixCbs,
  prefixRetained,
  presentCb,
  presentRetained,
  drawableAcquired,
  presentCbOpen,
  cbOpenDuringAcquire,
  coalesced,
  prefixFailedLatch,
  completionReported,
  reportedOk

vars == <<phase, prefixCbs, prefixRetained, presentCb, presentRetained,
          drawableAcquired, presentCbOpen, cbOpenDuringAcquire, coalesced,
          prefixFailedLatch, completionReported, reportedOk>>

AllPrefixesDone(cbs) ==
  \A i \in 1..Len(cbs) : cbs[i] \in {"Succeeded", "Failed"}

AllPrefixesSucceeded(cbs) ==
  \A i \in 1..Len(cbs) : cbs[i] = "Succeeded"

LastPrefixSucceeded(cbs) ==
  Len(cbs) = 0 \/ cbs[Len(cbs)] = "Succeeded"

TypeInvariant ==
  /\ phase \in {"Encoding", "OffscreenCommitted", "DrawableAcquired",
                "PresentOpen", "PresentCommitted", "Done"}
  /\ Len(prefixCbs) <= MaxPrefixes
  /\ Len(prefixRetained) = Len(prefixCbs)
  /\ \A i \in 1..Len(prefixCbs) :
       /\ prefixCbs[i] \in {"Pending", "Succeeded", "Failed"}
       /\ prefixRetained[i] \in {"Held", "Released"}
  /\ presentCb \in {"None", "Pending", "Succeeded", "Failed"}
  /\ presentRetained \in {"None", "Held", "Released"}
  /\ drawableAcquired \in BOOLEAN
  /\ presentCbOpen \in BOOLEAN
  /\ cbOpenDuringAcquire \in BOOLEAN
  /\ coalesced \in BOOLEAN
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
  /\ presentCbOpen = FALSE
  /\ cbOpenDuringAcquire = FALSE
  /\ coalesced = FALSE
  /\ prefixFailedLatch = FALSE
  /\ completionReported = FALSE
  /\ reportedOk = FALSE

CommitPrefixCb ==
  /\ phase = "Encoding"
  /\ Len(prefixCbs) + 1 < MaxPrefixes
  /\ prefixCbs' = Append(prefixCbs, "Pending")
  /\ prefixRetained' = Append(prefixRetained, "Held")
  /\ UNCHANGED <<phase, presentCb, presentRetained, drawableAcquired,
                 presentCbOpen, cbOpenDuringAcquire, coalesced,
                 prefixFailedLatch, completionReported, reportedOk>>

CommitOffscreenBeforePresent ==
  /\ phase = "Encoding"
  /\ NeedsDrawableSync
  /\ Len(prefixCbs) < MaxPrefixes
  /\ prefixCbs' = Append(prefixCbs, "Pending")
  /\ prefixRetained' = Append(prefixRetained, "Held")
  /\ presentCbOpen' = FALSE
  /\ phase' = "OffscreenCommitted"
  /\ UNCHANGED <<presentCb, presentRetained, drawableAcquired,
                 cbOpenDuringAcquire, coalesced,
                 prefixFailedLatch, completionReported, reportedOk>>

AcquireDrawable ==
  /\ phase = "OffscreenCommitted"
  /\ NeedsDrawableSync
  /\ drawableAcquired' = TRUE
  /\ cbOpenDuringAcquire' = presentCbOpen
  /\ phase' = "DrawableAcquired"
  /\ UNCHANGED <<prefixCbs, prefixRetained, presentCb, presentRetained,
                 presentCbOpen, coalesced,
                 prefixFailedLatch, completionReported, reportedOk>>

OpenPresentCb ==
  /\ phase = "DrawableAcquired"
  /\ NeedsDrawableSync
  /\ ~presentCbOpen
  /\ presentCbOpen' = TRUE
  /\ phase' = "PresentOpen"
  /\ UNCHANGED <<prefixCbs, prefixRetained, presentCb, presentRetained,
                 drawableAcquired, cbOpenDuringAcquire, coalesced,
                 prefixFailedLatch, completionReported, reportedOk>>

CommitPresentCb ==
  /\ phase = "PresentOpen"
  /\ NeedsDrawableSync
  /\ presentCbOpen
  /\ presentCb' = "Pending"
  /\ presentRetained' = "Held"
  /\ presentCbOpen' = FALSE
  /\ phase' = "PresentCommitted"
  /\ UNCHANGED <<prefixCbs, prefixRetained, drawableAcquired,
                 cbOpenDuringAcquire, coalesced,
                 prefixFailedLatch, completionReported, reportedOk>>

CommitCoalescedPresentCb ==
  /\ phase = "Encoding"
  /\ ~NeedsDrawableSync
  /\ presentCb' = "Pending"
  /\ presentRetained' = "Held"
  /\ coalesced' = TRUE
  /\ phase' = "PresentCommitted"
  /\ UNCHANGED <<prefixCbs, prefixRetained, drawableAcquired,
                 presentCbOpen, cbOpenDuringAcquire,
                 prefixFailedLatch, completionReported, reportedOk>>

BuggyCoalesceWithDrawable ==
  /\ FaultCoalesceWithDrawable
  /\ NeedsDrawableSync
  /\ phase = "Encoding"
  /\ drawableAcquired' = TRUE
  /\ cbOpenDuringAcquire' = TRUE
  /\ coalesced' = TRUE
  /\ presentCb' = "Pending"
  /\ presentRetained' = "Held"
  /\ phase' = "PresentCommitted"
  /\ UNCHANGED <<prefixCbs, prefixRetained, presentCbOpen,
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
                 presentCbOpen, cbOpenDuringAcquire, coalesced,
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
  /\ UNCHANGED <<prefixCbs, prefixRetained, drawableAcquired,
                 presentCbOpen, cbOpenDuringAcquire, coalesced, prefixFailedLatch>>

DoneStutter ==
  /\ phase = "Done"
  /\ AllPrefixesDone(prefixCbs)
  /\ UNCHANGED vars

Next ==
  \/ CommitPrefixCb
  \/ CommitOffscreenBeforePresent
  \/ AcquireDrawable
  \/ OpenPresentCb
  \/ CommitPresentCb
  \/ CommitCoalescedPresentCb
  \/ BuggyCoalesceWithDrawable
  \/ \E ok \in BOOLEAN : GpuCompleteNextPrefix(ok)
  \/ \E ok \in BOOLEAN : GpuCompletePresentCb(ok)
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

OffscreenCommittedBeforeDrawableAcquire ==
  drawableAcquired => (phase \in {"DrawableAcquired", "PresentOpen", "PresentCommitted", "Done"} /\ Len(prefixCbs) >= 1)

NoOpenCbDuringDrawableAcquire ==
  ~cbOpenDuringAcquire

CoalescedOnlyWithoutDrawableSync ==
  coalesced => ~NeedsDrawableSync

CompleteOnlyAfterAllPrefixAndPresent ==
  completionReported => (AllPrefixesDone(prefixCbs) /\ presentCb \in {"Succeeded", "Failed"})

NoDroppedPrefixError ==
  (completionReported /\ reportedOk) => (AllPrefixesSucceeded(prefixCbs) /\ presentCb = "Succeeded")

StagingAndVisibilityRetainedUntilOwningCbCompletes ==
  /\ (\A i \in 1..Len(prefixCbs) : prefixCbs[i] = "Pending" => prefixRetained[i] = "Held")
  /\ (presentCb = "Pending" => presentRetained = "Held")
====
