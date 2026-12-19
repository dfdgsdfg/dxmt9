---- MODULE WsiSurfaceQuiescentRelease ----
EXTENDS Naturals

\* Bounded temporal safety model for F-WSI-1.3:
\* Across concurrent Present, Reset/Rebind, HWND destruction, and teardown,
\* every acquired WSI surface token transitions to Released AT MOST ONCE and
\* strictly after queue/presenter quiescence (inFlightPresents = 0).

CONSTANTS
  MaxPresents,
  AllowDoubleRelease,
  AllowReleaseWhilePresenting

VARIABLES
  phase,
  inFlightPresents,
  releaseCount,
  releasedWhilePresenting

vars == <<phase, inFlightPresents, releaseCount, releasedWhilePresenting>>

TypeOK ==
  /\ phase \in {"Unbound", "Acquiring", "Active", "Quiescing", "Released"}
  /\ inFlightPresents \in 0..MaxPresents
  /\ releaseCount \in 0..2
  /\ releasedWhilePresenting \in BOOLEAN

Init ==
  /\ phase = "Unbound"
  /\ inFlightPresents = 0
  /\ releaseCount = 0
  /\ releasedWhilePresenting = FALSE

BeginAcquire ==
  /\ phase = "Unbound"
  /\ phase' = "Acquiring"
  /\ UNCHANGED <<inFlightPresents, releaseCount, releasedWhilePresenting>>

AcquireSucceed ==
  /\ phase = "Acquiring"
  /\ phase' = "Active"
  /\ UNCHANGED <<inFlightPresents, releaseCount, releasedWhilePresenting>>

AcquireFailRollback ==
  /\ phase = "Acquiring"
  /\ phase' = "Unbound"
  /\ UNCHANGED <<inFlightPresents, releaseCount, releasedWhilePresenting>>

StartPresent ==
  /\ phase = "Active"
  /\ inFlightPresents < MaxPresents
  /\ inFlightPresents' = inFlightPresents + 1
  /\ UNCHANGED <<phase, releaseCount, releasedWhilePresenting>>

FinishPresent ==
  /\ inFlightPresents > 0
  /\ inFlightPresents' = inFlightPresents - 1
  /\ UNCHANGED <<phase, releaseCount, releasedWhilePresenting>>

\* Reset, HWND destroy, or device teardown initiates quiescence
BeginQuiesce ==
  /\ phase = "Active"
  /\ phase' = "Quiescing"
  /\ UNCHANGED <<inFlightPresents, releaseCount, releasedWhilePresenting>>

\* Release surface token (legal iff Quiescing /\ inFlightPresents = 0 /\ releaseCount = 0)
ReleaseSurface ==
  /\ ( (phase = "Quiescing" /\ (inFlightPresents = 0 \/ AllowReleaseWhilePresenting))
       \/ (AllowDoubleRelease /\ phase = "Released" /\ releaseCount < 2) )
  /\ releasedWhilePresenting' = (releasedWhilePresenting \/ (inFlightPresents > 0))
  /\ releaseCount' = releaseCount + 1
  /\ phase' = "Released"
  /\ UNCHANGED <<inFlightPresents>>

\* Terminal absorbing idle once released (prevents artificial TLC deadlock on teardown)
TerminalIdle ==
  /\ phase = "Released"
  /\ UNCHANGED vars

Next ==
  \/ BeginAcquire
  \/ AcquireSucceed
  \/ AcquireFailRollback
  \/ StartPresent
  \/ FinishPresent
  \/ BeginQuiesce
  \/ ReleaseSurface
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

\* Safety Invariants
AtMostOnceRelease == releaseCount <= 1
NoReleaseWhilePresenting == ~releasedWhilePresenting
ReleasedImpliesQuiescent == (phase = "Released") => (inFlightPresents = 0)

====
