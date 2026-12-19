---- MODULE IndexedConstTransport ----
(***************************************************************************
 * Serial file pe is authoritative. Three registers model a two-register
 * inline bound. A flat alias stays pinned while an inclusive patch interval
 * owns its shadow values, including any gap filled from that alias. The
 * production cursor, completion and promotion protocol is separately modeled
 * by UmaConstRingDirectBind. Exact byte layout and timing are abstracted.
 ***************************************************************************)
EXTENDS Naturals, FiniteSets
CONSTANTS LoseAlias, ClearOnRefusal, DropPendingHigh, SkipGap, KeepPatch, BindStale
Regs == 0..2
Zero == [i \in Regs |-> 0]
Hull(s) == {i \in Regs : (\E lo \in s: lo <= i) /\ (\E hi \in s: hi >= i)}
VARIABLES pe, dirty, shadow, flat, live, patch, observed, reference
vars == <<pe, dirty, shadow, flat, live, patch, observed, reference>>
File(s, f, l, p) == [i \in Regs |-> IF l /\ i \notin p THEN f[i] ELSE s[i]]
Logical == File(shadow, flat, live, patch)
Init ==
  /\ pe = Zero /\ dirty = {} /\ shadow = Zero /\ flat = Zero /\ live = FALSE
  /\ patch = {} /\ observed = Zero /\ reference = Zero
SetReg(i) ==
  /\ pe' = [pe EXCEPT ![i] = 1 - @]
  /\ dirty' = dirty \cup {i}
  /\ UNCHANGED <<shadow, flat, live, patch, observed, reference>>
Refuse ==
  /\ dirty' = IF ClearOnRefusal THEN {} ELSE dirty
  /\ UNCHANGED <<pe, shadow, flat, live, patch, observed, reference>>
Materialize ==
  /\ live
  /\ shadow' = IF LoseAlias THEN shadow ELSE Logical
  /\ flat' = Zero /\ live' = FALSE /\ patch' = {}
  /\ UNCHANGED <<pe, dirty, observed, reference>>
StaticLow ==
  /\ 0 \in dirty
  /\ shadow' = [Logical EXCEPT ![0] = pe[0]]
  /\ dirty' = dirty \ {0} /\ live' = FALSE /\ flat' = Zero /\ patch' = {}
  /\ UNCHANGED <<pe, observed, reference>>
Indexed(ringSpace) ==
  LET wide == 0 \in dirty /\ 2 \in dirty
      direct == ringSpace /\ wide
      sent == IF DropPendingHigh /\ 2 \in dirty /\ Cardinality(dirty) > 1
              THEN dirty \ {2} ELSE Hull(dirty)
      keep == live /\ ~wide
      merged == Hull(patch \cup sent)
      restored == patch \subseteq sent /\ (\A i \in sent: pe[i] = flat[i])
      updated == [i \in Regs |-> IF i \in sent THEN pe[i] ELSE Logical[i]]
      filled == [i \in Regs |-> IF i \in sent THEN pe[i]
                               ELSE IF i \in merged \ patch /\ ~SkipGap
                                    THEN flat[i] ELSE shadow[i]]
  IN /\ pe' = pe /\ dirty' = {} /\ reference' = pe
     /\ live' = (direct \/ keep)
     /\ flat' = IF direct THEN pe ELSE IF keep THEN flat ELSE Zero
     /\ patch' = IF direct /\ KeepPatch THEN patch
                 ELSE IF keep /\ ~restored THEN merged ELSE {}
     /\ shadow' = IF direct THEN shadow ELSE IF keep THEN filled ELSE updated
     /\ observed' = IF BindStale /\ live' THEN flat'
                     ELSE File(shadow', flat', live', patch')
Next == (\E i \in Regs: SetReg(i)) \/ StaticLow \/ Refuse \/ Materialize
        \/ (\E space \in BOOLEAN: Indexed(space))
SettledRegistersAgree == \A i \in Regs \ dirty: Logical[i] = pe[i]
IndexedReadsAgree == observed = reference
PatchValid == patch = Hull(patch) /\ (live \/ patch = {})
Safety == SettledRegistersAgree /\ IndexedReadsAgree /\ PatchValid
Spec == Init /\ [][Next]_vars
====
