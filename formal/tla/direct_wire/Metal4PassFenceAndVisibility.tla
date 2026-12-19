---- MODULE Metal4PassFenceAndVisibility ----
EXTENDS Integers, TLC

\* Formal safety refinement model for Phase A1:
\*   - Per-pass MTLFence pool (`CbHazardTracker::kFencePoolSize`, `CbFenceWait`,
\*     `CbFenceUpdate`) in `src/dxmt9/metal/dxmt9_tbdr_barrier_tracker.hpp`.
\*   - RAW/WAW `MTL4VisibilityOptionDevice` vs pure WAR `MTL4VisibilityOptionNone`.
\*   - Intra-encoder fence dedup (`activeEncoderFenceMask_`) vs NEVER skipping
\*     fence waits across distinct consumer encoders.
\*   - Coalesced compute encoder single-fence update & `emitFence = FALSE` on
\*     external Present encoders.

CONSTANTS
  GlobalFenceDedup,
  SkipDeviceVisibilityOnRaw,
  RegisterUnsignaledPresentFence

ASSUME GlobalFenceDedup \in BOOLEAN
ASSUME SkipDeviceVisibilityOnRaw \in BOOLEAN
ASSUME RegisterUnsignaledPresentFence \in BOOLEAN

Resources == {1, 2}
FenceSlots == {0, 1}
MaxEpoch == 3

VARIABLES
  epoch,
  nextFenceSlot,
  fenceEpoch,          \* [f \in FenceSlots -> 0..MaxEpoch]
  fenceSignaled,       \* [f \in FenceSlots -> BOOLEAN]
  globalWaitedFences,  \* SUBSET FenceSlots (buggy global dedup tracker)
  hwWriteEpoch,        \* [r \in Resources -> 0..MaxEpoch]
  hwWriteFence,        \* [r \in Resources -> FenceSlots \cup {-1}]
  hwReadEpoch,         \* [r \in Resources -> 0..MaxEpoch]
  hwReadFence,         \* [r \in Resources -> FenceSlots \cup {-1}]
  orderFault,
  coherenceFault,
  unsignaledFenceFault

vars == <<
  epoch, nextFenceSlot, fenceEpoch, fenceSignaled, globalWaitedFences,
  hwWriteEpoch, hwWriteFence, hwReadEpoch, hwReadFence,
  orderFault, coherenceFault, unsignaledFenceFault
>>

Init ==
  /\ epoch = 0
  /\ nextFenceSlot = 0
  /\ fenceEpoch = [f \in FenceSlots |-> 0]
  /\ fenceSignaled = [f \in FenceSlots |-> FALSE]
  /\ globalWaitedFences = {}
  /\ hwWriteEpoch = [r \in Resources |-> 0]
  /\ hwWriteFence = [r \in Resources |-> -1]
  /\ hwReadEpoch = [r \in Resources |-> 0]
  /\ hwReadFence = [r \in Resources |-> -1]
  /\ orderFault = FALSE
  /\ coherenceFault = FALSE
  /\ unsignaledFenceFault = FALSE

TypeOK ==
  /\ epoch \in 0..MaxEpoch
  /\ nextFenceSlot \in FenceSlots
  /\ fenceEpoch \in [FenceSlots -> 0..MaxEpoch]
  /\ fenceSignaled \in [FenceSlots -> BOOLEAN]
  /\ globalWaitedFences \subseteq FenceSlots
  /\ hwWriteEpoch \in [Resources -> 0..MaxEpoch]
  /\ hwWriteFence \in [Resources -> FenceSlots \cup {-1}]
  /\ hwReadEpoch \in [Resources -> 0..MaxEpoch]
  /\ hwReadFence \in [Resources -> FenceSlots \cup {-1}]
  /\ orderFault \in BOOLEAN
  /\ coherenceFault \in BOOLEAN
  /\ unsignaledFenceFault \in BOOLEAN

\* Producer/Consumer render or coalesced compute pass writing `w` and reading `s`
\* (where `s = 0` means no read).
RunPass(w, s) ==
  /\ epoch < MaxEpoch
  /\ w \in Resources
  /\ s \in {0} \cup (Resources \ {w})
  /\ LET \* Determine required fence waits vs queue-barrier fallback.
         needWaw == hwWriteEpoch[w] > 0
         needWar == hwReadEpoch[w] > 0
         needRaw == (s /= 0) /\ hwWriteEpoch[s] > 0
         rawFence == IF needRaw THEN hwWriteFence[s] ELSE -1
         wawFence == IF needWaw THEN hwWriteFence[w] ELSE -1
         warFence == IF needWar THEN hwReadFence[w] ELSE -1
         rawValidFence == rawFence /= -1 /\ fenceEpoch[rawFence] = hwWriteEpoch[s]
         wawValidFence == wawFence /= -1 /\ fenceEpoch[wawFence] = hwWriteEpoch[w]
         warValidFence == warFence /= -1 /\ fenceEpoch[warFence] = hwReadEpoch[w]
         \* Collect fences to wait on (with optional buggy GlobalFenceDedup).
         rawWaited ==
           IF ~needRaw THEN TRUE
           ELSE IF rawValidFence THEN ~(GlobalFenceDedup /\ rawFence \in globalWaitedFences)
           ELSE TRUE \* queue-wide barrier fallback
         wawWaited ==
           IF ~needWaw THEN TRUE
           ELSE IF wawValidFence THEN ~(GlobalFenceDedup /\ wawFence \in globalWaitedFences)
           ELSE TRUE
         warWaited ==
           IF ~needWar THEN TRUE
           ELSE IF warValidFence THEN ~(GlobalFenceDedup /\ warFence \in globalWaitedFences)
           ELSE TRUE
         \* Visibility option: RAW/WAW require Device visibility; pure WAR can use None.
         needsDeviceVis == needRaw \/ needWaw
         usedDeviceVis == IF SkipDeviceVisibilityOnRaw /\ needRaw /\ ~needWaw THEN FALSE ELSE needsDeviceVis
         \* Check if any waited fence was never signaled on GPU.
         waitedSet ==
           (IF needRaw /\ rawValidFence /\ rawWaited THEN {rawFence} ELSE {}) \cup
           (IF needWaw /\ wawValidFence /\ wawWaited THEN {wawFence} ELSE {}) \cup
           (IF needWar /\ warValidFence /\ warWaited THEN {warFence} ELSE {})
         badUnsignaled == \E f \in waitedSet : ~fenceSignaled[f]
         badOrder == ~rawWaited \/ ~wawWaited \/ ~warWaited
         badCoherence == needsDeviceVis /\ ~usedDeviceVis
         nextE == epoch + 1
         updSlot == nextFenceSlot
         nextSlot == (nextFenceSlot + 1) % 2
     IN
       /\ orderFault' = (orderFault \/ badOrder)
       /\ coherenceFault' = (coherenceFault \/ badCoherence)
       /\ unsignaledFenceFault' = (unsignaledFenceFault \/ badUnsignaled)
       /\ epoch' = nextE
       /\ nextFenceSlot' = nextSlot
       /\ fenceEpoch' = [fenceEpoch EXCEPT ![updSlot] = nextE]
       /\ fenceSignaled' = [fenceSignaled EXCEPT ![updSlot] = TRUE]
       /\ globalWaitedFences' = (globalWaitedFences \cup waitedSet) \ {updSlot}
       /\ hwWriteEpoch' = [hwWriteEpoch EXCEPT ![w] = nextE]
       /\ hwWriteFence' = [hwWriteFence EXCEPT ![w] = updSlot]
       /\ hwReadEpoch' = IF s /= 0 THEN [hwReadEpoch EXCEPT ![s] = nextE] ELSE hwReadEpoch
       /\ hwReadFence' = IF s /= 0 THEN [hwReadFence EXCEPT ![s] = updSlot] ELSE hwReadFence

\* External Present encoder reads backbuffer `r` without calling `updateFence:`.
\* Production passes `emitFence = FALSE` (fence slot = -1 -> fallback barrier on
\* future WAR); buggy mode registers an unsignaled fence slot.
ExternalPresent(r) ==
  /\ epoch < MaxEpoch
  /\ r \in Resources
  /\ LET needRaw == hwWriteEpoch[r] > 0
         rawFence == IF needRaw THEN hwWriteFence[r] ELSE -1
         rawValidFence == rawFence /= -1 /\ fenceEpoch[rawFence] = hwWriteEpoch[r]
         rawWaited ==
           IF ~needRaw THEN TRUE
           ELSE IF rawValidFence THEN ~(GlobalFenceDedup /\ rawFence \in globalWaitedFences)
           ELSE TRUE
         waitedSet == IF needRaw /\ rawValidFence /\ rawWaited THEN {rawFence} ELSE {}
         badUnsignaled == \E f \in waitedSet : ~fenceSignaled[f]
         badOrder == ~rawWaited
         nextE == epoch + 1
         updSlot == nextFenceSlot
         nextSlot == IF RegisterUnsignaledPresentFence THEN (nextFenceSlot + 1) % 2 ELSE nextFenceSlot
     IN
       /\ orderFault' = (orderFault \/ badOrder)
       /\ coherenceFault' = (coherenceFault \/ (needRaw /\ SkipDeviceVisibilityOnRaw))
       /\ unsignaledFenceFault' = (unsignaledFenceFault \/ badUnsignaled)
       /\ epoch' = nextE
       /\ nextFenceSlot' = nextSlot
       /\ IF RegisterUnsignaledPresentFence
          THEN /\ fenceEpoch' = [fenceEpoch EXCEPT ![updSlot] = nextE]
               /\ fenceSignaled' = [fenceSignaled EXCEPT ![updSlot] = FALSE]
               /\ hwReadFence' = [hwReadFence EXCEPT ![r] = updSlot]
          ELSE /\ UNCHANGED <<fenceEpoch, fenceSignaled>>
               /\ hwReadFence' = [hwReadFence EXCEPT ![r] = -1]
       /\ globalWaitedFences' =
            IF RegisterUnsignaledPresentFence
            THEN (globalWaitedFences \cup waitedSet) \ {updSlot}
            ELSE globalWaitedFences \cup waitedSet
       /\ hwReadEpoch' = [hwReadEpoch EXCEPT ![r] = nextE]
       /\ UNCHANGED <<hwWriteEpoch, hwWriteFence>>

Terminated ==
  /\ epoch = MaxEpoch
  /\ UNCHANGED vars

Next ==
  \/ \E w \in Resources, s \in {0} \cup Resources : RunPass(w, s)
  \/ \E r \in Resources : ExternalPresent(r)
  \/ Terminated

Spec == Init /\ [][Next]_vars

NoOrderViolation == ~orderFault
NoCacheCoherenceFault == ~coherenceFault
NoUnsignaledFenceWait == ~unsignaledFenceFault

====
