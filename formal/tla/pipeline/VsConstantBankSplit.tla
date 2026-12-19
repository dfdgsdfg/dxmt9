---- MODULE VsConstantBankSplit ----
(*
 * Safety model for 8x32 VS Float Constant Bank Splitting (`dxmt9_vs_const_banks.hpp`
 * + `MetalDirectBackendOps` + `ArgbufLayout::vsBank0..7`).
 *
 * Scaled to 2 banks x 2 registers/bank (4 total registers) so TLC exhaustively
 * verifies:
 *  - Per-bank dirty/prefix invalidation across partial prefix uploads
 *  - Indexed shader reads of unwritten banks routing to zero-initialized dummy slice
 *  - Per-CB epoch slice invalidation (`NoCrossCbBankReuse`)
 *
 * Counterexamples:
 *  - CheckEpoch = FALSE: reuses slice across CB epoch advance -> NoCrossCbBankReuse violated.
 *  - ClearEverWrittenOnCb = TRUE: clears everWritten on CB boundary -> indexed draw
 *    in next CB binds dummy zero buffer for a previously written bank ->
 *    GpuReadsExactHostValues violated.
 *)
EXTENDS Naturals

CONSTANTS CheckEpoch, ClearEverWrittenOnCb
ASSUME CheckEpoch \in BOOLEAN
ASSUME ClearEverWrittenOnCb \in BOOLEAN

Banks == {0, 1}
Lanes == {0, 1}
Values == {0, 1}
MaxEpoch == 2

VARIABLES
  cbEpoch,
  hostVal,
  dirty,
  everWritten,
  sliceEpoch,
  slicePrefix,
  sliceVal,
  staleRead,
  crossCbReuse

vars == <<cbEpoch, hostVal, dirty, everWritten, sliceEpoch, slicePrefix,
          sliceVal, staleRead, crossCbReuse>>

Init ==
  /\ cbEpoch = 1
  /\ hostVal = [b \in Banks |-> [l \in Lanes |-> 0]]
  /\ dirty = [b \in Banks |-> [l \in Lanes |-> FALSE]]
  /\ everWritten = [b \in Banks |-> FALSE]
  /\ sliceEpoch = [b \in Banks |-> 0]
  /\ slicePrefix = [b \in Banks |-> 0]
  /\ sliceVal = [b \in Banks |-> [l \in Lanes |-> 0]]
  /\ staleRead = FALSE
  /\ crossCbReuse = FALSE

WriteHostReg(b, l, v) ==
  /\ b \in Banks /\ l \in Lanes /\ v \in Values
  /\ hostVal' = [hostVal EXCEPT ![b][l] = v]
  /\ dirty' = [dirty EXCEPT ![b][l] = TRUE]
  /\ everWritten' = [everWritten EXCEPT ![b] = TRUE]
  /\ UNCHANGED <<cbEpoch, sliceEpoch, slicePrefix, sliceVal, staleRead, crossCbReuse>>

NextCbEpoch ==
  /\ cbEpoch < MaxEpoch
  /\ cbEpoch' = cbEpoch + 1
  /\ everWritten' = IF ClearEverWrittenOnCb THEN [b \in Banks |-> FALSE] ELSE everWritten
  /\ UNCHANGED <<hostVal, dirty, sliceEpoch, slicePrefix,
                 sliceVal, staleRead, crossCbReuse>>

DeviceReset ==
  /\ cbEpoch' = IF cbEpoch < MaxEpoch THEN cbEpoch + 1 ELSE cbEpoch
  /\ hostVal' = [b \in Banks |-> [l \in Lanes |-> 0]]
  /\ dirty' = [b \in Banks |-> [l \in Lanes |-> FALSE]]
  /\ everWritten' = [b \in Banks |-> FALSE]
  /\ sliceEpoch' = [b \in Banks |-> 0]
  /\ slicePrefix' = [b \in Banks |-> 0]
  /\ sliceVal' = [b \in Banks |-> [l \in Lanes |-> 0]]
  /\ UNCHANGED <<staleRead, crossCbReuse>>

RequiredPrefix(usedB, isIndexed) ==
  IF isIndexed \/ usedB[1] THEN 2
  ELSE IF usedB[0] THEN 1
  ELSE 0

BankIsUsed(usedB, isIndexed) ==
  isIndexed \/ usedB[0] \/ usedB[1]

BankNeedsUpload(b, usedB, isIndexed) ==
  LET prefix == RequiredPrefix(usedB, isIndexed)
      validEpoch == IF CheckEpoch THEN (sliceEpoch[b] = cbEpoch) ELSE (sliceEpoch[b] > 0)
      dirtyUsed == \E l \in Lanes : (isIndexed \/ usedB[l]) /\ dirty[b][l]
  IN ~(validEpoch /\ slicePrefix[b] >= prefix /\ ~dirtyUsed)

Draw(usedMask, isIndexed) ==
  /\ LET bindDummy == [b \in Banks |-> ~BankIsUsed(usedMask[b], isIndexed) \/
                                     (isIndexed /\ ~everWritten[b])]
         upload == [b \in Banks |-> ~bindDummy[b] /\
                                   BankNeedsUpload(b, usedMask[b], isIndexed)]
         reqPrefix == [b \in Banks |-> IF bindDummy[b] THEN 0
                                       ELSE RequiredPrefix(usedMask[b], isIndexed)]
         nextSliceEpoch == [b \in Banks |->
           IF bindDummy[b] THEN sliceEpoch[b]
           ELSE IF upload[b] THEN cbEpoch
           ELSE sliceEpoch[b]]
         nextSlicePrefix == [b \in Banks |->
           IF bindDummy[b] THEN slicePrefix[b]
           ELSE IF upload[b] THEN reqPrefix[b]
           ELSE slicePrefix[b]]
         nextSliceVal == [b \in Banks |-> [l \in Lanes |->
           IF upload[b] /\ l < reqPrefix[b] THEN hostVal[b][l]
           ELSE sliceVal[b][l]]]
         nextDirty == [b \in Banks |-> [l \in Lanes |->
           IF upload[b] /\ l < reqPrefix[b] THEN FALSE
           ELSE dirty[b][l]]]
         boundEpochMismatch == \E b \in Banks :
           ~bindDummy[b] /\ nextSliceEpoch[b] /= cbEpoch
         readMismatch == \E b \in Banks, l \in Lanes :
           (isIndexed \/ usedMask[b][l]) /\
           (LET observed == IF bindDummy[b] THEN 0 ELSE nextSliceVal[b][l]
            IN observed /= hostVal[b][l])
     IN /\ sliceEpoch' = nextSliceEpoch
        /\ slicePrefix' = nextSlicePrefix
        /\ sliceVal' = nextSliceVal
        /\ dirty' = nextDirty
        /\ staleRead' = (staleRead \/ readMismatch)
        /\ crossCbReuse' = (crossCbReuse \/ boundEpochMismatch)
        /\ UNCHANGED <<cbEpoch, hostVal, everWritten>>

NonEmptyMasks ==
  { m \in [Banks -> [Lanes -> BOOLEAN]] : \E b \in Banks, l \in Lanes : m[b][l] }

Next ==
  \/ \E b \in Banks, l \in Lanes, v \in Values : WriteHostReg(b, l, v)
  \/ NextCbEpoch
  \/ DeviceReset
  \/ \E m \in NonEmptyMasks, idx \in BOOLEAN : Draw(m, idx)

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ cbEpoch \in 1..MaxEpoch
  /\ hostVal \in [Banks -> [Lanes -> Values]]
  /\ dirty \in [Banks -> [Lanes -> BOOLEAN]]
  /\ everWritten \in [Banks -> BOOLEAN]
  /\ sliceEpoch \in [Banks -> 0..MaxEpoch]
  /\ slicePrefix \in [Banks -> 0..2]
  /\ sliceVal \in [Banks -> [Lanes -> Values]]
  /\ staleRead \in BOOLEAN
  /\ crossCbReuse \in BOOLEAN

GpuReadsExactHostValues == ~staleRead
NoCrossCbBankReuse == ~crossCbReuse
Safety == TypeOK /\ GpuReadsExactHostValues /\ NoCrossCbBankReuse
====
