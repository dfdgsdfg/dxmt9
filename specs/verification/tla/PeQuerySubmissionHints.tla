---- MODULE PeQuerySubmissionHints ----
EXTENDS Naturals, Sequences, FiniteSets

(*
  R-CORE-11.5(g). One tracked query, and an independently qualified second
  occlusion query contending for the same device budget. Ages of stalled ENDs
  implement a reduced 2-of-3 EVENT window. The serial oracle keeps an ordered
  poll history and remembers threshold crossings. Adaptive uses the two
  latest ages for quiet expiry. Native tests cover 16-of-32 and 64 clean ENDs.
  Group defers a hint to a draw after the latest occlusion END in that writer.
  An intervening BEGIN pauses it. The actual FLUSH path never depends on a draw.
  Issue atomically admits END and selects its hint under recorder ownership.
  The serial last boundary (inside) is independent of the recorder's pause
  flag. DelayedArm permits an older END to overwrite a newer BEGIN's pause.
  SkipDraw bypasses a deferred group on a direct software-vertex draw.
  A refused ring request leaves the normal FLUSH route available.
  A recorder failure terminates the issue.
  Complete abstracts successful, issue-qualified GPU and result publication.
  SharedQueryTable, SharedCommandRingDoorbell and QueryOcclusionResults own
  the lower protocols. No driver latency, CPU memory model or pixels here.
*)
CONSTANT Mutation
VARIABLES policy, s
vars == <<policy, s>>
Policies == {"Window", "Latch", "Adaptive", "Recent", "Group", "Disabled"}
Pending == {"Open", "Requested", "Submitted"}
Initial == [ages |-> {}, history |-> <<0, 0, 0>>, latched |-> FALSE,
            ever |-> FALSE, spent |-> FALSE, attempts |-> 0,
            phase |-> "Idle", covered |-> FALSE, polled |-> FALSE,
            wrongHint |-> FALSE, gpuReady |-> FALSE,
            deferred |-> FALSE, inside |-> FALSE, paused |-> FALSE,
            owns |-> FALSE, badCut |-> FALSE]
Init == /\ policy \in Policies /\ s = Initial

Threshold(h) == h[1] + h[2] + h[3] >= 2
Reference ==
  CASE policy = "Window" -> Threshold(s.history)
    [] policy = "Latch" -> s.ever
    [] policy = "Adaptive" -> s.ever /\ (s.history[1] + s.history[2] > 0)
    [] policy \in {"Recent", "Group"} -> s.history[1] + s.history[2] > 0
    [] OTHER -> FALSE
Predict ==
  CASE policy = "Window" -> Cardinality(s.ages) >= 2
    [] policy = "Latch" -> Cardinality(s.ages) >= 2 \/
                            (s.latched /\ Mutation # "ForgetLatch")
    [] policy = "Adaptive" ->
         (Cardinality(s.ages) >= 2 \/ (s.latched /\ Mutation # "ForgetQualification")) /\
         (0 \in s.ages \/ 1 \in s.ages \/ Mutation = "NeverExpire")
    [] policy \in {"Recent", "Group"} -> 0 \in s.ages \/ 1 \in s.ages \/
                            (Mutation = "TooOld" /\ 2 \in s.ages)
    [] OTHER -> FALSE

\* Only a matching live owner can spend the optional occlusion attempt.
Issue(live, outcome) ==
  /\ s.phase \notin {"Failed"}
  /\ LET oc == policy = "Recent"
         group == policy = "Group"
         arm == group /\ ~s.spent /\ live /\ (s.deferred \/ Predict)
         attempt == ~group /\ Predict /\ (~oc \/ (live /\ ~s.spent))
         accepted == attempt /\ outcome = "Accepted"
         failed == attempt /\ outcome = "Error"
     IN s' = [s EXCEPT
       !.wrongHint = Predict # Reference, !.gpuReady = FALSE,
       !.ages = {i + 1 : i \in (s.ages \cap {0, 1})},
       !.history = <<0, s.history[1], s.history[2]>>,
       !.latched = IF policy = "Adaptive" THEN @ \/ Cardinality(s.ages) >= 2
                   ELSE policy = "Latch" /\ Predict,
       !.deferred = arm, !.inside = FALSE, !.paused = FALSE, !.owns = arm,
       !.spent = @ \/ (oc /\ attempt),
       !.attempts = IF oc /\ attempt THEN @ + 1 ELSE @,
       !.phase = IF failed THEN "Failed" ELSE IF accepted THEN "Requested" ELSE "Open",
       !.covered = accepted \/ (Mutation = "SuppressFlush" /\ attempt /\ ~failed),
       !.polled = FALSE]

Poll(flush) ==
  /\ s.phase \in Pending
  /\ LET train == flush /\ policy # "Disabled"
         h == IF train THEN [s.history EXCEPT ![1] = 1] ELSE s.history
         nextAges == IF Mutation = "CountRepeat" /\ flush /\ 0 \in s.ages
                     THEN s.ages \cup {1}
                     ELSE IF train \/ Mutation = "TrainNonFlush" THEN s.ages \cup {0}
                     ELSE s.ages
         request == flush /\ ~s.covered
     IN s' = [s EXCEPT
       !.ages = nextAges, !.history = h, !.ever = @ \/ Threshold(h),
       !.phase = IF Mutation = "EarlyResult" /\ s.covered THEN "Success"
                 ELSE IF request /\ @ = "Open" THEN "Requested" ELSE @,
       !.covered = @ \/ request, !.polled = @ \/ flush,
       !.deferred = @ /\ ~flush, !.owns = @ /\ ~flush,
       !.inside = @ /\ ~flush, !.paused = @ /\ ~flush]

\* The competitor has its own history and is already qualified. Present
\* failure, BEGIN-only polls and unrelated cuts leave the budget unchanged.
Competitor ==
  /\ policy = "Recent" /\ (~s.spent \/ Mutation = "PerObject")
  /\ s' = [s EXCEPT !.spent = TRUE, !.attempts = @ + 1]
\* The second query joins a pending group. Models only the most recent
\* occlusion boundary, not a count of nested GPU visibility scopes.
Adjacent(begin) ==
  /\ policy = "Group" /\ s.deferred
  /\ s' = [s EXCEPT !.inside = begin, !.paused = begin]
DelayedArm ==
  /\ Mutation = "DelayedArm" /\ s.deferred /\ s.paused
  /\ s' = [s EXCEPT !.paused = FALSE]
Draw(outcome) ==
  /\ policy = "Group" /\ s.deferred
  /\ LET eligible == s.owns /\ ~s.inside
         cut == (~s.paused \/ Mutation = "SplitInside") /\ Mutation # "SkipDraw"
     IN IF cut
        THEN s' = [s EXCEPT !.spent = TRUE, !.attempts = @ + 1,
                   !.badCut = @ \/ ~eligible,
                   !.deferred = FALSE, !.owns = FALSE, !.inside = FALSE, !.paused = FALSE,
                   !.phase = CASE outcome = "Accepted" -> "Requested"
                               [] outcome = "Error" -> "Failed"
                               [] OTHER -> @,
                   \* A group cannot set the individual coverage bit.
                   \* A repeated FLUSH must not regress Submit.
                   !.covered = FALSE]
        ELSE s' = [s EXCEPT !.badCut = @ \/ eligible]
CloseWriter(present) ==
  s' = [s EXCEPT !.spent = @ /\ ~present, !.attempts = IF present THEN 0 ELSE @,
       !.deferred = @ /\ Mutation = "KeepGroup", !.inside = FALSE,
       !.paused = FALSE, !.owns = FALSE]
Reset ==
  s' = [Initial EXCEPT !.attempts = s.attempts, !.spent = s.spent,
       !.latched = Mutation = "KeepEpoch" /\ s.latched]
Submit == /\ s.phase = "Requested" /\ s' = [s EXCEPT !.phase = "Submitted"]
Complete == /\ s.phase = "Submitted" /\ s' = [s EXCEPT !.phase = "Complete", !.gpuReady = TRUE]
Read == /\ s.phase = "Complete" /\ s' = [s EXCEPT !.phase = "Success"]

Transitions ==
  \/ \E live \in BOOLEAN, outcome \in {"Accepted", "Rejected", "Error"} : Issue(live, outcome)
  \/ \E f \in BOOLEAN : Poll(f)
  \/ \E begin \in BOOLEAN : Adjacent(begin)
  \/ \E outcome \in {"Accepted", "Rejected", "Error"} : Draw(outcome)
  \/ \E present \in BOOLEAN : CloseWriter(present)
  \/ Competitor \/ DelayedArm \/ Reset \/ Submit \/ Complete \/ Read
Next == UNCHANGED policy /\ Transitions
Spec == Init /\ [][Next]_vars /\ WF_s(Submit) /\ WF_s(Complete) /\ WF_s(Read)

HistoryExact == s.ages = {i \in 0..2 : s.history[i + 1] = 1}
HintMatchesHistory == ~s.wrongHint
OneDeviceAttempt == s.attempts <= 1 /\ (s.spent = (s.attempts = 1))
GroupLocal == s.deferred => policy = "Group" /\ s.owns /\ ~s.spent /\ ~s.covered /\ s.phase = "Open"
CutAfterEnd == ~s.badCut
CoverageSound == s.covered => s.phase \in {"Requested", "Submitted", "Complete", "Success"}
NoEarlyResult == s.phase = "Success" => s.gpuReady
\* Reset or a superseding Issue cancels the old caller's obligation.
FlushProgress == s.polled ~> (~s.polled \/ s.phase = "Success")
====
