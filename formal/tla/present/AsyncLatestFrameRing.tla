---- MODULE AsyncLatestFrameRing ----
(*
 * dxmt9 Decoupled Latest-Frame Async Present Ring - TLA+ Specification
 *
 * Models the bounded HedgehogWSI-inspired latest-completed-frame ring owned by
 * Presenter (`src/dxmt9/present/dxmt9_async_present_ring.hpp`, R-BACK-6.17,
 * F-BACK-6.2).
 *
 * Slot lifecycle:
 *   Free -> Acquired -> Submitted -> ReadyLatest -> Presenting -> Free
 *                                 -> Free (on error, stale gen, or supersession)
 *
 * Bounded model constants (production uses SLOT_COUNT = 5, unbounded serial/gen):
 *   SLOT_COUNT = 3
 *   MAX_SERIAL = 4
 *   MAX_GEN    = 2
 *
 * Named fault-injection negative controls:
 *   ALLOW_RECYCLE_WHILE_PRESENTING  violates NoRecycleWhilePresenting
 *   ALLOW_STALE_SERIAL_OVERWRITE    violates LatestSerialMonotone
 *   ALLOW_STALE_GEN_PRESENT         violates GenerationMismatchNeverPresented
 *)

EXTENDS Naturals, FiniteSets

CONSTANTS
  SLOT_COUNT,
  MAX_SERIAL,
  MAX_GEN,
  ALLOW_RECYCLE_WHILE_PRESENTING,
  ALLOW_STALE_SERIAL_OVERWRITE,
  ALLOW_STALE_GEN_PRESENT

ASSUME SLOT_COUNT \in Nat /\ SLOT_COUNT >= 2
ASSUME MAX_SERIAL \in Nat /\ MAX_SERIAL >= 2
ASSUME MAX_GEN \in Nat /\ MAX_GEN >= 1
ASSUME ALLOW_RECYCLE_WHILE_PRESENTING \in BOOLEAN
ASSUME ALLOW_STALE_SERIAL_OVERWRITE \in BOOLEAN
ASSUME ALLOW_STALE_GEN_PRESENT \in BOOLEAN

Slots == 1 .. SLOT_COUNT
SlotOrNone == 0 .. SLOT_COUNT
SlotStates == {"Free", "Acquired", "Submitted", "ReadyLatest", "Presenting"}

VARIABLES
  slotState,
  slotSerial,
  slotGen,
  readySlot,
  presentingSlot,
  nextSerial,
  latestPublishedSerial,
  currentGen,
  stopped,
  everViolatedRecycle,
  everPresentedStaleGen

vars ==
  << slotState,
     slotSerial,
     slotGen,
     readySlot,
     presentingSlot,
     nextSerial,
     latestPublishedSerial,
     currentGen,
     stopped,
     everViolatedRecycle,
     everPresentedStaleGen >>

Init ==
  /\ slotState             = [s \in Slots |-> "Free"]
  /\ slotSerial            = [s \in Slots |-> 0]
  /\ slotGen               = [s \in Slots |-> 1]
  /\ readySlot             = 0
  /\ presentingSlot        = 0
  /\ nextSerial            = 1
  /\ latestPublishedSerial = 0
  /\ currentGen            = 1
  /\ stopped               = FALSE
  /\ everViolatedRecycle   = FALSE
  /\ everPresentedStaleGen = FALSE

ProducerAcquire(s) ==
  /\ ~stopped
  /\ nextSerial <= MAX_SERIAL
  /\ slotState[s] = "Free"
  /\ slotState' = [slotState EXCEPT ![s] = "Acquired"]
  /\ slotSerial' = [slotSerial EXCEPT ![s] = nextSerial]
  /\ slotGen' = [slotGen EXCEPT ![s] = currentGen]
  /\ nextSerial' = nextSerial + 1
  /\ UNCHANGED << readySlot, presentingSlot, latestPublishedSerial, currentGen,
                  stopped, everViolatedRecycle, everPresentedStaleGen >>

ProducerSubmit(s) ==
  /\ slotState[s] = "Acquired"
  /\ slotState' = [slotState EXCEPT ![s] = "Submitted"]
  /\ UNCHANGED << slotSerial, slotGen, readySlot, presentingSlot, nextSerial,
                  latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everPresentedStaleGen >>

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
  /\ UNCHANGED << slotSerial, slotGen, presentingSlot, nextSerial, currentGen,
                  stopped, everViolatedRecycle, everPresentedStaleGen >>

GpuCompleteError(s) ==
  /\ slotState[s] = "Submitted"
  /\ slotState' = [slotState EXCEPT ![s] = "Free"]
  /\ UNCHANGED << slotSerial, slotGen, readySlot, presentingSlot, nextSerial,
                  latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everPresentedStaleGen >>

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
  /\ UNCHANGED << slotSerial, slotGen, nextSerial, latestPublishedSerial,
                  currentGen, stopped, everViolatedRecycle >>

PresenterFinish ==
  /\ presentingSlot # 0
  /\ slotState' = [slotState EXCEPT ![presentingSlot] = "Free"]
  /\ presentingSlot' = 0
  /\ UNCHANGED << slotSerial, slotGen, readySlot, nextSerial,
                  latestPublishedSerial, currentGen, stopped,
                  everViolatedRecycle, everPresentedStaleGen >>

BuggyEarlyRecycle(s) ==
  /\ ALLOW_RECYCLE_WHILE_PRESENTING
  /\ presentingSlot = s
  /\ slotState[s] = "Presenting"
  /\ slotState' = [slotState EXCEPT ![s] = "Free"]
  /\ everViolatedRecycle' = TRUE
  /\ UNCHANGED << slotSerial, slotGen, readySlot, presentingSlot, nextSerial,
                  latestPublishedSerial, currentGen, stopped,
                  everPresentedStaleGen >>

ResizeBumpGen ==
  /\ ~stopped
  /\ currentGen < MAX_GEN
  /\ currentGen' = currentGen + 1
  /\ IF readySlot # 0 /\ ~ALLOW_STALE_GEN_PRESENT
     THEN
       /\ slotState' = [slotState EXCEPT ![readySlot] = "Free"]
       /\ readySlot' = 0
     ELSE
       /\ UNCHANGED << slotState, readySlot >>
  /\ UNCHANGED << slotSerial, slotGen, presentingSlot, nextSerial,
                  latestPublishedSerial, stopped, everViolatedRecycle,
                  everPresentedStaleGen >>

Stop ==
  /\ ~stopped
  /\ stopped' = TRUE
  /\ IF readySlot # 0
     THEN
       /\ slotState' = [slotState EXCEPT ![readySlot] = "Free"]
       /\ readySlot' = 0
     ELSE
       /\ UNCHANGED << slotState, readySlot >>
  /\ UNCHANGED << slotSerial, slotGen, presentingSlot, nextSerial,
                  latestPublishedSerial, currentGen, everViolatedRecycle,
                  everPresentedStaleGen >>

QuiescentDone ==
  /\ stopped \/ nextSerial > MAX_SERIAL
  /\ presentingSlot = 0
  /\ readySlot = 0
  /\ \A s \in Slots : slotState[s] \in {"Free", "Acquired"}
  /\ UNCHANGED vars

Next ==
  \/ \E s \in Slots : ProducerAcquire(s)
  \/ \E s \in Slots : ProducerSubmit(s)
  \/ \E s \in Slots : GpuCompleteOk(s)
  \/ \E s \in Slots : GpuCompleteError(s)
  \/ PresenterLatch
  \/ PresenterFinish
  \/ \E s \in Slots : BuggyEarlyRecycle(s)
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
  /\ nextSerial \in 1 .. (MAX_SERIAL + 1)
  /\ latestPublishedSerial \in 0 .. MAX_SERIAL
  /\ currentGen \in 1 .. MAX_GEN
  /\ stopped \in BOOLEAN
  /\ everViolatedRecycle \in BOOLEAN
  /\ everPresentedStaleGen \in BOOLEAN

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

NoRecycleWhilePresenting ==
  ~everViolatedRecycle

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
