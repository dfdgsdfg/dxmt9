---- MODULE PeDrawRingPayloadCommit ----
EXTENDS Naturals

\* Bounded temporal safety & liveness model for F-REC-1.5:
\* appendDrawRecordFast RingPayload (.textnv) vs. Commit (.text) separation.
\*
\* Producer stages UMA/UP payload inside .textnv without publishing any atomic
\* cursor, serializes the draw record in .textnv, then either release-publishes
\* producerCursor strictly after admission or rolls writeCursor back to
\* savedCursor on failure/retry.
\*
\* Negative controls inject:
\*   1. PublishBeforeAdmit: advances publishedCursor during UMA staging.
\*   2. SkipUmaRollbackOnFail: omits writeCursor rollback on serialize failure.
\*   3. AtomicInTextNv: executes an atomic/fence instruction inside .textnv.

CONSTANTS
  PublishBeforeAdmit,
  SkipUmaRollbackOnFail,
  AtomicInTextNv,
  MaxCursor

Pcs == {
  "idle",
  "uma_staged",
  "serialized_ok",
  "serialized_fail",
  "committed",
  "rolled_back"
}

VARIABLES
  prodPc,
  savedCursor,
  writeCursor,
  admittedCursor,
  publishedCursor,
  gpuCompleted,
  inTextNv,
  atomicInTextNv,
  umaPayloadValid,
  publishedPayloadValid

vars == <<
  prodPc,
  savedCursor,
  writeCursor,
  admittedCursor,
  publishedCursor,
  gpuCompleted,
  inTextNv,
  atomicInTextNv,
  umaPayloadValid,
  publishedPayloadValid
>>

TypeOK ==
  /\ prodPc \in Pcs
  /\ savedCursor \in 0..MaxCursor
  /\ writeCursor \in 0..MaxCursor
  /\ admittedCursor \in 0..MaxCursor
  /\ publishedCursor \in 0..MaxCursor
  /\ gpuCompleted \in 0..MaxCursor
  /\ inTextNv \in BOOLEAN
  /\ atomicInTextNv \in BOOLEAN
  /\ umaPayloadValid \in BOOLEAN
  /\ publishedPayloadValid \in BOOLEAN

Init ==
  /\ prodPc = "idle"
  /\ savedCursor = 0
  /\ writeCursor = 0
  /\ admittedCursor = 0
  /\ publishedCursor = 0
  /\ gpuCompleted = 0
  /\ inTextNv = FALSE
  /\ atomicInTextNv = FALSE
  /\ umaPayloadValid = FALSE
  /\ publishedPayloadValid = FALSE

StartStageUma ==
  /\ prodPc = "idle"
  /\ writeCursor < MaxCursor
  /\ savedCursor' = writeCursor
  /\ writeCursor' = writeCursor + 1
  /\ inTextNv' = TRUE
  /\ umaPayloadValid' = TRUE
  /\ prodPc' = "uma_staged"
  /\ IF PublishBeforeAdmit THEN
       /\ publishedCursor' = writeCursor + 1
       /\ publishedPayloadValid' = TRUE
     ELSE
       /\ UNCHANGED <<publishedCursor, publishedPayloadValid>>
  /\ UNCHANGED <<admittedCursor, gpuCompleted, atomicInTextNv>>

AtomicFaultInTextNv ==
  /\ AtomicInTextNv
  /\ inTextNv
  /\ atomicInTextNv' = TRUE
  /\ UNCHANGED <<
       prodPc, savedCursor, writeCursor, admittedCursor, publishedCursor,
       gpuCompleted, inTextNv, umaPayloadValid, publishedPayloadValid
     >>

SerializeAdmit ==
  /\ prodPc = "uma_staged"
  /\ inTextNv' = TRUE
  /\ admittedCursor' = writeCursor
  /\ prodPc' = "serialized_ok"
  /\ UNCHANGED <<
       savedCursor, writeCursor, publishedCursor, gpuCompleted,
       atomicInTextNv, umaPayloadValid, publishedPayloadValid
     >>

SerializeFail ==
  /\ prodPc = "uma_staged"
  /\ inTextNv' = FALSE
  /\ prodPc' = "serialized_fail"
  /\ UNCHANGED <<
       savedCursor, writeCursor, admittedCursor, publishedCursor,
       gpuCompleted, atomicInTextNv, umaPayloadValid, publishedPayloadValid
     >>

CommitRelease ==
  /\ prodPc = "serialized_ok"
  /\ inTextNv' = FALSE
  /\ publishedCursor' = writeCursor
  /\ publishedPayloadValid' = umaPayloadValid
  /\ prodPc' = "committed"
  /\ UNCHANGED <<savedCursor, writeCursor, admittedCursor, gpuCompleted, atomicInTextNv, umaPayloadValid>>

RollbackFailed ==
  /\ prodPc = "serialized_fail"
  /\ inTextNv' = FALSE
  /\ writeCursor' = IF SkipUmaRollbackOnFail THEN writeCursor ELSE savedCursor
  /\ prodPc' = "rolled_back"
  /\ UNCHANGED <<savedCursor, admittedCursor, publishedCursor, gpuCompleted, atomicInTextNv, umaPayloadValid, publishedPayloadValid>>

FinishDraw ==
  /\ prodPc \in {"committed", "rolled_back"}
  /\ prodPc' = "idle"
  /\ umaPayloadValid' = FALSE
  /\ UNCHANGED <<savedCursor, writeCursor, admittedCursor, publishedCursor, gpuCompleted, inTextNv, atomicInTextNv, publishedPayloadValid>>

ConsumerAdvance ==
  /\ gpuCompleted < publishedCursor
  /\ gpuCompleted' = gpuCompleted + 1
  /\ UNCHANGED <<
       prodPc, savedCursor, writeCursor, admittedCursor, publishedCursor,
       inTextNv, atomicInTextNv, umaPayloadValid, publishedPayloadValid
     >>

DoneStutter ==
  /\ prodPc = "idle"
  /\ writeCursor = MaxCursor
  /\ gpuCompleted = publishedCursor
  /\ UNCHANGED vars

Next ==
  \/ StartStageUma
  \/ AtomicFaultInTextNv
  \/ SerializeAdmit
  \/ SerializeFail
  \/ CommitRelease
  \/ RollbackFailed
  \/ FinishDraw
  \/ ConsumerAdvance
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

FairSpec ==
  Spec
  /\ WF_vars(SerializeAdmit)
  /\ WF_vars(CommitRelease)
  /\ WF_vars(RollbackFailed)
  /\ WF_vars(FinishDraw)
  /\ WF_vars(ConsumerAdvance)

\* --- Safety Invariants ---

TextNvEffectBounded ==
  ~atomicInTextNv

PublishedImpliesAdmitted ==
  publishedCursor <= admittedCursor

ConsumerWithinPublished ==
  /\ gpuCompleted <= publishedCursor
  /\ (publishedCursor > 0 => publishedPayloadValid)

RollbackRestoresCursor ==
  (prodPc = "rolled_back") => (writeCursor = savedCursor /\ publishedCursor <= savedCursor)

\* --- Liveness Properties ---

EveryDrawResolves ==
  (prodPc # "idle") ~> (prodPc = "idle")

PublishedEventuallyConsumed ==
  \A c \in 1..MaxCursor : (publishedCursor >= c) ~> (gpuCompleted >= c)

====
