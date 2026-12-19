------------------------ MODULE DirectWireEncodeLifecycle ------------------------
EXTENDS Naturals, Sequences, FiniteSets, TLC

(***************************************************************************
 R-BACK-45.5--45.7/45.12; R-VERIF-1.5. Two ingress attempts, two reusable
 slabs/backings, one ManagedMutationTask, and at most two sub-CBs per chunk.
 Ingress capture is atomic under HandleArena::inspect; structural validation
 is represented by acceptance/rejection, not a byte parser. Producer order is
 serialized. Backing generations do not wrap. Same-queue GPU execution is
 ordered, but may interleave with Encode and ingress. Fence completion is NOT
 successful completion of an unsubmitted tail. Failed sequences remain below
 the successful completion waterline and use a separate drained-failure owner.
 No C++ memory-order, shader ABI, allocator, Metal-driver or pixel proof.
 The record variable keeps independent actions' unchanged fields explicit via
 EXCEPT; no action can assign an unconstrained companion variable.
***************************************************************************)
CONSTANT Mode
ASSUME Mode \in {"Normal", "PrematureSlab", "MutationReorder", "SkipDrain", "StaleSnapshot"}
Chunks == 1..2
Backings == 0..1
EmptyChunk == [phase |-> "Absent", seqId |-> 0, presentOrdinal |-> 0,
  slab |-> 0, retained |-> FALSE, lease |-> FALSE, backing |-> 0,
  snapshot |-> 0, capturedGeneration |-> 0, admittedGeneration |-> 0,
  reading |-> FALSE, submitted |-> 0, gpuDone |-> 0,
  tail |-> FALSE, failed |-> FALSE, fence |-> FALSE, drained |-> FALSE]
VARIABLE s
vars == <<s>>
Init == s = [chunks |-> [c \in Chunks |-> EmptyChunk], nextAttempt |-> 1,
  local |-> 0, localSlab |-> 0, localRetain |-> FALSE, localLease |-> FALSE,
  fifo |-> <<>>, accepted |-> <<>>, executed |-> <<>>, active |-> 0,
  nextSeqId |-> 1, nextPresent |-> 1, completedSeqId |-> 0,
  presentCompletedSeqId |-> 0, freeSlabs |-> {1, 2},
  generation |-> 1, currentBacking |-> 0, content |-> [b \in Backings |-> 0],
  mutation |-> "Absent", stopped |-> FALSE, failStop |-> FALSE,
  badMutation |-> FALSE, inlineCompletion |-> FALSE]

(* Synchronous ingress holds call-local ownership before committing anything. *)
Capture ==
  /\ ~s.stopped /\ s.local = 0 /\ s.nextAttempt <= 2 /\ s.freeSlabs # {}
  /\ LET slab == CHOOSE x \in s.freeSlabs : TRUE
     IN s' = [s EXCEPT !.local = s.nextAttempt, !.localSlab = slab,
       !.freeSlabs = @ \ {slab}, !.localRetain = TRUE, !.localLease = TRUE]
Reject ==
  /\ s.local # 0
  /\ s' = [s EXCEPT !.chunks[s.local].phase = "Rejected",
       !.nextAttempt = @ + 1, !.local = 0, !.localSlab = 0,
       !.freeSlabs = @ \cup {s.localSlab},
       !.localRetain = FALSE, !.localLease = FALSE]
Admit(present) ==
  /\ s.local # 0 /\ ~s.stopped
  /\ LET c == s.local
         slab == s.localSlab
     IN s' = [s EXCEPT
       !.chunks[c] = [EmptyChunk EXCEPT !.phase = "Queued",
         !.seqId = s.nextSeqId,
         !.presentOrdinal = IF present THEN s.nextPresent ELSE 0,
         !.slab = slab, !.retained = TRUE, !.lease = TRUE,
         !.backing = s.currentBacking,
         !.snapshot = IF Mode = "StaleSnapshot" THEN 0 ELSE s.generation - 1,
         !.capturedGeneration = IF Mode = "StaleSnapshot" THEN 0 ELSE s.generation,
         !.admittedGeneration = s.generation],
       !.fifo = Append(@, c),
       !.accepted = Append(@, c), !.nextSeqId = @ + 1,
       !.nextPresent = IF present THEN @ + 1 ELSE @,
       !.nextAttempt = @ + 1, !.local = 0, !.localSlab = 0,
       !.localRetain = FALSE, !.localLease = FALSE]

(* The unlock rotates synchronously; only materialization is deferred. It
   cannot reuse an entry leased by an admitted chunk. *)
SubmitMutation ==
  /\ ~s.stopped /\ s.local = 0 /\ s.mutation = "Absent"
  /\ \A c \in Chunks : s.chunks[c].lease => s.chunks[c].backing # 1
  /\ s' = [s EXCEPT !.generation = 2, !.currentBacking = 1,
       !.mutation = "Queued", !.fifo = Append(@, 0),
       !.accepted = Append(@, 0)]
ApplyMutation ==
  /\ s.active = 0 /\ ~s.stopped /\ Len(s.fifo) > 0 /\ Head(s.fifo) = 0
  /\ s' = [s EXCEPT !.mutation = "Applied", !.content[1] = 1,
       !.fifo = Tail(@), !.executed = Append(@, 0)]
Dequeue ==
  /\ s.active = 0 /\ ~s.stopped /\ Len(s.fifo) > 0
  /\ LET pos == IF Mode = "MutationReorder" /\ Head(s.fifo) = 0 /\ Len(s.fifo) > 1
                THEN 2 ELSE 1
         c == s.fifo[pos]
     IN /\ c # 0
        /\ s' = [s EXCEPT !.active = c,
          !.fifo = IF pos = 2 THEN <<0>> \o SubSeq(s.fifo, 3, Len(s.fifo)) ELSE Tail(@),
          !.executed = Append(@, c), !.chunks[c].phase = "Encoding",
          !.chunks[c].reading = TRUE,
          !.badMutation = (@ \/ s.content[s.chunks[c].backing] # s.chunks[c].snapshot)]
SubmitPrefix ==
  /\ s.active # 0 /\ ~s.stopped
  /\ s.chunks[s.active].submitted = 0
  /\ s' = [s EXCEPT !.chunks[s.active].submitted = 1]
SubmitTail ==
  /\ s.active # 0 /\ ~s.stopped
  /\ s' = [s EXCEPT !.chunks[s.active].submitted = @ + 1,
       !.chunks[s.active].tail = TRUE, !.chunks[s.active].reading = FALSE,
       !.chunks[s.active].phase = "Submitted",
       !.freeSlabs = @ \cup {s.chunks[s.active].slab}, !.active = 0]
PrematureRecycle ==
  /\ Mode = "PrematureSlab" /\ s.active # 0
  /\ s' = [s EXCEPT !.freeSlabs = @ \cup {s.chunks[s.active].slab}]

(* Any open/submission failure, including before the first commit, stops
   admission. A same-queue fence covers earlier chunks and this chunk's prefix.
   Queued later chunks are cancelled only after that one fence has drained. *)
EncodeFailure ==
  /\ s.active # 0 /\ ~s.stopped
  /\ s' = [s EXCEPT !.stopped = TRUE,
       !.chunks[s.active].failed = TRUE, !.chunks[s.active].fence = TRUE,
       !.chunks[s.active].reading = FALSE,
       !.chunks[s.active].phase = "Draining",
       !.freeSlabs = @ \cup {s.chunks[s.active].slab}]
GpuStep(c) ==
  /\ s.chunks[c].gpuDone < s.chunks[c].submitted
  /\ \A d \in Chunks : s.chunks[d].seqId < s.chunks[c].seqId =>
       s.chunks[d].gpuDone = s.chunks[d].submitted
  /\ s' = [s EXCEPT !.chunks[c].gpuDone = @ + 1]
CompleteTail(c) ==
  /\ s.chunks[c].phase = "Submitted" /\ s.chunks[c].tail
  /\ s.chunks[c].gpuDone = s.chunks[c].submitted
  /\ s.chunks[c].seqId = s.completedSeqId + 1
  /\ s' = [s EXCEPT !.chunks[c].phase = "Completed",
       !.completedSeqId = s.chunks[c].seqId,
       !.presentCompletedSeqId = IF s.chunks[c].presentOrdinal > 0
                                THEN s.chunks[c].seqId ELSE @]
Retire(c) ==
  /\ s.chunks[c].retained /\ s.chunks[c].seqId <= s.completedSeqId
  /\ s' = [s EXCEPT !.chunks[c].retained = FALSE,
       !.chunks[c].lease = FALSE, !.chunks[c].phase = "Retired"]
FenceCompletes ==
  /\ s.active # 0 /\ s.chunks[s.active].fence
  /\ ~s.chunks[s.active].drained
  /\ \A c \in Chunks : s.chunks[c].gpuDone = s.chunks[c].submitted
  /\ s' = [s EXCEPT !.chunks[s.active].drained = TRUE]
FailureRelease ==
  /\ s.active # 0 /\ s.chunks[s.active].failed
  /\ (s.chunks[s.active].drained \/
      (Mode = "SkipDrain" /\ s.chunks[s.active].gpuDone < s.chunks[s.active].submitted))
  /\ s' = [s EXCEPT
       !.chunks = [c \in Chunks |-> IF s.chunks[c].seqId > 0
         THEN [s.chunks[c] EXCEPT !.retained = FALSE, !.lease = FALSE,
           !.reading = FALSE, !.phase = "Cancelled"] ELSE s.chunks[c]],
       !.freeSlabs = {1, 2} \ {s.localSlab}, !.fifo = <<>>, !.active = 0, !.failStop = TRUE,
       !.inlineCompletion = (Mode = "SkipDrain" /\ ~s.chunks[s.active].drained)]
Next == Capture \/ Reject \/ (\E p \in BOOLEAN : Admit(p)) \/ SubmitMutation
  \/ ApplyMutation \/ Dequeue \/ SubmitPrefix \/ SubmitTail \/ PrematureRecycle
  \/ EncodeFailure \/ (\E c \in Chunks : GpuStep(c) \/ CompleteTail(c) \/ Retire(c))
  \/ FenceCompletes \/ FailureRelease
Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ s.nextAttempt \in 1..3 /\ s.nextSeqId \in 1..3
  /\ s.completedSeqId \in 0..2 /\ s.presentCompletedSeqId \in 0..2
  /\ s.freeSlabs \subseteq {1, 2} /\ s.active \in 0..2
  /\ s.generation \in 1..2 /\ s.content \in [Backings -> 0..1]
  /\ \A c \in Chunks :
       /\ s.chunks[c].submitted \in 0..2
       /\ s.chunks[c].gpuDone \in 0..s.chunks[c].submitted
       /\ s.chunks[c].phase \in {"Absent", "Rejected", "Queued", "Encoding",
            "Submitted", "Draining", "Completed", "Retired", "Cancelled"}
SlabReadSafety == \A c \in Chunks : s.chunks[c].reading =>
  s.chunks[c].slab \notin s.freeSlabs
MutationBeforeDraw == ~s.badMutation
SnapshotLeaseSafety == \A c \in Chunks : s.chunks[c].seqId > 0 =>
  /\ s.chunks[c].capturedGeneration = s.chunks[c].admittedGeneration
  /\ s.chunks[c].snapshot = s.chunks[c].capturedGeneration - 1
  /\ (s.chunks[c].retained => s.chunks[c].lease)
PostEffectDrainSafety ==
  /\ ~s.inlineCompletion
  /\ \A c \in Chunks : s.chunks[c].failed /\ ~s.chunks[c].retained =>
       s.chunks[c].drained /\ s.chunks[c].gpuDone = s.chunks[c].submitted
LeaseRetirementSafety == \A c \in Chunks :
  s.chunks[c].seqId > s.completedSeqId /\ ~s.chunks[c].retained =>
    s.failStop /\ (\A d \in Chunks : s.chunks[d].gpuDone = s.chunks[d].submitted)
CompletionSafety ==
  /\ s.presentCompletedSeqId <= s.completedSeqId
  /\ \A c \in Chunks : s.chunks[c].seqId > 0 /\ s.chunks[c].seqId <= s.completedSeqId =>
       s.chunks[c].tail /\ s.chunks[c].gpuDone = s.chunks[c].submitted
FifoExecution == s.executed = SubSeq(s.accepted, 1, Len(s.executed))
SequenceIdentity ==
  /\ s.nextSeqId = 1 + Cardinality({c \in Chunks : s.chunks[c].seqId > 0})
  /\ \A c, d \in Chunks : c < d /\ s.chunks[c].seqId > 0 /\ s.chunks[d].seqId > 0 =>
       s.chunks[c].seqId < s.chunks[d].seqId
PresentIdentity ==
  /\ s.nextPresent = 1 + Cardinality({c \in Chunks : s.chunks[c].presentOrdinal > 0})
  /\ \A c, d \in Chunks : c < d /\ s.chunks[c].presentOrdinal > 0 /\
       s.chunks[d].presentOrdinal > 0 =>
       s.chunks[c].presentOrdinal < s.chunks[d].presentOrdinal
SlabExclusive ==
  /\ (s.local # 0 => s.localSlab \notin s.freeSlabs)
  /\ \A c \in Chunks : s.chunks[c].phase \in {"Queued", "Encoding"} =>
       s.chunks[c].slab # s.localSlab
  /\ \A c, d \in Chunks :
       c # d /\ s.chunks[c].phase \in {"Queued", "Encoding"} /\
       s.chunks[d].phase \in {"Queued", "Encoding"} =>
         s.chunks[c].slab # s.chunks[d].slab
RejectionLocal ==
  /\ (s.local = 0 => s.localSlab = 0 /\ ~s.localRetain /\ ~s.localLease)
  /\ \A c \in Chunks : s.chunks[c].phase = "Rejected" =>
       s.chunks[c].seqId = 0 /\ ~s.chunks[c].retained /\ ~s.chunks[c].lease
RejectNoQueueEffect == [][Reject =>
  UNCHANGED <<s.fifo, s.accepted, s.nextSeqId, s.nextPresent, s.content>>]_vars
NoRetryAfterFailure == [][s.stopped =>
  /\ s.stopped'
  /\ UNCHANGED s.executed
  /\ \A c \in Chunks : s.chunks'[c].submitted = s.chunks[c].submitted]_vars
MonotonicWaterlines == [][s.nextSeqId' >= s.nextSeqId /\
  s.completedSeqId' >= s.completedSeqId /\
  s.presentCompletedSeqId' >= s.presentCompletedSeqId]_vars
Safety == TypeOK /\ SlabReadSafety /\ MutationBeforeDraw /\ SnapshotLeaseSafety
  /\ PostEffectDrainSafety /\ LeaseRetirementSafety /\ CompletionSafety
  /\ FifoExecution /\ SequenceIdentity /\ PresentIdentity /\ SlabExclusive /\ RejectionLocal

(* Progress includes failure and rejection paths, not just a success subset.
   Finite producer choices and the cap prevent fairness masking starvation.
   Scheduler/GPU/fence progress are premises, not driver guarantees. *)
Ingress == Capture \/ Reject \/ (\E p \in BOOLEAN : Admit(p))
Encode == ApplyMutation \/ Dequeue \/ SubmitPrefix \/ SubmitTail \/ EncodeFailure
Finish == (\E c \in Chunks : GpuStep(c) \/ CompleteTail(c) \/ Retire(c))
          \/ FenceCompletes \/ FailureRelease
ProgressSpec == Spec /\ WF_vars(Ingress) /\ WF_vars(Encode) /\ WF_vars(Finish)
StalledFinishSpec == Spec /\ WF_vars(Ingress) /\ WF_vars(Encode)
EventuallySettled == \A c \in Chunks : s.chunks[c].seqId > 0 ~> ~s.chunks[c].retained
FailureEventuallyStops == s.stopped ~> s.failStop
PresentEventuallySettles == \A c \in Chunks : s.chunks[c].presentOrdinal > 0 ~>
  (s.presentCompletedSeqId >= s.chunks[c].seqId \/ s.failStop)
=============================================================================
