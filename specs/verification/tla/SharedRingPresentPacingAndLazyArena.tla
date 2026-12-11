---- MODULE SharedRingPresentPacingAndLazyArena ----
EXTENDS Naturals

(*
 * Bounded formal safety model for Cycle 2 PE/Unix shared-ring transport fixes:
 *   1. `D9C_SHARED_COMMAND_RING_DOORBELL_PACE_PRESENT` (`wireBytes = 2u`)
 *      publishing `producerPresentOrdinal` so PE paces within `MaxLatency`
 *      frames without locking `sharedCommandIngestMutex` or overflowing the
 *      bounded shared command ring (`d3d9_pe_device_recorder.cpp`,
 *      `device_c_direct_wire_ingress.cpp`).
 *   2. Sequence-tracked UMA texture upload flushing (`lastUmaUploadSeq_` vs
 *      `completedProducerSeq`, `d3d9_pe_device_child_surface.cpp`).
 *   3. Versioned-backing snapshot filter (`D9CBuffer::mayHaveVersionedBacking`).
 *
 * Broken-premise flags (all FALSE in safety cfg):
 *   - AllowZeroWireBytesPace: send `wireBytes=0` (drops presentOrdinal) so PE
 *     races past `MaxLatency` frames ahead of GPU.
 *   - AllowSkipPendingUmaFlush: clear `hasPendingUmaUpload` even when
 *     `completedSeq < lastUmaUploadSeq`.
 *   - AllowSkipVersionedSnapshot: skip buffer snapshot capture for a dynamic or
 *     managed versioned buffer.
 *)

CONSTANTS
  MaxLatency,
  MaxPresents,
  AllowZeroWireBytesPace,
  AllowSkipPendingUmaFlush,
  AllowSkipVersionedSnapshot

ASSUME
  /\ MaxLatency \in 2..2
  /\ MaxPresents \in 4..4
  /\ AllowZeroWireBytesPace \in BOOLEAN
  /\ AllowSkipPendingUmaFlush \in BOOLEAN
  /\ AllowSkipVersionedSnapshot \in BOOLEAN

VARIABLES
  pePresentOrd,         \* 0..MaxPresents
  gpuPresentOrd,        \* 0..MaxPresents
  producerSeq,          \* 0..MaxPresents
  completedSeq,         \* 0..MaxPresents
  umaPendingSeq,        \* 0..MaxPresents (0 = none pending)
  faultLatencyOverflow, \* TRUE if pePresentOrd - gpuPresentOrd > MaxLatency
  faultUmaHazard,       \* TRUE if CPU lock skipped flush while UMA upload uncompleted
  faultMissedSnapshot   \* TRUE if versioned buffer skipped backing snapshot

vars == <<pePresentOrd, gpuPresentOrd, producerSeq, completedSeq,
          umaPendingSeq, faultLatencyOverflow, faultUmaHazard, faultMissedSnapshot>>

Init ==
  /\ pePresentOrd = 0
  /\ gpuPresentOrd = 0
  /\ producerSeq = 0
  /\ completedSeq = 0
  /\ umaPendingSeq = 0
  /\ faultLatencyOverflow = FALSE
  /\ faultUmaHazard = FALSE
  /\ faultMissedSnapshot = FALSE

EmitUmaTextureUpload ==
  /\ umaPendingSeq = 0
  /\ producerSeq < MaxPresents
  /\ umaPendingSeq' = producerSeq + 1
  /\ UNCHANGED <<pePresentOrd, gpuPresentOrd, producerSeq, completedSeq,
                 faultLatencyOverflow, faultUmaHazard, faultMissedSnapshot>>

CpuPartialLockTexture ==
  /\ umaPendingSeq > 0
  /\ LET alreadyRetired == completedSeq >= umaPendingSeq
         skipFlush == alreadyRetired \/ AllowSkipPendingUmaFlush
     IN /\ IF skipFlush
           THEN /\ umaPendingSeq' = 0
                /\ faultUmaHazard' = (faultUmaHazard \/ ~alreadyRetired)
           ELSE /\ umaPendingSeq' = 0
                /\ faultUmaHazard' = faultUmaHazard
        /\ UNCHANGED <<pePresentOrd, gpuPresentOrd, producerSeq, completedSeq,
                       faultLatencyOverflow, faultMissedSnapshot>>

PublishPresentChunk ==
  /\ pePresentOrd < MaxPresents
  /\ producerSeq < MaxPresents
  /\ LET nextOrd == pePresentOrd + 1
         targetOrd == IF nextOrd > MaxLatency THEN nextOrd - MaxLatency ELSE 0
         withinLatency == gpuPresentOrd >= targetOrd
         paced == withinLatency \/ ~AllowZeroWireBytesPace
         nextGpuOrd == IF ~withinLatency /\ ~AllowZeroWireBytesPace THEN targetOrd ELSE gpuPresentOrd
         nextCompleted == IF nextGpuOrd > completedSeq THEN nextGpuOrd ELSE completedSeq
     IN /\ pePresentOrd' = nextOrd
        /\ producerSeq' = producerSeq + 1
        /\ gpuPresentOrd' = nextGpuOrd
        /\ completedSeq' = nextCompleted
        /\ faultLatencyOverflow' = (faultLatencyOverflow \/ (nextOrd - nextGpuOrd > MaxLatency))
        /\ UNCHANGED <<umaPendingSeq, faultUmaHazard, faultMissedSnapshot>>

GpuCompleteFrame ==
  /\ gpuPresentOrd < pePresentOrd
  /\ gpuPresentOrd' = gpuPresentOrd + 1
  /\ completedSeq' = IF gpuPresentOrd + 1 > completedSeq THEN gpuPresentOrd + 1 ELSE completedSeq
  /\ UNCHANGED <<pePresentOrd, producerSeq, umaPendingSeq,
                 faultLatencyOverflow, faultUmaHazard, faultMissedSnapshot>>

CaptureBufferBacking(isVersioned) ==
  /\ isVersioned \in BOOLEAN
  /\ LET captured == IF isVersioned THEN ~AllowSkipVersionedSnapshot ELSE FALSE
     IN /\ faultMissedSnapshot' = (faultMissedSnapshot \/ (isVersioned /\ ~captured))
        /\ UNCHANGED <<pePresentOrd, gpuPresentOrd, producerSeq, completedSeq,
                       umaPendingSeq, faultLatencyOverflow, faultUmaHazard>>

Idle == UNCHANGED vars

Next ==
  \/ EmitUmaTextureUpload
  \/ CpuPartialLockTexture
  \/ PublishPresentChunk
  \/ GpuCompleteFrame
  \/ \E v \in BOOLEAN : CaptureBufferBacking(v)
  \/ Idle

Spec == Init /\ [][Next]_vars

NoPacingUmaOrSnapshotFault ==
  /\ ~faultLatencyOverflow
  /\ ~faultUmaHazard
  /\ ~faultMissedSnapshot
  /\ (pePresentOrd - gpuPresentOrd <= MaxLatency)

====
