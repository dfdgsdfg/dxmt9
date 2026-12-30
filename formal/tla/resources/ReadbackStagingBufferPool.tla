---- MODULE ReadbackStagingBufferPool ----
EXTENDS Naturals, TLC

\* Bounded concurrency, lifetime, residency, and budget model for
\* `dxmt9::resources::ReadbackStagingPoolTable` and `encoders::readbackSurface`.

CONSTANTS
  ReuseBeforeGpuComplete,
  SkipStaticResidencyOnAlloc,
  EvictCheckedOutSlot,
  FreeRetiredBeforeWaterline

ASSUME ReuseBeforeGpuComplete \in BOOLEAN
ASSUME SkipStaticResidencyOnAlloc \in BOOLEAN
ASSUME EvictCheckedOutSlot \in BOOLEAN
ASSUME FreeRetiredBeforeWaterline \in BOOLEAN

MaxSlots == 2
MaxTotalSize == 3
MaxSeq == 2
Slots == 1..MaxSlots
Callers == 1..2
Buckets == 1..3 \* 1..2 poolable, 3 oversized transient fallback

VARIABLES
  slotState,
  slotCap,
  slotOwner,
  slotLastSeq,
  slotInStaticRes,
  callerPc,
  callerReq,
  callerSlot,
  callerTransient,
  callerTransientRes,
  callerSubSeq,
  submittedSeq,
  completedSeq,
  faultUaf

vars ==
  << slotState, slotCap, slotOwner, slotLastSeq, slotInStaticRes,
     callerPc, callerReq, callerSlot, callerTransient, callerTransientRes,
     callerSubSeq, submittedSeq, completedSeq, faultUaf >>

TotalPooledSize == slotCap[1] + slotCap[2]

Init ==
  /\ slotState = [s \in Slots |-> "Empty"]
  /\ slotCap = [s \in Slots |-> 0]
  /\ slotOwner = [s \in Slots |-> 0]
  /\ slotLastSeq = [s \in Slots |-> 0]
  /\ slotInStaticRes = [s \in Slots |-> FALSE]
  /\ callerPc = [c \in Callers |-> "Ready"]
  /\ callerReq = [c \in Callers |-> 0]
  /\ callerSlot = [c \in Callers |-> 0]
  /\ callerTransient = [c \in Callers |-> FALSE]
  /\ callerTransientRes = [c \in Callers |-> FALSE]
  /\ callerSubSeq = [c \in Callers |-> 0]
  /\ submittedSeq = 0
  /\ completedSeq = 0
  /\ faultUaf = FALSE

CallerAcquireReuse(c, b, s) ==
  /\ callerPc[c] = "Ready"
  /\ b \in 1..2
  /\ slotState[s] = "Idle"
  /\ slotCap[s] >= b
  /\ slotCap[s] <= b * 2
  /\ IF ReuseBeforeGpuComplete
     THEN faultUaf' = (faultUaf \/ slotLastSeq[s] > completedSeq)
     ELSE /\ slotLastSeq[s] <= completedSeq
          /\ faultUaf' = faultUaf
  /\ slotState' = [slotState EXCEPT ![s] = "CheckedOut"]
  /\ slotOwner' = [slotOwner EXCEPT ![s] = c]
  /\ callerPc' = [callerPc EXCEPT ![c] = "Acquired"]
  /\ callerReq' = [callerReq EXCEPT ![c] = b]
  /\ callerSlot' = [callerSlot EXCEPT ![c] = s]
  /\ callerTransient' = [callerTransient EXCEPT ![c] = FALSE]
  /\ callerTransientRes' = [callerTransientRes EXCEPT ![c] = FALSE]
  /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = 0]
  /\ UNCHANGED << slotCap, slotLastSeq, slotInStaticRes, submittedSeq, completedSeq >>

CallerAcquireAlloc(c, b, s) ==
  /\ callerPc[c] = "Ready"
  /\ b \in 1..2
  /\ slotState[s] = "Empty"
  /\ TotalPooledSize + b <= MaxTotalSize
  /\ slotState' = [slotState EXCEPT ![s] = "CheckedOut"]
  /\ slotCap' = [slotCap EXCEPT ![s] = b]
  /\ slotOwner' = [slotOwner EXCEPT ![s] = c]
  /\ slotLastSeq' = [slotLastSeq EXCEPT ![s] = 0]
  /\ slotInStaticRes' = [slotInStaticRes EXCEPT ![s] = ~SkipStaticResidencyOnAlloc]
  /\ callerPc' = [callerPc EXCEPT ![c] = "Acquired"]
  /\ callerReq' = [callerReq EXCEPT ![c] = b]
  /\ callerSlot' = [callerSlot EXCEPT ![c] = s]
  /\ callerTransient' = [callerTransient EXCEPT ![c] = FALSE]
  /\ callerTransientRes' = [callerTransientRes EXCEPT ![c] = FALSE]
  /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = 0]
  /\ UNCHANGED << submittedSeq, completedSeq, faultUaf >>

CallerEvictAndAlloc(c, b, s) ==
  /\ callerPc[c] = "Ready"
  /\ b \in 1..2
  /\ TotalPooledSize - slotCap[s] + b <= MaxTotalSize
  /\ IF EvictCheckedOutSlot
     THEN /\ slotState[s] \in {"Idle", "CheckedOut"}
          /\ faultUaf' = (faultUaf \/ slotState[s] = "CheckedOut" \/ slotLastSeq[s] > completedSeq)
     ELSE /\ slotState[s] = "Idle"
          /\ slotLastSeq[s] <= completedSeq
          /\ faultUaf' = faultUaf
  /\ slotState' = [slotState EXCEPT ![s] = "CheckedOut"]
  /\ slotCap' = [slotCap EXCEPT ![s] = b]
  /\ slotOwner' = [slotOwner EXCEPT ![s] = c]
  /\ slotLastSeq' = [slotLastSeq EXCEPT ![s] = 0]
  /\ slotInStaticRes' = [slotInStaticRes EXCEPT ![s] = ~SkipStaticResidencyOnAlloc]
  /\ callerPc' = [callerPc EXCEPT ![c] = "Acquired"]
  /\ callerReq' = [callerReq EXCEPT ![c] = b]
  /\ callerSlot' = [callerSlot EXCEPT ![c] = s]
  /\ callerTransient' = [callerTransient EXCEPT ![c] = FALSE]
  /\ callerTransientRes' = [callerTransientRes EXCEPT ![c] = FALSE]
  /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = 0]
  /\ UNCHANGED << submittedSeq, completedSeq >>

CallerAcquireTransient(c, b) ==
  /\ callerPc[c] = "Ready"
  /\ b \in Buckets
  /\ callerPc' = [callerPc EXCEPT ![c] = "Acquired"]
  /\ callerReq' = [callerReq EXCEPT ![c] = b]
  /\ callerSlot' = [callerSlot EXCEPT ![c] = 0]
  /\ callerTransient' = [callerTransient EXCEPT ![c] = TRUE]
  /\ callerTransientRes' = [callerTransientRes EXCEPT ![c] = TRUE]
  /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = 0]
  /\ UNCHANGED << slotState, slotCap, slotOwner, slotLastSeq, slotInStaticRes,
                  submittedSeq, completedSeq, faultUaf >>

CallerAbortBeforeSubmit(c) ==
  /\ callerPc[c] = "Acquired"
  /\ IF callerSlot[c] # 0
     THEN /\ slotState' = [slotState EXCEPT ![callerSlot[c]] = "Idle"]
          /\ slotOwner' = [slotOwner EXCEPT ![callerSlot[c]] = 0]
     ELSE /\ UNCHANGED << slotState, slotOwner >>
  /\ callerPc' = [callerPc EXCEPT ![c] = "Ready"]
  /\ callerReq' = [callerReq EXCEPT ![c] = 0]
  /\ callerSlot' = [callerSlot EXCEPT ![c] = 0]
  /\ callerTransient' = [callerTransient EXCEPT ![c] = FALSE]
  /\ callerTransientRes' = [callerTransientRes EXCEPT ![c] = FALSE]
  /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = 0]
  /\ UNCHANGED << slotCap, slotLastSeq, slotInStaticRes, submittedSeq, completedSeq, faultUaf >>

CallerSubmit(c) ==
  /\ callerPc[c] = "Acquired"
  /\ submittedSeq < MaxSeq
  /\ LET nextSeq == submittedSeq + 1
     IN /\ submittedSeq' = nextSeq
        /\ callerPc' = [callerPc EXCEPT ![c] = "Submitted"]
        /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = nextSeq]
        /\ IF callerSlot[c] # 0
           THEN slotLastSeq' = [slotLastSeq EXCEPT ![callerSlot[c]] = nextSeq]
           ELSE UNCHANGED slotLastSeq
  /\ UNCHANGED << slotState, slotCap, slotOwner, slotInStaticRes,
                  callerReq, callerSlot, callerTransient, callerTransientRes,
                  completedSeq, faultUaf >>

CallerCompleteAndCopy(c) ==
  /\ callerPc[c] = "Submitted"
  /\ callerSubSeq[c] <= completedSeq
  /\ callerPc' = [callerPc EXCEPT ![c] = "Copied"]
  /\ UNCHANGED << slotState, slotCap, slotOwner, slotLastSeq, slotInStaticRes,
                  callerReq, callerSlot, callerTransient, callerTransientRes,
                  callerSubSeq, submittedSeq, completedSeq, faultUaf >>

CallerReleaseAfterCopy(c) ==
  /\ callerPc[c] = "Copied"
  /\ IF callerSlot[c] # 0
     THEN /\ slotState' = [slotState EXCEPT ![callerSlot[c]] = "Idle"]
          /\ slotOwner' = [slotOwner EXCEPT ![callerSlot[c]] = 0]
     ELSE /\ UNCHANGED << slotState, slotOwner >>
  /\ callerPc' = [callerPc EXCEPT ![c] = "Ready"]
  /\ callerReq' = [callerReq EXCEPT ![c] = 0]
  /\ callerSlot' = [callerSlot EXCEPT ![c] = 0]
  /\ callerTransient' = [callerTransient EXCEPT ![c] = FALSE]
  /\ callerTransientRes' = [callerTransientRes EXCEPT ![c] = FALSE]
  /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = 0]
  /\ UNCHANGED << slotCap, slotLastSeq, slotInStaticRes, submittedSeq, completedSeq, faultUaf >>

CallerFailRelease(c) ==
  /\ callerPc[c] = "Submitted"
  /\ callerSubSeq[c] > completedSeq
  /\ IF callerSlot[c] # 0
     THEN /\ slotState' = [slotState EXCEPT ![callerSlot[c]] =
                           IF ReuseBeforeGpuComplete THEN "Idle" ELSE "Retired"]
          /\ slotOwner' = [slotOwner EXCEPT ![callerSlot[c]] = 0]
     ELSE /\ UNCHANGED << slotState, slotOwner >>
  /\ callerPc' = [callerPc EXCEPT ![c] = "Ready"]
  /\ callerReq' = [callerReq EXCEPT ![c] = 0]
  /\ callerSlot' = [callerSlot EXCEPT ![c] = 0]
  /\ callerTransient' = [callerTransient EXCEPT ![c] = FALSE]
  /\ callerTransientRes' = [callerTransientRes EXCEPT ![c] = FALSE]
  /\ callerSubSeq' = [callerSubSeq EXCEPT ![c] = 0]
  /\ UNCHANGED << slotCap, slotLastSeq, slotInStaticRes, submittedSeq, completedSeq, faultUaf >>

GpuCompleteOne ==
  /\ completedSeq < submittedSeq
  /\ completedSeq' = completedSeq + 1
  /\ UNCHANGED << slotState, slotCap, slotOwner, slotLastSeq, slotInStaticRes,
                  callerPc, callerReq, callerSlot, callerTransient, callerTransientRes,
                  callerSubSeq, submittedSeq, faultUaf >>

ReclaimRetired(s) ==
  /\ slotState[s] = "Retired"
  /\ IF FreeRetiredBeforeWaterline
     THEN faultUaf' = (faultUaf \/ slotLastSeq[s] > completedSeq)
     ELSE /\ slotLastSeq[s] <= completedSeq
          /\ faultUaf' = faultUaf
  /\ slotState' = [slotState EXCEPT ![s] = "Empty"]
  /\ slotCap' = [slotCap EXCEPT ![s] = 0]
  /\ slotOwner' = [slotOwner EXCEPT ![s] = 0]
  /\ slotLastSeq' = [slotLastSeq EXCEPT ![s] = 0]
  /\ slotInStaticRes' = [slotInStaticRes EXCEPT ![s] = FALSE]
  /\ UNCHANGED << callerPc, callerReq, callerSlot, callerTransient, callerTransientRes,
                  callerSubSeq, submittedSeq, completedSeq >>

TerminalIdle ==
  /\ completedSeq = submittedSeq
  /\ \A c \in Callers : callerPc[c] = "Ready"
  /\ \A s \in Slots : slotState[s] # "Retired"
  /\ UNCHANGED vars

Next ==
  \/ \E c \in Callers, b \in 1..2, s \in Slots :
       CallerAcquireReuse(c, b, s) \/ CallerAcquireAlloc(c, b, s) \/ CallerEvictAndAlloc(c, b, s)
  \/ \E c \in Callers, b \in Buckets : CallerAcquireTransient(c, b)
  \/ \E c \in Callers :
       CallerAbortBeforeSubmit(c) \/ CallerSubmit(c) \/ CallerCompleteAndCopy(c) \/
       CallerReleaseAfterCopy(c) \/ CallerFailRelease(c)
  \/ GpuCompleteOne
  \/ \E s \in Slots : ReclaimRetired(s)
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

FairSpec ==
  /\ Spec
  /\ WF_vars(GpuCompleteOne)
  /\ \A s \in Slots : WF_vars(ReclaimRetired(s))

TypeOK ==
  /\ slotState \in [Slots -> {"Empty", "Idle", "CheckedOut", "Retired"}]
  /\ slotCap \in [Slots -> 0..2]
  /\ slotOwner \in [Slots -> 0..2]
  /\ slotLastSeq \in [Slots -> 0..MaxSeq]
  /\ slotInStaticRes \in [Slots -> BOOLEAN]
  /\ callerPc \in [Callers -> {"Ready", "Acquired", "Submitted", "Copied"}]
  /\ callerReq \in [Callers -> 0..3]
  /\ callerSlot \in [Callers -> 0..MaxSlots]
  /\ callerTransient \in [Callers -> BOOLEAN]
  /\ callerTransientRes \in [Callers -> BOOLEAN]
  /\ callerSubSeq \in [Callers -> 0..MaxSeq]
  /\ submittedSeq \in 0..MaxSeq
  /\ completedSeq \in 0..MaxSeq
  /\ faultUaf \in BOOLEAN

NoUseAfterFreeOrRace ==
  /\ ~faultUaf
  /\ \A s \in Slots :
       (slotState[s] = "CheckedOut") =>
         (slotOwner[s] \in Callers /\ callerPc[slotOwner[s]] # "Ready" /\
          callerSlot[slotOwner[s]] = s)
  /\ \A s \in Slots : (slotState[s] # "CheckedOut") => (slotOwner[s] = 0)
  /\ \A c1, c2 \in Callers : (c1 # c2 /\ callerSlot[c1] # 0) => (callerSlot[c1] # callerSlot[c2])
  /\ \A c \in Callers :
       (callerPc[c] # "Ready" /\ callerSlot[c] # 0) =>
         (slotState[callerSlot[c]] = "CheckedOut" /\ slotOwner[callerSlot[c]] = c)

ResidencySound ==
  /\ \A s \in Slots : (slotState[s] # "Empty") <=> slotInStaticRes[s]
  /\ \A c \in Callers : callerTransient[c] => callerTransientRes[c]

BudgetBounded == TotalPooledSize <= MaxTotalSize

SlotCapacityCoversRequest ==
  \A c \in Callers :
    (callerPc[c] # "Ready" /\ callerSlot[c] # 0) => slotCap[callerSlot[c]] >= callerReq[c]

RetiredEventuallyReclaimed ==
  \A s \in Slots : (slotState[s] = "Retired") ~> (slotState[s] = "Empty")

====
