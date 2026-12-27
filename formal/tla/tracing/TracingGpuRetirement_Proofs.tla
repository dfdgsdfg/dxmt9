---- MODULE TracingGpuRetirement_Proofs ----
(*
 * TLAPS inductive safety proof for TracingGpuRetirement.tla.
 * Proves that under Mode = "Normal", TypeOK and all nine safety invariants
 * hold across every reachable interleaving.
 *
 * TLC continues to own liveness properties and the six named Mode
 * counterexample configurations.
 *)
EXTENDS TracingGpuRetirement, TLAPS

Safety ==
  /\ TypeOK
  /\ NoCompletionBeforePublication
  /\ NoStaleCompletion
  /\ NoReuseBeforeConsumption
  /\ SessionReuseRequiresQuiescence
  /\ NoRetireBeforeGpuCompletion
  /\ NoRetireWithCpuReaders
  /\ RetirementRequiresConsumedResult
  /\ QuarantineRetainsLiveStorage
  /\ NoActiveSessionWhenRetired

RangesOK ==
  /\ session \in 0 .. 2
  /\ slotGeneration \in 0 .. 3
  /\ delayedSession \in 0 .. 2
  /\ delayedSlot \in 0 .. 3
  /\ state \in SlotStates

BoolsOK ==
  /\ open \in BOOLEAN /\ payloadReady \in BOOLEAN /\ reservationLive \in BOOLEAN
  /\ callbackLive \in BOOLEAN /\ readerLive \in BOOLEAN /\ gpuPending \in BOOLEAN
  /\ gpuDone \in BOOLEAN /\ quarantined \in BOOLEAN /\ retired \in BOOLEAN
  /\ badPublication \in BOOLEAN /\ badTicket \in BOOLEAN /\ badReuse \in BOOLEAN
  /\ badSessionReuse \in BOOLEAN

IndInv ==
  /\ Safety
  /\ RangesOK
  /\ BoolsOK
  /\ delayedSlot <= slotGeneration
  /\ delayedSession <= session
  /\ session = 0 =>
       (~open /\ state = "Free" /\ ~retired /\ slotGeneration = 0 /\
        delayedSession = 0 /\ delayedSlot = 0)
  /\ state = "Free" =>
       (~reservationLive /\ ~callbackLive /\ ~readerLive /\ ~gpuPending)
  /\ state = "Initializing" =>
       (reservationLive /\ ~callbackLive /\ ~readerLive /\ ~gpuPending /\ ~gpuDone /\
        (~payloadReady => slotGeneration < 3) /\
        (payloadReady => delayedSlot < slotGeneration))
  /\ state = "Reserved" =>
       (~reservationLive /\ ~callbackLive /\ ~readerLive /\ payloadReady /\
        ((gpuPending /\ ~gpuDone) \/ (~gpuPending /\ gpuDone)) /\
        delayedSlot < slotGeneration)
  /\ state = "Completing" =>
       (~reservationLive /\ callbackLive /\ ~readerLive /\ payloadReady /\
        ~gpuPending /\ delayedSlot < slotGeneration)
  /\ state = "Ready" =>
       (~reservationLive /\ ~callbackLive /\ ~readerLive /\ payloadReady /\ ~gpuPending)
  /\ state = "Draining" =>
       (~reservationLive /\ ~callbackLive /\ readerLive /\ payloadReady /\ ~gpuPending)
  /\ retired => ~open /\ NoUsers /\ state = "Free" /\ ~gpuPending

LEMMA RangesAndBoolsImplyTypeOK ==
  RangesOK /\ BoolsOK => TypeOK
<1> SUFFICES ASSUME RangesOK, BoolsOK PROVE TypeOK
  OBVIOUS
<1>1. \A value \in {open, payloadReady, reservationLive, callbackLive,
                    readerLive, gpuPending, gpuDone, quarantined, retired,
                    badPublication, badTicket, badReuse, badSessionReuse} :
         value \in BOOLEAN
  BY SMT DEF BoolsOK
<1>2. QED
  BY <1>1 DEF RangesOK, TypeOK

LEMMA RangesAndBoolsImplyTypeOKPrime ==
  RangesOK' /\ BoolsOK' => TypeOK'
<1> SUFFICES ASSUME RangesOK', BoolsOK' PROVE TypeOK'
  OBVIOUS
<1>1. \A value \in {open', payloadReady', reservationLive', callbackLive',
                    readerLive', gpuPending', gpuDone', quarantined', retired',
                    badPublication', badTicket', badReuse', badSessionReuse'} :
         value \in BOOLEAN
  BY SMT DEF BoolsOK
<1>2. QED
  BY <1>1 DEF RangesOK, TypeOK

LEMMA InitImpliesIndInv ==
  ASSUME Mode = "Normal"
  PROVE  Init => IndInv
<1> SUFFICES ASSUME Init PROVE IndInv
  OBVIOUS
<1>1. RangesOK
  BY SMT DEF Init, RangesOK, SlotStates
<1>2. BoolsOK
  BY Zenon DEF Init, BoolsOK
<1>3. TypeOK
  BY <1>1, <1>2, RangesAndBoolsImplyTypeOK
<1>4. QED
  BY <1>1, <1>2, <1>3, SMT
     DEF Init, IndInv, Safety, RangesOK, SlotStates, NoUsers,
         CanBeginSession, CanRetireStorage,
         NoCompletionBeforePublication, NoStaleCompletion,
         NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
         NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
         RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
         NoActiveSessionWhenRetired

LEMMA NextPreservesIndInv ==
  ASSUME Mode = "Normal"
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE Start
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>1, <2>0, SMT DEF Start, RangesOK, SlotStates, CanBeginSession
  <2>1f. payloadReady' \in BOOLEAN /\ quarantined' \in BOOLEAN
    BY <1>1, Zenon DEF Start
  <2>1g. /\ open' \in BOOLEAN
          /\ reservationLive' \in BOOLEAN
          /\ callbackLive' \in BOOLEAN
          /\ readerLive' \in BOOLEAN
          /\ gpuPending' \in BOOLEAN
          /\ gpuDone' \in BOOLEAN
          /\ retired' \in BOOLEAN
          /\ badPublication' \in BOOLEAN
          /\ badTicket' \in BOOLEAN
          /\ badReuse' \in BOOLEAN
          /\ badSessionReuse' \in BOOLEAN
    BY <1>1, <2>0, SMT DEF Start, BoolsOK, CanBeginSession, NoUsers
  <2>1b. BoolsOK'
    BY <2>1f, <2>1g DEF BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2sp0. CanBeginSession /\ ~badSessionReuse /\ badSessionReuse' = (badSessionReuse \/ ~CanBeginSession)
    BY <1>1, SMT DEF Start, IndInv, Safety, SessionReuseRequiresQuiescence, CanBeginSession
  <2>2sp. ~badSessionReuse'
    BY <2>2sp0, Zenon
  <2>2s. Safety'
    BY <1>1, <2>2, <2>2sp, SMT
       DEF Start, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>1, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF Start, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>2. CASE Reserve
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>2, <2>0, SMT DEF Reserve, RangesOK, SlotStates
  <2>1f. payloadReady' \in BOOLEAN /\ gpuDone' \in BOOLEAN
    BY <1>2, Zenon DEF Reserve
  <2>1g. /\ open' \in BOOLEAN
          /\ reservationLive' \in BOOLEAN
          /\ callbackLive' \in BOOLEAN
          /\ readerLive' \in BOOLEAN
          /\ gpuPending' \in BOOLEAN
          /\ quarantined' \in BOOLEAN
          /\ retired' \in BOOLEAN
          /\ badPublication' \in BOOLEAN
          /\ badTicket' \in BOOLEAN
          /\ badReuse' \in BOOLEAN
          /\ badSessionReuse' \in BOOLEAN
    BY <1>2, <2>0, SMT DEF Reserve, BoolsOK
  <2>1b. BoolsOK'
    BY <2>1f, <2>1g DEF BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2sp0. ~badReuse /\ ~readerLive /\ ~callbackLive /\ ~gpuPending /\ badReuse' = (badReuse \/ readerLive \/ callbackLive \/ gpuPending)
    BY <1>2, SMT DEF Reserve, IndInv, Safety, NoReuseBeforeConsumption
  <2>2sp. ~badReuse'
    BY <2>2sp0, Zenon
  <2>2s. Safety'
    BY <1>2, <2>2, <2>2sp, SMT
       DEF Reserve, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>2, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF Reserve, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>3. CASE InitializePayload
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>0b. slotGeneration < 3
    BY <1>3, SMT DEF InitializePayload, IndInv, RangesOK
  <2>1a. RangesOK'
    BY <1>3, <2>0, <2>0b, SMT DEF InitializePayload, RangesOK, SlotStates
  <2>1b. BoolsOK'
    BY <1>3, <2>0, SMT DEF InitializePayload, BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>3, <2>2, SMT
       DEF InitializePayload, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>3, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF InitializePayload, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>4. CASE Publish
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>4, <2>0, SMT DEF Publish, RangesOK, SlotStates
  <2>1f. reservationLive' \in BOOLEAN
    BY <1>4, Zenon DEF Publish
  <2>1g. /\ open' \in BOOLEAN
          /\ payloadReady' \in BOOLEAN
          /\ callbackLive' \in BOOLEAN
          /\ readerLive' \in BOOLEAN
          /\ gpuPending' \in BOOLEAN
          /\ gpuDone' \in BOOLEAN
          /\ quarantined' \in BOOLEAN
          /\ retired' \in BOOLEAN
          /\ badPublication' \in BOOLEAN
          /\ badTicket' \in BOOLEAN
          /\ badReuse' \in BOOLEAN
          /\ badSessionReuse' \in BOOLEAN
    BY <1>4, <2>0, SMT DEF Publish, BoolsOK
  <2>1b. BoolsOK'
    BY <2>1f, <2>1g DEF BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>4, <2>2, SMT
       DEF Publish, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>4, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF Publish, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>5. CASE GpuCompletes
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>5, <2>0, SMT DEF GpuCompletes, RangesOK, SlotStates
  <2>1f. gpuPending' \in BOOLEAN
    BY <1>5, Zenon DEF GpuCompletes
  <2>1g. /\ open' \in BOOLEAN
          /\ payloadReady' \in BOOLEAN
          /\ reservationLive' \in BOOLEAN
          /\ callbackLive' \in BOOLEAN
          /\ readerLive' \in BOOLEAN
          /\ gpuDone' \in BOOLEAN
          /\ quarantined' \in BOOLEAN
          /\ retired' \in BOOLEAN
          /\ badPublication' \in BOOLEAN
          /\ badTicket' \in BOOLEAN
          /\ badReuse' \in BOOLEAN
          /\ badSessionReuse' \in BOOLEAN
    BY <1>5, <2>0, SMT DEF GpuCompletes, BoolsOK
  <2>1b. BoolsOK'
    BY <2>1f, <2>1g DEF BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>5, <2>2, SMT
       DEF GpuCompletes, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>5, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF GpuCompletes, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>6. CASE ClaimCurrent
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>6, <2>0, SMT DEF ClaimCurrent, RangesOK, SlotStates
  <2>1b. BoolsOK'
    BY <1>6, <2>0, SMT DEF ClaimCurrent, BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>6, <2>2, SMT
       DEF ClaimCurrent, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>6, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF ClaimCurrent, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>7. CASE ClaimDelayed
  BY <1>7, SMT DEF ClaimDelayed, TicketMatches, IndInv, RangesOK
<1>8. CASE PublishCompletion
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>8, <2>0, SMT DEF PublishCompletion, RangesOK, SlotStates
  <2>1f. callbackLive' \in BOOLEAN
    BY <1>8, Zenon DEF PublishCompletion
  <2>1g. /\ open' \in BOOLEAN
          /\ payloadReady' \in BOOLEAN
          /\ reservationLive' \in BOOLEAN
          /\ readerLive' \in BOOLEAN
          /\ gpuPending' \in BOOLEAN
          /\ gpuDone' \in BOOLEAN
          /\ quarantined' \in BOOLEAN
          /\ retired' \in BOOLEAN
          /\ badPublication' \in BOOLEAN
          /\ badTicket' \in BOOLEAN
          /\ badReuse' \in BOOLEAN
          /\ badSessionReuse' \in BOOLEAN
    BY <1>8, <2>0, SMT DEF PublishCompletion, BoolsOK
  <2>1b. BoolsOK'
    BY <2>1f, <2>1g DEF BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>8, <2>2, SMT
       DEF PublishCompletion, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>8, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF PublishCompletion, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>9. CASE BeginDrain
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>9, <2>0, SMT DEF BeginDrain, RangesOK, SlotStates
  <2>1b. BoolsOK'
    BY <1>9, <2>0, SMT DEF BeginDrain, BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>9, <2>2, SMT
       DEF BeginDrain, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>9, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF BeginDrain, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>10. CASE EndDrain
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>10, <2>0, SMT DEF EndDrain, RangesOK, SlotStates
  <2>1f. readerLive' \in BOOLEAN /\ payloadReady' \in BOOLEAN
    BY <1>10, Zenon DEF EndDrain
  <2>1g. /\ open' \in BOOLEAN
          /\ reservationLive' \in BOOLEAN
          /\ callbackLive' \in BOOLEAN
          /\ gpuPending' \in BOOLEAN
          /\ gpuDone' \in BOOLEAN
          /\ quarantined' \in BOOLEAN
          /\ retired' \in BOOLEAN
          /\ badPublication' \in BOOLEAN
          /\ badTicket' \in BOOLEAN
          /\ badReuse' \in BOOLEAN
          /\ badSessionReuse' \in BOOLEAN
    BY <1>10, <2>0, SMT DEF EndDrain, BoolsOK
  <2>1b. BoolsOK'
    BY <2>1f, <2>1g DEF BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>10, <2>2, SMT
       DEF EndDrain, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>10, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF EndDrain, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>11. CASE Close
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>11, <2>0, SMT DEF Close, RangesOK, SlotStates
  <2>1f. open' \in BOOLEAN
    BY <1>11, Zenon DEF Close
  <2>1g. /\ payloadReady' \in BOOLEAN
          /\ reservationLive' \in BOOLEAN
          /\ callbackLive' \in BOOLEAN
          /\ readerLive' \in BOOLEAN
          /\ gpuPending' \in BOOLEAN
          /\ gpuDone' \in BOOLEAN
          /\ quarantined' \in BOOLEAN
          /\ retired' \in BOOLEAN
          /\ badPublication' \in BOOLEAN
          /\ badTicket' \in BOOLEAN
          /\ badReuse' \in BOOLEAN
          /\ badSessionReuse' \in BOOLEAN
    BY <1>11, <2>0, SMT DEF Close, BoolsOK
  <2>1b. BoolsOK'
    BY <2>1f, <2>1g DEF BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>11, <2>2, SMT
       DEF Close, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>11, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF Close, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>12. CASE Quarantine
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>12, <2>0, SMT DEF Quarantine, RangesOK, SlotStates
  <2>1b. BoolsOK'
    BY <1>12, <2>0, SMT DEF Quarantine, BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>12, <2>2, SMT
       DEF Quarantine, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>12, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF Quarantine, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>13. CASE Retire
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>13, <2>0, SMT DEF Retire, RangesOK, SlotStates
  <2>1b. BoolsOK'
    BY <1>13, <2>0, SMT DEF Retire, BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>2s. Safety'
    BY <1>13, <2>2, SMT
       DEF Retire, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
  <2>3. QED
    BY <1>13, <2>1a, <2>1b, <2>2, <2>2s, SMT
       DEF Retire, IndInv, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage
<1>14. CASE UNCHANGED vars
  <2>0. RangesOK /\ BoolsOK
    BY DEF IndInv
  <2>1a. RangesOK'
    BY <1>14, <2>0, SMT DEF vars, RangesOK
  <2>1b. BoolsOK'
    BY <1>14, <2>0, SMT DEF vars, BoolsOK
  <2>2. TypeOK'
    BY <2>1a, <2>1b, RangesAndBoolsImplyTypeOKPrime
  <2>3. QED
    BY <1>14, <2>1a, <2>1b, <2>2, SMT
       DEF vars, IndInv, Safety, RangesOK, SlotStates, NoUsers,
           CanBeginSession, CanRetireStorage,
           NoCompletionBeforePublication, NoStaleCompletion,
           NoReuseBeforeConsumption, SessionReuseRequiresQuiescence,
           NoRetireBeforeGpuCompletion, NoRetireWithCpuReaders,
           RetirementRequiresConsumedResult, QuarantineRetainsLiveStorage,
           NoActiveSessionWhenRetired
<1>15. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5, <1>6, <1>7, <1>8, <1>9, <1>10, <1>11, <1>12, <1>13, <1>14
     DEF Next

THEOREM NormalSafety ==
  ASSUME Mode = "Normal"
  PROVE  Spec => []Safety
<1>1. Init => IndInv
  BY InitImpliesIndInv
<1>2. IndInv /\ [Next]_vars => IndInv'
  BY NextPreservesIndInv
<1>3. IndInv => Safety
  BY DEF IndInv
<1>4. QED
  BY <1>1, <1>2, <1>3, PTL DEF Spec

====
