---- MODULE Low4GBTextureBacking ----
(*
 * Safety model for lazy WoW64 low-4GB native texture/surface backing
 * (`dxmt9::core::LevelByteStorage` + `dxmt9c_texture_lock_rect` /
 * `dxmt9c_surface_lock_rect` + `Low4GBBackingBudget`).
 *
 * Models:
 *   - Lazy heap -> low-4GB promotion outside active lock scopes
 *   - Fixed low-4GB byte budget capacity (`BudgetCap`) with graceful fallback to
 *     64-bit heap + pointer shadow
 *   - Byte preservation across non-discard promotion & CopyFrom
 *   - Overrun headroom floor (e.g., SFIV BC3 tiny mips)
 *   - Compressed multi-slice volume exclusion (must remain Shadow even if 32-bit)
 *   - Lifetime safety: no free/demotion of backing while locked
 *)
EXTENDS Naturals

CONSTANT Mode
ASSUME Mode \in {"Normal", "PrematureFree", "BudgetOverflow", "DiscardCopyLoss"}

Textures == {"tex0", "tex1", "vol"}
Vals == {0, 1, 2}
BudgetCap == 1

VARIABLES backing, locked, lockPtr, capacity, logicalSize, overrunFloor,
          sutVal, refVal, budgetUsed

vars == <<backing, locked, lockPtr, capacity, logicalSize, overrunFloor,
          sutVal, refVal, budgetUsed>>

Init ==
  /\ backing = [t \in Textures |-> "Heap"]
  /\ locked = [t \in Textures |-> "None"]
  /\ lockPtr = [t \in Textures |-> "None"]
  /\ capacity = [t \in Textures |-> 1]
  /\ logicalSize = [t \in Textures |-> 1]
  /\ overrunFloor = [t \in Textures |-> IF t = "tex0" THEN 2 ELSE 1]
  /\ sutVal = [t \in Textures |-> 0]
  /\ refVal = [t \in Textures |-> 0]
  /\ budgetUsed = 0

(* Lazy promotion prior to lockRect; refuses while locked or for compressed volumes *)
Promote(t, discard) ==
  /\ t /= "vol"
  /\ backing[t] = "Heap"
  /\ locked[t] = "None"
  /\ IF Mode = "BudgetOverflow" THEN TRUE ELSE budgetUsed + 1 <= BudgetCap
  /\ backing' = [backing EXCEPT ![t] = "Low4GB"]
  /\ capacity' = [capacity EXCEPT ![t] = overrunFloor[t]]
  /\ budgetUsed' = budgetUsed + 1
  /\ IF discard
     THEN /\ sutVal' = sutVal
          /\ refVal' = refVal
     ELSE IF Mode = "DiscardCopyLoss"
          THEN /\ sutVal' = [sutVal EXCEPT ![t] = 0]
               /\ refVal' = refVal
          ELSE /\ sutVal' = sutVal
               /\ refVal' = refVal
  /\ UNCHANGED <<locked, lockPtr, logicalSize, overrunFloor>>

Lock(t, readOnly) ==
  /\ backing[t] /= "Freed"
  /\ locked[t] = "None"
  /\ locked' = [locked EXCEPT ![t] = IF readOnly THEN "ReadOnly" ELSE "ReadWrite"]
  /\ lockPtr' = [lockPtr EXCEPT ![t] =
       IF t = "vol" THEN "Shadow"
       ELSE IF backing[t] = "Low4GB" THEN "Low4GB"
       ELSE "Shadow"]
  /\ UNCHANGED <<backing, capacity, logicalSize, overrunFloor, sutVal, refVal, budgetUsed>>

Write(t, v) ==
  /\ v \in Vals
  /\ backing[t] /= "Freed"
  /\ locked[t] = "ReadWrite"
  /\ sutVal' = [sutVal EXCEPT ![t] = v]
  /\ refVal' = [refVal EXCEPT ![t] = v]
  /\ UNCHANGED <<backing, locked, lockPtr, capacity, logicalSize, overrunFloor, budgetUsed>>

Unlock(t) ==
  /\ locked[t] /= "None"
  /\ locked' = [locked EXCEPT ![t] = "None"]
  /\ lockPtr' = [lockPtr EXCEPT ![t] = "None"]
  /\ UNCHANGED <<backing, capacity, logicalSize, overrunFloor, sutVal, refVal, budgetUsed>>

CopyFrom(dst, src) ==
  /\ dst /= src
  /\ backing[dst] /= "Freed"
  /\ backing[src] /= "Freed"
  /\ locked[dst] = "None"
  /\ locked[src] = "None"
  /\ sutVal' = [sutVal EXCEPT ![dst] = sutVal[src]]
  /\ refVal' = [refVal EXCEPT ![dst] = refVal[src]]
  /\ UNCHANGED <<backing, locked, lockPtr, capacity, logicalSize, overrunFloor, budgetUsed>>

Destroy(t) ==
  /\ backing[t] /= "Freed"
  /\ IF Mode = "PrematureFree" THEN TRUE ELSE locked[t] = "None"
  /\ backing' = [backing EXCEPT ![t] = "Freed"]
  /\ budgetUsed' = IF backing[t] = "Low4GB" THEN budgetUsed - 1 ELSE budgetUsed
  /\ UNCHANGED <<locked, lockPtr, capacity, logicalSize, overrunFloor, sutVal, refVal>>

Next ==
  \/ \E t \in Textures, d \in BOOLEAN : Promote(t, d)
  \/ \E t \in Textures, ro \in BOOLEAN : Lock(t, ro)
  \/ \E t \in Textures, v \in Vals : Write(t, v)
  \/ \E t \in Textures : Unlock(t)
  \/ \E dst \in Textures, src \in Textures : CopyFrom(dst, src)
  \/ \E t \in Textures : Destroy(t)

Spec == Init /\ [][Next]_vars

BudgetBounded ==
  /\ budgetUsed >= 0
  /\ budgetUsed <= BudgetCap

NoUseAfterFree ==
  \A t \in Textures :
    locked[t] /= "None" =>
      /\ backing[t] /= "Freed"
      /\ (lockPtr[t] = "Low4GB" => backing[t] = "Low4GB")
      /\ (t /= "vol" /\ backing[t] = "Low4GB" => lockPtr[t] = "Low4GB")

HeadroomSufficient ==
  \A t \in Textures :
    backing[t] = "Low4GB" =>
      /\ capacity[t] >= overrunFloor[t]
      /\ capacity[t] >= logicalSize[t]

BytesMatchReference ==
  \A t \in Textures :
    backing[t] /= "Freed" => sutVal[t] = refVal[t]

CompressedMultiSliceStillShadowed ==
  locked["vol"] /= "None" => lockPtr["vol"] = "Shadow"

Safety ==
  /\ BudgetBounded
  /\ NoUseAfterFree
  /\ HeadroomSufficient
  /\ BytesMatchReference
  /\ CompressedMultiSliceStillShadowed

====
