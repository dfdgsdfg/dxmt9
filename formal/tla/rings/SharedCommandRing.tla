---- MODULE SharedCommandRing ----
(*
 * Safety model for DXMT9 Zero-Copy Shared Command Slab Ring
 * (D9CSharedCommandRingHeader + DirectWireSlab::adoptExternal).
 *
 * Models SPSC handoff between PE producer (writes into free low-4GB slot and
 * publishes Submitted state) and Unix ingress / Encode worker:
 *  - Normal: Ingress adopts Submitted slot into FIFO without copying; worker
 *    decodes while slot remains protected; DirectWireSlab::reset() releases
 *    slot -> Free only after decode finishes (or immediately on ingress reject).
 *  - EarlyReleaseBeforeDecode: Ingress releases slot -> Free on enqueue before
 *    worker decodes -> PE overwrites live bytes while worker decodes.
 *  - OverwriteSubmittedSlot: PE overwrites a Submitted slot without checking Free.
 *)
EXTENDS Naturals, Sequences

CONSTANT Mode
ASSUME Mode \in {"Normal", "EarlyReleaseBeforeDecode", "OverwriteSubmittedSlot"}

Slots == {1, 2}
Tokens == 0..3
SlotStates == {"Free", "Submitted", "Decoding"}

VARIABLES state, slotToken, queue, activeToken, nextToken, corrupted

vars == <<state, slotToken, queue, activeToken, nextToken, corrupted>>

Init ==
  /\ state = [s \in Slots |-> "Free"]
  /\ slotToken = [s \in Slots |-> 0]
  /\ queue = <<>>
  /\ activeToken = [s \in Slots |-> 0]
  /\ nextToken = 1
  /\ corrupted = FALSE

TypeOK ==
  /\ state \in [Slots -> SlotStates]
  /\ slotToken \in [Slots -> Tokens]
  /\ activeToken \in [Slots -> Tokens]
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
  /\ UNCHANGED <<queue, activeToken, corrupted>>

UnixAdoptEnqueue(s) ==
  /\ state[s] = "Submitted"
  /\ \A i \in 1..Len(queue) : queue[i].slot # s
  /\ Len(queue) < 2
  /\ queue' = Append(queue, [slot |-> s, expectedToken |-> slotToken[s]])
  /\ state' = IF Mode = "EarlyReleaseBeforeDecode"
                THEN [state EXCEPT ![s] = "Free"]
                ELSE state
  /\ UNCHANGED <<slotToken, activeToken, nextToken, corrupted>>

UnixRejectRollback(s) ==
  /\ state[s] = "Submitted"
  /\ \A i \in 1..Len(queue) : queue[i].slot # s
  /\ state' = [state EXCEPT ![s] = "Free"]
  /\ UNCHANGED <<slotToken, queue, activeToken, nextToken, corrupted>>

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
        /\ UNCHANGED <<slotToken, nextToken>>

WorkerFinishDecode(s) ==
  /\ state[s] = "Decoding"
  /\ corrupted' = (corrupted \/ (slotToken[s] # activeToken[s]))
  /\ state' = [state EXCEPT ![s] = "Free"]
  /\ activeToken' = [activeToken EXCEPT ![s] = 0]
  /\ UNCHANGED <<slotToken, queue, nextToken>>

Next ==
  \/ \E s \in Slots : PePublish(s)
  \/ \E s \in Slots : UnixAdoptEnqueue(s)
  \/ \E s \in Slots : UnixRejectRollback(s)
  \/ WorkerBeginDecode
  \/ \E s \in Slots : WorkerFinishDecode(s)

Spec == Init /\ [][Next]_vars

NoOverwriteBeforeDecode == ~corrupted
Safety == TypeOK /\ NoOverwriteBeforeDecode
====
