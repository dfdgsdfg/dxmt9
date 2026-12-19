---- MODULE TrackCMemoryAndPassClosure ----
EXTENDS Naturals

\* Formal safety model for Track C Metal 4 Memory & Pass Closure:
\*  1) C.1 Inline ResourceInitializer zero-init in DirectWire CB stream
\*     (`dxmt9_direct_metal_encoder.mm`): multi-mip/cube subresource clears
\*     record `emitFence = FALSE` so the first dependent consumer emits a
\*     stage-scoped `barrierAfterQueueStages:MTLStageFragment` instead of
\*     relying on a single fence attached only to the last clear pass.
\*  2) C.2 Per-slot `BufferRenameRingEntry` heap tracking (`dxmt9_resource_pool.mm`,
\*     `dxmt9_resource_pool_buffer.mm`): mixed heap + direct-fallback rename
\*     rings release `HeapManager::liveMembers` per slot so trimming/destroy
\*     never leaks heap members or corrupts residency tracking.
\*  3) C.3 Lock-free `earliestEmptyHeapSeq_` gate (`dxmt9_heap_manager.mm`):
\*     recomputing the atomic min-empty-seq watermark on every `liveMembers`
\*     mutation ensures `retireFreedHeaps(completedSeq)` never skips an
\*     eligible empty heap.
\*  4) C.4 Device-lived shared ring ownership (`dxmt9_command_queue.hpp`,
\*     `device_c_state.cpp`): retaining shared rings once on CommandQueue and
\*     waiting GPU idle even after fail-stop prevents CB completion callbacks
\*     from dereferencing freed ring headers.

CONSTANTS
  MultiSubresourceUsesStageBarrier,
  PerSlotHeapTracking,
  UpdateRetireGateOnRelease,
  WaitGpuIdleOnFailStopTeardown

ASSUME MultiSubresourceUsesStageBarrier \in BOOLEAN
ASSUME PerSlotHeapTracking \in BOOLEAN
ASSUME UpdateRetireGateOnRelease \in BOOLEAN
ASSUME WaitGpuIdleOnFailStopTeardown \in BOOLEAN

Inf == 99

VARIABLES
  \* C.1 Multi-mip inline zero-init
  mip0Done,
  mip1Done,
  zeroInitEncoded,
  barrierEnforced,
  consumerRaceFault,
  \* C.2 Per-slot heap tracking across rotation + destroy
  slot0Heap,
  slot1Heap,
  recordHeapFlag,
  heapLiveMembers,
  bufferDestroyed,
  heapLeakFault,
  \* C.3 Lock-free retire gate
  emptyHeapSeq,
  gateWatermark,
  completedSeq,
  heapRetired,
  missedRetireFault,
  \* C.4 Device-lived ring teardown on fail-stop
  cbInFlight,
  failStopped,
  ringMapped,
  ringUafFault

vars == <<
  mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
  slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
  emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
  cbInFlight, failStopped, ringMapped, ringUafFault
>>

Init ==
  /\ mip0Done = FALSE
  /\ mip1Done = FALSE
  /\ zeroInitEncoded = FALSE
  /\ barrierEnforced = FALSE
  /\ consumerRaceFault = FALSE
  /\ slot0Heap = TRUE
  /\ slot1Heap = FALSE
  /\ recordHeapFlag = TRUE
  /\ heapLiveMembers = 1
  /\ bufferDestroyed = FALSE
  /\ heapLeakFault = FALSE
  /\ emptyHeapSeq = Inf
  /\ gateWatermark = Inf
  /\ completedSeq = 0
  /\ heapRetired = FALSE
  /\ missedRetireFault = FALSE
  /\ cbInFlight = TRUE
  /\ failStopped = FALSE
  /\ ringMapped = TRUE
  /\ ringUafFault = FALSE

TypeOK ==
  /\ mip0Done \in BOOLEAN
  /\ mip1Done \in BOOLEAN
  /\ zeroInitEncoded \in BOOLEAN
  /\ barrierEnforced \in BOOLEAN
  /\ consumerRaceFault \in BOOLEAN
  /\ slot0Heap \in BOOLEAN
  /\ slot1Heap \in BOOLEAN
  /\ recordHeapFlag \in BOOLEAN
  /\ heapLiveMembers \in 0..2
  /\ bufferDestroyed \in BOOLEAN
  /\ heapLeakFault \in BOOLEAN
  /\ emptyHeapSeq \in {1, Inf}
  /\ gateWatermark \in {1, Inf}
  /\ completedSeq \in 0..2
  /\ heapRetired \in BOOLEAN
  /\ missedRetireFault \in BOOLEAN
  /\ cbInFlight \in BOOLEAN
  /\ failStopped \in BOOLEAN
  /\ ringMapped \in BOOLEAN
  /\ ringUafFault \in BOOLEAN

\* C.1: Encode 2-mip inline zero-init clears into the active DirectWire CB.
EncodeMultiMipZeroInit ==
  /\ ~zeroInitEncoded
  /\ zeroInitEncoded' = TRUE
  /\ barrierEnforced' = MultiSubresourceUsesStageBarrier
  /\ UNCHANGED <<mip0Done, mip1Done, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringMapped, ringUafFault>>

CompleteMip1Only ==
  /\ zeroInitEncoded
  /\ ~mip1Done
  /\ mip1Done' = TRUE
  /\ UNCHANGED <<mip0Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringMapped, ringUafFault>>

CompleteMip0 ==
  /\ zeroInitEncoded
  /\ ~mip0Done
  /\ mip0Done' = TRUE
  /\ UNCHANGED <<mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringMapped, ringUafFault>>

\* Consumer executes: if stage-scoped Fragment barrier is enforced, GPU waits for ALL
\* concurrent Fragment subresource clears (both mip0 and mip1); otherwise a single fence
\* on mip1 allows the consumer to run while mip0 is still incomplete!
DependentConsumerRead ==
  /\ zeroInitEncoded
  /\ IF barrierEnforced
     THEN /\ mip0Done /\ mip1Done
          /\ consumerRaceFault' = consumerRaceFault
     ELSE /\ mip1Done
          /\ consumerRaceFault' = (consumerRaceFault \/ ~mip0Done)
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringMapped, ringUafFault>>

\* C.2: Buffer rotates from heap-backed slot0 to direct-fallback slot1 (overwriting recordHeapFlag).
RotateToDirectFallback ==
  /\ ~bufferDestroyed
  /\ recordHeapFlag
  /\ recordHeapFlag' = FALSE
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringMapped, ringUafFault>>

\* C.2 + C.3: Destroy mixed buffer and release heap membership.
DestroyBuffer ==
  /\ ~bufferDestroyed
  /\ ~recordHeapFlag
  /\ bufferDestroyed' = TRUE
  /\ IF PerSlotHeapTracking
     THEN /\ heapLiveMembers' = 0
          /\ heapLeakFault' = heapLeakFault
          /\ emptyHeapSeq' = 1
          /\ gateWatermark' = IF UpdateRetireGateOnRelease THEN 1 ELSE gateWatermark
     ELSE /\ heapLiveMembers' = heapLiveMembers
          /\ heapLeakFault' = TRUE
          /\ emptyHeapSeq' = emptyHeapSeq
          /\ gateWatermark' = gateWatermark
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringMapped, ringUafFault>>

AdvanceCompletedSeq ==
  /\ completedSeq < 2
  /\ completedSeq' = completedSeq + 1
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringMapped, ringUafFault>>

\* C.3: Pool::reclaimCompleted calls HeapManager::retireFreedHeaps(completedSeq).
CallRetireFreedHeaps ==
  /\ bufferDestroyed
  /\ emptyHeapSeq <= completedSeq
  /\ ~heapRetired
  /\ IF gateWatermark <= completedSeq
     THEN /\ heapRetired' = TRUE
          /\ emptyHeapSeq' = Inf
          /\ gateWatermark' = Inf
          /\ missedRetireFault' = missedRetireFault
     ELSE /\ heapRetired' = FALSE
          /\ missedRetireFault' = TRUE
          /\ UNCHANGED <<emptyHeapSeq, gateWatermark>>
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 completedSeq, cbInFlight, failStopped, ringMapped, ringUafFault>>

\* C.4: Fail-stop occurs while a Metal 4 CB with deferred ring advance is still in flight.
EnterFailStop ==
  /\ ~failStopped
  /\ failStopped' = TRUE
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, ringMapped, ringUafFault>>

GpuCbComplete ==
  /\ cbInFlight
  /\ cbInFlight' = FALSE
  /\ ringUafFault' = (ringUafFault \/ ~ringMapped)
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 failStopped, ringMapped>>

TeardownDevice ==
  /\ failStopped
  /\ ringMapped
  /\ IF WaitGpuIdleOnFailStopTeardown
     THEN /\ ~cbInFlight
          /\ ringMapped' = FALSE
     ELSE /\ ringMapped' = FALSE
  /\ UNCHANGED <<mip0Done, mip1Done, zeroInitEncoded, barrierEnforced, consumerRaceFault,
                 slot0Heap, slot1Heap, recordHeapFlag, heapLiveMembers, bufferDestroyed, heapLeakFault,
                 emptyHeapSeq, gateWatermark, completedSeq, heapRetired, missedRetireFault,
                 cbInFlight, failStopped, ringUafFault>>

Done ==
  /\ zeroInitEncoded /\ mip0Done /\ mip1Done
  /\ bufferDestroyed /\ (heapRetired \/ ~PerSlotHeapTracking \/ ~UpdateRetireGateOnRelease)
  /\ failStopped /\ ~cbInFlight /\ ~ringMapped
  /\ UNCHANGED vars

Next ==
  \/ EncodeMultiMipZeroInit
  \/ CompleteMip1Only
  \/ CompleteMip0
  \/ DependentConsumerRead
  \/ RotateToDirectFallback
  \/ DestroyBuffer
  \/ AdvanceCompletedSeq
  \/ CallRetireFreedHeaps
  \/ EnterFailStop
  \/ GpuCbComplete
  \/ TeardownDevice
  \/ Done

Spec == Init /\ [][Next]_vars

NoMultiMipConsumerRace == ~consumerRaceFault
NoHeapMemberLeak == ~heapLeakFault
NoMissedHeapRetire == ~missedRetireFault
NoRingTeardownUaf == ~ringUafFault

====
