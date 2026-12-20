---- MODULE SharedCommandRing ----
(*
 * Safety model for DXMT9 Zero-Copy Shared Command Slab Ring
 * (D9CSharedCommandRingHeader + DirectWireSlab::adoptExternal).
 *
 * Models SPSC handoff between PE producer (writes into free low-4GB slot and
 * publishes Submitted state) and Unix ingress / Encode worker:
 *  - Normal: Ingress adopts Submitted slot into FIFO without copying (or holds
 *    it in Deferred state on non-blocking QueueRejected without releasing
 *    slot -> Free); worker decodes while slot remains protected;
 *    DirectWireSlab::reset() releases slot -> Free only after decode finishes.
 *  - EarlyReleaseBeforeDecode: Ingress releases slot -> Free on enqueue before
 *    worker decodes -> PE overwrites live bytes while worker decodes.
 *  - OverwriteSubmittedSlot: PE overwrites a Submitted slot without checking Free.
 *  - RetryDropsSlab: On non-blocking QueueRejected, ingress drops adopted slab
 *    (releasing slot -> Free) while still scheduling retry -> PE overwrites
 *    live bytes before deferred retry admits/decodes (A7-P0-D2 negative control).
 *)
EXTENDS Naturals, Sequences

CONSTANT Mode
ASSUME Mode \in {"Normal", "EarlyReleaseBeforeDecode", "OverwriteSubmittedSlot", "RetryDropsSlab"}

Slots == {1, 2}
Tokens == 0..3
SlotStates == {"Free", "Submitted", "Deferred", "Decoding"}

VARIABLES state, slotToken, queue, activeToken, deferredToken, nextToken, corrupted

vars == <<state, slotToken, queue, activeToken, deferredToken, nextToken, corrupted>>

Init ==
  /\ state = [s \in Slots |-> "Free"]
  /\ slotToken = [s \in Slots |-> 0]
  /\ queue = <<>>
  /\ activeToken = [s \in Slots |-> 0]
  /\ deferredToken = [s \in Slots |-> 0]
  /\ nextToken = 1
  /\ corrupted = FALSE

TypeOK ==
  /\ state \in [Slots -> SlotStates]
  /\ slotToken \in [Slots -> Tokens]
  /\ activeToken \in [Slots -> Tokens]
  /\ deferredToken \in [Slots -> Tokens]
  /\ nextToken \in 1..3
  /\ Len(queue) <= 2
  /\ corrupted \in BOOLEAN

PePublish(s) ==
  /\ nextToken < 3
  /\ IF Mode = "OverwriteSubmittedSlot"
       THEN state[s] \in {"Free", "Submitted"}
       ELSE state[s] = "Free"
  /\ slotToken' = [slotToken EXCEPT ![s] = nextToken]
  /\ state' = [state EXCEPT ![s] = "Submitted"]
  /\ nextToken' = nextToken + 1
  /\ UNCHANGED <<queue, activeToken, deferredToken, corrupted>>

UnixAdoptEnqueue(s) ==
  /\ state[s] = "Submitted"
  /\ deferredToken[s] = 0
  /\ \A i \in 1..Len(queue) : queue[i].slot # s
  /\ Len(queue) < 2
  /\ queue' = Append(queue, [slot |-> s, expectedToken |-> slotToken[s]])
  /\ state' = IF Mode = "EarlyReleaseBeforeDecode"
                THEN [state EXCEPT ![s] = "Free"]
                ELSE state
  /\ UNCHANGED <<slotToken, activeToken, deferredToken, nextToken, corrupted>>

UnixDeferOnQueueReject(s) ==
  /\ state[s] = "Submitted"
  /\ deferredToken[s] = 0
  /\ \A i \in 1..Len(queue) : queue[i].slot # s
  /\ deferredToken' = [deferredToken EXCEPT ![s] = slotToken[s]]
  /\ state' = IF Mode = "RetryDropsSlab"
                THEN [state EXCEPT ![s] = "Free"]
                ELSE [state EXCEPT ![s] = "Deferred"]
  /\ UNCHANGED <<slotToken, queue, activeToken, nextToken, corrupted>>

UnixRetryDeferredEnqueue(s) ==
  /\ deferredToken[s] # 0
  /\ \A i \in 1..Len(queue) : queue[i].slot # s
  /\ Len(queue) < 2
  /\ corrupted' = (corrupted \/ (slotToken[s] # deferredToken[s]))
  /\ queue' = Append(queue, [slot |-> s, expectedToken |-> deferredToken[s]])
  /\ deferredToken' = [deferredToken EXCEPT ![s] = 0]
  /\ state' = [state EXCEPT ![s] = "Submitted"]
  /\ UNCHANGED <<slotToken, activeToken, nextToken>>

UnixRejectRollback(s) ==
  /\ state[s] = "Submitted"
  /\ deferredToken[s] = 0
  /\ \A i \in 1..Len(queue) : queue[i].slot # s
  /\ state' = [state EXCEPT ![s] = "Free"]
  /\ UNCHANGED <<slotToken, queue, activeToken, deferredToken, nextToken, corrupted>>

WorkerBeginDecode ==
  /\ Len(queue) > 0
  /\ LET item == Head(queue)
         s == item.slot
         tok == item.expectedToken
     IN /\ state[s] \in {"Submitted", "Free"}
        /\ corrupted' = (corrupted \/ (slotToken[s] # tok))
        /\ activeToken' = [activeToken EXCEPT ![s] = tok]
        /\ state' = [state EXCEPT ![s] = "Decoding"]
        /\ queue' = Tail(queue)
        /\ UNCHANGED <<slotToken, deferredToken, nextToken>>

WorkerFinishDecode(s) ==
  /\ state[s] = "Decoding"
  /\ corrupted' = (corrupted \/ (slotToken[s] # activeToken[s]))
  /\ state' = [state EXCEPT ![s] = "Free"]
  /\ activeToken' = [activeToken EXCEPT ![s] = 0]
  /\ UNCHANGED <<slotToken, queue, deferredToken, nextToken>>

Next ==
  \/ \E s \in Slots : PePublish(s)
  \/ \E s \in Slots : UnixAdoptEnqueue(s)
  \/ \E s \in Slots : UnixDeferOnQueueReject(s)
  \/ \E s \in Slots : UnixRetryDeferredEnqueue(s)
  \/ \E s \in Slots : UnixRejectRollback(s)
  \/ WorkerBeginDecode
  \/ \E s \in Slots : WorkerFinishDecode(s)

Spec == Init /\ [][Next]_vars

NoOverwriteBeforeDecode == ~corrupted
Safety == TypeOK /\ NoOverwriteBeforeDecode
====
