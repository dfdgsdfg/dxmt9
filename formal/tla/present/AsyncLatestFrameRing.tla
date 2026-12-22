---- MODULE AsyncLatestFrameRing ----
(*
 * dxmt9 Decoupled Latest-Frame Async Present Ring - TLA+ Specification
 *
 * Models the bounded HedgehogWSI-inspired latest-completed-frame ring owned by
 * Presenter (`src/dxmt9/present/dxmt9_async_present_ring.hpp`, R-BACK-6.17,
 * R-BACK-6.19, F-BACK-6.2, F-BACK-6.5).
 *
 * Slot lifecycle:
 *   Free -> Acquired -> Submitted -> ReadyLatest -> Presenting -> Free
 *                                                             -> PrevAnchor -> Free (when ANCHOR_PIN_ENABLED)
 *                                 -> Free (on error, stale gen, or supersession)
 *
 * Bounded model constants (production uses SLOT_COUNT = 5, unbounded serial/gen):
 *   SLOT_COUNT = 3 (single-slot) / 4 (anchor-pin)
 *   MAX_SERIAL = 4
 *   MAX_GEN    = 2
 *
 * Named fault-injection negative controls:
 *   ALLOW_RECYCLE_WHILE_PRESENTING  violates NoRecycleWhilePresenting
 *   ALLOW_STALE_SERIAL_OVERWRITE    violates LatestSerialMonotone
 *   ALLOW_STALE_GEN_PRESENT         violates GenerationMismatchNeverPresented
 *   ALLOW_RECYCLE_ANCHOR            violates NoRecycleWhileAnchor
 *)

EXTENDS Naturals, FiniteSets

CONSTANTS
  SLOT_COUNT,
  MAX_SERIAL,
  MAX_GEN,
  ANCHOR_PIN_ENABLED,
  ALLOW_RECYCLE_WHILE_PRESENTING,
  ALLOW_STALE_SERIAL_OVERWRITE,
  ALLOW_STALE_GEN_PRESENT,
  ALLOW_RECYCLE_ANCHOR

ASSUME SLOT_COUNT \in Nat /\ SLOT_COUNT >= 2
ASSUME MAX_SERIAL \in Nat /\ MAX_SERIAL >= 2
ASSUME MAX_GEN \in Nat /\ MAX_GEN >= 1
ASSUME ANCHOR_PIN_ENABLED \in BOOLEAN
ASSUME ALLOW_RECYCLE_WHILE_PRESENTING \in BOOLEAN
ASSUME ALLOW_STALE_SERIAL_OVERWRITE \in BOOLEAN
ASSUME ALLOW_STALE_GEN_PRESENT \in BOOLEAN
ASSUME ALLOW_RECYCLE_ANCHOR \in BOOLEAN

Slots == 1 .. SLOT_COUNT
SlotOrNone == 0 .. SLOT_COUNT
SlotStates == {"Free", "Acquired", "Submitted", "ReadyLatest", "Presenting", "PrevAnchor"}

VARIABLES
  slotState,
  slotSerial,
  slotGen,
  readySlot,
  presentingSlot,
  prevAnchorSlot,
  nextSerial,
  latestPublishedSerial,
  currentGen,
  stopped,
  everViolatedRecycle,
  everPresentedStaleGen,
  everViolatedAnchorRecycle

vars ==
  << slotState,
     slotSerial,
     slotGen,
     readySlot,
     presentingSlot,
     prevAnchorSlot,
     nextSerial,
     latestPublishedSerial,
     currentGen,
     stopped,
     everViolatedRecycle,
     everPresentedStaleGen,
     everViolatedAnchorRecycle >>

Init ==
  /\ slotState                 = [s \in Slots |-> "Free"]
  /\ slotSerial                = [s \in Slots |-> 0]
  /\ slotGen                   = [s \in Slots |-> 1]
  /\ readySlot                 = 0
  /\ presentingSlot            = 0
  /\ prevAnchorSlot            = 0
  /\ nextSerial                = 1
  /\ latestPublishedSerial     = 0
  /\ currentGen                = 1
  /\ stopped                   = FALSE
  /\ everViolatedRecycle       = FALSE
  /\ everPresentedStaleGen     = FALSE
  /\ everViolatedAnchorRecycle = FALSE

ProducerAcquire(s) ==
  /\ ~stopped
  /\ nextSerial <= MAX_SERIAL
  /\ slotState[s] = "Free"
  /\ slotState' = [slotState EXCEPT ![s] = "Acquired"]
  /\ slotSerial' = [slotSerial EXCEPT ![s] = nextSerial]
  /\ slotGen' = [slotGen EXCEPT ![s] = currentGen]
  /\ nextSerial' = nextSerial + 1
  /\ UNCHANGED << readySlot, presentingSlot, prevAnchorSlot, latestPublishedSerial,
                  currentGen, stopped, everViolatedRecycle, everPresentedStaleGen,
                  everViolatedAnchorRecycle >>

ProducerSubmit(s) ==
  /\ slotState[s] = "Acquired"
  /\ slotState' = [slotState EXCEPT ![s] = "Submitted"]
  /\ UNCHANGED << slotSerial, slotGen, readySlot, presentingSlot, prevAnchorSlot,
                  nextSerial, latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everPresentedStaleGen,
                  everViolatedAnchorRecycle >>

GpuCompleteOk(s) ==
  /\ slotState[s] = "Submitted"
  /\ IF ~stopped
        /\ slotGen[s] = currentGen
        /\ (slotSerial[s] > latestPublishedSerial \/ ALLOW_STALE_SERIAL_OVERWRITE)
     THEN
       /\ slotState' =
            IF readySlot # 0 /\ readySlot # s
            THEN [slotState EXCEPT ![readySlot] = "Free", ![s] = "ReadyLatest"]
            ELSE [slotState EXCEPT ![s] = "ReadyLatest"]
       /\ readySlot' = s
       /\ latestPublishedSerial' =
            IF slotSerial[s] > latestPublishedSerial
            THEN slotSerial[s]
            ELSE latestPublishedSerial
     ELSE
       /\ slotState' = [slotState EXCEPT ![s] = "Free"]
       /\ UNCHANGED << readySlot, latestPublishedSerial >>
  /\ UNCHANGED << slotSerial, slotGen, presentingSlot, prevAnchorSlot, nextSerial,
                  currentGen, stopped, everViolatedRecycle, everPresentedStaleGen,
                  everViolatedAnchorRecycle >>

GpuCompleteError(s) ==
  /\ slotState[s] = "Submitted"
  /\ slotState' = [slotState EXCEPT ![s] = "Free"]
  /\ UNCHANGED << slotSerial, slotGen, readySlot, presentingSlot, prevAnchorSlot,
                  nextSerial, latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everPresentedStaleGen,
                  everViolatedAnchorRecycle >>

PresenterLatch ==
  /\ presentingSlot = 0
  /\ readySlot # 0
  /\ (~stopped \/ ALLOW_STALE_GEN_PRESENT)
  /\ IF slotGen[readySlot] = currentGen \/ ALLOW_STALE_GEN_PRESENT
     THEN
       /\ slotState' = [slotState EXCEPT ![readySlot] = "Presenting"]
       /\ presentingSlot' = readySlot
       /\ readySlot' = 0
       /\ everPresentedStaleGen' =
            (everPresentedStaleGen \/ (slotGen[readySlot] # currentGen))
     ELSE
       /\ slotState' = [slotState EXCEPT ![readySlot] = "Free"]
       /\ readySlot' = 0
       /\ UNCHANGED << presentingSlot, everPresentedStaleGen >>
  /\ UNCHANGED << slotSerial, slotGen, prevAnchorSlot, nextSerial,
                  latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everViolatedAnchorRecycle >>

PresenterFinish ==
  /\ presentingSlot # 0
  /\ IF ANCHOR_PIN_ENABLED /\ ~stopped /\ slotGen[presentingSlot] = currentGen
     THEN
       /\ slotState' =
            IF prevAnchorSlot # 0 /\ prevAnchorSlot # presentingSlot
            THEN [slotState EXCEPT ![prevAnchorSlot] = "Free",
                                   ![presentingSlot] = "PrevAnchor"]
            ELSE [slotState EXCEPT ![presentingSlot] = "PrevAnchor"]
       /\ prevAnchorSlot' = presentingSlot
       /\ presentingSlot' = 0
     ELSE
       /\ slotState' = [slotState EXCEPT ![presentingSlot] = "Free"]
       /\ presentingSlot' = 0
       /\ UNCHANGED prevAnchorSlot
  /\ UNCHANGED << slotSerial, slotGen, readySlot, nextSerial,
                  latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everPresentedStaleGen,
                  everViolatedAnchorRecycle >>

BuggyEarlyRecycle(s) ==
  /\ ALLOW_RECYCLE_WHILE_PRESENTING
  /\ presentingSlot = s
  /\ slotState[s] = "Presenting"
  /\ slotState' = [slotState EXCEPT ![s] = "Free"]
  /\ everViolatedRecycle' = TRUE
  /\ UNCHANGED << slotSerial, slotGen, readySlot, presentingSlot, prevAnchorSlot,
                  nextSerial, latestPublishedSerial, currentGen, stopped,
                  everPresentedStaleGen, everViolatedAnchorRecycle >>

BuggyRecycleAnchor(s) ==
  /\ ALLOW_RECYCLE_ANCHOR
  /\ prevAnchorSlot = s
  /\ slotState[s] = "PrevAnchor"
  /\ slotState' = [slotState EXCEPT ![s] = "Free"]
  /\ everViolatedAnchorRecycle' = TRUE
  /\ UNCHANGED << slotSerial, slotGen, readySlot, presentingSlot, prevAnchorSlot,
                  nextSerial, latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everPresentedStaleGen >>

ResizeBumpGen ==
  /\ ~stopped
  /\ currentGen < MAX_GEN
  /\ currentGen' = currentGen + 1
  /\ LET retireReady == readySlot # 0 /\ ~ALLOW_STALE_GEN_PRESENT
         retireAnchor == prevAnchorSlot # 0
     IN
       /\ slotState' =
            [s \in Slots |->
              IF (retireReady /\ s = readySlot) \/ (retireAnchor /\ s = prevAnchorSlot)
              THEN "Free"
              ELSE slotState[s]]
       /\ readySlot' = IF retireReady THEN 0 ELSE readySlot
       /\ prevAnchorSlot' = IF retireAnchor THEN 0 ELSE prevAnchorSlot
  /\ UNCHANGED << slotSerial, slotGen, presentingSlot, nextSerial,
                  latestPublishedSerial, stopped, everViolatedRecycle,
                  everPresentedStaleGen, everViolatedAnchorRecycle >>

Stop ==
  /\ ~stopped
  /\ stopped' = TRUE
  /\ slotState' =
       [s \in Slots |->
         IF (readySlot # 0 /\ s = readySlot) \/ (prevAnchorSlot # 0 /\ s = prevAnchorSlot)
         THEN "Free"
         ELSE slotState[s]]
  /\ readySlot' = 0
  /\ prevAnchorSlot' = 0
  /\ UNCHANGED << slotSerial, slotGen, presentingSlot, nextSerial,
                  latestPublishedSerial, currentGen, everViolatedRecycle,
                  everPresentedStaleGen, everViolatedAnchorRecycle >>

QuiescentDone ==
  /\ stopped \/ nextSerial > MAX_SERIAL
  /\ presentingSlot = 0
  /\ readySlot = 0
  /\ stopped => prevAnchorSlot = 0
  /\ \A s \in Slots : slotState[s] \in {"Free", "Acquired", "PrevAnchor"}
  /\ UNCHANGED vars

Next ==
  \/ \E s \in Slots : ProducerAcquire(s)
  \/ \E s \in Slots : ProducerSubmit(s)
  \/ \E s \in Slots : GpuCompleteOk(s)
  \/ \E s \in Slots : GpuCompleteError(s)
  \/ PresenterLatch
  \/ PresenterFinish
  \/ \E s \in Slots : BuggyEarlyRecycle(s)
  \/ \E s \in Slots : BuggyRecycleAnchor(s)
  \/ ResizeBumpGen
  \/ Stop
  \/ QuiescentDone

Spec == Init /\ [][Next]_vars

ProgressSpec ==
  /\ Spec
  /\ \A s \in Slots : WF_vars(ProducerSubmit(s))
  /\ \A s \in Slots : WF_vars(GpuCompleteOk(s))
  /\ \A s \in Slots : WF_vars(GpuCompleteError(s))
  /\ WF_vars(PresenterLatch)
  /\ WF_vars(PresenterFinish)

TypeOK ==
  /\ slotState \in [Slots -> SlotStates]
  /\ slotSerial \in [Slots -> 0 .. MAX_SERIAL]
  /\ slotGen \in [Slots -> 1 .. MAX_GEN]
  /\ readySlot \in SlotOrNone
  /\ presentingSlot \in SlotOrNone
  /\ prevAnchorSlot \in SlotOrNone
  /\ nextSerial \in 1 .. (MAX_SERIAL + 1)
  /\ latestPublishedSerial \in 0 .. MAX_SERIAL
  /\ currentGen \in 1 .. MAX_GEN
  /\ stopped \in BOOLEAN
  /\ everViolatedRecycle \in BOOLEAN
  /\ everPresentedStaleGen \in BOOLEAN
  /\ everViolatedAnchorRecycle \in BOOLEAN

SinglePresentingSlot ==
  /\ Cardinality({s \in Slots : slotState[s] = "Presenting"}) <= 1
  /\ IF presentingSlot = 0
     THEN \A s \in Slots : slotState[s] # "Presenting"
     ELSE slotState[presentingSlot] = "Presenting" \/ everViolatedRecycle

SingleReadySlot ==
  /\ Cardinality({s \in Slots : slotState[s] = "ReadyLatest"}) <= 1
  /\ IF readySlot = 0
     THEN \A s \in Slots : slotState[s] # "ReadyLatest"
     ELSE slotState[readySlot] = "ReadyLatest"

SinglePrevAnchorSlot ==
  /\ Cardinality({s \in Slots : slotState[s] = "PrevAnchor"}) <= 1
  /\ IF prevAnchorSlot = 0
     THEN \A s \in Slots : slotState[s] # "PrevAnchor"
     ELSE slotState[prevAnchorSlot] = "PrevAnchor" \/ everViolatedAnchorRecycle

NoRecycleWhilePresenting ==
  ~everViolatedRecycle

NoRecycleWhileAnchor ==
  ~everViolatedAnchorRecycle

AnchorDistinctFromPresentingAndReady ==
  prevAnchorSlot # 0 => (prevAnchorSlot # presentingSlot /\ prevAnchorSlot # readySlot)

AnchorStrictlyPrecedesReady ==
  (prevAnchorSlot # 0 /\ readySlot # 0) =>
    (slotSerial[prevAnchorSlot] < slotSerial[readySlot] /\
     slotGen[prevAnchorSlot] = slotGen[readySlot])

AnchorClearedOnStop ==
  stopped => prevAnchorSlot = 0

LatestSerialMonotone ==
  readySlot # 0 => slotSerial[readySlot] >= latestPublishedSerial

GenerationMismatchNeverPresented ==
  ~everPresentedStaleGen

NoLostSlots ==
  \A s \in Slots : slotState[s] \in SlotStates

SubmittedEventuallyResolves ==
  \A s \in Slots : (slotState[s] = "Submitted") ~> (slotState[s] # "Submitted")

PresentingEventuallyFinishes ==
  (presentingSlot # 0) ~> (presentingSlot = 0)

ReadyEventuallyConsumedOrRetired ==
  (readySlot # 0) ~> (readySlot = 0)

====
