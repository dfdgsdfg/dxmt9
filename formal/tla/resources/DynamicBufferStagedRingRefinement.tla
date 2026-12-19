---- MODULE DynamicBufferStagedRingRefinement ----
(*
 * Refinement model for PE staged NOOVERWRITE / DISCARD uploads paired with
 * Unix BufferRenameRing rotation (src/dxmt9/resources/dxmt9_buffer_rename_ring.hpp).
 *
 * Models:
 *   - PE staged upload queue (DISCARD & disjoint NOOVERWRITE),
 *   - PE chunk hazard seal before DISCARD when buffer is referenced by a pending Draw,
 *   - Unix batch upload (rotating rename ring on DISCARD before copying bytes),
 *   - Chunk commit snapshot capture, GPU completion watermark, and replay residency pin.
 *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANT Mode
ASSUME Mode \in {"Normal", "MissingHazardFlush", "ReuseInFlightBacking"}

Backings == {"R1", "R2", "R3"}
Offsets == {0, 1}
Vals == {0, 1, 2}
MaxSeq == 2

VARIABLE s

IdleBackings(st) ==
  {b \in st.allocated : st.lastUsed[b] <= st.completedSeq /\ ~st.replayResident[b]}

PickSlot(st) ==
  IF st.lastUsed[st.active] <= st.completedSeq /\ ~st.replayResident[st.active]
    THEN st.active
  ELSE IF IdleBackings(st) # {}
    THEN CHOOSE b \in IdleBackings(st) : TRUE
  ELSE LET avail == Backings \ st.allocated
       IN IF avail # {} THEN CHOOSE b \in avail : TRUE ELSE st.active

PickFaultSlot(st) ==
  IF \E b \in st.allocated : st.lastUsed[b] > st.completedSeq \/ st.replayResident[b]
    THEN CHOOSE b \in st.allocated : st.lastUsed[b] > st.completedSeq \/ st.replayResident[b]
  ELSE PickSlot(st)

Init ==
  s = [
    seq |-> 1,
    completedSeq |-> 0,
    active |-> "R1",
    allocated |-> {"R1"},
    lastUsed |-> [b \in Backings |-> 0],
    replayResident |-> [b \in Backings |-> FALSE],
    mem |-> [b \in Backings |-> [o \in Offsets |-> 0]],
    written |-> [o \in Offsets |-> FALSE],
    peExpected |-> [o \in Offsets |-> 0],
    staged |-> <<>>,
    pendingDraw |-> FALSE,
    pendingExpected |-> [o \in Offsets |-> 0],
    pendingUsed |-> [o \in Offsets |-> FALSE],
    inFlight |-> <<>>,
    overwriteFault |-> FALSE,
    drawMismatch |-> FALSE
  ]

TypeOK ==
  /\ s.seq \in 1..(MaxSeq + 1)
  /\ s.completedSeq \in 0..MaxSeq
  /\ s.active \in Backings
  /\ s.allocated \subseteq Backings
  /\ s.lastUsed \in [Backings -> 0..MaxSeq]
  /\ s.replayResident \in [Backings -> BOOLEAN]
  /\ s.mem \in [Backings -> [Offsets -> Vals]]
  /\ s.written \in [Offsets -> BOOLEAN]
  /\ s.peExpected \in [Offsets -> Vals]
  /\ Len(s.staged) <= 2
  /\ s.pendingDraw \in BOOLEAN
  /\ s.pendingExpected \in [Offsets -> Vals]
  /\ s.pendingUsed \in [Offsets -> BOOLEAN]
  /\ s.overwriteFault \in BOOLEAN
  /\ s.drawMismatch \in BOOLEAN

(* App performs D3DLOCK_NOOVERWRITE on an offset disjoint from any in-flight/pending draw on the active backing. *)
StageNoOverwrite(off, val) ==
  /\ s.seq <= MaxSeq
  /\ Len(s.staged) < 2
  /\ off \in Offsets
  /\ val \in {1, 2}
  /\ ~s.pendingUsed[off]
  /\ \A i \in 1..Len(s.inFlight) :
       LET d == s.inFlight[i]
       IN (d.commitSeq > s.completedSeq /\ d.backing = s.active) => ~d.used[off]
  /\ s' = [s EXCEPT
       !.staged = Append(s.staged, [kind |-> "NoOverwrite", off |-> off, val |-> val]),
       !.written = [s.written EXCEPT ![off] = TRUE],
       !.peExpected = [s.peExpected EXCEPT ![off] = val]
     ]

(* App performs D3DLOCK_DISCARD; requires pending chunk hazard flush in safe modes. *)
StageDiscard(off, val) ==
  /\ s.seq <= MaxSeq
  /\ Len(s.staged) < 2
  /\ off \in Offsets
  /\ val \in {1, 2}
  /\ (Mode = "MissingHazardFlush" \/ ~s.pendingDraw)
  /\ s' = [s EXCEPT
       !.staged = Append(s.staged, [kind |-> "Discard", off |-> off, val |-> val]),
       !.written = [o \in Offsets |-> (o = off)],
       !.peExpected = [o \in Offsets |-> IF o = off THEN val ELSE 0]
     ]

RecordDraw ==
  /\ s.seq <= MaxSeq
  /\ ~s.pendingDraw
  /\ \E o \in Offsets : s.written[o]
  /\ s' = [s EXCEPT
       !.pendingDraw = TRUE,
       !.pendingExpected = s.peExpected,
       !.pendingUsed = s.written
     ]

RECURSIVE ApplyStaged(_, _, _, _, _, _, _)
ApplyStaged(q, idx, b, alloc, memAcc, lu, faultAcc) ==
  IF idx > Len(q) THEN
    [ok |-> TRUE, active |-> b, allocated |-> alloc, mem |-> memAcc, fault |-> faultAcc]
  ELSE
    LET item == q[idx]
    IN IF item.kind = "Discard"
         THEN LET stNow == [active |-> b, allocated |-> alloc, lastUsed |-> lu,
                            completedSeq |-> s.completedSeq, replayResident |-> s.replayResident]
                  idleNow == {x \in alloc : lu[x] <= s.completedSeq /\ ~s.replayResident[x]}
              IN IF Mode # "ReuseInFlightBacking" /\ idleNow = {} /\ (Backings \ alloc) = {}
                   THEN [ok |-> FALSE, active |-> b, allocated |-> alloc, mem |-> memAcc, fault |-> faultAcc]
                   ELSE LET nextB == IF Mode = "ReuseInFlightBacking" THEN PickFaultSlot(stNow) ELSE PickSlot(stNow)
                            nextAlloc == alloc \cup {nextB}
                            bad == (lu[nextB] > s.completedSeq \/ s.replayResident[nextB])
                            nextMem == [memAcc EXCEPT ![nextB] = [o \in Offsets |-> IF o = item.off THEN item.val ELSE 0]]
                        IN ApplyStaged(q, idx + 1, nextB, nextAlloc, nextMem, lu, faultAcc \/ bad)
       ELSE
         LET nextMem == [memAcc EXCEPT ![b][item.off] = item.val]
         IN ApplyStaged(q, idx + 1, b, alloc, nextMem, lu, faultAcc)

CommitChunk ==
  /\ s.seq <= MaxSeq
  /\ (Len(s.staged) > 0 \/ s.pendingDraw)
  /\ LET res == ApplyStaged(s.staged, 1, s.active, s.allocated, s.mem, s.lastUsed, s.overwriteFault)
     IN /\ res.ok
        /\ LET nextLu == IF s.pendingDraw
                            THEN [s.lastUsed EXCEPT ![res.active] = s.seq]
                            ELSE s.lastUsed
               mismatchNow == s.pendingDraw /\
                 (\E o \in Offsets : s.pendingUsed[o] /\ res.mem[res.active][o] # s.pendingExpected[o])
               nextInFlight == IF s.pendingDraw
                                 THEN Append(s.inFlight, [
                                        backing |-> res.active,
                                        commitSeq |-> s.seq,
                                        expected |-> s.pendingExpected,
                                        used |-> s.pendingUsed
                                      ])
                                 ELSE s.inFlight
                     IN s' = [s EXCEPT
                    !.seq = s.seq + 1,
                    !.active = res.active,
                    !.allocated = res.allocated,
                    !.lastUsed = nextLu,
                    !.mem = res.mem,
                    !.staged = <<>>,
                    !.pendingDraw = FALSE,
                    !.pendingExpected = [o \in Offsets |-> 0],
                    !.pendingUsed = [o \in Offsets |-> FALSE],
                    !.inFlight = nextInFlight,
                    !.overwriteFault = res.fault,
                    !.drawMismatch = s.drawMismatch \/ mismatchNow
                  ]

GpuComplete ==
  /\ s.completedSeq < s.seq - 1
  /\ s' = [s EXCEPT !.completedSeq = s.completedSeq + 1]

ToggleReplayPin(b) ==
  /\ b \in s.allocated
  /\ s' = [s EXCEPT !.replayResident = [s.replayResident EXCEPT ![b] = ~s.replayResident[b]]]

Next ==
  \/ \E o \in Offsets, v \in {1, 2} : StageNoOverwrite(o, v)
  \/ \E o \in Offsets, v \in {1, 2} : StageDiscard(o, v)
  \/ RecordDraw
  \/ CommitChunk
  \/ GpuComplete
  \/ \E b \in Backings : ToggleReplayPin(b)

Spec == Init /\ [][Next]_s

NoOverwriteInFlightBacking == ~s.overwriteFault
DrawsObserveCommittedBytes == ~s.drawMismatch
Safety == TypeOK /\ NoOverwriteInFlightBacking /\ DrawsObserveCommittedBytes
====
