---- MODULE SharedUploadRingConsumerTracker ----
EXTENDS Naturals

\* Formal safety model for the 4-atomic lock-free `SharedUploadRingConsumerTracker`
\* (`src/d3d9/wire/d3d9_shared_upload_ring.hpp`).
\*
\* Encode thread issues strictly monotonic upload cursors (either GPU-deferred
\* zero-copy `NoteDeferred(c)` or CPU-copied `CompleteNonDeferred(c)`).
\* GPU completion thread retires previously noted deferred cursors via
\* `CompleteDeferred(c)` in 3 atomic steps:
\*   1. `maxCompletedDeferred := max(maxCompletedDeferred, c)`
\*   2. Load `pendingNonDeferred` FIRST (safe) or `maxNotedDeferred` FIRST (fault)
\*   3. Load the other atomic SECOND and publish `max(c, pending)` iff
\*      `maxCompletedDeferred >= noted`.
\*
\* Counterexample (`FaultReadNotedBeforePending = TRUE`):
\*   GPU retires D1=1, loads `noted = 1`, gets preempted while Encode runs
\*   `NoteDeferred(2)` + `CompleteNonDeferred(3)`, then GPU loads `pending = 3`
\*   and publishes `publishedCursor = 3`, overtaking in-flight deferred upload 2!

CONSTANTS
  MaxCursor,
  FaultReadNotedBeforePending,
  AllowOutOfOrderDeferredComplete

ASSUME MaxCursor \in Nat /\ MaxCursor >= 3
ASSUME FaultReadNotedBeforePending \in BOOLEAN
ASSUME AllowOutOfOrderDeferredComplete \in BOOLEAN

VARIABLES
  nextCursor,
  inFlightDeferred,      \* SUBSET (1..MaxCursor)
  maxNotedDeferred,
  pendingNonDeferred,
  maxCompletedDeferred,
  publishedCursor,
  \* GPU thread 2-step state
  gpuPc,                 \* "Idle" | "LoadedFirst"
  gpuCursor,
  gpuObservedPending,
  gpuObservedNoted,
  overtakeFault

vars == <<nextCursor, inFlightDeferred, maxNotedDeferred, pendingNonDeferred,
          maxCompletedDeferred, publishedCursor, gpuPc, gpuCursor,
          gpuObservedPending, gpuObservedNoted, overtakeFault>>

Max2(a, b) == IF a >= b THEN a ELSE b

Init ==
  /\ nextCursor = 0
  /\ inFlightDeferred = {}
  /\ maxNotedDeferred = 0
  /\ pendingNonDeferred = 0
  /\ maxCompletedDeferred = 0
  /\ publishedCursor = 0
  /\ gpuPc = "Idle"
  /\ gpuCursor = 0
  /\ gpuObservedPending = 0
  /\ gpuObservedNoted = 0
  /\ overtakeFault = FALSE

TypeOK ==
  /\ nextCursor \in 0..MaxCursor
  /\ inFlightDeferred \subseteq (1..MaxCursor)
  /\ maxNotedDeferred \in 0..MaxCursor
  /\ pendingNonDeferred \in 0..MaxCursor
  /\ maxCompletedDeferred \in 0..MaxCursor
  /\ publishedCursor \in 0..MaxCursor
  /\ gpuPc \in {"Idle", "LoadedFirst"}
  /\ gpuCursor \in 0..MaxCursor
  /\ gpuObservedPending \in 0..MaxCursor
  /\ gpuObservedNoted \in 0..MaxCursor
  /\ overtakeFault \in BOOLEAN

\* Encode thread records a GPU-deferred zero-copy upload at nextCursor + 1.
EncodeNoteDeferred ==
  /\ nextCursor < MaxCursor
  /\ LET c == nextCursor + 1
     IN /\ nextCursor' = c
        /\ inFlightDeferred' = inFlightDeferred \union {c}
        /\ maxNotedDeferred' = Max2(maxNotedDeferred, c)
        /\ UNCHANGED <<pendingNonDeferred, maxCompletedDeferred, publishedCursor,
                       gpuPc, gpuCursor, gpuObservedPending, gpuObservedNoted,
                       overtakeFault>>

\* Encode thread completes a CPU-copied non-deferred upload at nextCursor + 1.
EncodeCompleteNonDeferred ==
  /\ nextCursor < MaxCursor
  /\ LET c == nextCursor + 1
         newPending == Max2(pendingNonDeferred, c)
         canPub == maxCompletedDeferred >= maxNotedDeferred
         newPub == IF canPub THEN Max2(publishedCursor, c) ELSE publishedCursor
         bad == \E d \in inFlightDeferred : newPub > d
     IN /\ nextCursor' = c
        /\ pendingNonDeferred' = newPending
        /\ publishedCursor' = newPub
        /\ overtakeFault' = (overtakeFault \/ bad)
        /\ UNCHANGED <<inFlightDeferred, maxNotedDeferred, maxCompletedDeferred,
                       gpuPc, gpuCursor, gpuObservedPending, gpuObservedNoted>>

\* GPU completion thread step 1: retire minimum in-flight deferred cursor
\* (FIFO waterline caller precondition when ~AllowOutOfOrderDeferredComplete),
\* or any in-flight cursor when AllowOutOfOrderDeferredComplete = TRUE (F4),
\* and execute the FIRST load (`pending` in safe mode, `noted` in faulty mode).
GpuCompleteStep1 ==
  /\ gpuPc = "Idle"
  /\ inFlightDeferred /= {}
  /\ \E c \in inFlightDeferred :
       /\ (AllowOutOfOrderDeferredComplete \/ (\A x \in inFlightDeferred : c <= x))
       /\ inFlightDeferred' = inFlightDeferred \ {c}
       /\ maxCompletedDeferred' = Max2(maxCompletedDeferred, c)
       /\ gpuCursor' = c
       /\ gpuPc' = "LoadedFirst"
       /\ IF FaultReadNotedBeforePending
          THEN /\ gpuObservedNoted' = maxNotedDeferred
               /\ gpuObservedPending' = 0
          ELSE /\ gpuObservedPending' = pendingNonDeferred
               /\ gpuObservedNoted' = 0
       /\ UNCHANGED <<nextCursor, maxNotedDeferred, pendingNonDeferred,
                      publishedCursor, overtakeFault>>

\* GPU completion thread step 2: execute the SECOND load and publish max cursor.
GpuCompleteStep2 ==
  /\ gpuPc = "LoadedFirst"
  /\ LET pending == IF FaultReadNotedBeforePending THEN pendingNonDeferred ELSE gpuObservedPending
         noted   == IF FaultReadNotedBeforePending THEN gpuObservedNoted   ELSE maxNotedDeferred
         target  == IF maxCompletedDeferred >= noted /\ pending > gpuCursor
                    THEN pending
                    ELSE gpuCursor
         newPub  == Max2(publishedCursor, target)
         bad     == \E d \in inFlightDeferred : newPub > d
     IN /\ publishedCursor' = newPub
        /\ overtakeFault' = (overtakeFault \/ bad)
        /\ gpuPc' = "Idle"
        /\ gpuCursor' = 0
        /\ gpuObservedPending' = 0
        /\ gpuObservedNoted' = 0
        /\ UNCHANGED <<nextCursor, inFlightDeferred, maxNotedDeferred,
                       pendingNonDeferred, maxCompletedDeferred>>

Done ==
  /\ nextCursor = MaxCursor
  /\ inFlightDeferred = {}
  /\ gpuPc = "Idle"
  /\ UNCHANGED vars

Next ==
  \/ EncodeNoteDeferred
  \/ EncodeCompleteNonDeferred
  \/ GpuCompleteStep1
  \/ GpuCompleteStep2
  \/ Done

Spec == Init /\ [][Next]_vars

NeverOvertakeInFlightDeferred == ~overtakeFault

====
