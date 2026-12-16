---- MODULE DirectPsoMemo ----
(***************************************************************************
 * Two ways in one set model forced collisions, replacement, A-B-A and a
 * pass restart. tag selects candidates only. detail includes render state,
 * descriptor, texture shape and active attachments. generation distinguishes
 * recycled resources. A hit returns an already owned pipeline and still
 * passes through the encoder binding shadow. Failed builds do not publish.
 * No shader ABI, hash distribution, compilation progress or pixels modeled.
 ***************************************************************************)
EXTENDS Naturals
CONSTANTS TagOnly, SkipRebind, PublishFailed
Empty == <<2, 2, 2>>
Inputs == {<<0, 0, 0>>, <<0, 1, 0>>, <<0, 0, 1>>, <<1, 0, 0>>}
VARIABLES ways, victim, bound, wanted, rendered
vars == <<ways, victim, bound, wanted, rendered>>
Init ==
  /\ ways = [i \in 0..1 |-> <<Empty, Empty>>] /\ victim = 0
  /\ bound = Empty /\ wanted = Empty /\ rendered = Empty
Match(a, b) == a[1] = b[1] /\ (TagOnly \/ a = b)
Hit(x) == {i \in 0..1 : Match(ways[i][1], x)}
OpenPass ==
  /\ bound' = Empty
  /\ UNCHANGED <<ways, victim, wanted, rendered>>
Draw(x) ==
  LET hits == Hit(x)
      hit == hits # {}
      ready == IF hit THEN ways[CHOOSE i \in hits: TRUE][2] ELSE x
  IN /\ ways' = IF hit THEN ways ELSE [ways EXCEPT ![victim] = <<x, x>>]
     /\ victim' = IF hit THEN victim ELSE 1 - victim
     /\ bound' = IF hit /\ SkipRebind THEN bound ELSE ready
     /\ wanted' = x /\ rendered' = bound'
Fail(x) ==
  /\ Hit(x) = {}
  /\ ways' = IF PublishFailed THEN [ways EXCEPT ![victim] = <<x, Empty>>] ELSE ways
  /\ UNCHANGED <<victim, bound, wanted, rendered>>
Next == OpenPass \/ (\E x \in Inputs: Draw(x) \/ Fail(x))
OnlyReadyEntries == \A i \in 0..1: ways[i][1] = ways[i][2]
DrawUsesSerialPso == rendered = wanted
Safety == OnlyReadyEntries /\ DrawUsesSerialPso
Spec == Init /\ [][Next]_vars
====
