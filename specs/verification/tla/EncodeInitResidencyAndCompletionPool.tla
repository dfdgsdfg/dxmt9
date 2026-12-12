---- MODULE EncodeInitResidencyAndCompletionPool ----
EXTENDS Naturals, FiniteSets

\* Formal safety model for the 3 concurrent/GPU-ordering subsystems introduced
\* in the encode/init/residency CPU-bottleneck elimination wave:
\*
\*  1) GPU MTLLoadActionClear Texture Zero-Init (`dxmt9_resource_initializer.mm`):
\*     `Initializer::initializeTextureZero` defers a GPU render-pass clear
\*     (`MTLStageFragment`) instead of CPU zero-buffer staging. Any subsequent
\*     `copyFromTexture`/`generateMipmaps` (`MTLStageBlit`) on the same CB MUST
\*     emit a `Fragment -> Blit` barrier before encoding the blit.
\*  2) Split Static/Transient Residency Locks (`dxmt9_residency_set.{hpp,mm}`):
\*     `staticSet_.mutex` and `transientSet_.mutex` are acquired independently on
\*     hot paths (`addToSet`/`removeFromSet`/`commitIfDirty`), and in canonical
\*     order (`static` before `transient`) on lifecycle ops (`init`/`shutdown`/
\*     `attach`/`detach`). Inverting lock order (`transient` -> `static`) creates
\*     an AB-BA deadlock hazard.
\*  3) Pooled POD CB Completion Slots (`Metal4Context::feedbackPool_` in
\*     `dxmt9_metal4_backend.{hpp,mm}` and `MetalDirectBackendOps::cbCompletionPool_`
\*     in `dxmt9_direct_metal_encoder.mm`):
\*     a pooled slot bit in `freeMask` is cleared on acquire and restored ONLY
\*     after GPU feedback has finished reading the slot. Reusing a slot while
\*     its previous CB is still in flight corrupts completion state.

CONSTANTS
  EnforceZeroInitFragmentToBlitBarrier,
  EnforceCanonicalResidencyLockOrder,
  EnforcePoolSlotReleaseAfterFeedback

ASSUME EnforceZeroInitFragmentToBlitBarrier \in BOOLEAN
ASSUME EnforceCanonicalResidencyLockOrder \in BOOLEAN
ASSUME EnforcePoolSlotReleaseAfterFeedback \in BOOLEAN

Slots == 1..2
MaxStep == 6

VARIABLES
  zeroClearPendingBarrier,   \* BOOLEAN: GPU MTLLoadActionClear emitted, barrier not yet placed
  slotInFlight,              \* [Slots -> BOOLEAN]: slot currently owned by an in-flight CB
  slotInFreeMask,            \* [Slots -> BOOLEAN]: bit set in lock-free freeMask
  stepCount,
  zeroInitOrderingFault,
  residencyLockOrderFault,
  prematureSlotReuseFault

vars == <<
  zeroClearPendingBarrier, slotInFlight, slotInFreeMask, stepCount,
  zeroInitOrderingFault, residencyLockOrderFault, prematureSlotReuseFault
>>

Init ==
  /\ zeroClearPendingBarrier = FALSE
  /\ slotInFlight = [s \in Slots |-> FALSE]
  /\ slotInFreeMask = [s \in Slots |-> TRUE]
  /\ stepCount = 0
  /\ zeroInitOrderingFault = FALSE
  /\ residencyLockOrderFault = FALSE
  /\ prematureSlotReuseFault = FALSE

TypeOK ==
  /\ zeroClearPendingBarrier \in BOOLEAN
  /\ slotInFlight \in [Slots -> BOOLEAN]
  /\ slotInFreeMask \in [Slots -> BOOLEAN]
  /\ stepCount \in 0..MaxStep
  /\ zeroInitOrderingFault \in BOOLEAN
  /\ residencyLockOrderFault \in BOOLEAN
  /\ prematureSlotReuseFault \in BOOLEAN

\* 1) Emit GPU MTLLoadActionClear zero-init render pass in Initializer CB.
EmitGpuZeroInitClear ==
  /\ stepCount < MaxStep
  /\ zeroClearPendingBarrier' = TRUE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<slotInFlight, slotInFreeMask, zeroInitOrderingFault,
                 residencyLockOrderFault, prematureSlotReuseFault>>

\* 1b) Subsequent blit/upload/genMipmaps in the same Initializer CB.
EmitSubsequentBlit ==
  /\ stepCount < MaxStep
  /\ LET emittedBarrier == IF EnforceZeroInitFragmentToBlitBarrier THEN TRUE ELSE FALSE
         bad == zeroClearPendingBarrier /\ ~emittedBarrier
     IN
     /\ zeroClearPendingBarrier' = FALSE
     /\ zeroInitOrderingFault' = (zeroInitOrderingFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<slotInFlight, slotInFreeMask, residencyLockOrderFault,
                    prematureSlotReuseFault>>

\* 2) Lifecycle op acquiring both residency set locks (canonical: static -> transient).
ResidencyLifecycleDualLock ==
  /\ stepCount < MaxStep
  /\ LET canonicalOrder == IF EnforceCanonicalResidencyLockOrder THEN TRUE ELSE FALSE
         bad == ~canonicalOrder
     IN
     /\ residencyLockOrderFault' = (residencyLockOrderFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<zeroClearPendingBarrier, slotInFlight, slotInFreeMask,
                    zeroInitOrderingFault, prematureSlotReuseFault>>

\* 3a) Acquire a pooled completion slot for a new CB commit.
AcquirePooledSlot(s) ==
  /\ stepCount < MaxStep
  /\ slotInFreeMask[s] = TRUE
  /\ LET bad == slotInFlight[s]
     IN
     /\ slotInFreeMask' = [slotInFreeMask EXCEPT ![s] = FALSE]
     /\ slotInFlight' = [slotInFlight EXCEPT ![s] = TRUE]
     /\ prematureSlotReuseFault' = (prematureSlotReuseFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<zeroClearPendingBarrier, zeroInitOrderingFault, residencyLockOrderFault>>

\* 3b) Return slot to freeMask (safe only when feedback completed; broken premise returns early).
ReleasePooledSlot(s) ==
  /\ stepCount < MaxStep
  /\ slotInFlight[s] = TRUE
  /\ slotInFreeMask[s] = FALSE
  /\ LET gpuFeedbackDone == IF EnforcePoolSlotReleaseAfterFeedback THEN TRUE ELSE FALSE
     IN
     /\ slotInFreeMask' = [slotInFreeMask EXCEPT ![s] = TRUE]
     /\ slotInFlight' = [slotInFlight EXCEPT ![s] = ~gpuFeedbackDone]
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<zeroClearPendingBarrier, zeroInitOrderingFault, residencyLockOrderFault,
                    prematureSlotReuseFault>>

Done ==
  /\ stepCount >= MaxStep
  /\ UNCHANGED vars

Next ==
  \/ EmitGpuZeroInitClear
  \/ EmitSubsequentBlit
  \/ ResidencyLifecycleDualLock
  \/ (\E s \in Slots : AcquirePooledSlot(s))
  \/ (\E s \in Slots : ReleasePooledSlot(s))
  \/ Done

Spec == Init /\ [][Next]_vars

NoZeroInitOrderingHazard == ~zeroInitOrderingFault
NoResidencySplitLockDeadlock == ~residencyLockOrderFault
NoPrematureCompletionSlotReuse == ~prematureSlotReuseFault

====
