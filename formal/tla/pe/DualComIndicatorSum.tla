---- MODULE DualComIndicatorSum ----
EXTENDS Integers

\* Bounded concurrent interleaving model for the 32-bit two-word Indicator-Sum
\* DualComLifetime protocol (`F-CORE-3.1`, zero-cmpxchg8b refinement):
\*
\*   total = I(pub > 0) + edgeCredit + priv
\*
\* where:
\*   - `pub` tracks public COM references (updated with 32-bit atomics).
\*   - `total` tracks the collective public credit (`edgeCredit` during 0<->1 edges,
\*     or 1 while `pub > 0`) plus all private internal references (`priv`).
\*   - `AcquirePrivate` / `ReleasePrivate` / `TryReleasePrivateNonTerminal` touch
\*     ONLY `total` (single 32-bit `lock xadd` / `lock cmpxchg`) and run concurrently
\*     with ALL `0<->1` edge phases.
\*   - `AcquirePublicFast` (`pub >= 1`) / `ReleasePublicFast` (`pub >= 2`) touch
\*     ONLY `pub` (single 32-bit `lock cmpxchg`) and run concurrently with ALL phases.
\*   - Only `0->1` and `1->0` public edges serialize on `edgeLock`.
\*
\* Negative-control fault toggles:
\*   - DropCreditBeforePubZero: decrements `total` on `1->0` while `pub = 1` is still
\*     visible (allows premature destroy while public ref is live).
\*   - SkipEdgeLockOnZeroOne: allows `0->1` to proceed concurrently without taking
\*     `edgeLock`, racing with an in-flight `1->0` transition.
\*   - ResurrectAfterTerminal: allows `AcquirePrivate` or `0->1` from `total = 0`.

CONSTANTS
  MaxPub,
  MaxPriv,
  DropCreditBeforePubZero,
  SkipEdgeLockOnZeroOne,
  ResurrectAfterTerminal

VARIABLES
  pub,
  total,
  priv,
  edgeLock,
  edgePhase,
  parentHold,
  destroyCount,
  everDestroyed,
  earlyDropped

vars == <<pub, total, priv, edgeLock, edgePhase, parentHold,
          destroyCount, everDestroyed, earlyDropped>>

EdgeCredit ==
  IF edgePhase \in {"acq01_credited", "acq01_parent_held", "rel10_zeroed", "rel10_parent_dropped"}
  THEN 1
  ELSE 0

ExpectedTotal == (IF pub > 0 THEN 1 ELSE 0) + EdgeCredit + priv

TypeOK ==
  /\ pub \in 0..MaxPub
  /\ priv \in 0..MaxPriv
  /\ total \in 0..(MaxPriv + 2)
  /\ edgeLock \in BOOLEAN
  /\ edgePhase \in {"idle", "acq01_credited", "acq01_parent_held",
                    "rel10_zeroed", "rel10_parent_dropped"}
  /\ parentHold \in 0..2
  /\ destroyCount \in 0..2
  /\ everDestroyed \in BOOLEAN
  /\ earlyDropped \in BOOLEAN

Init ==
  /\ pub = 1
  /\ priv = 0
  /\ total = 1
  /\ edgeLock = FALSE
  /\ edgePhase = "idle"
  /\ parentHold = 1
  /\ destroyCount = 0
  /\ everDestroyed = FALSE
  /\ earlyDropped = FALSE

\* Fast public AddRef: pub >= 1 -> pub + 1, does NOT touch total or edgeLock.
AcquirePublicFast ==
  /\ ~everDestroyed
  /\ pub >= 1
  /\ pub < MaxPub
  /\ ~earlyDropped
  /\ pub' = pub + 1
  /\ UNCHANGED <<total, priv, edgeLock, edgePhase, parentHold,
                 destroyCount, everDestroyed, earlyDropped>>

\* Fast public Release: pub >= 2 -> pub - 1, does NOT touch total or edgeLock.
ReleasePublicFast ==
  /\ ~everDestroyed
  /\ pub >= 2
  /\ ~earlyDropped
  /\ pub' = pub - 1
  /\ UNCHANGED <<total, priv, edgeLock, edgePhase, parentHold,
                 destroyCount, everDestroyed, earlyDropped>>

\* Lock-free private acquire: single 32-bit fetch_add on total, concurrent with all phases.
AcquirePrivate ==
  /\ priv < MaxPriv
  /\ (total > 0 \/ ResurrectAfterTerminal)
  /\ total' = total + 1
  /\ priv' = priv + 1
  /\ UNCHANGED <<pub, edgeLock, edgePhase, parentHold,
                 destroyCount, everDestroyed, earlyDropped>>

\* Lock-free private release: single 32-bit fetch_sub on total; destroys iff prev total == 1.
ReleasePrivate ==
  /\ priv > 0
  /\ total > 0
  /\ priv' = priv - 1
  /\ total' = total - 1
  /\ IF total = 1 THEN
       /\ destroyCount' = IF destroyCount < 2 THEN destroyCount + 1 ELSE 2
       /\ everDestroyed' = TRUE
     ELSE
       /\ UNCHANGED <<destroyCount, everDestroyed>>
  /\ UNCHANGED <<pub, edgeLock, edgePhase, parentHold, earlyDropped>>

\* Non-terminal private release fast path: succeeds iff total > 1.
TryReleasePrivateNonTerminal ==
  /\ priv > 0
  /\ total > 1
  /\ priv' = priv - 1
  /\ total' = total - 1
  /\ UNCHANGED <<pub, edgeLock, edgePhase, parentHold,
                 destroyCount, everDestroyed, earlyDropped>>

\* Public 0 -> 1 slow path, step 1: acquire edgeLock and reserve collective credit on total.
AcquirePublic01_Step1_LockAndCredit ==
  /\ ( (~edgeLock /\ edgePhase = "idle")
       \/ (SkipEdgeLockOnZeroOne /\ edgePhase \in {"idle", "rel10_zeroed", "rel10_parent_dropped"}) )
  /\ pub = 0
  /\ (total > 0 \/ ResurrectAfterTerminal)
  /\ edgeLock' = TRUE
  /\ edgePhase' = "acq01_credited"
  /\ total' = total + 1
  /\ UNCHANGED <<pub, priv, parentHold, destroyCount, everDestroyed, earlyDropped>>

\* Public 0 -> 1 slow path, step 2: invoke acquireParents().
AcquirePublic01_Step2_Parents ==
  /\ edgePhase = "acq01_credited"
  /\ parentHold < 2
  /\ parentHold' = parentHold + 1
  /\ edgePhase' = "acq01_parent_held"
  /\ UNCHANGED <<pub, total, priv, edgeLock, destroyCount, everDestroyed, earlyDropped>>

\* Public 0 -> 1 slow path, step 3: publish pub = 1 (transfers edgeCredit -> I(pub > 0)) & unlock.
AcquirePublic01_Step3_PublishAndUnlock ==
  /\ edgePhase = "acq01_parent_held"
  /\ pub' = 1
  /\ edgePhase' = "idle"
  /\ edgeLock' = FALSE
  /\ UNCHANGED <<total, priv, parentHold, destroyCount, everDestroyed, earlyDropped>>

\* Public 1 -> 0 slow path, step 1: lock, transition pub 1 -> 0.
\* Case A (total = 1): atomically CAS total 1 -> 0, unlock, destroy, release parent.
\* Case B (total >= 2): hold edgeCredit in total, drop parent, then release edgeCredit.
ReleasePublic10_Step1_LockAndZeroPub ==
  /\ ~edgeLock
  /\ edgePhase = "idle"
  /\ pub = 1
  /\ IF DropCreditBeforePubZero THEN
       /\ total > 0
       /\ total' = total - 1
       /\ earlyDropped' = TRUE
       /\ IF total = 1 THEN
            /\ destroyCount' = IF destroyCount < 2 THEN destroyCount + 1 ELSE 2
            /\ everDestroyed' = TRUE
          ELSE
            /\ UNCHANGED <<destroyCount, everDestroyed>>
       /\ UNCHANGED <<pub, priv, edgeLock, edgePhase, parentHold>>
     ELSE IF total = 1 THEN
       /\ pub' = 0
       /\ total' = 0
       /\ parentHold' = IF parentHold > 0 THEN parentHold - 1 ELSE 0
       /\ destroyCount' = IF destroyCount < 2 THEN destroyCount + 1 ELSE 2
       /\ everDestroyed' = TRUE
       /\ UNCHANGED <<priv, edgeLock, edgePhase, earlyDropped>>
     ELSE
       /\ edgeLock' = TRUE
       /\ edgePhase' = "rel10_zeroed"
       /\ pub' = 0
       /\ UNCHANGED <<total, priv, parentHold, destroyCount, everDestroyed, earlyDropped>>

\* Public 1 -> 0 slow path (Case B), step 2: invoke releaseParents().
ReleasePublic10_Step2_ReleaseParents ==
  /\ edgePhase = "rel10_zeroed"
  /\ parentHold > 0
  /\ parentHold' = parentHold - 1
  /\ edgePhase' = "rel10_parent_dropped"
  /\ UNCHANGED <<pub, total, priv, edgeLock, destroyCount, everDestroyed, earlyDropped>>

\* Public 1 -> 0 slow path (Case B), step 3: release edgeCredit via total.fetch_sub(1);
\* if this was the final reference (total = 1), destroy; unlock edgeLock.
ReleasePublic10_Step3_DropCreditAndUnlock ==
  /\ edgePhase = "rel10_parent_dropped"
  /\ total > 0
  /\ total' = total - 1
  /\ edgePhase' = "idle"
  /\ edgeLock' = FALSE
  /\ IF total = 1 THEN
       /\ destroyCount' = IF destroyCount < 2 THEN destroyCount + 1 ELSE 2
       /\ everDestroyed' = TRUE
     ELSE
       /\ UNCHANGED <<destroyCount, everDestroyed>>
  /\ UNCHANGED <<pub, priv, parentHold, earlyDropped>>

\* Idempotent public Release when pub = 0 and total > 0.
ReleasePublicZeroIdempotent ==
  /\ pub = 0
  /\ total > 0
  /\ UNCHANGED vars

\* Terminal absorbing state once destroyed with no live refs.
TerminalIdle ==
  /\ total = 0
  /\ pub = 0
  /\ priv = 0
  /\ UNCHANGED vars

Next ==
  \/ AcquirePublicFast
  \/ ReleasePublicFast
  \/ AcquirePrivate
  \/ ReleasePrivate
  \/ TryReleasePrivateNonTerminal
  \/ AcquirePublic01_Step1_LockAndCredit
  \/ AcquirePublic01_Step2_Parents
  \/ AcquirePublic01_Step3_PublishAndUnlock
  \/ ReleasePublic10_Step1_LockAndZeroPub
  \/ ReleasePublic10_Step2_ReleaseParents
  \/ ReleasePublic10_Step3_DropCreditAndUnlock
  \/ ReleasePublicZeroIdempotent
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

\* Safety Invariants
IndicatorConservation == total = ExpectedTotal
AtMostOnceDestroy == destroyCount <= 1
NoPrematureDestroy == everDestroyed => (pub = 0 /\ priv = 0 /\ total = 0)
NoResurrection == everDestroyed => (total = 0 /\ pub = 0 /\ priv = 0)
ParentHoldBounds == parentHold \in 0..1

====
