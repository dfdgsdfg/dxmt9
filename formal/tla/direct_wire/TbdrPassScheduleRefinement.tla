---- MODULE TbdrPassScheduleRefinement ----
EXTENDS Naturals, Sequences, FiniteSets

\* Bounded temporal safety & liveness model for F-BACK-46.12:
\* "Untrusted TBDR Pass Scheduler + Certified Safety Boundary"
\* (`src/dxmt9/metal/tbdr/dxmt9_tbdr_pass_scheduler.hpp`).
\*
\* An adversarial untrusted scheduler nondeterministically proposes ANY of the
\* 6 permutations of 3 passes across 7 concrete scenarios. The Certified Safety
\* Boundary enforces:
\*   1) Hazard-free permutation + atomic UMA single-CB guard (else fail-closed
\*      to identity <<0, 1, 2>>).
\*   2) Coalesced physical-group partitioning (same target, origOrderIncreasing,
\*      no mid-group clear).
\*   3) Group hint synthesis: union of member writes/stencil, tail-only store
\*      discard masks forced to 0 whenever hasInvertedTail is TRUE.

CONSTANTS
  BypassHazardVerify,
  UseHeadDiscardMask,
  IgnoreInvertedTailDiscard,
  CoalesceAcrossClear,
  DropTailWriteHint,
  BypassUmaAtomicGuard

ASSUME BypassHazardVerify \in BOOLEAN
ASSUME UseHeadDiscardMask \in BOOLEAN
ASSUME IgnoreInvertedTailDiscard \in BOOLEAN
ASSUME CoalesceAcrossClear \in BOOLEAN
ASSUME DropTailWriteHint \in BOOLEAN
ASSUME BypassUmaAtomicGuard \in BOOLEAN

Resources == {"A", "B", "D"}
None == "None"
Scenarios == {
  "AltColor",
  "HeadTailDiscard",
  "ReadOnlyDsInv",
  "RawBlocked",
  "MidClear",
  "StencilExpand",
  "UmaAtomic"
}

Perms3 == {
  <<0, 1, 2>>,
  <<0, 2, 1>>,
  <<1, 0, 2>>,
  <<1, 2, 0>>,
  <<2, 0, 1>>,
  <<2, 1, 0>>
}

PassDesc(sc, idx) ==
  CASE sc = "AltColor" ->
    CASE idx = 0 -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 1, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] idx = 1 -> [rt |-> "B", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 2, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] OTHER   -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 3, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
  [] sc = "HeadTailDiscard" ->
    CASE idx = 0 -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 1, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> TRUE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] idx = 1 -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 2, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] OTHER   -> [rt |-> "B", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 3, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
  [] sc = "ReadOnlyDsInv" ->
    CASE idx = 0 -> [rt |-> "A", ds |-> "D", read |-> None, readD |-> TRUE,
                     val |-> 1, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] idx = 1 -> [rt |-> "B", ds |-> "D", read |-> None, readD |-> FALSE,
                     val |-> 2, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> TRUE, usesUma |-> FALSE, cursor |-> 0]
      [] OTHER   -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 3, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
  [] sc = "RawBlocked" ->
    CASE idx = 0 -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 1, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] idx = 1 -> [rt |-> "B", ds |-> None, read |-> "A", readD |-> FALSE,
                     val |-> 10, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] OTHER   -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 3, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
  [] sc = "MidClear" ->
    CASE idx = 0 -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 1, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] idx = 1 -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 2, hasClear |-> TRUE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] OTHER   -> [rt |-> "B", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 3, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
  [] sc = "StencilExpand" ->
    CASE idx = 0 -> [rt |-> "A", ds |-> "D", read |-> None, readD |-> FALSE,
                     val |-> 1, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] idx = 1 -> [rt |-> "A", ds |-> "D", read |-> None, readD |-> FALSE,
                     val |-> 2, hasClear |-> FALSE, wrStencil |-> TRUE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
      [] OTHER   -> [rt |-> "B", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 3, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> FALSE, cursor |-> 0]
  [] OTHER -> \* "UmaAtomic" (non-atomic split CB policy: atomicCb = FALSE)
    CASE idx = 0 -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 1, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> TRUE, cursor |-> 1]
      [] idx = 1 -> [rt |-> "B", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 2, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> TRUE, cursor |-> 2]
      [] OTHER   -> [rt |-> "A", ds |-> None, read |-> None, readD |-> FALSE,
                     val |-> 3, hasClear |-> FALSE, wrStencil |-> FALSE,
                     discC |-> FALSE, discD |-> FALSE, usesUma |-> TRUE, cursor |-> 3]

\* Reference serial D3D9 memory after executing 0, 1, 2 in order.
SerialStep(m, p) ==
  LET readBonus == IF p.read # None THEN m[p.read] ELSE 0
  IN [m EXCEPT ![p.rt] = p.val + readBonus]

InitMem == [r \in Resources |-> IF r = "D" THEN 9 ELSE 0]

RefFinalMem(sc) ==
  SerialStep(SerialStep(SerialStep(InitMem, PassDesc(sc, 0)), PassDesc(sc, 1)), PassDesc(sc, 2))

PassesConflict(pE, pL) ==
  \/ pE.rt = pL.rt
  \/ pE.rt = pL.read
  \/ pL.rt = pE.read

PosOf(ord, target) ==
  IF ord[1] = target THEN 1
  ELSE IF ord[2] = target THEN 2
  ELSE 3

OrderHazardFree(sc, ord) ==
  \A e \in 0..2 :
    \A l \in 0..2 :
      (e < l /\ PosOf(ord, l) < PosOf(ord, e)) =>
        ~PassesConflict(PassDesc(sc, e), PassDesc(sc, l))

CanCoalesce(pPrev, pCur, prevOrig, curOrig) ==
  /\ pPrev.rt = pCur.rt
  /\ pPrev.ds = pCur.ds
  /\ prevOrig < curOrig
  /\ (CoalesceAcrossClear \/ ~pCur.hasClear)

HasInvTail(ord, gEnd, tailOrig) ==
  \E k \in (gEnd + 1)..3 : ord[k] < tailOrig

\* Compute physical groups for a 3-pass schedule (positions 1..3).
\* Returns a sequence of <<gBegin, gEnd>> (1-indexed inclusive).
PartitionGroups(sc, ord) ==
  LET p1 == PassDesc(sc, ord[1])
      p2 == PassDesc(sc, ord[2])
      p3 == PassDesc(sc, ord[3])
      c12 == CanCoalesce(p1, p2, ord[1], ord[2])
      c23 == CanCoalesce(p2, p3, ord[2], ord[3])
  IN IF c12 /\ c23 THEN <<<<1, 3>>>>
     ELSE IF c12 THEN <<<<1, 2>>, <<3, 3>>>>
     ELSE IF c23 THEN <<<<1, 1>>, <<2, 3>>>>
     ELSE <<<<1, 1>>, <<2, 2>>, <<3, 3>>>>

\* Execute one physical group against `mem` and return updated memory and fault flags.
ExecGroup(sc, ord, mem, gBegin, gEnd) ==
  LET headP == PassDesc(sc, ord[gBegin])
      tailOrig == ord[gEnd]
      tailP == PassDesc(sc, tailOrig)
      invTail == HasInvTail(ord, gEnd, tailOrig)
      \* Step tile draws inside the single physical encoder.
      m0 == mem
      readBad == \E k \in gBegin..gEnd : PassDesc(sc, ord[k]).readD /\ m0["D"] # 9
      m1 == SerialStep(m0, headP)
      m2 == IF gEnd >= gBegin + 1 THEN SerialStep(m1, PassDesc(sc, ord[gBegin + 1])) ELSE m1
      m3 == IF gEnd = gBegin + 2 THEN SerialStep(m2, tailP) ELSE m2
      midClearBad == (gEnd > gBegin) /\ \E k \in (gBegin + 1)..gEnd : PassDesc(sc, ord[k]).hasClear
      anyWrStencil == \E k \in gBegin..gEnd : PassDesc(sc, ord[k]).wrStencil
      groupWrStencil == IF DropTailWriteHint THEN headP.wrStencil ELSE anyWrStencil
      dropHintBad == anyWrStencil /\ ~groupWrStencil
      allowDisc == (~invTail) \/ IgnoreInvertedTailDiscard
      effDiscC == IF allowDisc THEN (IF UseHeadDiscardMask THEN headP.discC ELSE tailP.discC) ELSE FALSE
      effDiscD == IF allowDisc THEN (IF UseHeadDiscardMask THEN headP.discD ELSE tailP.discD) ELSE FALSE
      mAfterC == IF effDiscC THEN [m3 EXCEPT ![tailP.rt] = 0] ELSE m3
      mAfterD == IF effDiscD /\ tailP.ds = "D" THEN [mAfterC EXCEPT !["D"] = 0] ELSE mAfterC
  IN [mem |-> mAfterD,
      readBad |-> readBad,
      midClearBad |-> midClearBad,
      dropHintBad |-> dropHintBad]

VARIABLES
  phase,
  scenario,
  activeOrder,
  groups,
  groupIdx,
  mem,
  retiredCursor,
  corruptedReadFault,
  droppedWriteHintFault,
  midPassClearFault,
  prematureUmaRetireFault

vars == <<
  phase, scenario, activeOrder, groups, groupIdx, mem, retiredCursor,
  corruptedReadFault, droppedWriteHintFault, midPassClearFault, prematureUmaRetireFault
>>

Init ==
  /\ phase = "Propose"
  /\ scenario \in Scenarios
  /\ activeOrder = <<0, 1, 2>>
  /\ groups = <<<<1, 1>>, <<2, 2>>, <<3, 3>>>>
  /\ groupIdx = 1
  /\ mem = InitMem
  /\ retiredCursor = 0
  /\ corruptedReadFault = FALSE
  /\ droppedWriteHintFault = FALSE
  /\ midPassClearFault = FALSE
  /\ prematureUmaRetireFault = FALSE

ProposeAndCertify ==
  /\ phase = "Propose"
  /\ \E prop \in Perms3 :
     LET hasUma == (scenario = "UmaAtomic")
         atomicOk == (~hasUma) \/ BypassUmaAtomicGuard
         hazOk == OrderHazardFree(scenario, prop) \/ BypassHazardVerify
         certified == IF (prop # <<0, 1, 2>>) /\ atomicOk /\ hazOk
                      THEN prop
                      ELSE <<0, 1, 2>>
     IN /\ activeOrder' = certified
        /\ groups' = PartitionGroups(scenario, certified)
        /\ groupIdx' = 1
        /\ phase' = "Execute"
        /\ UNCHANGED <<scenario, mem, retiredCursor,
                       corruptedReadFault, droppedWriteHintFault,
                       midPassClearFault, prematureUmaRetireFault>>

ExecuteNextGroup ==
  /\ phase = "Execute"
  /\ groupIdx <= Len(groups)
  /\ LET g == groups[groupIdx]
         res == ExecGroup(scenario, activeOrder, mem, g[1], g[2])
         tailCur == PassDesc(scenario, activeOrder[g[2]]).cursor
         umaBad == (scenario = "UmaAtomic") /\ (tailCur > retiredCursor + 1)
     IN /\ mem' = res.mem
        /\ retiredCursor' = IF tailCur > retiredCursor THEN tailCur ELSE retiredCursor
        /\ corruptedReadFault' = (corruptedReadFault \/ res.readBad)
        /\ droppedWriteHintFault' = (droppedWriteHintFault \/ res.dropHintBad)
        /\ midPassClearFault' = (midPassClearFault \/ res.midClearBad)
        /\ prematureUmaRetireFault' = (prematureUmaRetireFault \/ umaBad)
        /\ groupIdx' = groupIdx + 1
        /\ phase' = IF groupIdx = Len(groups) THEN "Done" ELSE "Execute"
        /\ UNCHANGED <<scenario, activeOrder, groups>>

Done ==
  /\ phase = "Done"
  /\ UNCHANGED vars

Next == ProposeAndCertify \/ ExecuteNextGroup \/ Done

Spec == Init /\ [][Next]_vars
FairSpec == Init /\ [][Next]_vars /\ WF_vars(ProposeAndCertify) /\ WF_vars(ExecuteNextGroup)

TypeOK ==
  /\ phase \in {"Propose", "Execute", "Done"}
  /\ scenario \in Scenarios
  /\ activeOrder \in Perms3
  /\ groupIdx \in 1..4
  /\ retiredCursor \in 0..3
  /\ corruptedReadFault \in BOOLEAN
  /\ droppedWriteHintFault \in BOOLEAN
  /\ midPassClearFault \in BOOLEAN
  /\ prematureUmaRetireFault \in BOOLEAN

FinalMemoryMatchesSerial ==
  phase = "Done" =>
    (mem["A"] = RefFinalMem(scenario)["A"] /\ mem["B"] = RefFinalMem(scenario)["B"])

NoCorruptedRead == ~corruptedReadFault
NoDroppedWriteHint == ~droppedWriteHintFault
NoMidPassClearCorruption == ~midPassClearFault
NoPrematureUmaRetire == ~prematureUmaRetireFault

Safety ==
  /\ TypeOK
  /\ FinalMemoryMatchesSerial
  /\ NoCorruptedRead
  /\ NoDroppedWriteHint
  /\ NoMidPassClearCorruption
  /\ NoPrematureUmaRetire

EventuallyDone == <>(phase = "Done")
====
