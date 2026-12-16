---- MODULE Metal4VisibilityAccumulation ----
(*
 * R-CORE-8.2(a). Each counted interval has an immutable set of owners.
 * A slot belongs to the command buffer until completion, including after
 * an owner's END. Reset may lose earlier slots. Model the worst case.
 * The model excludes driver reset granularity and numeric overflow.
 *)
EXTENDS Naturals, Sequences

CONSTANT Mode
ASSUME Mode \in {"Adaptive", "ResetEveryPass", "ResetAfterCompletedOwner",
                 "DropInheritedFusion"}

Owners == {"A", "B"}
Slots == 1..3
Samples == 0..2
Interval(owners, opens, fused) ==
    [owners |-> owners, opens |-> opens, fused |-> fused]

A == Interval({"A"}, TRUE, FALSE)
B == Interval({"B"}, TRUE, FALSE)
Both == Interval(Owners, FALSE, FALSE)
Fused == Interval({"A"}, TRUE, TRUE)

\* A continuing scope across three encoders, an in-pass scope switch,
\* a disjoint subsequent owner, and a two-draw fused pass inheriting A.
\* An empty attached encoder before the first draw leaves zero used slots.
Plans == {<<A, A, A>>, <<A, Both, B>>, <<A, B>>, <<Fused>>, <<A, Fused, A>>}

VARIABLES plan, cursor, values, retained, serial, resetSafe
vars == <<plan, cursor, values, retained, serial, resetSafe>>

Init ==
    /\ plan \in Plans
    /\ cursor = 1
    /\ values = [s \in Slots |-> 0]
    /\ retained = [s \in Slots |-> {}]
    /\ serial = [q \in Owners |-> 0]
    /\ resetSafe = TRUE

\* MetalDirectBackendOps prepares the visibility attachment at each open.
\* armDeferredOcclusionScopeForDraw reserves the next slot on the first
\* draw. A fused encoder has one scope across both logical stages.
Encode ==
    /\ cursor <= Len(plan)
    /\ LET batch == plan[cursor]
           issued == UNION {retained[s] : s \in 1..(cursor - 1)}
           ended == issued \ batch.owners
           reset == batch.opens /\
                    (cursor = 1 \/ Mode = "ResetEveryPass" \/
                     (Mode = "ResetAfterCompletedOwner" /\ ended # {}))
           saved == IF reset THEN [s \in Slots |-> 0] ELSE values
           attach == ~(batch.fused /\ Mode = "DropInheritedFusion")
       IN /\ \E first, second \in Samples :
                 /\ (batch.fused \/ second = 0)
                 /\ serial' = [q \in Owners |->
                      IF q \in batch.owners THEN serial[q] + first + second ELSE serial[q]]
                 /\ values' = [saved EXCEPT ![cursor] = IF attach THEN first + second ELSE 0]
          /\ retained' = [retained EXCEPT ![cursor] = IF attach THEN batch.owners ELSE {}]
          /\ resetSafe' = (resetSafe /\ (reset <=> (batch.opens /\ cursor = 1)))
    /\ cursor' = cursor + 1
    /\ UNCHANGED plan

Done == cursor > Len(plan)
Next == Encode \/ (Done /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ plan \in Plans
    /\ cursor \in 1..4
    /\ values \in [Slots -> 0..4]
    /\ retained \in [Slots -> SUBSET Owners]
    /\ serial \in [Owners -> 0..8]
    /\ resetSafe \in BOOLEAN

\* resolveOcclusionContributions distributes a slot once per retained owner.
Contribution(q, s) == IF q \in retained[s] THEN values[s] ELSE 0
NoInventedOrLostSamples ==
    Done => \A q \in Owners :
        serial[q] = Contribution(q, 1) + Contribution(q, 2) + Contribution(q, 3)

ResetOnlyBeforeUsedSlots == resetSafe
====
