---- MODULE SharedCommandRing ----
(*
 * Safety model for DXMT9 Shared Command Slab Ring copy-then-early-release
 * (`D9CSharedCommandRingHeader` + `device_c_direct_wire_ingress.cpp`).
 *
 * Models SPSC handoff between PE producer (writes into free low-4GB slot and
 * publishes `Submitted` state) and Unix ingress / Encode worker:
 *  - Normal: Ingress transitions `Submitted -> Copying` (slot state 2), copies
 *    payload into private Unix snapshot slab memory, and on admission enqueues
 *    the independent copy while immediately releasing the ring slot -> `Free`
 *    (allowing PE to reuse the slot for token 3 while token 1 is still queued
 *    or decoding). On non-blocking `QueueRejected`, ingress retains the copy
 *    and keeps the slot `Deferred` until retry enqueues the preserved copy.
 *  - Arbitrary slot choice in PePublish(s)/UnixBeginCopy(s) intentionally
 *    over-approximates overwrite safety; strict FIFO ordering is verified in
 *    SharedCommandRingDoorbell.tla and Dxmt9Rings.CommandRing.
 *  - EarlyReleaseBeforeDecode: Protects the slot in `Decoding` until decode
 *    begins, then enqueues a direct slot reference without copy and prematurely
 *    releases the slot -> `Free` before decode finishes -> PE overwrites live
 *    bytes mid-decode (`WorkerFinishDecode`).
 *  - OverwriteSubmittedSlot: PE overwrites a `Submitted` or `Copying` slot.
 *  - RetryDropsSlab: On non-blocking `QueueRejected`, ingress drops private
 *    copy and releases slot -> `Free` while scheduling retry -> PE overwrites
 *    live bytes before retry reads slot.
 *  - ReleaseBeforeCopy: Ingress releases slot -> `Free` before snapshot copy
 *    completes -> PE overwrites live bytes during copy.
 *  - QueueReadsSlotInsteadOfCopy: Releases slot at admission while queue stores
 *    a direct slot reference instead of the independent snapshot copy -> PE
 *    reuses slot while queued (`WorkerBeginDecode`).
 *  - RetryLosesCopy: On non-blocking `QueueRejected`, ingress retains slot
 *    lock but loses its private snapshot copy before retry -> corrupted item.
 *)
EXTENDS Naturals, Sequences

CONSTANTS Mode, Slots, MaxToken, QueueCap
ASSUME Mode \in {
  "Normal",
  "EarlyReleaseBeforeDecode",
  "OverwriteSubmittedSlot",
  "RetryDropsSlab",
  "ReleaseBeforeCopy",
  "QueueReadsSlotInsteadOfCopy",
  "RetryLosesCopy"
}
ASSUME Slots # {}
ASSUME MaxToken \in Nat /\ MaxToken >= 2
ASSUME QueueCap \in Nat /\ QueueCap >= 1

Tokens == 0..MaxToken
SlotStates == {"Free", "Submitted", "Copying", "Deferred", "Decoding"}
DefaultSlot == CHOOSE s \in Slots : TRUE
NoActiveItem == [valid |-> FALSE, slot |-> DefaultSlot, expectedToken |-> 0, copiedToken |-> 0, usesCopy |-> TRUE]

VARIABLES
  state,
  slotToken,
  copyExpected,
  deferredToken,
  deferredCopyToken,
  queue,
  activeItem,
  nextToken,
  corrupted

vars == <<state, slotToken, copyExpected, deferredToken, deferredCopyToken,
          queue, activeItem, nextToken, corrupted>>

Init ==
  /\ state = [s \in Slots |-> "Free"]
  /\ slotToken = [s \in Slots |-> 0]
  /\ copyExpected = [s \in Slots |-> 0]
  /\ deferredToken = [s \in Slots |-> 0]
  /\ deferredCopyToken = [s \in Slots |-> 0]
  /\ queue = <<>>
  /\ activeItem = NoActiveItem
  /\ nextToken = 1
  /\ corrupted = FALSE

TypeOK ==
  /\ state \in [Slots -> SlotStates]
  /\ slotToken \in [Slots -> Tokens]
  /\ copyExpected \in [Slots -> Tokens]
  /\ deferredToken \in [Slots -> Tokens]
  /\ deferredCopyToken \in [Slots -> Tokens]
  /\ nextToken \in 1..MaxToken
  /\ Len(queue) <= QueueCap
  /\ activeItem.valid \in BOOLEAN
  /\ activeItem.slot \in Slots
  /\ activeItem.expectedToken \in Tokens
  /\ activeItem.copiedToken \in Tokens
  /\ activeItem.usesCopy \in BOOLEAN
  /\ corrupted \in BOOLEAN

PePublish(s) ==
  /\ nextToken < MaxToken
  /\ IF Mode = "OverwriteSubmittedSlot"
       THEN state[s] \in {"Free", "Submitted", "Copying"}
       ELSE state[s] = "Free"
  /\ slotToken' = [slotToken EXCEPT ![s] = nextToken]
  /\ state' = [state EXCEPT ![s] = "Submitted"]
  /\ nextToken' = nextToken + 1
  /\ UNCHANGED <<copyExpected, deferredToken, deferredCopyToken, queue, activeItem, corrupted>>

UnixBeginCopy(s) ==
  /\ state[s] = "Submitted"
  /\ copyExpected[s] = 0
  /\ deferredToken[s] = 0
  /\ copyExpected' = [copyExpected EXCEPT ![s] = slotToken[s]]
  /\ state' = IF Mode = "ReleaseBeforeCopy"
                THEN [state EXCEPT ![s] = "Free"]
                ELSE [state EXCEPT ![s] = "Copying"]
  /\ UNCHANGED <<slotToken, deferredToken, deferredCopyToken, queue, activeItem, nextToken, corrupted>>

UnixAdmitCopyAndRelease(s) ==
  /\ copyExpected[s] # 0
  /\ Len(queue) < QueueCap
  /\ LET snapTok == slotToken[s]
         usesCopy == Mode \notin {"EarlyReleaseBeforeDecode", "QueueReadsSlotInsteadOfCopy"}
     IN /\ corrupted' = (corrupted \/ (snapTok # copyExpected[s]))
        /\ queue' = Append(queue, [
             slot |-> s,
             expectedToken |-> copyExpected[s],
             copiedToken |-> snapTok,
             usesCopy |-> usesCopy
           ])
        /\ state' = IF Mode = "EarlyReleaseBeforeDecode"
                      THEN [state EXCEPT ![s] = "Decoding"]
                      ELSE [state EXCEPT ![s] = "Free"]
        /\ copyExpected' = [copyExpected EXCEPT ![s] = 0]
        /\ UNCHANGED <<slotToken, deferredToken, deferredCopyToken, activeItem, nextToken>>

UnixDeferOnQueueReject(s) ==
  /\ copyExpected[s] # 0
  /\ deferredToken[s] = 0
  /\ LET snapTok == slotToken[s]
     IN /\ corrupted' = (corrupted \/ (snapTok # copyExpected[s]))
        /\ deferredToken' = [deferredToken EXCEPT ![s] = copyExpected[s]]
        /\ copyExpected' = [copyExpected EXCEPT ![s] = 0]
        /\ IF Mode = "RetryDropsSlab"
             THEN /\ state' = [state EXCEPT ![s] = "Free"]
                  /\ deferredCopyToken' = [deferredCopyToken EXCEPT ![s] = 0]
             ELSE IF Mode = "RetryLosesCopy"
                    THEN /\ state' = [state EXCEPT ![s] = "Deferred"]
                         /\ deferredCopyToken' = [deferredCopyToken EXCEPT ![s] = 0]
                    ELSE /\ state' = [state EXCEPT ![s] = "Deferred"]
                         /\ deferredCopyToken' = [deferredCopyToken EXCEPT ![s] = snapTok]
        /\ UNCHANGED <<slotToken, queue, activeItem, nextToken>>

UnixRetryDeferredEnqueue(s) ==
  /\ deferredToken[s] # 0
  /\ Len(queue) < QueueCap
  /\ IF Mode = "RetryDropsSlab"
       THEN /\ corrupted' = (corrupted \/ (slotToken[s] # deferredToken[s]))
            /\ queue' = Append(queue, [
                 slot |-> s,
                 expectedToken |-> deferredToken[s],
                 copiedToken |-> slotToken[s],
                 usesCopy |-> TRUE
               ])
       ELSE IF Mode = "RetryLosesCopy"
              THEN /\ corrupted' = (corrupted \/ (deferredCopyToken[s] # deferredToken[s]))
                   /\ queue' = Append(queue, [
                        slot |-> s,
                        expectedToken |-> deferredToken[s],
                        copiedToken |-> deferredCopyToken[s],
                        usesCopy |-> TRUE
                      ])
              ELSE /\ corrupted' = (corrupted \/ (deferredCopyToken[s] # deferredToken[s]))
                   /\ queue' = Append(queue, [
                        slot |-> s,
                        expectedToken |-> deferredToken[s],
                        copiedToken |-> deferredCopyToken[s],
                        usesCopy |-> TRUE
                      ])
  /\ deferredToken' = [deferredToken EXCEPT ![s] = 0]
  /\ deferredCopyToken' = [deferredCopyToken EXCEPT ![s] = 0]
  /\ state' = [state EXCEPT ![s] = "Free"]
  /\ UNCHANGED <<slotToken, copyExpected, activeItem, nextToken>>

UnixRejectRollback(s) ==
  /\ state[s] = "Submitted"
  /\ copyExpected[s] = 0
  /\ deferredToken[s] = 0
  /\ state' = [state EXCEPT ![s] = "Free"]
  /\ UNCHANGED <<slotToken, copyExpected, deferredToken, deferredCopyToken, queue, activeItem, nextToken, corrupted>>

WorkerBeginDecode ==
  /\ ~activeItem.valid
  /\ Len(queue) > 0
  /\ LET item == Head(queue)
         observed == IF item.usesCopy THEN item.copiedToken ELSE slotToken[item.slot]
     IN /\ corrupted' = (corrupted \/ (observed # item.expectedToken))
        /\ activeItem' = [
             valid |-> TRUE,
             slot |-> item.slot,
             expectedToken |-> item.expectedToken,
             copiedToken |-> item.copiedToken,
             usesCopy |-> item.usesCopy
           ]
        /\ queue' = Tail(queue)
        /\ state' = IF Mode = "EarlyReleaseBeforeDecode"
                      THEN [state EXCEPT ![item.slot] = "Free"]
                      ELSE state
        /\ UNCHANGED <<slotToken, copyExpected, deferredToken, deferredCopyToken, nextToken>>

WorkerFinishDecode ==
  /\ activeItem.valid
  /\ LET observed == IF activeItem.usesCopy THEN activeItem.copiedToken ELSE slotToken[activeItem.slot]
     IN /\ corrupted' = (corrupted \/ (observed # activeItem.expectedToken))
        /\ activeItem' = NoActiveItem
        /\ UNCHANGED <<state, slotToken, copyExpected, deferredToken, deferredCopyToken, queue, nextToken>>

Next ==
  \/ \E s \in Slots : PePublish(s)
  \/ \E s \in Slots : UnixBeginCopy(s)
  \/ \E s \in Slots : UnixAdmitCopyAndRelease(s)
  \/ \E s \in Slots : UnixDeferOnQueueReject(s)
  \/ \E s \in Slots : UnixRetryDeferredEnqueue(s)
  \/ \E s \in Slots : UnixRejectRollback(s)
  \/ WorkerBeginDecode
  \/ WorkerFinishDecode

Spec == Init /\ [][Next]_vars

NoOverwriteBeforeDecode == ~corrupted
Safety == TypeOK /\ NoOverwriteBeforeDecode
====
