---- MODULE QueuedPassContinuation ----
(*
One attached aspect. A known full clear kills its value, but any compatible
queued draw before that clear may need to reload it. The physical encoder
may be closed immediately, after the initial decision, or after a middle
chunk. An eager DontCare cannot be retracted. Unknown resolves at close.
The reference always stores. Check loads when they occur, before the clear.
At the scheduled middle close the encoder can re-evaluate Unknown using
the current suffix. Fresh visibility is independent of the initial peek.
*)
EXTENDS Naturals
CONSTANTS Policy, Focus
ASSUME Policy \in {"Preserve", "Merge", "ForcedOnly", "CountTwice",
                   "IgnoreFresh", "IgnoreRead", "TrustOldPeek"}

VARIABLES pc, middle, boundary, visible, fresh, readsFirst, action,
          tile, ref, mem, mismatch, counted, discarded
vars == <<pc, middle, boundary, visible, fresh, readsFirst, action,
          tile, ref, mem, mismatch, counted, discarded>>
context == <<middle, boundary, visible, fresh, readsFirst>>
Init ==
    /\ pc = "Choose"
    /\ middle \in BOOLEAN
    /\ boundary \in IF middle THEN {"Carry", "FlushFirst", "FlushMiddle", "LateFlush"}
                              ELSE {"Carry", "FlushFirst", "LateFlush"}
    /\ (Focus = "All" \/ boundary = Focus)
    /\ visible \in BOOLEAN
    /\ fresh \in BOOLEAN
    /\ readsFirst \in BOOLEAN
    /\ action = "None"
    /\ tile = 1
    /\ ref = 1
    /\ mem = 0
    /\ mismatch = FALSE
    /\ counted = 0
    /\ discarded = 0

Choose ==
    /\ pc = "Choose"
    /\ LET joins == Policy = "Merge" \/ (Policy = "ForcedOnly" /\ boundary # "FlushFirst")
           mayReload == middle \/ readsFirst
           eager == visible /\ (~mayReload \/ joins)
       IN /\ action' = IF eager THEN "DontCare"
                        ELSE IF boundary = "FlushFirst" THEN "Store" ELSE "Unknown"
          /\ counted' = IF eager THEN 1 ELSE 0
    /\ pc' = "AfterFirst"
    /\ UNCHANGED <<context, tile, ref, mem, mismatch, discarded>>

MiddleClose == pc = "AfterMiddle" /\ boundary = "FlushMiddle"
ResolvePending ==
    /\ MiddleClose /\ action = "Unknown"
    /\ IF Policy = "TrustOldPeek" THEN visible ELSE fresh
    /\ (~readsFirst \/ Policy = "IgnoreRead")
    /\ Policy # "IgnoreFresh"

CloseOrCarry ==
    /\ pc \in {"AfterFirst", "AfterMiddle"}
    /\ LET close == IF pc = "AfterFirst" THEN boundary \in {"FlushFirst", "LateFlush"}
                      ELSE boundary = "FlushMiddle"
           drop == action = "DontCare" \/ ResolvePending
       IN /\ mem' = IF close THEN (IF drop THEN 0 ELSE tile) ELSE mem
          /\ tile' = IF close THEN 0 ELSE tile
          /\ discarded' = IF close /\ drop THEN discarded + 1 ELSE discarded
          /\ counted' = IF ResolvePending THEN counted + 1 ELSE counted
          /\ action' = IF close THEN "None" ELSE action
    /\ pc' = IF middle /\ pc = "AfterFirst" THEN "Continue" ELSE "Last"
    /\ UNCHANGED <<context, ref, mismatch>>

Loaded == IF tile = 0 THEN mem ELSE tile
Continue ==
    /\ pc = "Continue"
    /\ mismatch' = (Loaded # ref)
    /\ ref' = 2
    /\ tile' = 2
    /\ action' = IF action = "None" THEN "Unknown" ELSE action
    /\ pc' = "AfterMiddle"
    /\ UNCHANGED <<context, mem, counted, discarded>>

Last ==
    /\ pc = "Last"
    /\ mismatch' = (mismatch \/ (readsFirst /\ Loaded # ref))
    \* Before a full clear only pending store actions can become new discards.
    /\ LET active == IF action = "None" /\ readsFirst THEN "Unknown" ELSE action
       IN /\ counted' = IF active = "Unknown" \/ (active = "DontCare" /\ Policy = "CountTwice")
                         THEN counted + 1 ELSE counted
          /\ discarded' = IF active \in {"Unknown", "DontCare"} THEN discarded + 1 ELSE discarded
    /\ pc' = "Done"
    /\ UNCHANGED <<context, action, ref, tile, mem>>

Next == Choose \/ CloseOrCarry \/ Continue \/ Last \/ (pc = "Done" /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
NoDiscardedRead == ~mismatch
CountOnce == pc = "Done" => counted = discarded
FreshClearElided == MiddleClose /\ fresh /\ ~readsFirst => ResolvePending
NoStalePeek == ResolvePending => fresh
====
