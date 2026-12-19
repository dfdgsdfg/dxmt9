---- MODULE MidChunkMultiCbSplit ----
EXTENDS Naturals

\* Bounded temporal safety model for F-BACK-5.2:
\* Splitting a single chunk across 1..MaxSubCbs sub-command-buffers sharing one
\* chunk seqId under MidChunkCommitPolicy::PerRenderPass / PerNRecords.
\*
\* Verifies:
\*   1. NoEarlyChunkCompletion: chunk seqId is NEVER signaled until all K sub-CBs
\*      complete (or after fail-stop prefix drain of all committed prefix sub-CBs).
\*   2. NoLeakedPrefixLeasesAfterFailStop: on mid-split error, fail-stop drains
\*      every committed prefix sub-CB and releases all prefix leases to 0.
\*   3. SerialSubCbOrder: subCompleted <= subCommitted <= MaxSubCbs at all states.

CONSTANTS
  MaxSubCbs,
  AllowEarlyCompletion,
  AllowLeakedPrefixLease

VARIABLES
  subCommitted,
  subCompleted,
  prefixLeasesHeld,
  failStopped,
  chunkSignaled,
  earlyCompleted

vars == <<subCommitted, subCompleted, prefixLeasesHeld,
          failStopped, chunkSignaled, earlyCompleted>>

TypeOK ==
  /\ subCommitted \in 0..MaxSubCbs
  /\ subCompleted \in 0..MaxSubCbs
  /\ prefixLeasesHeld \in 0..MaxSubCbs
  /\ failStopped \in BOOLEAN
  /\ chunkSignaled \in BOOLEAN
  /\ earlyCompleted \in BOOLEAN

Init ==
  /\ subCommitted = 0
  /\ subCompleted = 0
  /\ prefixLeasesHeld = 0
  /\ failStopped = FALSE
  /\ chunkSignaled = FALSE
  /\ earlyCompleted = FALSE

\* Commit next sub-CB (acquiring one prefix lease for its bindings/allocations)
CommitSubCb ==
  /\ ~failStopped
  /\ ~chunkSignaled
  /\ subCommitted < MaxSubCbs
  /\ subCommitted' = subCommitted + 1
  /\ prefixLeasesHeld' = prefixLeasesHeld + 1
  /\ UNCHANGED <<subCompleted, failStopped, chunkSignaled, earlyCompleted>>

\* Mid-split error after at least 1 sub-CB committed (before MaxSubCbs reached)
MidSplitFailStop ==
  /\ ~failStopped
  /\ ~chunkSignaled
  /\ subCommitted > 0
  /\ subCommitted < MaxSubCbs
  /\ failStopped' = TRUE
  /\ UNCHANGED <<subCommitted, subCompleted, prefixLeasesHeld, chunkSignaled, earlyCompleted>>

\* GPU completes the next in-order sub-CB and releases its prefix lease
\* (unless AllowLeakedPrefixLease fault leaks the lease during fail-stop drain).
CompleteSubCb ==
  /\ subCompleted < subCommitted
  /\ subCompleted' = subCompleted + 1
  /\ IF failStopped /\ AllowLeakedPrefixLease THEN
       prefixLeasesHeld' = prefixLeasesHeld
     ELSE
       prefixLeasesHeld' = prefixLeasesHeld - 1
  /\ UNCHANGED <<subCommitted, failStopped, chunkSignaled, earlyCompleted>>

\* Signal chunk seqId completion:
\*   Legal iff (subCompleted = MaxSubCbs) \/ (failStopped /\ subCompleted = subCommitted /\ prefixLeasesHeld = 0)
\*   Negative control AllowEarlyCompletion permits signaling on subCompleted >= 1 < MaxSubCbs.
SignalChunkComplete ==
  /\ ~chunkSignaled
  /\ ( (subCompleted = MaxSubCbs /\ ~failStopped)
       \/ (failStopped /\ subCompleted = subCommitted /\ prefixLeasesHeld = 0)
       \/ (AllowEarlyCompletion /\ ~failStopped /\ subCompleted >= 1 /\ subCompleted < MaxSubCbs) )
  /\ earlyCompleted' = (earlyCompleted \/ (~failStopped /\ subCompleted < MaxSubCbs))
  /\ chunkSignaled' = TRUE
  /\ UNCHANGED <<subCommitted, subCompleted, prefixLeasesHeld, failStopped>>

TerminalIdle ==
  /\ (chunkSignaled \/ (failStopped /\ subCompleted = subCommitted))
  /\ UNCHANGED vars

Next ==
  \/ CommitSubCb
  \/ MidSplitFailStop
  \/ CompleteSubCb
  \/ SignalChunkComplete
  \/ TerminalIdle

Spec == Init /\ [][Next]_vars

\* Safety Invariants
SerialSubCbOrder == subCompleted <= subCommitted
NoEarlyChunkCompletion ==
  /\ ~earlyCompleted
  /\ chunkSignaled => ((~failStopped /\ subCompleted = MaxSubCbs)
                        \/ (failStopped /\ subCompleted = subCommitted))
NoLeakedPrefixLeasesAfterFailStop ==
  (failStopped /\ subCompleted = subCommitted) => (prefixLeasesHeld = 0)

====
