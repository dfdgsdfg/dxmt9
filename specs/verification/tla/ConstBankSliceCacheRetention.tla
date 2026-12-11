---- MODULE ConstBankSliceCacheRetention ----
EXTENDS Naturals, FiniteSets

(*
 * Bounded formal safety model for Stage 2A `ConstBankSliceCache` + `constRing_`
 * cross-CB slice retention (`dxmt9_vs_const_banks.hpp`, `dxmt9_direct_metal_draw.mm`).
 *
 * Models:
 *   - Bump-allocated UMA constant ring with monotonic `wrapEpoch`.
 *   - 4-way content-hash slice cache verifying `wrapEpoch`, `hash`, and exact
 *     `memcmp` equality against `constRing_.contents`.
 *   - Cross-CB reuse calling `noteReusedSlice()` so a slice cached in CB k and
 *     reused in CB k+1 is never overwritten until CB k+1 completes on GPU.
 *
 * Broken-premise flags (all FALSE in safety cfg):
 *   - AllowSkipReusedSliceNote: omit `noteReusedSlice()` on cross-CB cache hit.
 *   - AllowReuseAcrossWrapEpoch: accept cache hit even when `wrapEpoch` advanced.
 *   - AllowMissingMemcmpCollision: skip exact `memcmp` on hash collision.
 *)

CONSTANTS
  MaxSlots,
  MaxValues,
  AllowSkipReusedSliceNote,
  AllowReuseAcrossWrapEpoch,
  AllowMissingMemcmpCollision

ASSUME
  /\ MaxSlots \in 2..3
  /\ MaxValues \in 2..3
  /\ AllowSkipReusedSliceNote \in BOOLEAN
  /\ AllowReuseAcrossWrapEpoch \in BOOLEAN
  /\ AllowMissingMemcmpCollision \in BOOLEAN

Slots == 1..MaxSlots
Values == 1..MaxValues
HashOf(v) == 1  \* Deliberately colliding hash to stress memcmp verification

VARIABLES
  ringVal,          \* [Slots -> 0..MaxValues] current UMA bytes at each slot
  slotInFlight,     \* [Slots -> BOOLEAN] TRUE iff an uncommitted/in-flight CB reads this slot
  cursor,           \* 1..MaxSlots next bump slot
  wrapEpoch,        \* 0..2 current ring wrap epoch
  cbEpoch,          \* 1..3 current command buffer epoch
  cacheValid,       \* BOOLEAN
  cacheSlot,        \* Slots
  cacheEpoch,       \* 0..2 wrapEpoch when cached
  cacheCbEpoch,     \* 1..3 last CB epoch that retained cacheSlot
  cacheHash,        \* 1..MaxValues
  cacheOrigVal,     \* 0..MaxValues
  boundSlot,        \* 0..MaxSlots last slot bound to GPU in active CB
  expectedVal,      \* 0..MaxValues value the GPU draw expects to read
  faultOverwritten, \* TRUE if ring overwrote a slot still in-flight for a GPU draw
  faultStaleValue   \* TRUE if GPU draw reads a value != expectedVal

vars == <<ringVal, slotInFlight, cursor, wrapEpoch, cbEpoch,
          cacheValid, cacheSlot, cacheEpoch, cacheCbEpoch, cacheHash, cacheOrigVal,
          boundSlot, expectedVal, faultOverwritten, faultStaleValue>>

Init ==
  /\ ringVal = [s \in Slots |-> 0]
  /\ slotInFlight = [s \in Slots |-> FALSE]
  /\ cursor = 1
  /\ wrapEpoch = 0
  /\ cbEpoch = 1
  /\ cacheValid = FALSE
  /\ cacheSlot = 1
  /\ cacheEpoch = 0
  /\ cacheCbEpoch = 1
  /\ cacheHash = 1
  /\ cacheOrigVal = 0
  /\ boundSlot = 0
  /\ expectedVal = 0
  /\ faultOverwritten = FALSE
  /\ faultStaleValue = FALSE

\* Draw allocates a fresh ring slot on cache miss (wrapping if cursor > MaxSlots).
DrawMiss(v) ==
  /\ v \in Values
  /\ LET nextSlot == IF cursor <= MaxSlots THEN cursor ELSE 1
         wrapped  == cursor > MaxSlots
     IN /\ IF wrapped THEN wrapEpoch < 2 ELSE TRUE
        /\ ~slotInFlight[nextSlot]
        /\ ringVal' = [ringVal EXCEPT ![nextSlot] = v]
        /\ slotInFlight' = [slotInFlight EXCEPT ![nextSlot] = TRUE]
        /\ cursor' = nextSlot + 1
        /\ wrapEpoch' = IF wrapped THEN wrapEpoch + 1 ELSE wrapEpoch
        /\ cacheValid' = TRUE
        /\ cacheSlot' = nextSlot
        /\ cacheEpoch' = IF wrapped THEN wrapEpoch + 1 ELSE wrapEpoch
        /\ cacheCbEpoch' = cbEpoch
        /\ cacheHash' = HashOf(v)
        /\ cacheOrigVal' = v
        /\ boundSlot' = nextSlot
        /\ expectedVal' = v
        /\ faultOverwritten' = faultOverwritten
        /\ faultStaleValue' = faultStaleValue
        /\ UNCHANGED <<cbEpoch>>

\* Draw hits the slice cache for value v.
DrawCacheHit(v) ==
  /\ v \in Values
  /\ cacheValid
  /\ cacheHash = HashOf(v)
  /\ (cacheEpoch = wrapEpoch \/ AllowReuseAcrossWrapEpoch)
  /\ (ringVal[cacheSlot] = v \/ AllowMissingMemcmpCollision)
  /\ LET crossCb == cacheCbEpoch /= cbEpoch
         noteRetain == ~crossCb \/ ~AllowSkipReusedSliceNote
         actualVal == ringVal[cacheSlot]
     IN /\ slotInFlight' = IF noteRetain
                           THEN [slotInFlight EXCEPT ![cacheSlot] = TRUE]
                           ELSE slotInFlight
        /\ cacheCbEpoch' = IF noteRetain THEN cbEpoch ELSE cacheCbEpoch
        /\ boundSlot' = cacheSlot
        /\ expectedVal' = v
        /\ faultStaleValue' = (faultStaleValue \/ (actualVal /= v) \/ (cacheEpoch /= wrapEpoch))
        /\ UNCHANGED <<ringVal, cursor, wrapEpoch, cbEpoch,
                       cacheValid, cacheSlot, cacheEpoch, cacheHash, cacheOrigVal,
                       faultOverwritten>>

\* Commit active CB and retire its in-flight spans once GPU finishes.
CommitAndCompleteCb ==
  /\ cbEpoch < 3
  /\ cbEpoch' = cbEpoch + 1
  /\ slotInFlight' = [s \in Slots |-> FALSE]
  /\ boundSlot' = 0
  /\ expectedVal' = 0
  /\ UNCHANGED <<ringVal, cursor, wrapEpoch,
                 cacheValid, cacheSlot, cacheEpoch, cacheCbEpoch, cacheHash, cacheOrigVal,
                 faultOverwritten, faultStaleValue>>

\* Concurrent bump allocation from another constant write in the same CB overwrites
\* any slot not marked `slotInFlight` (modeling unretained slice reuse).
OtherBankBump(s, v) ==
  /\ s \in Slots
  /\ v \in Values
  /\ ~slotInFlight[s]
  /\ ringVal' = [ringVal EXCEPT ![s] = v]
  /\ faultOverwritten' = (faultOverwritten \/ (boundSlot = s /\ expectedVal /= v))
  /\ UNCHANGED <<slotInFlight, cursor, wrapEpoch, cbEpoch,
                 cacheValid, cacheSlot, cacheEpoch, cacheCbEpoch, cacheHash, cacheOrigVal,
                 boundSlot, expectedVal, faultStaleValue>>

\* Another constant bank wraps or grows `constRing_`, advancing `wrapEpoch`
\* while leaving this bank's cache entry stamped with the previous `wrapEpoch`.
OtherBankWrap ==
  /\ wrapEpoch < 2
  /\ wrapEpoch' = wrapEpoch + 1
  /\ cursor' = 1
  /\ UNCHANGED <<ringVal, slotInFlight, cbEpoch,
                 cacheValid, cacheSlot, cacheEpoch, cacheCbEpoch, cacheHash, cacheOrigVal,
                 boundSlot, expectedVal, faultOverwritten, faultStaleValue>>

Idle ==
  /\ cbEpoch = 3
  /\ UNCHANGED vars

Next ==
  \/ \E v \in Values : DrawMiss(v)
  \/ \E v \in Values : DrawCacheHit(v)
  \/ CommitAndCompleteCb
  \/ \E s \in Slots, v \in Values : OtherBankBump(s, v)
  \/ OtherBankWrap
  \/ Idle

Spec == Init /\ [][Next]_vars

NoStaleOrOverwrittenConstSlice ==
  /\ ~faultOverwritten
  /\ ~faultStaleValue
  /\ (boundSlot /= 0 => ringVal[boundSlot] = expectedVal)

====
