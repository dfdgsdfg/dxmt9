------------------------ MODULE DirectWireStateRefinement ------------------------
EXTENDS Naturals, Sequences, FiniteSets, TLC

(***************************************************************************
 R-BACK-45.8--45.11 / R-VERIF-1.5. Serial and optimized interpretation of a
 small distinguishing wire grammar. Two canonical textures (surface aliases
 0 and 2 name texture 0; aliases 1 and 3 name texture 1), independent color,
 depth and stencil aspects, and two regions per aspect distinguish partial
 and full clears. Values are symbolic 0/1, not GPU pixels. A state represents
 one binding domain; stateDirty/encoderDirty are its one-bit masks. The grammar
 forces A->B->A draws, reopen without state mutation, RAW alias read, eligible
 coalesced clears, RT switch, barrier, partial/scissored clear and chunk end.
 Boundary kind, clear aspects and clear values are exhaustively chosen.
 This is bounded grammar refinement, not all opcode sequences, shader/ABI,
 floating-point, MSAA, store-policy relaxation, Metal or C++ memory ordering.
***************************************************************************)
CONSTANT Mode
ASSUME Mode \in {"Normal", "MissingReopenDirty", "LostPendingClear", "MissedRawHazard"}
Textures == 0..1
Aspects == {"Color", "Depth", "Stencil"}
Cells == Textures \X Aspects \X {0, 1}
Owner(alias) == alias % 2
EmptyContents == [cell \in Cells |-> 0]
VARIABLE s
vars == <<s>>
Init ==
  \E boundary \in {"PassSwitch", "SubCB", "Barrier", "PostBlit"},
     mask \in (SUBSET Aspects) \ {{ }}, value \in 0..1 :
  s = [pc |-> 1, boundary |-> boundary, mask |-> mask, value |-> value,
    refState |-> 0, directState |-> 0, stateDirty |-> TRUE,
    encoderDirty |-> TRUE, boundState |-> 2, passOpen |-> FALSE,
    activeWriteAttachments |-> {}, target |-> 0,
    refAttachments |-> EmptyContents, directAttachments |-> EmptyContents,
    pendingClear |-> [cell \in {} |-> 0],
    badBinding |-> FALSE, badObservation |-> FALSE, badHazard |-> FALSE,
    subCBs |-> 1]

(* Aspect and region-qualified functional updates, independently interpreted
   by the serial reference and the deferred implementation. *)
ClearCells(target, mask, regions) == {<<target, a, r>> : a \in mask, r \in regions}
Write(mem, cells, value) == [cell \in Cells |-> IF cell \in cells THEN value ELSE mem[cell]]
Flush(mem, pending) == [cell \in Cells |-> IF cell \in DOMAIN pending THEN pending[cell] ELSE mem[cell]]
Merge(pending, cells, value) ==
  [cell \in (DOMAIN pending) \cup cells |-> IF cell \in cells THEN value ELSE pending[cell]]
DrawPCs == {1, 3, 5, 7, 8, 14, 18, 20}
(* pc 8 samples a distinct surface alias of the current render texture. *)
Sampled == IF s.pc = 8 THEN {Owner(s.target + 2)} ELSE {}
Hazard == s.passOpen /\ (Sampled \cap s.activeWriteAttachments) # {}

SetState(value) ==
  /\ s.pc \in {2, 4}
  /\ s' = [s EXCEPT !.pc = @ + 1, !.refState = value,
       !.directState = value, !.stateDirty = TRUE]
SplitRaw ==
  /\ s.pc \in DrawPCs /\ Hazard /\ Mode # "MissedRawHazard"
  /\ s' = [s EXCEPT !.passOpen = FALSE, !.activeWriteAttachments = {},
       !.boundState = 2]
Open ==
  /\ s.pc \in DrawPCs /\ ~s.passOpen
  /\ s' = [s EXCEPT !.passOpen = TRUE,
       !.encoderDirty = IF Mode = "MissingReopenDirty" THEN @ ELSE TRUE,
       !.directAttachments = Flush(@, s.pendingClear),
       !.pendingClear = [cell \in {} |-> 0]]
EmitDraw ==
  /\ s.pc \in DrawPCs /\ s.passOpen
  /\ (~Hazard \/ Mode = "MissedRawHazard")
  /\ LET bound == IF s.stateDirty \/ s.encoderDirty THEN s.directState ELSE s.boundState
         cells == ClearCells(s.target, {"Color"}, {0, 1})
     IN s' = [s EXCEPT !.pc = @ + 1,
       !.boundState = bound, !.stateDirty = FALSE, !.encoderDirty = FALSE,
       !.badBinding = (@ \/ bound # s.refState),
       !.badObservation = (@ \/ s.directAttachments # s.refAttachments),
       !.badHazard = (@ \/ Hazard),
       !.refAttachments = Write(@, cells, s.refState),
       !.directAttachments = Write(@, cells, s.directState),
       !.activeWriteAttachments = @ \cup {s.target}]

(* All reopen causes preserve effective state and discard Metal bindings.
   A sub-CB split is capped at two; no extra CB is needed for other causes. *)
Boundary ==
  /\ s.pc = 6
  /\ s' = [s EXCEPT !.pc = @ + 1, !.passOpen = FALSE,
       !.activeWriteAttachments = {}, !.boundState = 2,
       !.target = IF s.boundary = "PassSwitch" THEN 1 - @ ELSE @,
       !.subCBs = IF s.boundary = "SubCB" THEN 2 ELSE @,
       !.badObservation = (@ \/ s.directAttachments # s.refAttachments)]

(* Eligible clears close an already open pass; multiple aspect-qualified
   intents merge with last-write-wins on overlapping aspects only. *)
FullClear ==
  /\ s.pc \in {9, 10, 12, 15, 16, 19, 21}
  /\ LET mask == IF s.pc = 10 THEN {"Depth"} ELSE s.mask
         value == IF s.pc = 10 THEN 1 - s.value ELSE s.value
         cells == ClearCells(s.target, mask, {0, 1})
     IN s' = [s EXCEPT !.pc = @ + 1, !.passOpen = FALSE,
       !.activeWriteAttachments = {}, !.boundState = 2,
       !.refAttachments = Write(@, cells, value),
       !.pendingClear = Merge(@, cells, value)]

(* Incompatible transitions consume pending intent before changing target or
   observing memory. Partial/scissored clears update only region 0, never fuse.
   Present/readback/surface-op boundaries share this flush predicate. *)
Incompatible ==
  /\ s.pc \in {11, 13, 17, 22}
  /\ LET flushed == IF Mode = "LostPendingClear" THEN s.directAttachments
                    ELSE Flush(s.directAttachments, s.pendingClear)
         partial == s.pc = 17
         cells == ClearCells(s.target, s.mask, {0})
         direct == IF partial THEN Write(flushed, cells, 1 - s.value) ELSE flushed
         ref == IF partial THEN Write(s.refAttachments, cells, 1 - s.value)
                ELSE s.refAttachments
     IN s' = [s EXCEPT !.pc = @ + 1, !.passOpen = FALSE,
       !.activeWriteAttachments = {}, !.boundState = 2,
       !.target = IF s.pc = 11 THEN 1 - @ ELSE @,
       !.directAttachments = direct, !.refAttachments = ref,
       !.pendingClear = [cell \in {} |-> 0],
       !.badObservation = (@ \/ direct # ref)]
Next == (IF s.pc = 2 THEN SetState(1) ELSE SetState(0))
  \/ SplitRaw \/ Open \/ EmitDraw \/ Boundary \/ FullClear \/ Incompatible
Spec == Init /\ [][Next]_vars
TypeOK ==
  /\ s.pc \in 1..23 /\ s.refState \in 0..1 /\ s.directState \in 0..1
  /\ s.boundState \in 0..2 /\ s.target \in Textures
  /\ s.refAttachments \in [Cells -> 0..1]
  /\ s.directAttachments \in [Cells -> 0..1]
  /\ DOMAIN s.pendingClear \subseteq Cells
  /\ s.activeWriteAttachments \subseteq Textures /\ s.subCBs \in 1..2
  /\ \A b \in {s.stateDirty, s.encoderDirty, s.passOpen,
        s.badBinding, s.badObservation, s.badHazard} : b \in BOOLEAN
DrawBindingMatchesReference == ~s.badBinding
ObservedAttachmentsMatchReference == ~s.badObservation
NoActivePassRawRead == ~s.badHazard
EffectiveStateMatchesReference == s.directState = s.refState
PendingClearRefinement == Flush(s.directAttachments, s.pendingClear) = s.refAttachments
ClosedPassHasNoWrites == ~s.passOpen => s.activeWriteAttachments = {}
Safety == TypeOK /\ DrawBindingMatchesReference /\ ObservedAttachmentsMatchReference
  /\ NoActivePassRawRead /\ EffectiveStateMatchesReference
  /\ PendingClearRefinement /\ ClosedPassHasNoWrites
=============================================================================
