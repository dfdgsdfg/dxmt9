---- MODULE HeapUntrackedAndMirrorDedup ----
EXTENDS Naturals, TLC

CONSTANTS
  AllowUnpinnedPrevSlot,
  SkipCrossCbEvent

MaxSeq == 3
MaxRotations == 2
Slots == {1, 2}
RingSlices == {1, 2}

VARIABLES
  \* Heap retirement state
  heapLiveMembers,
  heapLastUsedSeq,
  heapRetired,
  heapUseAfterRetireFault,
  \* Untracked intra-CB fence + cross-CB event sync
  curCb,
  completedSeq,
  rtWrittenInCb,
  rtFenceUpdated,
  crossEventSignaledVal,
  curCbWaitedEventVal,
  untrackedHazardFault,
  \* Shadow-free Managed buffer rotation
  activeSlot,
  slotVal,
  slotLastSeq,
  slotPinned,
  copyPending,
  copySrcSlot,
  copyDstSlot,
  copySrcGen,
  slotGen,
  rotationCount,
  copyRecycledFault,
  \* Persistent SharedUploadRing blit state
  sliceSeq,
  sliceBusy,
  ringOverwriteFault

vars == <<
  heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
  curCb, completedSeq, rtWrittenInCb, rtFenceUpdated,
  crossEventSignaledVal, curCbWaitedEventVal, untrackedHazardFault,
  activeSlot, slotVal, slotLastSeq, slotPinned,
  copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen, rotationCount,
  copyRecycledFault, sliceSeq, sliceBusy, ringOverwriteFault
>>

Init ==
  /\ heapLiveMembers = 1
  /\ heapLastUsedSeq = 0
  /\ heapRetired = FALSE
  /\ heapUseAfterRetireFault = FALSE
  /\ curCb = 1
  /\ completedSeq = 0
  /\ rtWrittenInCb = 0
  /\ rtFenceUpdated = FALSE
  /\ crossEventSignaledVal = 0
  /\ curCbWaitedEventVal = 0
  /\ untrackedHazardFault = FALSE
  /\ activeSlot = 1
  /\ slotVal = [s \in Slots |-> 1]
  /\ slotLastSeq = [s \in Slots |-> 0]
  /\ slotPinned = [s \in Slots |-> FALSE]
  /\ copyPending = FALSE
  /\ copySrcSlot = 1
  /\ copyDstSlot = 1
  /\ copySrcGen = 0
  /\ slotGen = [s \in Slots |-> 0]
  /\ rotationCount = 0
  /\ copyRecycledFault = FALSE
  /\ sliceSeq = [r \in RingSlices |-> 0]
  /\ sliceBusy = [r \in RingSlices |-> FALSE]
  /\ ringOverwriteFault = FALSE

EncodeRenderWrite ==
  /\ ~heapRetired
  /\ heapLiveMembers > 0
  /\ rtWrittenInCb' = curCb
  /\ heapLastUsedSeq' = curCb
  /\ rtFenceUpdated' = TRUE
  /\ UNCHANGED <<heapLiveMembers, heapRetired, heapUseAfterRetireFault,
                 curCb, completedSeq, crossEventSignaledVal, curCbWaitedEventVal,
                 untrackedHazardFault, activeSlot, slotVal, slotLastSeq, slotPinned,
                 copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen,
                 rotationCount, copyRecycledFault, sliceSeq, sliceBusy, ringOverwriteFault>>

EncodeReaderOnCurrentCb ==
  /\ rtWrittenInCb > 0
  /\ IF rtWrittenInCb = curCb
     THEN /\ IF ~rtFenceUpdated THEN untrackedHazardFault' = TRUE ELSE UNCHANGED untrackedHazardFault
          /\ UNCHANGED crossEventSignaledVal
     ELSE /\ IF SkipCrossCbEvent \/ (curCbWaitedEventVal < crossEventSignaledVal)
             THEN untrackedHazardFault' = TRUE
             ELSE UNCHANGED untrackedHazardFault
          /\ UNCHANGED crossEventSignaledVal
  /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                 curCb, completedSeq, rtWrittenInCb, rtFenceUpdated, curCbWaitedEventVal,
                 activeSlot, slotVal, slotLastSeq, slotPinned,
                 copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen,
                 rotationCount, copyRecycledFault, sliceSeq, sliceBusy, ringOverwriteFault>>

CommitCbAndStartNext ==
  /\ curCb < MaxSeq
  /\ LET nextCb == curCb + 1
         nextEv == IF SkipCrossCbEvent THEN crossEventSignaledVal ELSE crossEventSignaledVal + 1
     IN /\ crossEventSignaledVal' = nextEv
        /\ curCb' = nextCb
        /\ curCbWaitedEventVal' = nextEv
        /\ rtFenceUpdated' = FALSE
  /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                 completedSeq, rtWrittenInCb, untrackedHazardFault,
                 activeSlot, slotVal, slotLastSeq, slotPinned,
                 copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen,
                 rotationCount, copyRecycledFault, sliceSeq, sliceBusy, ringOverwriteFault>>

GpuCompleteNext ==
  /\ completedSeq < curCb
  /\ LET nextDone == completedSeq + 1
     IN /\ completedSeq' = nextDone
        /\ sliceBusy' = [r \in RingSlices |-> IF sliceBusy[r] /\ sliceSeq[r] > nextDone THEN TRUE ELSE FALSE]
  /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                 curCb, rtWrittenInCb, rtFenceUpdated, crossEventSignaledVal,
                 curCbWaitedEventVal, untrackedHazardFault,
                 activeSlot, slotVal, slotLastSeq, slotPinned,
                 copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen,
                 rotationCount, copyRecycledFault, sliceSeq, ringOverwriteFault>>

ReleaseHeapMember ==
  /\ heapLiveMembers > 0
  /\ heapLiveMembers' = heapLiveMembers - 1
  /\ UNCHANGED <<heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                 curCb, completedSeq, rtWrittenInCb, rtFenceUpdated,
                 crossEventSignaledVal, curCbWaitedEventVal, untrackedHazardFault,
                 activeSlot, slotVal, slotLastSeq, slotPinned,
                 copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen,
                 rotationCount, copyRecycledFault, sliceSeq, sliceBusy, ringOverwriteFault>>

RetireHeap ==
  /\ ~heapRetired
  /\ heapLiveMembers = 0
  /\ heapLastUsedSeq <= completedSeq
  /\ heapRetired' = TRUE
  /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapUseAfterRetireFault,
                 curCb, completedSeq, rtWrittenInCb, rtFenceUpdated,
                 crossEventSignaledVal, curCbWaitedEventVal, untrackedHazardFault,
                 activeSlot, slotVal, slotLastSeq, slotPinned,
                 copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen,
                 rotationCount, copyRecycledFault, sliceSeq, sliceBusy, ringOverwriteFault>>

RotateManagedAndStartCopy ==
  /\ ~copyPending
  /\ rotationCount < MaxRotations
  /\ \E dst \in Slots :
       /\ dst # activeSlot
       /\ slotLastSeq[dst] <= completedSeq
       /\ ~slotPinned[dst]
       /\ copyPending' = TRUE
       /\ copySrcSlot' = activeSlot
       /\ copyDstSlot' = dst
       /\ copySrcGen' = slotGen[activeSlot]
       /\ slotGen' = [slotGen EXCEPT ![dst] = @ + 1]
       /\ rotationCount' = rotationCount + 1
       /\ activeSlot' = dst
       /\ IF AllowUnpinnedPrevSlot
          THEN slotPinned' = [slotPinned EXCEPT ![dst] = TRUE]
          ELSE slotPinned' = [slotPinned EXCEPT ![dst] = TRUE, ![activeSlot] = TRUE]
  /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                 curCb, completedSeq, rtWrittenInCb, rtFenceUpdated,
                 crossEventSignaledVal, curCbWaitedEventVal, untrackedHazardFault,
                 slotVal, slotLastSeq, copyRecycledFault,
                 sliceSeq, sliceBusy, ringOverwriteFault>>

RecycleUnpinnedSlotForOverwrite ==
  /\ copyPending
  /\ rotationCount < MaxRotations
  /\ AllowUnpinnedPrevSlot
  /\ ~slotPinned[copySrcSlot]
  /\ slotGen' = [slotGen EXCEPT ![copySrcSlot] = @ + 1]
  /\ rotationCount' = rotationCount + 1
  /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                 curCb, completedSeq, rtWrittenInCb, rtFenceUpdated,
                 crossEventSignaledVal, curCbWaitedEventVal, untrackedHazardFault,
                 activeSlot, slotVal, slotLastSeq, slotPinned,
                 copyPending, copySrcSlot, copyDstSlot, copySrcGen, copyRecycledFault,
                 sliceSeq, sliceBusy, ringOverwriteFault>>

FinishManagedCopy ==
  /\ copyPending
  /\ IF slotGen[copySrcSlot] # copySrcGen
     THEN copyRecycledFault' = TRUE
     ELSE UNCHANGED copyRecycledFault
  /\ copyPending' = FALSE
  /\ slotVal' = [slotVal EXCEPT ![copyDstSlot] = slotVal[copySrcSlot] + 1]
  /\ slotPinned' = [s \in Slots |-> FALSE]
  /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                 curCb, completedSeq, rtWrittenInCb, rtFenceUpdated,
                 crossEventSignaledVal, curCbWaitedEventVal, untrackedHazardFault,
                 activeSlot, slotLastSeq, copySrcSlot, copyDstSlot, copySrcGen,
                 slotGen, rotationCount,
                 sliceSeq, sliceBusy, ringOverwriteFault>>

UploadRingBlitSlice ==
  \E r \in RingSlices :
    /\ ~sliceBusy[r]
    /\ sliceBusy' = [sliceBusy EXCEPT ![r] = TRUE]
    /\ sliceSeq' = [sliceSeq EXCEPT ![r] = curCb]
    /\ UNCHANGED <<heapLiveMembers, heapLastUsedSeq, heapRetired, heapUseAfterRetireFault,
                   curCb, completedSeq, rtWrittenInCb, rtFenceUpdated,
                   crossEventSignaledVal, curCbWaitedEventVal, untrackedHazardFault,
                   activeSlot, slotVal, slotLastSeq, slotPinned,
                   copyPending, copySrcSlot, copyDstSlot, copySrcGen, slotGen,
                   rotationCount, copyRecycledFault, ringOverwriteFault>>

Next ==
  \/ EncodeRenderWrite
  \/ EncodeReaderOnCurrentCb
  \/ CommitCbAndStartNext
  \/ GpuCompleteNext
  \/ ReleaseHeapMember
  \/ RetireHeap
  \/ RotateManagedAndStartCopy
  \/ RecycleUnpinnedSlotForOverwrite
  \/ FinishManagedCopy
  \/ UploadRingBlitSlice
  \/ UNCHANGED vars

NoUseAfterHeapRetire == ~heapUseAfterRetireFault /\ (~heapRetired \/ (heapLiveMembers = 0 /\ heapLastUsedSeq <= completedSeq))
UntrackedHazardSynchronized == ~untrackedHazardFault
NoCopyForwardFromRecycledPrevSlot == ~copyRecycledFault
NoOverwriteInFlightUploadRingBlit == ~ringOverwriteFault

Spec == Init /\ [][Next]_vars
====
