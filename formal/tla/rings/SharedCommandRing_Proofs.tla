---- MODULE SharedCommandRing_Proofs ----
(*
 * Unbounded TLAPS inductive safety proof for SharedCommandRing.tla.
 * Proves that under Mode = "Normal", Safety (TypeOK /\ ~corrupted) holds for
 * all non-empty Slots sets, all MaxToken >= 2, and all QueueCap >= 1.
 *
 * TLC continues to own the six named Mode fault counterexamples.
 *)
EXTENDS SharedCommandRing, SequenceTheorems, TLAPS

QueueItem ==
  [slot : Slots, expectedToken : Tokens, copiedToken : Tokens, usesCopy : BOOLEAN]

ActiveItemSet ==
  [valid : BOOLEAN, slot : Slots, expectedToken : Tokens, copiedToken : Tokens, usesCopy : BOOLEAN]

IndInv ==
  /\ TypeOK
  /\ queue \in Seq(QueueItem)
  /\ activeItem \in ActiveItemSet
  /\ \A s \in Slots : state[s] = "Submitted" => slotToken[s] # 0
  /\ \A s \in Slots : copyExpected[s] # 0 =>
       (state[s] = "Copying" /\ slotToken[s] = copyExpected[s])
  /\ \A s \in Slots : deferredToken[s] # 0 =>
       (state[s] = "Deferred" /\ deferredCopyToken[s] = deferredToken[s])
  /\ \A i \in 1..Len(queue) :
       queue[i].usesCopy /\ queue[i].copiedToken = queue[i].expectedToken
  /\ activeItem.valid =>
       (activeItem.usesCopy /\ activeItem.copiedToken = activeItem.expectedToken)
  /\ ~corrupted

LEMMA DefaultSlotInSlots ==
  ASSUME Slots # {}
  PROVE  DefaultSlot \in Slots
<1>1. \E s : s \in Slots
  OBVIOUS
<1>2. QED
  BY <1>1 DEF DefaultSlot

LEMMA InitImpliesIndInv ==
  ASSUME Slots # {},
         MaxToken \in Nat, MaxToken >= 2,
         QueueCap \in Nat, QueueCap >= 1
  PROVE  Init => IndInv
<1> SUFFICES ASSUME Init PROVE IndInv
  OBVIOUS
<1>1. queue \in Seq(QueueItem) /\ Len(queue) = 0
  BY EmptySeq DEF Init
<1>2. DefaultSlot \in Slots
  BY DefaultSlotInSlots
<1>2b. 0 \in Tokens /\ 1 \in 1..MaxToken /\ Len(queue) <= QueueCap
  BY <1>1 DEF Tokens
<1>3. TypeOK
  <2>1. /\ state \in [Slots -> SlotStates]
        /\ slotToken \in [Slots -> Tokens]
        /\ copyExpected \in [Slots -> Tokens]
        /\ deferredToken \in [Slots -> Tokens]
        /\ deferredCopyToken \in [Slots -> Tokens]
    BY <1>2b DEF Init, SlotStates
  <2>2. nextToken \in 1..MaxToken /\ Len(queue) <= QueueCap /\ corrupted \in BOOLEAN
    <3>1. nextToken \in 1..MaxToken /\ Len(queue) <= QueueCap
      BY <1>1, <1>2b DEF Init
    <3>2. corrupted \in BOOLEAN
      BY Isa DEF Init
    <3>3. QED
      BY <3>1, <3>2
  <2>3. /\ activeItem.valid \in BOOLEAN
        /\ activeItem.slot \in Slots
        /\ activeItem.expectedToken \in Tokens
        /\ activeItem.copiedToken \in Tokens
        /\ activeItem.usesCopy \in BOOLEAN
    <3>1. activeItem.valid \in BOOLEAN /\ activeItem.usesCopy \in BOOLEAN
      BY DEF Init, NoActiveItem
    <3>2. activeItem.slot \in Slots /\ activeItem.expectedToken \in Tokens /\ activeItem.copiedToken \in Tokens
      BY <1>2, <1>2b DEF Init, NoActiveItem
    <3>3. QED
      BY <3>1, <3>2
  <2>4. QED
    BY <2>1, <2>2, <2>3 DEF TypeOK
<1>4. activeItem \in ActiveItemSet
  BY <1>2 DEF Init, NoActiveItem, ActiveItemSet, Tokens
<1>5. QED
  BY <1>1, <1>3, <1>4 DEF Init, IndInv, NoActiveItem

LEMMA NextPreservesIndInv ==
  ASSUME Mode = "Normal",
         Slots # {},
         MaxToken \in Nat, MaxToken >= 2,
         QueueCap \in Nat, QueueCap >= 1
  PROVE  IndInv /\ [Next]_vars => IndInv'
<1> SUFFICES ASSUME IndInv, [Next]_vars
             PROVE  IndInv'
  OBVIOUS
<1>1. CASE \E s \in Slots : PePublish(s)
  <2>a. PICK s \in Slots : PePublish(s)
    BY <1>1
  <2>1. QED
    BY <2>a DEF PePublish, IndInv, TypeOK, Tokens, SlotStates, QueueItem, ActiveItemSet
<1>2. CASE \E s \in Slots : UnixBeginCopy(s)
  <2>a. PICK s \in Slots : UnixBeginCopy(s)
    BY <1>2
  <2>1. QED
    BY <2>a DEF UnixBeginCopy, IndInv, TypeOK, Tokens, SlotStates, QueueItem, ActiveItemSet
<1>3. CASE \E s \in Slots : UnixAdmitCopyAndRelease(s)
  <2>a. PICK s \in Slots : UnixAdmitCopyAndRelease(s)
    BY <1>3
  <2> DEFINE u == Mode \notin {"EarlyReleaseBeforeDecode", "QueueReadsSlotInsteadOfCopy"}
  <2> DEFINE item == [slot |-> s,
                      expectedToken |-> copyExpected[s],
                      copiedToken |-> slotToken[s],
                      usesCopy |-> u]
  <2>0a. u = TRUE
    BY SMT
  <2>0b. u \in BOOLEAN
    BY <2>0a, SMT
  <2>1. slotToken[s] = copyExpected[s]
    BY <2>a DEF UnixAdmitCopyAndRelease, IndInv
  <2>1b. item.usesCopy /\ item.copiedToken = item.expectedToken
    BY <2>0a, <2>1
  <2>2. item \in QueueItem
    BY <2>a, <2>0a, <2>0b, SMT DEF UnixAdmitCopyAndRelease, IndInv, TypeOK, Tokens, QueueItem
  <2>3. queue' = Append(queue, item)
    BY <2>a, SMT DEF UnixAdmitCopyAndRelease
  <2>4. queue' \in Seq(QueueItem) /\ Len(queue') = Len(queue) + 1
    BY <2>2, <2>3, AppendProperties, LenProperties DEF IndInv
  <2>5. \A i \in 1..Len(queue') :
          queue'[i].usesCopy /\ queue'[i].copiedToken = queue'[i].expectedToken
    BY <2>0a, <2>1b, <2>2, <2>3, <2>4, AppendProperties, LenProperties DEF IndInv
  <2>5b. /\ state' = [state EXCEPT ![s] = "Free"]
         /\ copyExpected' = [copyExpected EXCEPT ![s] = 0]
         /\ corrupted' = FALSE
         /\ UNCHANGED <<slotToken, deferredToken, deferredCopyToken, activeItem, nextToken>>
    BY <2>a, <2>1 DEF UnixAdmitCopyAndRelease, IndInv, TypeOK
  <2>5c. TypeOK'
    <3>1. 0 \in Tokens
      BY DEF Tokens
    <3>1b. corrupted' \in BOOLEAN
      BY <2>5b, Isa
    <3>2. QED
      BY <2>a, <2>4, <2>5b, <3>1, <3>1b DEF UnixAdmitCopyAndRelease, IndInv, TypeOK, SlotStates
  <2>5d. deferredToken[s] = 0
    BY <2>a DEF UnixAdmitCopyAndRelease, IndInv
  <2>6. QED
    BY <2>1, <2>4, <2>5, <2>5b, <2>5c, <2>5d DEF IndInv, TypeOK
<1>4. CASE \E s \in Slots : UnixDeferOnQueueReject(s)
  <2>a. PICK s \in Slots : UnixDeferOnQueueReject(s)
    BY <1>4
  <2>1. slotToken[s] = copyExpected[s]
    BY <2>a DEF UnixDeferOnQueueReject, IndInv
  <2>2a. corrupted' = FALSE
    BY <2>a, <2>1 DEF UnixDeferOnQueueReject, IndInv, TypeOK
  <2>2b. /\ state' = [state EXCEPT ![s] = "Deferred"]
         /\ copyExpected' = [copyExpected EXCEPT ![s] = 0]
         /\ deferredToken' = [deferredToken EXCEPT ![s] = copyExpected[s]]
         /\ deferredCopyToken' = [deferredCopyToken EXCEPT ![s] = slotToken[s]]
         /\ UNCHANGED <<slotToken, queue, activeItem, nextToken>>
    BY <2>a DEF UnixDeferOnQueueReject
  <2>3. TypeOK'
    <3>1. 0 \in Tokens
      BY DEF Tokens
    <3>2. state' \in [Slots -> SlotStates]
          /\ copyExpected' \in [Slots -> Tokens]
          /\ deferredToken' \in [Slots -> Tokens]
          /\ deferredCopyToken' \in [Slots -> Tokens]
      BY <2>2b, <3>1 DEF IndInv, TypeOK, SlotStates
    <3>2b. corrupted' \in BOOLEAN
      BY <2>2a, Isa
    <3>3. QED
      BY <2>2b, <3>2, <3>2b DEF IndInv, TypeOK
  <2>4. QED
    <3>1. \A t \in Slots : state'[t] = "Submitted" => slotToken'[t] # 0
      BY <2>2b DEF IndInv, TypeOK
    <3>2. \A t \in Slots : copyExpected'[t] # 0 => (state'[t] = "Copying" /\ slotToken'[t] = copyExpected'[t])
      BY <2>2b DEF IndInv, TypeOK
    <3>3. \A t \in Slots : deferredToken'[t] # 0 => (state'[t] = "Deferred" /\ deferredCopyToken'[t] = deferredToken'[t])
      BY <2>1, <2>2b DEF IndInv, TypeOK
    <3>4. QED
      BY <2>2a, <2>2b, <2>3, <3>1, <3>2, <3>3 DEF IndInv
<1>5. CASE \E s \in Slots : UnixRetryDeferredEnqueue(s)
  <2>a. PICK s \in Slots : UnixRetryDeferredEnqueue(s)
    BY <1>5
  <2> DEFINE item == [slot |-> s,
                      expectedToken |-> deferredToken[s],
                      copiedToken |-> deferredCopyToken[s],
                      usesCopy |-> TRUE]
  <2>1. deferredCopyToken[s] = deferredToken[s]
    BY <2>a DEF UnixRetryDeferredEnqueue, IndInv
  <2>2. item \in QueueItem
    BY <2>a DEF UnixRetryDeferredEnqueue, IndInv, TypeOK, Tokens, QueueItem
  <2>3. queue' = Append(queue, item)
    BY <2>a DEF UnixRetryDeferredEnqueue
  <2>4. queue' \in Seq(QueueItem) /\ Len(queue') = Len(queue) + 1
    BY <2>2, <2>3, AppendProperties, LenProperties DEF IndInv
  <2>5. \A i \in 1..Len(queue') :
          queue'[i].usesCopy /\ queue'[i].copiedToken = queue'[i].expectedToken
    BY <2>1, <2>2, <2>3, <2>4, AppendProperties, LenProperties DEF IndInv
  <2>6. QED
    BY <2>a, <2>1, <2>2, <2>3, <2>4, <2>5
       DEF UnixRetryDeferredEnqueue, IndInv, TypeOK, Tokens, SlotStates, QueueItem, ActiveItemSet
<1>6. CASE \E s \in Slots : UnixRejectRollback(s)
  <2>a. PICK s \in Slots : UnixRejectRollback(s)
    BY <1>6
  <2>1. QED
    BY <2>a DEF UnixRejectRollback, IndInv, TypeOK, Tokens, SlotStates, QueueItem, ActiveItemSet
<1>7. CASE WorkerBeginDecode
  <2>1. Len(queue) > 0 /\ queue # <<>>
    BY <1>7, EmptySeq DEF WorkerBeginDecode, IndInv
  <2>2. Head(queue) \in QueueItem /\ Tail(queue) \in Seq(QueueItem) /\ Len(Tail(queue)) = Len(queue) - 1
    BY <2>1, HeadTailProperties, LenProperties DEF IndInv
  <2>3. Head(queue).usesCopy /\ Head(queue).copiedToken = Head(queue).expectedToken
    <3>1. 1 \in 1..Len(queue)
      BY <2>1, LenProperties DEF IndInv
    <3>2. Head(queue) = queue[1]
      BY <2>1, HeadTailProperties DEF IndInv
    <3>3. QED
      BY <3>1, <3>2 DEF IndInv
  <2>4. \A i \in 1..Len(Tail(queue)) :
          Tail(queue)[i].usesCopy /\ Tail(queue)[i].copiedToken = Tail(queue)[i].expectedToken
    <3> SUFFICES ASSUME NEW i \in 1..Len(Tail(queue))
                 PROVE  Tail(queue)[i].usesCopy /\ Tail(queue)[i].copiedToken = Tail(queue)[i].expectedToken
      OBVIOUS
    <3>1. i + 1 \in 1..Len(queue) /\ Tail(queue)[i] = queue[i + 1]
      BY <2>1, <2>2, HeadTailProperties, LenProperties DEF IndInv
    <3>2. QED
      BY <3>1 DEF IndInv
  <2>5. QED
    BY <1>7, <2>2, <2>3, <2>4
       DEF WorkerBeginDecode, IndInv, TypeOK, Tokens, SlotStates, QueueItem, ActiveItemSet
<1>8. CASE WorkerFinishDecode
  BY <1>8, DefaultSlotInSlots
     DEF WorkerFinishDecode, IndInv, TypeOK, Tokens, SlotStates, NoActiveItem, QueueItem, ActiveItemSet
<1>9. CASE UNCHANGED vars
  BY <1>9 DEF vars, IndInv, TypeOK, Tokens, SlotStates, QueueItem, ActiveItemSet
<1>10. QED
  BY <1>1, <1>2, <1>3, <1>4, <1>5, <1>6, <1>7, <1>8, <1>9 DEF Next

THEOREM NormalSafety ==
  ASSUME Mode = "Normal",
         Slots # {},
         MaxToken \in Nat, MaxToken >= 2,
         QueueCap \in Nat, QueueCap >= 1
  PROVE  Spec => []Safety
<1>1. Init => IndInv
  BY InitImpliesIndInv
<1>2. IndInv /\ [Next]_vars => IndInv'
  BY NextPreservesIndInv
<1>3. IndInv => Safety
  BY DEF IndInv, Safety, NoOverwriteBeforeDecode
<1>4. QED
  BY <1>1, <1>2, <1>3, PTL DEF Spec

====
