---- MODULE ArchiveSaveJoin ----
EXTENDS Naturals

\* Archive::notePresent holds mutex_ while triggerSave joins the previous
\* worker. Model the second (last) milestone and the first worker only.
\* Assume serialization returns. A successful base save must publish its
\* flags before the replacement worker chooses its delta mode.
CONSTANT WorkerNeedsMutex
VARIABLES caller, worker, baseReady, writeDelta
vars == <<caller, worker, baseReady, writeDelta>>

Init ==
  /\ caller = "Ready"
  /\ worker = "Writing"
  /\ baseReady = FALSE
  /\ writeDelta = FALSE

StartJoin ==
  /\ caller = "Ready"
  /\ caller' = "Joining"
  /\ UNCHANGED <<worker, baseReady, writeDelta>>

FinishIO ==
  /\ worker = "Writing"
  /\ worker' = "Publishing"
  /\ UNCHANGED <<caller, baseReady, writeDelta>>

Publish ==
  /\ worker = "Publishing"
  /\ ~WorkerNeedsMutex \/ caller # "Joining"
  /\ worker' = "Returned"
  /\ baseReady' = TRUE
  /\ UNCHANGED <<caller, writeDelta>>

ReplaceWorker ==
  /\ caller = "Joining"
  /\ worker = "Returned"
  /\ writeDelta' = baseReady
  /\ caller' = "Done"
  /\ UNCHANGED <<worker, baseReady>>

Next ==
  \/ StartJoin \/ FinishIO \/ Publish \/ ReplaceWorker
  \/ /\ caller = "Done"
     /\ UNCHANGED vars

Spec == Init /\ [][Next]_vars
NoJoinCycle == ~(caller = "Joining" /\ worker = "Publishing" /\ WorkerNeedsMutex)
JoinedBeforeReuse == caller = "Done" => (worker = "Returned" /\ writeDelta)
====
