---- MODULE QueryReplayReceipt ----
EXTENDS Naturals

(******************************************************************************
 * One captured polling attempt, bounded FIFO raws, one final Issue summary per
 * query-bearing raw (possibly the last of several BEGIN/END records). Raw
 * ordinals abstract qualified identities, not backend Metal sequence numbers.
 * Publish models Issue snapshot publication; Complete models the whole raw,
 * including its suffix. Only Complete authorizes copying the immutable value.
 * Later unrelated raws do not change the query target. New query admission
 * before copy supersedes; after copy it cannot redirect the retained value.
 *
 * Classify matches query::classifyReplayReceipt. Snapshot is the synchronized
 * visitReadyReceipt/cold-snapshot copy. Poll models pollQuerySnapshot and the
 * bridge's final terminal check. Ordinary and initializer completion are
 * distinct monotone abstractions; QueryInitializerFence owns actual upload
 * success tracking. No pixels, driver failure recovery or C++ memory model is
 * proved here. Fair CPU replay proves attempt termination, not bounded latency
 * or eventual GPU success. A pending GPU poll legitimately ends with S_FALSE.
 ******************************************************************************)

CONSTANTS MaxRaw, MaxEpoch, Mutation

VARIABLES
  next, admitted, queries,
  published, replayed, liveQuery, liveEpoch,
  epoch, terminal, ordinary, initializer,
  phase, captured, captureOriginal, retained,
  snapshotTarget, snapshotValue, snapshotEpoch,
  copyAdmitted, copyReplayed, result,
  seenTerminal, seenEpoch, seenOrdinary, seenInitializer

vars == <<next, admitted, queries,
          published, replayed, liveQuery, liveEpoch,
          epoch, terminal, ordinary, initializer,
          phase, captured, captureOriginal, retained,
          snapshotTarget, snapshotValue, snapshotEpoch,
          copyAdmitted, copyReplayed, result,
          seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Init ==
  /\ next = 0
  /\ admitted = 0
  /\ queries = {}
  /\ published = 0
  /\ replayed = 0
  /\ liveQuery = 0
  /\ liveEpoch = 1
  /\ epoch = 1
  /\ terminal = FALSE
  /\ ordinary = 0
  /\ initializer = 0
  /\ phase = "Idle"
  /\ captured = 0
  /\ captureOriginal = 0
  /\ retained = FALSE
  /\ snapshotTarget = 0
  /\ snapshotValue = 0
  /\ snapshotEpoch = 1
  /\ copyAdmitted = 0
  /\ copyReplayed = 0
  /\ result = "None"
  /\ seenTerminal = FALSE
  /\ seenEpoch = 1
  /\ seenOrdinary = 0
  /\ seenInitializer = 0

Classify(c, a, r, t) ==
  IF t \/ c > a \/ r > a THEN "Failed"
  ELSE IF c # a THEN "Superseded"
  ELSE IF r >= c THEN "Ready"
  ELSE "Pending"

(* Query completion is its last replayed query-bearing raw, not a device tail. *)
QueryReplayed ==
  LET done == {r \in queries : r <= replayed}
  IN IF done = {} THEN 0 ELSE CHOOSE r \in done : \A n \in done : n <= r

Admit(hasQuery) ==
  /\ ~terminal /\ next < MaxRaw
  /\ next' = next + 1
  /\ admitted' = IF hasQuery THEN next + 1 ELSE admitted
  /\ queries' = IF hasQuery THEN queries \cup {next + 1} ELSE queries
  /\ UNCHANGED <<published, replayed, liveQuery, liveEpoch,
                 epoch, terminal, ordinary, initializer,
                 phase, captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Publish ==
  /\ ~terminal /\ published = replayed /\ published < next
  /\ LET r == published + 1
         q == r \in queries
     IN /\ published' = r
        /\ liveQuery' = IF q THEN r ELSE liveQuery
        /\ liveEpoch' = IF q THEN epoch ELSE liveEpoch
        /\ snapshotValue' = IF Mutation = "MutableReceiptRedirection" /\
                              q /\ snapshotTarget > 0 THEN r ELSE snapshotValue
  /\ UNCHANGED <<next, admitted, queries,
                 replayed, epoch, terminal, ordinary, initializer,
                 phase, captured, captureOriginal, retained,
                 snapshotTarget, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Complete ==
  /\ ~terminal /\ replayed < published
  /\ replayed' = published
  /\ UNCHANGED <<next, admitted, queries,
                 published, liveQuery, liveEpoch,
                 epoch, terminal, ordinary, initializer,
                 phase, captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Capture ==
  /\ ~terminal /\ phase = "Idle" /\ admitted > 0
  /\ phase' = "Captured"
  /\ captured' = admitted
  /\ captureOriginal' = admitted
  /\ retained' = TRUE
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 epoch, terminal, ordinary, initializer,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Snapshot ==
  /\ phase = "Captured" /\ ~terminal
  /\ IF Mutation = "MissingReplayCompletion"
        THEN admitted = captured /\ published >= captured
        ELSE IF Mutation = "IgnoreSuperseded"
          THEN QueryReplayed >= captured
          ELSE Classify(captured, admitted, QueryReplayed, terminal) = "Ready"
  /\ phase' = "Copied"
  /\ snapshotTarget' = liveQuery
  /\ snapshotValue' = liveQuery
  /\ snapshotEpoch' = liveEpoch
  /\ copyAdmitted' = admitted
  /\ copyReplayed' = QueryReplayed
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 epoch, terminal, ordinary, initializer,
                 captured, captureOriginal, retained,
                 result, seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

FinishWait ==
  /\ phase = "Captured"
  /\ Classify(captured, admitted, QueryReplayed, terminal)
       \in {"Failed", "Superseded"}
  /\ phase' = "Done"
  /\ result' = IF terminal THEN "Failed" ELSE "Pending"
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 epoch, terminal, ordinary, initializer,
                 captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

GpuOrdinary ==
  /\ ~terminal /\ ordinary < published
  /\ ordinary' = ordinary + 1
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 epoch, terminal, initializer,
                 phase, captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

GpuInitializer ==
  /\ ~terminal /\ initializer < published
  /\ initializer' = initializer + 1
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 epoch, terminal, ordinary,
                 phase, captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Poll ==
  /\ phase = "Copied"
  /\ LET invalid == terminal \/ snapshotEpoch # epoch
         gpuReady == ordinary >= snapshotTarget /\
           (Mutation = "MissingGpuCompletion" \/ initializer >= snapshotTarget)
         res == IF invalid /\ Mutation # "IgnoreTerminalOrReset"
                  THEN "Failed" ELSE IF gpuReady THEN "Ok" ELSE "Pending"
     IN /\ phase' = "Done"
        /\ result' = res
        /\ seenTerminal' = terminal
        /\ seenEpoch' = epoch
        /\ seenOrdinary' = ordinary
        /\ seenInitializer' = initializer
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 epoch, terminal, ordinary, initializer,
                 captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed>>

Reset ==
  /\ ~terminal /\ epoch < MaxEpoch
  /\ epoch' = epoch + 1
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 terminal, ordinary, initializer,
                 phase, captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Fail ==
  /\ ~terminal
  /\ terminal' = TRUE
  /\ UNCHANGED <<next, admitted, queries,
                 published, replayed, liveQuery, liveEpoch,
                 epoch, ordinary, initializer,
                 phase, captured, captureOriginal, retained,
                 snapshotTarget, snapshotValue, snapshotEpoch,
                 copyAdmitted, copyReplayed, result,
                 seenTerminal, seenEpoch, seenOrdinary, seenInitializer>>

Next == Admit(TRUE) \/ Admit(FALSE) \/ Publish \/ Complete \/ Capture \/
        Snapshot \/ FinishWait \/ GpuOrdinary \/ GpuInitializer \/ Poll \/ Reset \/ Fail

Spec == Init /\ [][Next]_vars /\ WF_vars(Publish) /\ WF_vars(Complete) /\
        WF_vars(Snapshot) /\ WF_vars(FinishWait) /\ WF_vars(Poll)

TypeOK ==
  /\ next \in 0..MaxRaw /\ admitted \in 0..MaxRaw
  /\ queries \subseteq 1..MaxRaw
  /\ replayed \in 0..MaxRaw /\ published \in 0..MaxRaw
  /\ replayed <= published /\ published <= next
  /\ admitted <= next /\ liveQuery <= published
  /\ ordinary \in 0..published /\ initializer \in 0..published
  /\ epoch \in 1..MaxEpoch /\ liveEpoch \in 1..MaxEpoch
  /\ snapshotEpoch \in 1..MaxEpoch /\ terminal \in BOOLEAN
  /\ phase \in {"Idle", "Captured", "Copied", "Done"}
  /\ result \in {"None", "Pending", "Failed", "Ok"}
  /\ retained \in BOOLEAN /\ captured \in 0..MaxRaw
  /\ snapshotTarget \in 0..MaxRaw /\ snapshotValue \in 0..MaxRaw

NoCpuEarlySnapshot == snapshotTarget > 0 => copyReplayed >= captured
NoGpuEarlySuccess == result = "Ok" =>
  seenOrdinary >= snapshotTarget /\ seenInitializer >= snapshotTarget
SnapshotAdmissionIdentity == snapshotTarget > 0 =>
  snapshotTarget = captured /\ copyAdmitted = captured
PostSnapshotIssueStable == snapshotTarget > 0 => snapshotValue = snapshotTarget
NoFutureWaitExtension == captured > 0 => captured = captureOriginal
PollTargetFixed == snapshotTarget > 0 => snapshotTarget = captured
TerminalAndResetInvalidate == result = "Ok" =>
  ~seenTerminal /\ seenEpoch = snapshotEpoch
ReceiptRetained == captured > 0 => retained
ResolutionProgress == (phase = "Captured") ~> (phase = "Done")
====
