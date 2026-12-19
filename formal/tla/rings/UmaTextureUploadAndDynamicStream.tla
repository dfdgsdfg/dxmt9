---- MODULE UmaTextureUploadAndDynamicStream ----
EXTENDS Naturals, TLC

\* Formal safety model for Tier 2 zero-copy UMA texture uploads & worker-sole Present pacing:
\*  1) In-stream UMA texture upload ring (`D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE`
\*     in `d3d9_pe_device_child_surface.cpp`, `dxmt9_direct_metal_ops.mm`): PE writes
\*     texel payload into `umaRing[slice]`, emits an in-stream blit record, and
\*     `consumerOffset` advances only after GPU completion of the CB encoding that blit.
\*  2) Disjoint slice allocation for back-to-back locks on the same subresource:
\*     a second lock before GPU completion must allocate a distinct free slice (or wait),
\*     never overwriting an in-flight GPU-readable slice.
\*  3) Worker-sole Present pacing doorbell (`wireBytes = 0`): `completedPresentOrd`
\*     advances strictly monotonically and never exceeds GPU-completed presents.

CONSTANTS
  RetireAfterGpuComplete,
  DisjointSliceOnRelock,
  WorkerOnlyPresentAdvance

ASSUME RetireAfterGpuComplete \in BOOLEAN
ASSUME DisjointSliceOnRelock \in BOOLEAN
ASSUME WorkerOnlyPresentAdvance \in BOOLEAN

MaxStep == 6
NumSlices == 2

VARIABLES
  \* Slice state: 0 = Free, 1 = PeLocked, 2 = InFlightGpu
  sliceState,
  sliceGen,
  gpuReadingSlice,
  gpuExpectedGen,
  submittedPresentOrd,
  gpuCompletedPresentOrd,
  observedPresentOrd,
  stepCount,
  umaDataRaceFault,
  activeSliceOverwriteFault,
  presentOrderingFault

vars == <<
  sliceState, sliceGen, gpuReadingSlice, gpuExpectedGen,
  submittedPresentOrd, gpuCompletedPresentOrd, observedPresentOrd,
  stepCount, umaDataRaceFault, activeSliceOverwriteFault, presentOrderingFault
>>

Init ==
  /\ sliceState = [s \in 1..NumSlices |-> 0]
  /\ sliceGen = [s \in 1..NumSlices |-> 0]
  /\ gpuReadingSlice = 0
  /\ gpuExpectedGen = 0
  /\ submittedPresentOrd = 0
  /\ gpuCompletedPresentOrd = 0
  /\ observedPresentOrd = 0
  /\ stepCount = 0
  /\ umaDataRaceFault = FALSE
  /\ activeSliceOverwriteFault = FALSE
  /\ presentOrderingFault = FALSE

TypeOK ==
  /\ sliceState \in [1..NumSlices -> 0..2]
  /\ sliceGen \in [1..NumSlices -> 0..MaxStep]
  /\ gpuReadingSlice \in 0..NumSlices
  /\ gpuExpectedGen \in 0..MaxStep
  /\ submittedPresentOrd \in 0..MaxStep
  /\ gpuCompletedPresentOrd \in 0..MaxStep
  /\ observedPresentOrd \in 0..MaxStep
  /\ stepCount \in 0..MaxStep
  /\ umaDataRaceFault \in BOOLEAN
  /\ activeSliceOverwriteFault \in BOOLEAN
  /\ presentOrderingFault \in BOOLEAN

\* PE locks a free slice (or erroneously reuses an active slice if DisjointSliceOnRelock = FALSE).
PeLockAndUnlockSlice(s) ==
  /\ stepCount < MaxStep
  /\ (sliceState[s] = 0 \/ (~DisjointSliceOnRelock /\ sliceState[s] = 2))
  /\ LET overwriting == (sliceState[s] = 2)
         nextGen == sliceGen[s] + 1
     IN
     /\ activeSliceOverwriteFault' = (activeSliceOverwriteFault \/ overwriting)
     /\ sliceState' = [sliceState EXCEPT ![s] = 1]
     /\ sliceGen' = [sliceGen EXCEPT ![s] = nextGen]
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<gpuReadingSlice, gpuExpectedGen, submittedPresentOrd,
                    gpuCompletedPresentOrd, observedPresentOrd,
                    umaDataRaceFault, presentOrderingFault>>

\* Worker encodes GPU copyFromBuffer:toTexture: for slice s.
\* If RetireAfterGpuComplete = FALSE, consumer advances immediately at encode time,
\* freeing the slice while GPU is still reading it!
WorkerEncodeBlit(s) ==
  /\ stepCount < MaxStep
  /\ sliceState[s] = 1
  /\ gpuReadingSlice = 0
  /\ gpuReadingSlice' = s
  /\ gpuExpectedGen' = sliceGen[s]
  /\ sliceState' = [sliceState EXCEPT ![s] = IF RetireAfterGpuComplete THEN 2 ELSE 0]
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<sliceGen, submittedPresentOrd, gpuCompletedPresentOrd, observedPresentOrd,
                 umaDataRaceFault, activeSliceOverwriteFault, presentOrderingFault>>

\* GPU finishes reading gpuReadingSlice: checks that its generation was not overwritten.
GpuCompleteBlit ==
  /\ gpuReadingSlice /= 0
  /\ LET s == gpuReadingSlice
         corrupted == (sliceGen[s] /= gpuExpectedGen)
     IN
     /\ umaDataRaceFault' = (umaDataRaceFault \/ corrupted)
     /\ sliceState' = [sliceState EXCEPT ![s] = 0]
     /\ gpuReadingSlice' = 0
     /\ gpuExpectedGen' = 0
     /\ UNCHANGED <<sliceGen, submittedPresentOrd, gpuCompletedPresentOrd, observedPresentOrd,
                    stepCount, activeSliceOverwriteFault, presentOrderingFault>>

SubmitPresent ==
  /\ stepCount < MaxStep
  /\ submittedPresentOrd' = submittedPresentOrd + 1
  /\ observedPresentOrd' =
       IF WorkerOnlyPresentAdvance THEN observedPresentOrd ELSE submittedPresentOrd + 1
  /\ presentOrderingFault' =
       (presentOrderingFault \/ (~WorkerOnlyPresentAdvance /\ (submittedPresentOrd + 1 > gpuCompletedPresentOrd)))
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<sliceState, sliceGen, gpuReadingSlice, gpuExpectedGen,
                 gpuCompletedPresentOrd, umaDataRaceFault, activeSliceOverwriteFault>>

WorkerCompletePresent ==
  /\ gpuCompletedPresentOrd < submittedPresentOrd
  /\ gpuCompletedPresentOrd' = gpuCompletedPresentOrd + 1
  /\ observedPresentOrd' =
       IF observedPresentOrd < gpuCompletedPresentOrd + 1
       THEN gpuCompletedPresentOrd + 1
       ELSE observedPresentOrd
  /\ UNCHANGED <<sliceState, sliceGen, gpuReadingSlice, gpuExpectedGen,
                 submittedPresentOrd, stepCount,
                 umaDataRaceFault, activeSliceOverwriteFault, presentOrderingFault>>

Done ==
  /\ stepCount = MaxStep
  /\ gpuReadingSlice = 0
  /\ gpuCompletedPresentOrd = submittedPresentOrd
  /\ UNCHANGED vars

Next ==
  \/ \E s \in 1..NumSlices : PeLockAndUnlockSlice(s)
  \/ \E s \in 1..NumSlices : WorkerEncodeBlit(s)
  \/ GpuCompleteBlit
  \/ SubmitPresent
  \/ WorkerCompletePresent
  \/ Done

Spec == Init /\ [][Next]_vars

NoUmaDataRaceFault == ~umaDataRaceFault
NoActiveSliceOverwriteFault == ~activeSliceOverwriteFault
NoPresentOrderingFault == ~presentOrderingFault /\ (observedPresentOrd <= gpuCompletedPresentOrd)

Safety ==
  /\ TypeOK
  /\ NoUmaDataRaceFault
  /\ NoActiveSliceOverwriteFault
  /\ NoPresentOrderingFault

====
