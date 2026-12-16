---- MODULE PhysicalPassHints ----
(*
A query is logically in the active pass. The physical backend may instead
close for its visibility buffer, or a handled query may hit the split limit.
An enabled stencil test needs a new encoder only if the format has a
stencil aspect that was omitted. A needless split on a depth-only format
would reload depth that the logical pass can discard at a later clear.
The reference stores each written value before any following reload/sample.
*)
EXTENDS Naturals
CONSTANT Policy
ASSUME Policy \in {"Scoped", "StaleHint", "EagerQuery", "IgnoreShift", "MissedKill",
                 "ReopenAbsent", "IgnoreOmission"}

VARIABLES pc, boundary, sameTarget, carried, owner, canApply, action,
          tile, memory, read, expected
vars == <<pc, boundary, sameTarget, carried, owner, canApply, action,
          tile, memory, read, expected>>
context == <<boundary, sameTarget, carried>>

Init ==
    /\ pc = "First"
    /\ boundary \in {"Handled", "Fallback", "Limit", "ShiftedLimit",
                    "AbsentStencil", "OmittedStencil"}
    /\ sameTarget \in BOOLEAN
    /\ carried \in BOOLEAN
    /\ (boundary = "ShiftedLimit" => (sameTarget /\ ~carried))
    /\ (boundary = "AbsentStencil" => (sameTarget /\ ~carried))
    /\ (boundary = "OmittedStencil" => (sameTarget /\ carried))
    /\ owner = "A"
    /\ canApply = carried
    /\ action = "Unknown"
    /\ tile = 1
    /\ memory = 0
    /\ read = 0
    /\ expected = 0

\* The later full clear kills A. A query between compatible draws can force
\* an earlier close, so the first draw may still have to store A.
First ==
    /\ pc = "First"
    /\ LET shifted == boundary = "ShiftedLimit"
           drop == CASE shifted -> Policy = "IgnoreShift"
                     [] boundary = "AbsentStencil" -> TRUE
                     [] OTHER -> Policy = "EagerQuery"
       IN action' = IF ~carried /\ (~sameTarget \/ drop) THEN "DontCare"
                    ELSE IF shifted THEN "Store" ELSE "Unknown"
    /\ pc' = "Boundary"
    /\ UNCHANGED <<context, owner, canApply, tile, memory, read, expected>>

\* With two handled queries in a previous pass, the first draw of this
\* pass reaches the physical record cap of three. The virtual draw count
\* is still one, even though the next compatible draw will need to reload.
Boundary ==
    /\ pc = "Boundary"
    /\ LET priorQueries == IF boundary = "ShiftedLimit" THEN 2 ELSE 0
           stencilReopen == (boundary = "OmittedStencil" /\ Policy # "IgnoreOmission")
                            \/ (boundary = "AbsentStencil" /\ Policy = "ReopenAbsent")
           split == boundary \in {"Fallback", "Limit"} \/ priorQueries + 1 = 3
                    \/ stencilReopen
           killed == canApply /\ ~sameTarget /\ Policy # "MissedKill"
       IN /\ memory' = IF split /\ action # "DontCare" /\ ~killed THEN tile ELSE memory
          /\ owner' = IF split THEN "None" ELSE owner
          /\ tile' = IF split THEN 0 ELSE tile
          /\ canApply' = (canApply /\ (~split \/ Policy = "StaleHint"))
    /\ pc' = "Draw"
    /\ UNCHANGED <<context, action, read, expected>>

\* Changing the target closes A normally if it was still open. Only a
\* physical close missed by the owner guard can leak A's mask onto B.
Draw ==
    /\ pc = "Draw"
    /\ owner' = IF sameTarget THEN "A" ELSE "B"
    /\ canApply' = (canApply /\ (sameTarget \/ owner = "None"))
    /\ read' = IF sameTarget THEN (IF owner = "A" THEN tile ELSE memory) ELSE 0
    /\ expected' = IF sameTarget THEN 1 ELSE 0
    /\ action' = "Unknown"
    /\ tile' = 2
    /\ pc' = "ClearA"
    /\ UNCHANGED <<context, memory>>

\* The full clear of A ends the current pass. B's own proof requires
\* Store because the next draw samples B. Both bindings use color slot 0.
ClearA ==
    /\ pc = "ClearA"
    /\ memory' = IF owner = "B" /\ ~canApply THEN tile ELSE 0
    /\ pc' = "Sample"
    /\ UNCHANGED <<context, owner, canApply, action, tile, read, expected>>

Sample ==
    /\ pc = "Sample"
    /\ read' = IF sameTarget THEN read ELSE memory
    /\ expected' = IF sameTarget THEN expected ELSE 2
    /\ pc' = "Done"
    /\ UNCHANGED <<context, owner, canApply, action, tile, memory>>

Next == First \/ Boundary \/ Draw \/ ClearA \/ Sample \/ (pc = "Done" /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
NoLostReload == sameTarget => read = expected
NoLostSample == ~sameTarget => read = expected
HintScope == canApply => owner = "A" /\ carried
ReattachOmittedStencil == (pc = "Draw" /\ boundary = "OmittedStencil") => owner = "None"
\* At this cut the later full clear kills A before any possible use.
\* Both a visibility fallback and a handled issue at the cap must resolve
\* its pending action. The following draw cannot consume this hint again.
DeadStoreElided ==
    (pc = "Draw" /\ carried /\ ~sameTarget /\ boundary \in {"Fallback", "Limit"})
    => memory = 0
====
