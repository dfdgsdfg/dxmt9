---- MODULE ZeroWorkEventElision ----
EXTENDS Naturals, TLC

(*
  Bounded model of zero-work EVENT tail chunk empty-CB elision.
  Sequence 1 is real GPU work (CB1). Sequence 2 is a zero-work EVENT END chunk
  that depends on depSeq = 1. Sequence 3 is subsequent real GPU work (CB3).
  Optional initializer upload or orphan blit blocks elision so pending non-chunk
  work is never bypassed. Terminal failure on CB1 prevents seq 2 from advancing.
*)
CONSTANT Mutation
ASSUME Mutation \in {"None", "EarlyCompleteBeforeDep", "AdvanceOnDepFail",
                     "IgnoreInitUpload", "IgnoreUmaConstSpan", "AdvanceOnQueueFailStop"}

VARIABLES
  initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
  seq1Submitted, seq1Done, seq1Failed,
  seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
  seq2Done, seq2Failed,
  seq3Submitted, seq3Done,
  completedSeq, terminalFailed,
  badEarlySignal, badInitBypass, badAdvanceOnFail

vars == <<
  initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
  seq1Submitted, seq1Done, seq1Failed,
  seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
  seq2Done, seq2Failed,
  seq3Submitted, seq3Done,
  completedSeq, terminalFailed,
  badEarlySignal, badInitBypass, badAdvanceOnFail
>>

Init ==
  /\ initPending \in BOOLEAN
  /\ orphanPending \in BOOLEAN
  /\ umaConstPending \in BOOLEAN
  /\ queueFailStopped = FALSE
  /\ failStopBeforeSeq2Done = FALSE
  /\ seq1Submitted = FALSE
  /\ seq1Done = FALSE
  /\ seq1Failed = FALSE
  /\ seq2Encoded = FALSE
  /\ seq2PendingElide = FALSE
  /\ seq2Elided = FALSE
  /\ seq2Dep = 0
  /\ seq2Piggybacked = FALSE
  /\ seq2CommitRealCb = FALSE
  /\ seq2Done = FALSE
  /\ seq2Failed = FALSE
  /\ seq3Submitted = FALSE
  /\ seq3Done = FALSE
  /\ completedSeq = 0
  /\ terminalFailed = FALSE
  /\ badEarlySignal = FALSE
  /\ badInitBypass = FALSE
  /\ badAdvanceOnFail = FALSE

\* Dynamic fail-stop arrival between Phase 1 accept and Phase 2 resolve or
\* while a zero-work completion is piggybacked.
QueueEnterFailStop ==
  /\ ~queueFailStopped
  /\ queueFailStopped' = TRUE
  /\ failStopBeforeSeq2Done' = (failStopBeforeSeq2Done \/ ~seq2Done)
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, seq1Submitted, seq1Done, seq1Failed,
       seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Done, seq2Failed, seq3Submitted, seq3Done,
       completedSeq, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

FlushInit ==
  /\ initPending
  /\ initPending' = FALSE
  /\ UNCHANGED <<
       orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done, seq1Failed,
       seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Done, seq2Failed, seq3Submitted, seq3Done,
       completedSeq, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

FlushUmaConst ==
  /\ umaConstPending
  /\ umaConstPending' = FALSE
  /\ UNCHANGED <<
       initPending, orphanPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done, seq1Failed,
       seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Done, seq2Failed, seq3Submitted, seq3Done,
       completedSeq, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

FinishOrphan ==
  /\ orphanPending
  /\ orphanPending' = FALSE
  /\ UNCHANGED <<
       initPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done, seq1Failed,
       seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Done, seq2Failed, seq3Submitted, seq3Done,
       completedSeq, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

SubmitSeq1 ==
  /\ ~terminalFailed
  /\ ~seq1Submitted
  /\ seq1Submitted' = TRUE
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Done, seq1Failed,
       seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Done, seq2Failed, seq3Submitted, seq3Done,
       completedSeq, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

CompleteSeq1Ok ==
  /\ seq1Submitted
  /\ ~seq1Done
  /\ ~seq1Failed
  /\ ~terminalFailed
  /\ (~queueFailStopped \/ Mutation = "AdvanceOnQueueFailStop")
  /\ seq1Done' = TRUE
  /\ LET allowPiggy == seq2Piggybacked /\ (~queueFailStopped \/ Mutation = "AdvanceOnQueueFailStop")
         nextComp == IF allowPiggy THEN 2 ELSE 1
     IN /\ completedSeq' = IF nextComp > completedSeq THEN nextComp ELSE completedSeq
        /\ seq2Done' = (seq2Done \/ allowPiggy)
        /\ badAdvanceOnFail' = (badAdvanceOnFail \/ (allowPiggy /\ queueFailStopped))
        /\ seq2Piggybacked' = FALSE
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Failed,
       seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2CommitRealCb, seq2Failed,
       seq3Submitted, seq3Done, terminalFailed,
       badEarlySignal, badInitBypass
     >>

CompleteSeq1Fail ==
  /\ seq1Submitted
  /\ ~seq1Done
  /\ ~seq1Failed
  /\ ~terminalFailed
  /\ seq1Failed' = TRUE
  /\ terminalFailed' = TRUE
  /\ IF Mutation = "AdvanceOnDepFail" /\ seq2Piggybacked
     THEN /\ completedSeq' = 2
          /\ seq2Done' = TRUE
          /\ badAdvanceOnFail' = TRUE
          /\ seq2Piggybacked' = FALSE
          /\ seq2Failed' = FALSE
     ELSE /\ completedSeq' = completedSeq
          /\ seq2Done' = seq2Done
          /\ badAdvanceOnFail' = badAdvanceOnFail
          /\ seq2Failed' = (seq2Failed \/ seq2Piggybacked)
          /\ seq2Piggybacked' = FALSE
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done,
       seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2CommitRealCb,
       seq3Submitted, seq3Done,
       badEarlySignal, badInitBypass
     >>

\* Phase 1 of C3 two-phase elision: accept elision (marking seq2PendingElide)
\* without advancing completedSeq until markSeqCommitted invokes ResolveZeroWorkSeq2.
EncodeSeq2 ==
  /\ seq1Submitted
  /\ ~seq2Encoded
  /\ ~terminalFailed
  /\ seq2Encoded' = TRUE
  /\ seq2Dep' = 1
  /\ LET canElide == (Mutation = "IgnoreInitUpload" \/ ~initPending) /\
                     (Mutation = "IgnoreUmaConstSpan" \/ ~umaConstPending) /\
                     ~orphanPending
     IN IF canElide
        THEN /\ seq2PendingElide' = TRUE
             /\ seq2Elided' = TRUE
             /\ seq2CommitRealCb' = FALSE
             /\ badInitBypass' = (initPending \/ orphanPending \/ umaConstPending)
        ELSE /\ seq2PendingElide' = FALSE
             /\ seq2Elided' = FALSE
             /\ seq2CommitRealCb' = TRUE
             /\ badInitBypass' = FALSE
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done,
       seq1Failed, seq2Piggybacked, seq2Done, seq2Failed, seq3Submitted, seq3Done,
       completedSeq, terminalFailed, badEarlySignal, badAdvanceOnFail
     >>

\* Phase 2 of C3 two-phase elision: deferred resolve after markSeqCommitted.
ResolveZeroWorkSeq2 ==
  /\ seq2PendingElide
  /\ seq2PendingElide' = FALSE
  /\ IF terminalFailed \/ (queueFailStopped /\ Mutation # "AdvanceOnQueueFailStop")
     THEN /\ completedSeq' = completedSeq
          /\ seq2Done' = FALSE
          /\ seq2Failed' = TRUE
          /\ seq2Piggybacked' = FALSE
          /\ badEarlySignal' = FALSE
          /\ badAdvanceOnFail' = badAdvanceOnFail
     ELSE IF completedSeq >= 1
     THEN /\ completedSeq' = IF 2 > completedSeq THEN 2 ELSE completedSeq
          /\ seq2Done' = TRUE
          /\ seq2Failed' = seq2Failed
          /\ seq2Piggybacked' = FALSE
          /\ badEarlySignal' = FALSE
          /\ badAdvanceOnFail' = (badAdvanceOnFail \/ queueFailStopped)
     ELSE IF Mutation = "EarlyCompleteBeforeDep"
     THEN /\ completedSeq' = 2
          /\ seq2Done' = TRUE
          /\ seq2Failed' = seq2Failed
          /\ seq2Piggybacked' = FALSE
          /\ badEarlySignal' = TRUE
          /\ badAdvanceOnFail' = badAdvanceOnFail
     ELSE /\ completedSeq' = completedSeq
          /\ seq2Done' = FALSE
          /\ seq2Failed' = seq2Failed
          /\ seq2Piggybacked' = TRUE
          /\ badEarlySignal' = FALSE
          /\ badAdvanceOnFail' = badAdvanceOnFail
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done,
       seq1Failed, seq2Encoded, seq2Elided, seq2Dep, seq2CommitRealCb,
       seq3Submitted, seq3Done, terminalFailed, badInitBypass
     >>

CompleteSeq2RealCb ==
  /\ seq2CommitRealCb
  /\ seq1Done
  /\ ~seq2Done
  /\ ~terminalFailed
  /\ ~queueFailStopped
  /\ seq2Done' = TRUE
  /\ completedSeq' = IF 2 > completedSeq THEN 2 ELSE completedSeq
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done,
       seq1Failed, seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Failed, seq3Submitted, seq3Done, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

SubmitSeq3 ==
  /\ seq2Encoded
  /\ ~seq3Submitted
  /\ ~terminalFailed
  /\ seq3Submitted' = TRUE
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done,
       seq1Failed, seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Done, seq2Failed, seq3Done,
       completedSeq, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

CompleteSeq3 ==
  /\ seq3Submitted
  /\ seq1Done
  /\ (seq2Done \/ seq2Elided)
  /\ ~seq3Done
  /\ ~terminalFailed
  /\ ~queueFailStopped
  /\ seq3Done' = TRUE
  /\ completedSeq' = IF 3 > completedSeq THEN 3 ELSE completedSeq
  /\ UNCHANGED <<
       initPending, orphanPending, umaConstPending, queueFailStopped, failStopBeforeSeq2Done,
       seq1Submitted, seq1Done,
       seq1Failed, seq2Encoded, seq2PendingElide, seq2Elided, seq2Dep, seq2Piggybacked, seq2CommitRealCb,
       seq2Done, seq2Failed, seq3Submitted, terminalFailed,
       badEarlySignal, badInitBypass, badAdvanceOnFail
     >>

Next ==
  \/ QueueEnterFailStop
  \/ FlushInit
  \/ FlushUmaConst
  \/ FinishOrphan
  \/ SubmitSeq1
  \/ CompleteSeq1Ok
  \/ CompleteSeq1Fail
  \/ EncodeSeq2
  \/ ResolveZeroWorkSeq2
  \/ CompleteSeq2RealCb
  \/ SubmitSeq3
  \/ CompleteSeq3

Spec == Init /\ [][Next]_vars

ProgressSpec ==
  /\ Spec
  /\ WF_vars(FlushInit)
  /\ WF_vars(FlushUmaConst)
  /\ WF_vars(FinishOrphan)
  /\ WF_vars(SubmitSeq1)
  /\ WF_vars(CompleteSeq1Ok)
  /\ WF_vars(EncodeSeq2)
  /\ WF_vars(ResolveZeroWorkSeq2)
  /\ WF_vars(CompleteSeq2RealCb)

TypeOK ==
  /\ initPending \in BOOLEAN
  /\ orphanPending \in BOOLEAN
  /\ umaConstPending \in BOOLEAN
  /\ queueFailStopped \in BOOLEAN
  /\ failStopBeforeSeq2Done \in BOOLEAN
  /\ seq2PendingElide \in BOOLEAN
  /\ completedSeq \in 0..3
  /\ seq2Dep \in 0..1
  /\ terminalFailed \in BOOLEAN

NoEarlyEventSignaling ==
  /\ ~badEarlySignal
  /\ (seq2Done => seq1Done)
  /\ (completedSeq >= 2 => seq1Done)

NoEarlyBeforeOrphanOrInit == ~badInitBypass

FailedDepNeverAdvancesZeroWork ==
  /\ ~badAdvanceOnFail
  /\ (seq1Failed => ~seq2Done)
  /\ (failStopBeforeSeq2Done => ~seq2Done)

MonotonicWaterline == [][completedSeq' >= completedSeq]_vars

ZeroWorkEventuallyRetiresOrFails ==
  seq2Encoded ~> (seq2Done \/ seq2Failed \/ terminalFailed \/ queueFailStopped)
====
