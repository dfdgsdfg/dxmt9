---- MODULE SharedUploadRing ----
(*
 * Refinement & FIFO ordering model for Shared Low-4GB Dynamic Upload Ring +
 * Worker-Offloaded Upload Copy (`D9CSharedUploadRingHeader` +
 * `DirectBufferUploadTask` + `Pool::prepareOffloadedBufferDataRanges`).
 *
 * Models:
 *   - 4-slot circular low-4GB staging ring shared by PE (producer) and
 *     DirectEncodeQueue worker (consumer) with mandatory >=1-slot free gap
 *   - Synchronous ingress `DISCARD` backing rotation (`curBacking`) before
 *     capturing draw snapshots, preserving `SnapshotLeaseSafety`
 *   - Strictly FIFO execution of `Upload` and `Draw` items on worker
 *   - Backpressure/overwrite hazard vs out-of-order draw/upload bugs
 *)
EXTENDS Naturals, Sequences

CONSTANT Mode
ASSUME Mode \in {"Normal", "OverwriteBeforeCopy", "DrawBeforeCopy"}

RingSize == 4
RingIdx == 0..(RingSize - 1)
Vals == {1, 2}
MaxGen == 3
MaxOps == 6

VARIABLES ring, consumerOffset, producerOffset,
          peStaged, peStagedStart, peChunkHasRef,
          curBackingGen, liveBacking, refVal,
          fifo, opCount, corruptRing, corruptDraw

vars == <<ring, consumerOffset, producerOffset,
          peStaged, peStagedStart, peChunkHasRef,
          curBackingGen, liveBacking, refVal,
          fifo, opCount, corruptRing, corruptDraw>>

NextSlot(idx) == (idx + 1) % RingSize

SlotInUseByPendingUpload(idx) ==
  \E k \in 1..Len(fifo) :
    fifo[k].kind = "Upload" /\ fifo[k].slot = idx

Init ==
  /\ ring = [i \in RingIdx |-> 0]
  /\ consumerOffset = 0
  /\ producerOffset = 0
  /\ peStaged = FALSE
  /\ peStagedStart = 0
  /\ peChunkHasRef = FALSE
  /\ curBackingGen = 1
  /\ liveBacking = [g \in 1..MaxGen |-> 0]
  /\ refVal = 0
  /\ fifo = <<>>
  /\ opCount = 0
  /\ corruptRing = FALSE
  /\ corruptDraw = FALSE

(* PE stages a dynamic buffer write (1 slot) into the shared low-4GB ring *)
PeStageWrite(v, isDiscard) ==
  /\ v \in Vals
  /\ opCount < MaxOps
  /\ ~peStaged
  /\ Len(fifo) < 5
  (* Must flush chunk on DISCARD if current pending chunk references this buffer *)
  /\ (~isDiscard \/ ~peChunkHasRef)
  /\ LET nextProd == NextSlot(producerOffset)
         hasSpace == nextProd /= consumerOffset
     IN /\ IF Mode = "OverwriteBeforeCopy" THEN TRUE ELSE hasSpace
        /\ IF SlotInUseByPendingUpload(producerOffset)
           THEN corruptRing' = TRUE
           ELSE corruptRing' = corruptRing
        /\ ring' = [ring EXCEPT ![producerOffset] = v]
        /\ peStagedStart' = producerOffset
        /\ producerOffset' = nextProd
        /\ peStaged' = TRUE
        /\ opCount' = opCount + 1
  /\ UNCHANGED <<consumerOffset, peChunkHasRef, curBackingGen, liveBacking,
                 refVal, fifo, corruptDraw>>

(* Synchronously flush staged write across ingress, rotating backing if DISCARD *)
IngressFlushUpload(isDiscard) ==
  /\ peStaged
  /\ peChunkHasRef' = FALSE
  /\ LET nextGen == IF isDiscard THEN curBackingGen + 1 ELSE curBackingGen
     IN /\ nextGen <= MaxGen
        /\ curBackingGen' = nextGen
        /\ LET expected == ring[peStagedStart]
           IN /\ refVal' = expected
              /\ fifo' = Append(fifo, [kind |-> "Upload",
                                       slot |-> peStagedStart,
                                       gen |-> nextGen,
                                       val |-> expected])
        /\ peStaged' = FALSE
  /\ UNCHANGED <<ring, consumerOffset, producerOffset, peStagedStart,
                 liveBacking, opCount, corruptRing, corruptDraw>>

(* Enqueue a Draw referencing the current ingress buffer backing generation *)
IngressEnqueueDraw ==
  /\ ~peStaged
  /\ opCount < MaxOps
  /\ Len(fifo) < 5
  /\ peChunkHasRef' = TRUE
  /\ opCount' = opCount + 1
  /\ fifo' = Append(fifo, [kind |-> "Draw",
                           slot |-> 0,
                           gen |-> curBackingGen,
                           val |-> refVal])
  /\ UNCHANGED <<ring, consumerOffset, producerOffset, peStaged, peStagedStart,
                 curBackingGen, liveBacking, refVal, corruptRing, corruptDraw>>

(* Worker executes head of FIFO (or in DrawBeforeCopy allows Draw to jump ahead of Upload) *)
WorkerExecuteHead ==
  /\ Len(fifo) > 0
  /\ LET idx ==
           IF Mode = "DrawBeforeCopy" /\ Len(fifo) >= 2 /\
              fifo[1].kind = "Upload" /\ fifo[2].kind = "Draw"
           THEN 2
           ELSE 1
         item == fifo[idx]
         rest ==
           IF idx = 1 THEN Tail(fifo)
           ELSE <<fifo[1]>> \o SubSeq(fifo, 3, Len(fifo))
     IN /\ fifo' = rest
        /\ IF item.kind = "Upload"
           THEN /\ IF ring[item.slot] /= item.val
                   THEN corruptRing' = TRUE
                   ELSE corruptRing' = corruptRing
                /\ liveBacking' = [liveBacking EXCEPT ![item.gen] = ring[item.slot]]
                /\ consumerOffset' = NextSlot(item.slot)
                /\ UNCHANGED corruptDraw
           ELSE /\ IF liveBacking[item.gen] /= item.val
                   THEN corruptDraw' = TRUE
                   ELSE corruptDraw' = corruptDraw
                /\ UNCHANGED <<liveBacking, consumerOffset, corruptRing>>
  /\ UNCHANGED <<ring, producerOffset, peStaged, peStagedStart, peChunkHasRef,
                 curBackingGen, refVal, opCount>>

Next ==
  \/ \E v \in Vals, d \in BOOLEAN : PeStageWrite(v, d)
  \/ \E d \in BOOLEAN : IngressFlushUpload(d)
  \/ IngressEnqueueDraw
  \/ WorkerExecuteHead

Spec == Init /\ [][Next]_vars

RingBytesPreserved == ~corruptRing
DrawSeesUploadedBytes == ~corruptDraw

Safety ==
  /\ RingBytesPreserved
  /\ DrawSeesUploadedBytes

====
