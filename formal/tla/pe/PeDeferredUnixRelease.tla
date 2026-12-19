---- MODULE PeDeferredUnixRelease ----
EXTENDS Naturals, FiniteSets

\* Formal safety model for Track A PE seq-gated deferred Unix handle release +
\* worker-sole SharedCommandRing consumption (eliminating per-object Unix
\* addref/release and the 64-Present sync doorbell):
\*   1. Opening a chunk bumps `publishedOrOpenSeq := producerSeq + 1` BEFORE any
\*      handle reference is recorded into the chunk.
\*   2. Releasing a child COM wrapper (`Release() -> 0`) immediately decrements
\*      PE `defaultPoolRefs` (preserving D3D9 Reset accounting) and pushes the
\*      raw Unix handle onto `deferredQueue` with `reqSeq = publishedOrOpenSeq`
\*      whenever `consumerSeq < reqSeq`.
\*   3. The encode worker is the SOLE consumer of SharedCommandRing and advances
\*      `consumerSeq` strictly after capturing Unix-side pins (`warmPinCache` /
\*      `DirectWireOwner`).
\*   4. `drainReady` releases queued Unix handles strictly when
\*      `reqSeq <= consumerSeq` (zero doorbell).
\*   5. `Reset` / teardown drains `consumerSeq == producerSeq` and calls
\*      `drainAll` BEFORE invoking `dxmt9c_device_reset*`.

CONSTANTS
  MaxSeq,
  FaultReleaseBeforeConsumerSeq,
  FaultResetBeforeDeferredDrain

ASSUME MaxSeq \in Nat /\ MaxSeq >= 2
ASSUME FaultReleaseBeforeConsumerSeq \in BOOLEAN
ASSUME FaultResetBeforeDeferredDrain \in BOOLEAN

VARIABLES
  producerSeq,
  consumerSeq,
  openChunkActive,
  publishedOrOpenSeq,
  \* Set of chunk seqs in (consumerSeq .. producerSeq] or open chunk referencing obj
  referencedBySeqs,
  comAlive,
  defaultPoolTracked,
  unixHandleAlive,
  deferredReqSeq,       \* 0 = not queued, >0 = required consumerSeq
  uafFault,
  resetLeakFault

vars == <<producerSeq, consumerSeq, openChunkActive, publishedOrOpenSeq,
          referencedBySeqs, comAlive, defaultPoolTracked, unixHandleAlive,
          deferredReqSeq, uafFault, resetLeakFault>>

Max2(a, b) == IF a >= b THEN a ELSE b

Init ==
  /\ producerSeq = 0
  /\ consumerSeq = 0
  /\ openChunkActive = FALSE
  /\ publishedOrOpenSeq = 0
  /\ referencedBySeqs = {}
  /\ comAlive = TRUE
  /\ defaultPoolTracked = TRUE
  /\ unixHandleAlive = TRUE
  /\ deferredReqSeq = 0
  /\ uafFault = FALSE
  /\ resetLeakFault = FALSE

TypeOK ==
  /\ producerSeq \in 0..MaxSeq
  /\ consumerSeq \in 0..MaxSeq
  /\ consumerSeq <= producerSeq
  /\ openChunkActive \in BOOLEAN
  /\ publishedOrOpenSeq \in 0..MaxSeq
  /\ referencedBySeqs \subseteq (1..MaxSeq)
  /\ comAlive \in BOOLEAN
  /\ defaultPoolTracked \in BOOLEAN
  /\ unixHandleAlive \in BOOLEAN
  /\ deferredReqSeq \in 0..MaxSeq
  /\ uafFault \in BOOLEAN
  /\ resetLeakFault \in BOOLEAN

\* PE opens a new chunk and records a draw referencing the live COM object.
PeRecordRef ==
  /\ comAlive
  /\ ~openChunkActive
  /\ producerSeq < MaxSeq
  /\ LET nextSeq == producerSeq + 1
     IN /\ openChunkActive' = TRUE
        /\ publishedOrOpenSeq' = Max2(publishedOrOpenSeq, nextSeq)
        /\ referencedBySeqs' = referencedBySeqs \union {nextSeq}
        /\ UNCHANGED <<producerSeq, consumerSeq, comAlive, defaultPoolTracked,
                       unixHandleAlive, deferredReqSeq, uafFault, resetLeakFault>>

\* PE publishes the open chunk to SharedCommandRing (zero doorbell).
PePublishChunk ==
  /\ openChunkActive
  /\ producerSeq < MaxSeq
  /\ producerSeq' = producerSeq + 1
  /\ openChunkActive' = FALSE
  /\ publishedOrOpenSeq' = producerSeq + 1
  /\ UNCHANGED <<consumerSeq, referencedBySeqs, comAlive, defaultPoolTracked,
                 unixHandleAlive, deferredReqSeq, uafFault, resetLeakFault>>

\* Application drops final COM ref on PE child wrapper (Release() -> 0).
\* PE immediately untracks default-pool ref and defers raw Unix release if
\* consumerSeq < publishedOrOpenSeq.
PeComFinalRelease ==
  /\ comAlive
  /\ comAlive' = FALSE
  /\ defaultPoolTracked' = FALSE
  /\ IF FaultReleaseBeforeConsumerSeq \/ publishedOrOpenSeq = 0 \/ consumerSeq >= publishedOrOpenSeq
     THEN /\ unixHandleAlive' = FALSE
          /\ deferredReqSeq' = 0
     ELSE /\ unixHandleAlive' = TRUE
          /\ deferredReqSeq' = publishedOrOpenSeq
  /\ UNCHANGED <<producerSeq, consumerSeq, openChunkActive, publishedOrOpenSeq,
                 referencedBySeqs, uafFault, resetLeakFault>>

\* Encode worker (SOLE consumer) ingests next slot from SharedCommandRing.
\* Any handle referenced in `cons + 1` MUST still be alive on Unix here!
WorkerIngestSlot ==
  /\ consumerSeq < producerSeq
  /\ LET slotSeq == consumerSeq + 1
         refd == slotSeq \in referencedBySeqs
     IN /\ uafFault' = (uafFault \/ (refd /\ ~unixHandleAlive))
        /\ consumerSeq' = slotSeq
        /\ referencedBySeqs' = referencedBySeqs \ {slotSeq}
        /\ UNCHANGED <<producerSeq, openChunkActive, publishedOrOpenSeq,
                       comAlive, defaultPoolTracked, unixHandleAlive,
                       deferredReqSeq, resetLeakFault>>

\* Opportunistic zero-doorbell drain on chunk settle / Present.
PeDrainReadyDeferred ==
  /\ deferredReqSeq > 0
  /\ consumerSeq >= deferredReqSeq
  /\ unixHandleAlive' = FALSE
  /\ deferredReqSeq' = 0
  /\ UNCHANGED <<producerSeq, consumerSeq, openChunkActive, publishedOrOpenSeq,
                 referencedBySeqs, comAlive, defaultPoolTracked, uafFault,
                 resetLeakFault>>

\* Device Reset: app has already released default-pool COM object
\* (`~defaultPoolTracked`), open chunk is discarded, and ring is drained before
\* calling dxmt9c_device_reset*.
PeDeviceReset ==
  /\ ~defaultPoolTracked
  /\ ~openChunkActive
  /\ consumerSeq = producerSeq
  /\ IF FaultResetBeforeDeferredDrain
     THEN /\ resetLeakFault' = (resetLeakFault \/ unixHandleAlive)
          /\ UNCHANGED <<unixHandleAlive, deferredReqSeq>>
     ELSE /\ unixHandleAlive' = FALSE
          /\ deferredReqSeq' = 0
          /\ resetLeakFault' = resetLeakFault
  /\ UNCHANGED <<producerSeq, consumerSeq, openChunkActive, publishedOrOpenSeq,
                 referencedBySeqs, comAlive, defaultPoolTracked, uafFault>>

Done ==
  /\ ~comAlive
  /\ ~openChunkActive
  /\ consumerSeq = producerSeq
  /\ deferredReqSeq = 0
  /\ UNCHANGED vars

Next ==
  \/ PeRecordRef
  \/ PePublishChunk
  \/ PeComFinalRelease
  \/ WorkerIngestSlot
  \/ PeDrainReadyDeferred
  \/ PeDeviceReset
  \/ Done

Spec == Init /\ [][Next]_vars

NoUnixUseAfterFree == ~uafFault
NoResetWithLiveDefaultResource == ~resetLeakFault

====
