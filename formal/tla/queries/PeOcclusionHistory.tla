---- MODULE PeOcclusionHistory ----
EXTENDS Naturals, Sequences, FiniteSets

(***************************************************************************)
(* P6 test-only candidate history. One query object has recent              *)
(* stalled-END observations; each qualified END contributes to one shared *)
(* open Present interval, even after the optional attempt is spent. Only a  *)
(* successfully published Present closes an interval. Device epoch reset   *)
(* discards both open and closed history. This model checks the selector,   *)
(* not PE recording, ring publication, GPU completion, or returned pixels.  *)
(* Configs start from one representative eight-interval window and allow at  *)
(* most three later Presents per epoch. Native tests exhaust all 3^8 shapes. *)
(***************************************************************************)

CONSTANT Mutation
CONSTANT InitialWindow
Objects == {"A"}
Window == 8
MaxPresents == 3
StateSpace == 0..2

VARIABLES closed, referenceClosed, openCount, referenceOpenCount, spent,
          attempts, grouped, presents, generation, epoch, stalls, referenceStalls,
          choice, referenceChoice
vars == <<closed, referenceClosed, openCount, referenceOpenCount, spent,
          attempts, grouped, presents, generation, epoch, stalls, referenceStalls,
          choice, referenceChoice>>

InitialStalls == [o \in Objects |-> <<0, 0>>]
InitialGeneration == [o \in Objects |-> 0]
InitialClosed ==
  CASE InitialWindow = "SixSolitary" -> <<1, 1, 1, 1, 1, 1, 0, 0>>
    [] InitialWindow = "FiveSolitary" -> <<1, 1, 1, 1, 1, 0, 0, 0>>

Push(history, count) ==
  IF Len(history) < Window
  THEN Append(history, count)
  ELSE SubSeq(history, 2, Window) \o <<count>>

Rule(history) ==
  /\ Len(history) = Window
  /\ Cardinality({i \in 1..Window : history[i] = 1}) >= 6
  /\ Cardinality({i \in 1..Window : history[i] = 2}) = 0

SelectedRule(history, current) ==
  IF Mutation = "ThresholdFive"
  THEN Len(history) = Window /\
       Cardinality({i \in 1..Window : history[i] = 1}) >= 5 /\
       Cardinality({i \in 1..Window : history[i] = 2}) = 0
  ELSE IF Mutation = "UseOpenInterval"
       THEN Rule(Push(history, current))
       ELSE Rule(history)

Init ==
  /\ InitialWindow \in {"SixSolitary", "FiveSolitary"}
  /\ closed = InitialClosed
  /\ referenceClosed = InitialClosed
  /\ openCount = 0
  /\ referenceOpenCount = 0
  /\ spent = FALSE
  /\ attempts = 0
  /\ grouped = FALSE
  /\ presents = 0
  /\ generation = InitialGeneration
  /\ epoch = 0
  /\ stalls = InitialStalls
  /\ referenceStalls = InitialStalls
  /\ choice = FALSE
  /\ referenceChoice = FALSE

End(o) ==
  /\ o \in Objects
  /\ LET qualifies == stalls[o][1] = 1 \/ stalls[o][2] = 1
         selected == qualifies /\ SelectedRule(closed, openCount)
         reference == qualifies /\ Rule(referenceClosed)
         countCurrent == qualifies /\
                         ~(Mutation = "CountAfterBudget" /\ spent)
         actualCount == IF ~countCurrent THEN openCount
                        ELSE IF Mutation = "IgnoreOverlap" THEN 1
                             ELSE IF openCount = 2 THEN 2 ELSE openCount + 1
         expectedCount == IF qualifies
                          THEN IF referenceOpenCount = 2 THEN 2 ELSE referenceOpenCount + 1
                          ELSE referenceOpenCount
         armGroup == qualifies /\ ~selected /\ ~spent
         takeImmediate == qualifies /\ selected /\ ~spent
     IN
       /\ openCount' = actualCount
       /\ referenceOpenCount' = expectedCount
       /\ choice' = selected
       /\ referenceChoice' = reference
       /\ spent' = (spent \/ takeImmediate)
       /\ attempts' = attempts + (IF takeImmediate THEN 1 ELSE 0)
       /\ grouped' = IF takeImmediate THEN FALSE ELSE (grouped \/ armGroup)
  /\ stalls' = [stalls EXCEPT ![o] = <<stalls[o][2], 0>>]
       /\ referenceStalls' = [referenceStalls EXCEPT ![o] = <<referenceStalls[o][2], 0>>]
       /\ UNCHANGED <<closed, referenceClosed, presents, generation, epoch>>

NotePending(o) ==
  /\ o \in Objects
  /\ stalls' = [stalls EXCEPT ![o] = <<stalls[o][1], 1>>]
  /\ referenceStalls' = [referenceStalls EXCEPT ![o] = <<referenceStalls[o][1], 1>>]
  /\ UNCHANGED <<closed, referenceClosed, openCount, referenceOpenCount,
                  spent, attempts, grouped, presents, generation, epoch,
                  choice, referenceChoice>>

Draw ==
  /\ grouped
  /\ ~spent
  /\ spent' = TRUE
  /\ attempts' = attempts + 1
  /\ grouped' = FALSE
  /\ UNCHANGED <<closed, referenceClosed, openCount, referenceOpenCount,
                  presents, generation, epoch, stalls, referenceStalls,
                  choice, referenceChoice>>

PublishedPresent ==
  /\ presents < MaxPresents
  /\ closed' = Push(closed, openCount)
  /\ referenceClosed' = Push(referenceClosed, referenceOpenCount)
  /\ openCount' = 0
  /\ referenceOpenCount' = 0
  /\ spent' = FALSE
  /\ attempts' = 0
  /\ grouped' = FALSE
  /\ presents' = presents + 1
  /\ UNCHANGED <<generation, epoch, stalls, referenceStalls,
                  choice, referenceChoice>>

Reissue(o) ==
  /\ o \in Objects
  /\ generation[o] < 1
  /\ generation' = [generation EXCEPT ![o] = @ + 1]
  /\ stalls' = IF Mutation = "StaleGeneration" THEN stalls
               ELSE [stalls EXCEPT ![o] = <<0, 0>>]
  /\ referenceStalls' = [referenceStalls EXCEPT ![o] = <<0, 0>>]
  /\ UNCHANGED <<closed, referenceClosed, openCount, referenceOpenCount,
                  spent, attempts, grouped, presents, epoch, choice, referenceChoice>>

ResetEpoch ==
  /\ epoch = 0
  /\ epoch' = 1
  /\ closed' = IF Mutation = "StaleEpoch" THEN closed ELSE <<>>
  /\ referenceClosed' = <<>>
  /\ openCount' = IF Mutation = "StaleEpoch" THEN openCount ELSE 0
  /\ referenceOpenCount' = 0
  /\ spent' = FALSE
  /\ attempts' = 0
  /\ grouped' = FALSE
  /\ presents' = 0
  /\ stalls' = InitialStalls
  /\ referenceStalls' = InitialStalls
  /\ choice' = FALSE
  /\ referenceChoice' = FALSE
  /\ UNCHANGED generation

Next ==
  \/ \E o \in Objects : End(o)
  \/ \E o \in Objects : NotePending(o)
  \/ Draw
  \/ PublishedPresent
  \/ \E o \in Objects : Reissue(o)
  \/ ResetEpoch

Spec == Init /\ [][Next]_vars

CandidateHistoryExact ==
  /\ closed = referenceClosed
  /\ openCount = referenceOpenCount
QueryHistoryExact ==
  stalls = referenceStalls
CandidateChoiceExact == choice = referenceChoice
HistoryBounded ==
  /\ Len(closed) <= Window
  /\ presents \in 0..MaxPresents
  /\ openCount \in StateSpace
  /\ referenceOpenCount \in StateSpace
  /\ \A i \in 1..Len(closed) : closed[i] \in StateSpace
OneAttemptPerPresent == attempts <= 1 /\ (spent = (attempts = 1))
GroupAndSpentExclusive == grouped => ~spent
====
