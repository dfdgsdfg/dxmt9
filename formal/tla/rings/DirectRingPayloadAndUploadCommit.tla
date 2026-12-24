---- MODULE DirectRingPayloadAndUploadCommit ----
EXTENDS Naturals, Sequences, TLC

CONSTANTS
  AllowWriteActiveSlot,
  AllowAdvanceUploadBeforeCopy

SlotIds == {0, 1}
SliceIds == {1, 2}
MaxSeq == 4

VARIABLES
  cmdState,
  cmdUploadSlice,
  uploadState,
  uploadHasDiscard,
  uploadRotationApplied,
  backingVer,
  capturedVer,
  peAttachedSlot,
  producerSeq,
  consumerSeq,
  uploadProducerIdx,
  uploadConsumerIdx,
  encodeDoneForSlot,
  slotOccupants

vars == <<
  cmdState, cmdUploadSlice, uploadState, uploadHasDiscard,
  uploadRotationApplied, backingVer, capturedVer, peAttachedSlot,
  producerSeq, consumerSeq, uploadProducerIdx, uploadConsumerIdx,
  encodeDoneForSlot, slotOccupants
>>

Init ==
  /\ cmdState = [s \in SlotIds |-> "Free"]
  /\ cmdUploadSlice = [s \in SlotIds |-> 0]
  /\ uploadState = [u \in SliceIds |-> "Free"]
  /\ uploadHasDiscard = [u \in SliceIds |-> FALSE]
  /\ uploadRotationApplied = [u \in SliceIds |-> FALSE]
  /\ backingVer = 0
  /\ capturedVer = [s \in SlotIds |-> 0]
  /\ peAttachedSlot = 2
  /\ producerSeq = 0
  /\ consumerSeq = 0
  /\ uploadProducerIdx = 1
  /\ uploadConsumerIdx = 1
  /\ encodeDoneForSlot = [s \in SlotIds |-> TRUE]
  /\ slotOccupants = [s \in SlotIds |-> 0]

PeAttachSlot ==
  /\ peAttachedSlot = 2
  /\ producerSeq < MaxSeq
  /\ LET slot == producerSeq % 2
     IN \/ /\ cmdState[slot] = "Free"
           /\ cmdState' = [cmdState EXCEPT ![slot] = "Recording"]
           /\ peAttachedSlot' = slot
           /\ encodeDoneForSlot' = [encodeDoneForSlot EXCEPT ![slot] = FALSE]
           /\ slotOccupants' = [slotOccupants EXCEPT ![slot] = @ + 1]
           /\ UNCHANGED <<cmdUploadSlice, uploadState, uploadHasDiscard,
                          uploadRotationApplied, backingVer, capturedVer,
                          producerSeq, consumerSeq, uploadProducerIdx,
                          uploadConsumerIdx>>
        \/ /\ AllowWriteActiveSlot
           /\ cmdState[slot] # "Free"
           /\ slotOccupants[slot] < 2
           /\ cmdState' = [cmdState EXCEPT ![slot] = "Recording"]
           /\ peAttachedSlot' = slot
           /\ encodeDoneForSlot' = [encodeDoneForSlot EXCEPT ![slot] = FALSE]
           /\ slotOccupants' = [slotOccupants EXCEPT ![slot] = @ + 1]
           /\ UNCHANGED <<cmdUploadSlice, uploadState, uploadHasDiscard,
                          uploadRotationApplied, backingVer, capturedVer,
                          producerSeq, consumerSeq, uploadProducerIdx,
                          uploadConsumerIdx>>

PeStageUploadAndEmbed ==
  /\ peAttachedSlot \in SlotIds
  /\ cmdUploadSlice[peAttachedSlot] = 0
  /\ uploadProducerIdx \in SliceIds
  /\ uploadState[uploadProducerIdx] = "Free"
  /\ \E isDiscard \in BOOLEAN :
       /\ uploadState' = [uploadState EXCEPT ![uploadProducerIdx] = "Committed"]
       /\ uploadHasDiscard' = [uploadHasDiscard EXCEPT ![uploadProducerIdx] = isDiscard]
       /\ uploadRotationApplied' = [uploadRotationApplied EXCEPT ![uploadProducerIdx] = FALSE]
       /\ cmdUploadSlice' = [cmdUploadSlice EXCEPT ![peAttachedSlot] = uploadProducerIdx]
       /\ uploadProducerIdx' = uploadProducerIdx + 1
  /\ UNCHANGED <<cmdState, backingVer, capturedVer, peAttachedSlot,
                 producerSeq, consumerSeq, uploadConsumerIdx,
                 encodeDoneForSlot, slotOccupants>>

PeSubmitAttachedSlot ==
  /\ peAttachedSlot \in SlotIds
  /\ cmdState[peAttachedSlot] = "Recording"
  /\ cmdState' = [cmdState EXCEPT ![peAttachedSlot] = "Submitted"]
  /\ peAttachedSlot' = 2
  /\ producerSeq' = producerSeq + 1
  /\ UNCHANGED <<cmdUploadSlice, uploadState, uploadHasDiscard,
                 uploadRotationApplied, backingVer, capturedVer,
                 consumerSeq, uploadProducerIdx, uploadConsumerIdx,
                 encodeDoneForSlot, slotOccupants>>

UnixIngestNextSlot ==
  /\ consumerSeq < producerSeq
  /\ LET slot == consumerSeq % 2
         slice == cmdUploadSlice[slot]
     IN /\ cmdState[slot] = "Submitted"
        /\ cmdState' = [cmdState EXCEPT ![slot] = "InFlight"]
        /\ consumerSeq' = consumerSeq + 1
        /\ IF slice \in SliceIds /\ uploadHasDiscard[slice]
           THEN /\ backingVer' = backingVer + 1
                /\ uploadRotationApplied' = [uploadRotationApplied EXCEPT ![slice] = TRUE]
                /\ capturedVer' = [capturedVer EXCEPT ![slot] = backingVer + 1]
           ELSE /\ capturedVer' = [capturedVer EXCEPT ![slot] = backingVer]
                /\ UNCHANGED <<backingVer, uploadRotationApplied>>
  /\ UNCHANGED <<cmdUploadSlice, uploadState, uploadHasDiscard, peAttachedSlot,
                 producerSeq, uploadProducerIdx, uploadConsumerIdx,
                 encodeDoneForSlot, slotOccupants>>

WorkerExecuteCopyAndDraw ==
  /\ \E slot \in SlotIds :
       /\ cmdState[slot] = "InFlight"
       /\ ~encodeDoneForSlot[slot]
       /\ LET slice == cmdUploadSlice[slot]
          IN IF slice \in SliceIds
             THEN /\ uploadState[slice] = "Committed"
                  /\ uploadState' = [uploadState EXCEPT ![slice] = "Copied"]
             ELSE UNCHANGED uploadState
       /\ encodeDoneForSlot' = [encodeDoneForSlot EXCEPT ![slot] = TRUE]
  /\ UNCHANGED <<cmdState, cmdUploadSlice, uploadHasDiscard,
                 uploadRotationApplied, backingVer, capturedVer, peAttachedSlot,
                 producerSeq, consumerSeq, uploadProducerIdx, uploadConsumerIdx,
                 slotOccupants>>

WorkerAdvanceUploadConsumer ==
  /\ uploadConsumerIdx \in SliceIds
  /\ \/ /\ uploadState[uploadConsumerIdx] = "Copied"
        /\ uploadState' = [uploadState EXCEPT ![uploadConsumerIdx] = "Consumed"]
        /\ uploadConsumerIdx' = uploadConsumerIdx + 1
     \/ /\ AllowAdvanceUploadBeforeCopy
        /\ uploadState[uploadConsumerIdx] = "Committed"
        /\ uploadState' = [uploadState EXCEPT ![uploadConsumerIdx] = "Consumed"]
        /\ uploadConsumerIdx' = uploadConsumerIdx + 1
  /\ UNCHANGED <<cmdState, cmdUploadSlice, uploadHasDiscard,
                 uploadRotationApplied, backingVer, capturedVer, peAttachedSlot,
                 producerSeq, consumerSeq, uploadProducerIdx,
                 encodeDoneForSlot, slotOccupants>>

WorkerReleaseCommandSlot ==
  /\ \E slot \in SlotIds :
       /\ cmdState[slot] = "InFlight"
       /\ encodeDoneForSlot[slot]
       /\ LET slice == cmdUploadSlice[slot]
          IN (IF slice = 0 THEN TRUE ELSE uploadState[slice] \in {"Copied", "Consumed"})
       /\ cmdState' = [cmdState EXCEPT ![slot] = "Free"]
       /\ cmdUploadSlice' = [cmdUploadSlice EXCEPT ![slot] = 0]
       /\ slotOccupants' = [slotOccupants EXCEPT ![slot] = IF @ > 0 THEN @ - 1 ELSE 0]
  /\ UNCHANGED <<uploadState, uploadHasDiscard, uploadRotationApplied,
                 backingVer, capturedVer, peAttachedSlot, producerSeq,
                 consumerSeq, uploadProducerIdx, uploadConsumerIdx,
                 encodeDoneForSlot>>

Next ==
  \/ PeAttachSlot
  \/ PeStageUploadAndEmbed
  \/ PeSubmitAttachedSlot
  \/ UnixIngestNextSlot
  \/ WorkerExecuteCopyAndDraw
  \/ WorkerAdvanceUploadConsumer
  \/ WorkerReleaseCommandSlot

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ \A s \in SlotIds : cmdState[s] \in {"Free", "Recording", "Submitted", "InFlight"}
  /\ \A u \in SliceIds : uploadState[u] \in {"Free", "Committed", "Copied", "Consumed"}
  /\ producerSeq <= MaxSeq
  /\ consumerSeq <= producerSeq

NoOverwriteActiveDirectSlot ==
  \A s \in SlotIds : slotOccupants[s] <= 1

NoOverwriteUnreadUploadSlice ==
  \A u \in SliceIds :
    uploadState[u] = "Consumed" =>
      \A s \in SlotIds : cmdUploadSlice[s] = u => encodeDoneForSlot[s]

DrawSeesCommittedUploadAndRotation ==
  \A s \in SlotIds :
    (cmdState[s] = "InFlight" /\ encodeDoneForSlot[s] /\ cmdUploadSlice[s] \in SliceIds) =>
      LET u == cmdUploadSlice[s]
      IN /\ uploadState[u] \in {"Copied", "Consumed"}
         /\ (uploadHasDiscard[u] => (uploadRotationApplied[u] /\ capturedVer[s] > 0))

MonotonicUploadConsumer ==
  \A u \in SliceIds :
    (u < uploadConsumerIdx) => uploadState[u] = "Consumed"

====
