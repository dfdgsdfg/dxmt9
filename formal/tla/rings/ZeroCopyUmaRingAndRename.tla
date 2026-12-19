---- MODULE ZeroCopyUmaRingAndRename ----
EXTENDS Naturals, TLC

\* Formal safety refinement model for Wave C:
\* 1) Zero-copy GPU-visible UMA shared upload ring (`newBufferWithBytesNoCopy`)
\*    with consumerOffset advancement deferred to GPU completion waterline.
\* 2) In-stream dynamic buffer DISCARD rename inside a single chunk without
\*    splitting PE chunks (pre-chunk snapshot S0 -> zero-copy superseded S1 ->
\*    final rename slot S2 -> next chunk inherits S2).

CONSTANTS
  AdvanceConsumerBeforeGpu,
  CaptureSnapshotAfterUpload

RingSlots == {0, 1}
MaxSeq == 3

VARIABLES
  \* Ring slot state: "Free" | "PeWritten" | "GpuInFlight"
  slotState,
  slotSeq,
  \* Active buffer version in Pool (0..MaxSeq)
  poolVer,
  \* Chunk in flight: pre-chunk snapshot version, mid-chunk zc version, final version
  chunkSeq,
  chunkSnapVer,
  chunkZcSlot,
  chunkZcVer,
  chunkFinalVer,
  chunkPhase,      \* "Idle" | "Encoded" | "Retired"
  completedSeq,
  ringFault,
  orderFault

vars == <<
  slotState, slotSeq, poolVer,
  chunkSeq, chunkSnapVer, chunkZcSlot, chunkZcVer, chunkFinalVer,
  chunkPhase, completedSeq, ringFault, orderFault
>>

Init ==
  /\ slotState = [s \in RingSlots |-> "Free"]
  /\ slotSeq = [s \in RingSlots |-> 0]
  /\ poolVer = 0
  /\ chunkSeq = 0
  /\ chunkSnapVer = 0
  /\ chunkZcSlot = 0
  /\ chunkZcVer = 0
  /\ chunkFinalVer = 0
  /\ chunkPhase = "Idle"
  /\ completedSeq = 0
  /\ ringFault = FALSE
  /\ orderFault = FALSE

\* PE writes a superseded DISCARD into a free ring slot (or overwrites a
\* prematurely freed slot if AdvanceConsumerBeforeGpu caused early release).
PeWriteRing(s) ==
  /\ chunkSeq < MaxSeq
  /\ s \in RingSlots
  /\ slotState[s] = "Free"
  /\ slotState' = [slotState EXCEPT ![s] = "PeWritten"]
  /\ IF slotSeq[s] > completedSeq
     THEN ringFault' = TRUE
     ELSE UNCHANGED ringFault
  /\ UNCHANGED <<slotSeq, poolVer, chunkSeq, chunkSnapVer, chunkZcSlot,
                 chunkZcVer, chunkFinalVer, chunkPhase, completedSeq, orderFault>>

\* Ingress + Encode a single chunk with:
\*   Draw 1 (uses pre-chunk snapshot)
\*   -> COMMIT(DISCARD, zero-copy in slot s, ver = poolVer + 1)
\*   -> Draw 2 (uses zero-copy ring slot s)
\*   -> COMMIT(DISCARD, final rename slot, ver = poolVer + 2)
\*   -> Draw 3 (uses final rename slot)
IngressAndEncodeChunk(s) ==
  /\ chunkPhase = "Idle"
  /\ chunkSeq < MaxSeq
  /\ s \in RingSlots
  /\ slotState[s] = "PeWritten"
  /\ LET nextSeq == chunkSeq + 1
         preVer == poolVer
         zcVer == poolVer + 1
         finVer == poolVer + 2
         \* Capture BEFORE vs AFTER prepareInStreamUploadsForChunk:
         capturedSnap == IF CaptureSnapshotAfterUpload THEN finVer ELSE preVer
         draw1Observed == capturedSnap
         draw2Observed == zcVer
         draw3Observed == finVer
         badOrder == (draw1Observed /= preVer) \/ (draw2Observed /= zcVer) \/ (draw3Observed /= finVer)
     IN
       /\ chunkSeq' = nextSeq
       /\ chunkSnapVer' = capturedSnap
       /\ chunkZcSlot' = s
       /\ chunkZcVer' = zcVer
       /\ chunkFinalVer' = finVer
       /\ poolVer' = finVer
       /\ chunkPhase' = "Encoded"
       /\ orderFault' = (orderFault \/ badOrder)
       /\ slotSeq' = [slotSeq EXCEPT ![s] = nextSeq]
       /\ IF AdvanceConsumerBeforeGpu
          THEN slotState' = [slotState EXCEPT ![s] = "Free"]
          ELSE slotState' = [slotState EXCEPT ![s] = "GpuInFlight"]
       /\ UNCHANGED <<completedSeq, ringFault>>

GpuComplete ==
  /\ completedSeq < chunkSeq
  /\ completedSeq' = completedSeq + 1
  /\ UNCHANGED <<slotState, slotSeq, poolVer, chunkSeq, chunkSnapVer,
                 chunkZcSlot, chunkZcVer, chunkFinalVer, chunkPhase,
                 ringFault, orderFault>>

RetireChunk ==
  /\ chunkPhase = "Encoded"
  /\ completedSeq >= chunkSeq
  /\ chunkPhase' = "Idle"
  /\ slotState' = [slotState EXCEPT ![chunkZcSlot] = "Free"]
  /\ UNCHANGED <<slotSeq, poolVer, chunkSeq, chunkSnapVer, chunkZcSlot,
                 chunkZcVer, chunkFinalVer, completedSeq, ringFault, orderFault>>

Terminated ==
  /\ chunkSeq = MaxSeq
  /\ completedSeq = MaxSeq
  /\ chunkPhase = "Idle"
  /\ UNCHANGED vars

Next ==
  \/ \E s \in RingSlots : PeWriteRing(s)
  \/ \E s \in RingSlots : IngressAndEncodeChunk(s)
  \/ GpuComplete
  \/ RetireChunk
  \/ Terminated

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ chunkSeq \in 0..MaxSeq
  /\ completedSeq \in 0..MaxSeq
  /\ completedSeq <= chunkSeq
  /\ ringFault \in BOOLEAN
  /\ orderFault \in BOOLEAN

NoOverwriteGpuVisibleRingSlice == ~ringFault
InStreamRenameMatchesSerialOrder == ~orderFault

====
