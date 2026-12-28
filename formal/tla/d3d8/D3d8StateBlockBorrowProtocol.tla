---- MODULE D3d8StateBlockBorrowProtocol ----
EXTENDS Integers

\* Bounded temporal safety & progress model for F-D3D8-1.5 (R-D3D8-5.1..5.7, 11.1..11.4):
\* Verifies dense StateBlock slot ownership under two execution modes:
\*   - ST (single-threaded, !stateLockRequired_): owner thread 1 borrows entry->sb9
\*     directly under thread confinement with zero AddRef/Release atomics.
\*   - MT (multithreaded, stateLockRequired_): concurrent threads MUST pin sb9->AddRef()
\*     under stateMutex_ before dropping the lock for Apply()/Capture(), and release
\*     sb9->Release() afterward so concurrent DeleteStateBlock cannot free sb9 in flight.
\*
\* Fault toggles drive named *.counterexample.cfg negative controls:
\*   - AllowMtSkipPin: MT Apply/Capture skips sb9->AddRef() and races DeleteStateBlock.
\*   - AllowStConcurrentDelete: thread 2 deletes the slot while ST thread 1 borrows sb9.

CONSTANTS
  Threads,
  MaxOps,
  AllowMtSkipPin,
  AllowStConcurrentDelete

VARIABLES
  mode,
  tableLive,
  sb9Refs,
  pinCount,
  inFlight,
  opsLeft,
  uafHit

vars == <<mode, tableLive, sb9Refs, pinCount, inFlight, opsLeft, uafHit>>

InFlightStates == {"idle", "st_borrow", "mt_pinned", "mt_unpinned"}

TypeOK ==
  /\ mode \in {"ST", "MT"}
  /\ tableLive \in BOOLEAN
  /\ sb9Refs \in 0..(1 + 2)
  /\ pinCount \in 0..2
  /\ inFlight \in [Threads -> InFlightStates]
  /\ opsLeft \in 0..MaxOps
  /\ uafHit \in BOOLEAN

Init ==
  /\ mode \in {"ST", "MT"}
  /\ tableLive = FALSE
  /\ sb9Refs = 0
  /\ pinCount = 0
  /\ inFlight = [t \in Threads |-> "idle"]
  /\ opsLeft = MaxOps
  /\ uafHit = FALSE

CreateSb(t) ==
  /\ opsLeft > 0
  /\ ~tableLive
  /\ sb9Refs = 0
  /\ (mode = "MT" \/ t = 1 \/ AllowStConcurrentDelete)
  /\ tableLive' = TRUE
  /\ sb9Refs' = 1
  /\ opsLeft' = opsLeft - 1
  /\ UNCHANGED <<mode, pinCount, inFlight, uafHit>>

StartStBorrow(t) ==
  /\ mode = "ST"
  /\ t = 1
  /\ tableLive
  /\ inFlight[t] = "idle"
  /\ inFlight' = [inFlight EXCEPT ![t] = "st_borrow"]
  /\ UNCHANGED <<mode, tableLive, sb9Refs, pinCount, opsLeft, uafHit>>

FinishStBorrow(t) ==
  /\ inFlight[t] = "st_borrow"
  /\ uafHit' = (uafHit \/ sb9Refs = 0)
  /\ inFlight' = [inFlight EXCEPT ![t] = "idle"]
  /\ UNCHANGED <<mode, tableLive, sb9Refs, pinCount, opsLeft>>

StartMtPin(t) ==
  /\ mode = "MT"
  /\ tableLive
  /\ inFlight[t] = "idle"
  /\ pinCount < 2
  /\ pinCount' = pinCount + 1
  /\ sb9Refs' = sb9Refs + 1
  /\ inFlight' = [inFlight EXCEPT ![t] = "mt_pinned"]
  /\ UNCHANGED <<mode, tableLive, opsLeft, uafHit>>

FinishMtPin(t) ==
  /\ inFlight[t] = "mt_pinned"
  /\ uafHit' = (uafHit \/ sb9Refs = 0)
  /\ pinCount' = pinCount - 1
  /\ sb9Refs' = sb9Refs - 1
  /\ inFlight' = [inFlight EXCEPT ![t] = "idle"]
  /\ UNCHANGED <<mode, tableLive, opsLeft>>

BuggyStartMtUnpinned(t) ==
  /\ AllowMtSkipPin
  /\ mode = "MT"
  /\ tableLive
  /\ inFlight[t] = "idle"
  /\ inFlight' = [inFlight EXCEPT ![t] = "mt_unpinned"]
  /\ UNCHANGED <<mode, tableLive, sb9Refs, pinCount, opsLeft, uafHit>>

BuggyFinishMtUnpinned(t) ==
  /\ inFlight[t] = "mt_unpinned"
  /\ uafHit' = (uafHit \/ sb9Refs = 0)
  /\ inFlight' = [inFlight EXCEPT ![t] = "idle"]
  /\ UNCHANGED <<mode, tableLive, sb9Refs, pinCount, opsLeft>>

DeleteSb(t) ==
  /\ tableLive
  /\ (mode = "MT" \/ (t = 1 /\ inFlight[1] = "idle") \/ (AllowStConcurrentDelete /\ t = 2))
  /\ tableLive' = FALSE
  /\ sb9Refs' = sb9Refs - 1
  /\ UNCHANGED <<mode, pinCount, inFlight, opsLeft, uafHit>>

DoneStutter ==
  /\ opsLeft = 0
  /\ ~tableLive
  /\ pinCount = 0
  /\ sb9Refs = 0
  /\ \A t \in Threads : inFlight[t] = "idle"
  /\ UNCHANGED vars

Next ==
  \/ \E t \in Threads :
       \/ CreateSb(t)
       \/ StartStBorrow(t)
       \/ FinishStBorrow(t)
       \/ StartMtPin(t)
       \/ FinishMtPin(t)
       \/ BuggyStartMtUnpinned(t)
       \/ BuggyFinishMtUnpinned(t)
       \/ DeleteSb(t)
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

SpecProgress ==
  /\ Init
  /\ [][Next]_vars
  /\ \A t \in Threads :
       /\ WF_vars(FinishStBorrow(t))
       /\ WF_vars(FinishMtPin(t))
       /\ SF_vars(DeleteSb(t))

NoUseAfterFreeOnInnerSb9 == ~uafHit

ExactSb9RefConservation ==
  sb9Refs = (IF tableLive THEN 1 ELSE 0) + pinCount

EventuallyCleanSb9Teardown ==
  (tableLive \/ pinCount > 0 \/ \E t \in Threads : inFlight[t] /= "idle") ~>
    (~tableLive /\ pinCount = 0 /\ sb9Refs = 0 /\ \A t \in Threads : inFlight[t] = "idle")

====
