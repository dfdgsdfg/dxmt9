---- MODULE QueryReplayReceipt_Proofs ----
(*
 * Unbounded TLAPS inductive safety proof for QueryReplayReceipt.tla.
 * Proves that under Mutation = "None", all safety invariants hold for all
 * MaxRaw \in Nat and all MaxEpoch \in Nat \ {0}.
 *
 * TLC continues to own ResolutionProgress and the five Mutation counterexamples.
 *)
EXTENDS QueryReplayReceipt, TLAPS

Safety ==
  /\ TypeOK
  /\ NoCpuEarlySnapshot
  /\ NoGpuEarlySuccess
  /\ SnapshotAdmissionIdentity
  /\ PostSnapshotIssueStable
  /\ NoFutureWaitExtension
  /\ PollTargetFixed
  /\ TerminalAndResetInvalidate
  /\ ReceiptRetained

PubDone == {r \in queries : r <= published}
RepDone == {r \in queries : r <= replayed}

IndInv ==
  /\ Safety
  /\ liveQuery \in 0..MaxRaw
  /\ \A r \in queries : r <= admitted
  /\ admitted > 0 => admitted \in queries
  /\ admitted = 0 => queries = {}
  /\ \/ (PubDone = {} /\ liveQuery = 0)
     \/ (liveQuery \in PubDone /\ \A n \in PubDone : n <= liveQuery)
  /\ \/ (RepDone = {} /\ QueryReplayed = 0)
     \/ (QueryReplayed \in RepDone /\ \A n \in RepDone : n <= QueryReplayed)
  /\ phase = "Idle" =>
       (captured = 0 /\ captureOriginal = 0 /\ ~retained /\
        snapshotTarget = 0 /\ snapshotValue = 0)
  /\ phase # "Idle" =>
       (captured > 0 /\ captured = captureOriginal /\ retained)
  /\ phase = "Captured" =>
       (snapshotTarget = 0 /\ snapshotValue = 0)
  /\ phase = "Copied" =>
       (snapshotTarget = captured /\ snapshotValue = captured /\
        copyAdmitted = captured /\ copyReplayed >= captured)
  /\ phase # "Done" => result = "None"
  /\ (phase = "Done" /\ snapshotTarget > 0) =>
       (snapshotTarget = captured /\ snapshotValue = captured /\
        copyAdmitted = captured /\ copyReplayed >= captured)
  /\ result = "Ok" =>
       (phase = "Done" /\ snapshotTarget > 0 /\ ~seenTerminal /\
        seenEpoch = snapshotEpoch /\
        seenOrdinary >= snapshotTarget /\
        seenInitializer >= snapshotTarget)

LEMMA QueryReplayedEq ==
  ASSUME RepDone' = RepDone
  PROVE  QueryReplayed' = QueryReplayed
BY Isa DEF RepDone, QueryReplayed

LEMMA QueryReplayedUnchanged ==
  ASSUME queries' = queries, replayed' = replayed
  PROVE  RepDone' = RepDone /\ QueryReplayed' = QueryReplayed
<1>1. RepDone' = RepDone
  BY DEF RepDone
<1>2. QED
  BY <1>1, QueryReplayedEq

LEMMA InitImpliesIndInv ==
  ASSUME MaxRaw \in Nat, MaxEpoch \in Nat, MaxEpoch >= 1
  PROVE  Init => IndInv
<1> SUFFICES ASSUME Init PROVE IndInv
  OBVIOUS
<1>1. 0 \in 0..MaxRaw /\ 1 \in 1..MaxEpoch
  OBVIOUS
<1>2. TypeOK
  <2>1. /\ next \in 0..MaxRaw /\ admitted \in 0..MaxRaw
        /\ queries \subseteq 1..MaxRaw
        /\ replayed \in 0..MaxRaw /\ published \in 0..MaxRaw
        /\ replayed <= published /\ published <= next
        /\ admitted <= next /\ liveQuery <= published
        /\ ordinary \in 0..published /\ initializer \in 0..published
        /\ epoch \in 1..MaxEpoch /\ liveEpoch \in 1..MaxEpoch
        /\ snapshotEpoch \in 1..MaxEpoch
        /\ captured \in 0..MaxRaw /\ snapshotTarget \in 0..MaxRaw /\ snapshotValue \in 0..MaxRaw
    BY <1>1 DEF Init
  <2>2. /\ terminal \in BOOLEAN /\ retained \in BOOLEAN
        /\ phase \in {"Idle", "Captured", "Copied", "Done"}
        /\ result \in {"None", "Pending", "Failed", "Ok"}
    BY Isa DEF Init
  <2>3. QED
    BY <2>1, <2>2 DEF TypeOK
<1>3. Safety
  BY <1>2 DEF Init, Safety,
              NoCpuEarlySnapshot, NoGpuEarlySuccess,
              SnapshotAdmissionIdentity, PostSnapshotIssueStable,
              NoFutureWaitExtension, PollTargetFixed,
              TerminalAndResetInvalidate, ReceiptRetained
<1>4. PubDone = {} /\ RepDone = {} /\ QueryReplayed = 0
  BY DEF Init, PubDone, RepDone, QueryReplayed
<1>5. QED
  BY <1>1, <1>3, <1>4 DEF Init, IndInv

LEMMA NextPreservesIndInv ==
  ASSUME MaxRaw \in Nat, MaxEpoch \in Nat, MaxEpoch >= 1, Mutation = "None"
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE Admit(TRUE)
  <2>1. PubDone' = PubDone /\ RepDone' = RepDone
    BY <1>1 DEF Admit, IndInv, Safety, TypeOK, PubDone, RepDone
  <2>2. TypeOK'
    BY <1>1 DEF Admit, IndInv, Safety, TypeOK
  <2>3. Safety'
    BY <1>1, <2>2 DEF Admit, IndInv, Safety,
                      NoCpuEarlySnapshot, NoGpuEarlySuccess,
                      SnapshotAdmissionIdentity, PostSnapshotIssueStable,
                      NoFutureWaitExtension, PollTargetFixed,
                      TerminalAndResetInvalidate, ReceiptRetained
  <2>4. QED
    BY <1>1, <2>1, <2>3, QueryReplayedEq DEF Admit, IndInv, Safety, TypeOK
<1>2. CASE Admit(FALSE)
  <2>1. PubDone' = PubDone
    BY <1>2 DEF Admit, PubDone
  <2>2. TypeOK'
    BY <1>2 DEF Admit, IndInv, Safety, TypeOK
  <2>3. Safety'
    BY <1>2, <2>2 DEF Admit, IndInv, Safety,
                      NoCpuEarlySnapshot, NoGpuEarlySuccess,
                      SnapshotAdmissionIdentity, PostSnapshotIssueStable,
                      NoFutureWaitExtension, PollTargetFixed,
                      TerminalAndResetInvalidate, ReceiptRetained
  <2>4. QED
    BY <1>2, <2>1, <2>3, QueryReplayedUnchanged DEF Admit, IndInv
<1>3. CASE Publish
  <2> DEFINE r == published + 1
  <2>0. published' = r /\ queries' = queries
    BY <1>3 DEF Publish
  <2>1. \/ (PubDone' = {} /\ liveQuery' = 0)
        \/ (liveQuery' \in PubDone' /\ \A n \in PubDone' : n <= liveQuery')
    <3>1. CASE r \in queries
      <4>1. PubDone' = PubDone \cup {r}
        <5>1. \A x : x \in PubDone' <=> x \in PubDone \cup {r}
          <6> TAKE x
          <6>1. x \in PubDone' <=> (x \in queries /\ x <= published + 1)
            BY <2>0 DEF PubDone
          <6>2. x \in PubDone \cup {r} <=> ((x \in queries /\ x <= published) \/ x = published + 1)
            BY DEF PubDone
          <6>3. (x \in queries /\ x <= published + 1) <=> ((x \in queries /\ x <= published) \/ x = published + 1)
            <7>1. published \in Nat
              BY DEF IndInv, Safety, TypeOK
            <7>2. x \in queries => x \in Nat
              BY DEF IndInv, Safety, TypeOK
            <7>3. QED
              BY <3>1, <7>1, <7>2
          <6>4. QED
            BY <6>1, <6>2, <6>3
        <5>2. QED
          BY <5>1
      <4>2. liveQuery' = r /\ r \in PubDone'
        BY <1>3, <3>1, <4>1 DEF Publish
      <4>3. \A n \in PubDone' : n <= r
        BY <1>3, <4>1 DEF Publish, IndInv, Safety, TypeOK, PubDone
      <4>4. QED
        BY <4>2, <4>3
    <3>2. CASE r \notin queries
      <4>1. PubDone' = PubDone
        <5>1. \A x : x \in PubDone' <=> x \in PubDone
          <6> TAKE x
          <6>1. x \in PubDone' <=> (x \in queries /\ x <= published + 1)
            BY <2>0 DEF PubDone
          <6>2. x \in PubDone <=> (x \in queries /\ x <= published)
            BY DEF PubDone
          <6>3. (x \in queries /\ x <= published + 1) <=> (x \in queries /\ x <= published)
            <7>1. published \in Nat
              BY DEF IndInv, Safety, TypeOK
            <7>2. x \in queries => x \in Nat
              BY DEF IndInv, Safety, TypeOK
            <7>3. QED
              BY <3>2, <7>1, <7>2
          <6>4. QED
            BY <6>1, <6>2, <6>3
        <5>2. QED
          BY <5>1
      <4>2. liveQuery' = liveQuery
        BY <1>3, <3>2 DEF Publish
      <4>3. QED
        BY <4>1, <4>2 DEF IndInv
    <3>3. QED
      BY <3>1, <3>2
  <2>2. TypeOK'
    <3>1. /\ published' \in 0..MaxRaw /\ replayed' <= published'
          /\ published' <= next' /\ liveQuery' <= published'
          /\ liveEpoch' \in 1..MaxEpoch
      <4>1. published' = published + 1 /\ replayed' = replayed /\ next' = next
            /\ (liveQuery' = published + 1 \/ liveQuery' = liveQuery)
            /\ (liveEpoch' = epoch \/ liveEpoch' = liveEpoch)
        BY <1>3 DEF Publish
      <4>2. published' \in 0..MaxRaw /\ replayed' <= published' /\ published' <= next'
        BY <1>3, <4>1 DEF Publish, IndInv, Safety, TypeOK
      <4>3a. liveQuery' \in 0..MaxRaw /\ liveQuery' <= published'
        BY <4>1, <4>2 DEF IndInv, Safety, TypeOK
      <4>3b. liveEpoch' \in 1..MaxEpoch
        BY <4>1 DEF IndInv, Safety, TypeOK
      <4>4. QED
        BY <4>2, <4>3a, <4>3b
    <3>2. ordinary' \in 0..published' /\ initializer' \in 0..published'
      BY <1>3, <3>1 DEF Publish, IndInv, Safety, TypeOK
    <3>3. QED
      BY <1>3, <3>1, <3>2 DEF Publish, IndInv, Safety, TypeOK
  <2>2b. liveQuery' \in 0..MaxRaw
    BY <1>3, <2>2 DEF Publish, IndInv, Safety, TypeOK
  <2>3. Safety'
    BY <1>3, <2>2 DEF Publish, IndInv, Safety,
                      NoCpuEarlySnapshot, NoGpuEarlySuccess,
                      SnapshotAdmissionIdentity, PostSnapshotIssueStable,
                      NoFutureWaitExtension, PollTargetFixed,
                      TerminalAndResetInvalidate, ReceiptRetained
  <2>4. QED
    BY <1>3, <2>1, <2>2b, <2>3, QueryReplayedUnchanged DEF Publish, IndInv
<1>4. CASE Complete
  <2>1. RepDone' = PubDone /\ PubDone' = PubDone
    BY <1>4 DEF Complete, PubDone, RepDone
  <2>2. \/ (RepDone' = {} /\ QueryReplayed' = 0)
        \/ (QueryReplayed' \in RepDone' /\ \A n \in RepDone' : n <= QueryReplayed')
    <3>1. CASE PubDone = {}
      BY <2>1, <3>1 DEF QueryReplayed, RepDone
    <3>2. CASE PubDone # {}
      <4>0. RepDone' # {}
        BY <2>1, <3>2
      <4>1. \E r \in RepDone' : \A n \in RepDone' : n <= r
        BY <2>1, <3>2 DEF IndInv
      <4>2. (CHOOSE r \in RepDone' : \A n \in RepDone' : n <= r) \in RepDone' /\
            \A n \in RepDone' : n <= (CHOOSE r \in RepDone' : \A n \in RepDone' : n <= r)
        BY <4>1
      <4>3. QED
        BY <4>0, <4>2 DEF QueryReplayed, RepDone
    <3>3. QED
      BY <3>1, <3>2
  <2>3. QED
    BY <1>4, <2>1, <2>2
       DEF Complete, IndInv, Safety, TypeOK, PubDone,
           NoCpuEarlySnapshot, NoGpuEarlySuccess,
           SnapshotAdmissionIdentity, PostSnapshotIssueStable,
           NoFutureWaitExtension, PollTargetFixed,
           TerminalAndResetInvalidate, ReceiptRetained
<1>5. CASE Capture
  <2>1. phase' \in {"Idle", "Captured", "Copied", "Done"} /\ retained' \in BOOLEAN
    BY <1>5, Isa DEF Capture
  <2>2. TypeOK'
    BY <1>5, <2>1 DEF Capture, IndInv, Safety, TypeOK
  <2>3. Safety'
    BY <1>5, <2>2 DEF Capture, IndInv, Safety,
                      NoCpuEarlySnapshot, NoGpuEarlySuccess,
                      SnapshotAdmissionIdentity, PostSnapshotIssueStable,
                      NoFutureWaitExtension, PollTargetFixed,
                      TerminalAndResetInvalidate, ReceiptRetained
  <2>4. QED
    BY <1>5, <2>3, QueryReplayedUnchanged DEF Capture, IndInv, Safety, TypeOK, PubDone
<1>6. CASE Snapshot
  <2>1. phase = "Captured" /\ ~terminal
        /\ Classify(captured, admitted, QueryReplayed, terminal) = "Ready"
    BY <1>6 DEF Snapshot
  <2>2. captured = admitted /\ QueryReplayed >= captured /\ captured > 0
    BY <2>1 DEF Classify, IndInv
  <2>3. liveQuery = captured /\ QueryReplayed = captured
    <3>1. \/ (RepDone = {} /\ QueryReplayed = 0)
          \/ (QueryReplayed \in RepDone /\ \A n \in RepDone : n <= QueryReplayed)
      BY DEF IndInv
    <3>2a. RepDone # {}
      BY <2>2, <3>1 DEF IndInv, Safety, TypeOK
    <3>2b. QueryReplayed \in RepDone
      BY <3>1, <3>2a
    <3>2. QueryReplayed > 0 /\ QueryReplayed \in RepDone
      BY <3>2b DEF IndInv, Safety, TypeOK, RepDone
    <3>3. QueryReplayed \in queries /\ QueryReplayed <= replayed /\ QueryReplayed <= admitted
      BY <3>2 DEF IndInv, RepDone
    <3>4. QueryReplayed = captured /\ admitted \in PubDone
      BY <2>2, <3>3 DEF IndInv, Safety, TypeOK, PubDone
    <3>5a. liveQuery \in PubDone /\ admitted <= liveQuery
      BY <3>4 DEF IndInv, PubDone
    <3>5b. liveQuery <= admitted
      BY <3>5a DEF IndInv, PubDone
    <3>5. liveQuery = admitted
      BY <3>5a, <3>5b DEF IndInv, Safety, TypeOK
    <3>6. QED
      BY <2>2, <3>4, <3>5
  <2>4a. phase' = "Copied"
    BY <1>6 DEF Snapshot
  <2>4. phase' \in {"Idle", "Captured", "Copied", "Done"}
    BY <2>4a, Isa
  <2>5. TypeOK'
    BY <1>6, <2>3, <2>4 DEF Snapshot, IndInv, Safety, TypeOK
  <2>6. Safety'
    BY <1>6, <2>2, <2>3, <2>5
       DEF Snapshot, IndInv, Safety,
           NoCpuEarlySnapshot, NoGpuEarlySuccess,
           SnapshotAdmissionIdentity, PostSnapshotIssueStable,
           NoFutureWaitExtension, PollTargetFixed,
           TerminalAndResetInvalidate, ReceiptRetained
  <2>7. QED
    BY <1>6, <2>2, <2>3, <2>6, QueryReplayedUnchanged DEF Snapshot, IndInv, PubDone
<1>7. CASE FinishWait
  <2>1a. phase' = "Done" /\ (result' = "Failed" \/ result' = "Pending")
    BY <1>7 DEF FinishWait
  <2>1. phase' \in {"Idle", "Captured", "Copied", "Done"}
        /\ result' \in {"None", "Pending", "Failed", "Ok"}
    BY <2>1a, Isa
  <2>2. TypeOK'
    BY <1>7, <2>1 DEF FinishWait, IndInv, Safety, TypeOK
  <2>3. Safety'
    BY <1>7, <2>2 DEF FinishWait, IndInv, Safety,
                      NoCpuEarlySnapshot, NoGpuEarlySuccess,
                      SnapshotAdmissionIdentity, PostSnapshotIssueStable,
                      NoFutureWaitExtension, PollTargetFixed,
                      TerminalAndResetInvalidate, ReceiptRetained
  <2>4. QED
    BY <1>7, <2>3, QueryReplayedUnchanged DEF FinishWait, IndInv, PubDone
<1>8. CASE GpuOrdinary
  BY <1>8, QueryReplayedUnchanged DEF GpuOrdinary, IndInv, Safety, TypeOK, PubDone,
              NoCpuEarlySnapshot, NoGpuEarlySuccess,
              SnapshotAdmissionIdentity, PostSnapshotIssueStable,
              NoFutureWaitExtension, PollTargetFixed,
              TerminalAndResetInvalidate, ReceiptRetained
<1>9. CASE GpuInitializer
  BY <1>9, QueryReplayedUnchanged DEF GpuInitializer, IndInv, Safety, TypeOK, PubDone,
              NoCpuEarlySnapshot, NoGpuEarlySuccess,
              SnapshotAdmissionIdentity, PostSnapshotIssueStable,
              NoFutureWaitExtension, PollTargetFixed,
              TerminalAndResetInvalidate, ReceiptRetained
<1>10. CASE Poll
  <2>1a. phase' = "Done" /\ (result' = "Failed" \/ result' = "Ok" \/ result' = "Pending")
    BY <1>10 DEF Poll
  <2>1. phase' \in {"Idle", "Captured", "Copied", "Done"}
        /\ result' \in {"None", "Pending", "Failed", "Ok"}
    BY <2>1a, Isa
  <2>2. TypeOK'
    BY <1>10, <2>1 DEF Poll, IndInv, Safety, TypeOK
  <2>3. Safety'
    BY <1>10, <2>2 DEF Poll, IndInv, Safety,
                       NoCpuEarlySnapshot, NoGpuEarlySuccess,
                       SnapshotAdmissionIdentity, PostSnapshotIssueStable,
                       NoFutureWaitExtension, PollTargetFixed,
                       TerminalAndResetInvalidate, ReceiptRetained
  <2>4. QED
    BY <1>10, <2>3, QueryReplayedUnchanged DEF Poll, IndInv, PubDone
<1>11. CASE Reset
  BY <1>11, QueryReplayedUnchanged DEF Reset, IndInv, Safety, TypeOK, PubDone,
               NoCpuEarlySnapshot, NoGpuEarlySuccess,
               SnapshotAdmissionIdentity, PostSnapshotIssueStable,
               NoFutureWaitExtension, PollTargetFixed,
               TerminalAndResetInvalidate, ReceiptRetained
<1>12. CASE Fail
  <2>1. terminal' \in BOOLEAN
    BY <1>12, Isa DEF Fail
  <2>2. TypeOK'
    BY <1>12, <2>1 DEF Fail, IndInv, Safety, TypeOK
  <2>3. Safety'
    BY <1>12, <2>2 DEF Fail, IndInv, Safety,
                       NoCpuEarlySnapshot, NoGpuEarlySuccess,
                       SnapshotAdmissionIdentity, PostSnapshotIssueStable,
                       NoFutureWaitExtension, PollTargetFixed,
                       TerminalAndResetInvalidate, ReceiptRetained
  <2>4. QED
    BY <1>12, <2>3, QueryReplayedUnchanged DEF Fail, IndInv, PubDone
<1>13. CASE UNCHANGED vars
  BY <1>13, QueryReplayedUnchanged DEF vars, IndInv, Safety, TypeOK, PubDone,
               NoCpuEarlySnapshot, NoGpuEarlySuccess,
               SnapshotAdmissionIdentity, PostSnapshotIssueStable,
               NoFutureWaitExtension, PollTargetFixed,
               TerminalAndResetInvalidate, ReceiptRetained
<1>14. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5, <1>6, <1>7, <1>8, <1>9, <1>10, <1>11, <1>12, <1>13
     DEF Next

THEOREM NormalSafety ==
  ASSUME MaxRaw \in Nat, MaxEpoch \in Nat, MaxEpoch >= 1, Mutation = "None"
  PROVE  Spec => []Safety
<1>1. Init => IndInv
  BY InitImpliesIndInv
<1>2. IndInv /\ [Next]_vars => IndInv'
  BY NextPreservesIndInv
<1>3. IndInv => Safety
  BY DEF IndInv
<1>4. QED
  BY <1>1, <1>2, <1>3, PTL DEF Spec

====
