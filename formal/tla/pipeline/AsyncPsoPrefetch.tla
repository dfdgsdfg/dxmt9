---- MODULE AsyncPsoPrefetch ----
(*
 * Safety model for DXMT9 Phase 2 Epic 5: Priority-Separated Lookahead Async PSO
 * & Library Pre-Compilation Scheduler.
 *
 * Models two compile lanes sharing a bounded worker pool:
 *  - Urgent lane: synchronous draw/encode misses (`submitUrgent`). Can promote an
 *    unstarted key already waiting in the Prefetch queue without starting a
 *    second compile (`SingleFlight`).
 *  - Prefetch lane: speculative lookahead PSO/shader warming (`submitPrefetch`).
 *    Bounded by `MaxPrefetch` across queued + active prefetch jobs
 *    (`PrefetchCapBounded`) so background warming cannot starve urgent draws
 *    (`UrgentNoHeadOfLineBlock`).
 *  - Lifecycle / Shutdown: `BeginShutdown` stops new admissions and cancels
 *    unstarted prefetch entries; `Destroy` succeeds only after all workers drain
 *    (`QuiescentShutdown`).
 *
 * Counterexamples:
 *  - FaultDuplicateCompile = TRUE: compiles the same key twice in parallel ->
 *    `SingleFlight` violated.
 *  - FaultPrefetchOverflow = TRUE: admits speculative prefetch past MaxPrefetch ->
 *    `PrefetchCapBounded` violated.
 *  - FaultFifoStarvesUrgent = TRUE: worker pops Prefetch while Urgent waits ->
 *    `UrgentNoHeadOfLineBlock` violated.
 *  - FaultAdmitAfterShutdown = TRUE: admits work after shutdown began ->
 *    `NoAdmitAfterShutdown` violated.
 *)
EXTENDS Naturals, FiniteSets

CONSTANTS
  Keys,
  MaxPrefetch,
  MaxWorkers,
  FaultDuplicateCompile,
  FaultPrefetchOverflow,
  FaultFifoStarvesUrgent,
  FaultAdmitAfterShutdown

ASSUME Keys # {}
ASSUME MaxPrefetch \in Nat /\ MaxPrefetch >= 1
ASSUME MaxWorkers \in Nat /\ MaxWorkers >= 1
ASSUME FaultDuplicateCompile \in BOOLEAN
ASSUME FaultPrefetchOverflow \in BOOLEAN
ASSUME FaultFifoStarvesUrgent \in BOOLEAN
ASSUME FaultAdmitAfterShutdown \in BOOLEAN

VARIABLES
  state,
  compiledKey,
  workerKey,
  workerKind,
  shutdown,
  destroyed,
  duplicateDetected,
  workerUrgentAtStart,
  admittedCount,
  admittedAtShutdown

vars == <<state, compiledKey, workerKey, workerKind, shutdown, destroyed,
          duplicateDetected, workerUrgentAtStart, admittedCount, admittedAtShutdown>>

PrefetchPendingCount ==
  Cardinality({k \in Keys : state[k] = "QueuedPrefetch"}) +
  Cardinality({w \in 1..MaxWorkers : workerKind[w] = "Prefetch"})

TypeOK ==
  /\ state \in [Keys -> {"Idle", "QueuedUrgent", "QueuedPrefetch", "Compiling", "Ready"}]
  /\ compiledKey \in [Keys -> Keys \cup {0}]
  /\ workerKey \in [1..MaxWorkers -> Keys \cup {0}]
  /\ workerKind \in [1..MaxWorkers -> {"None", "Urgent", "Prefetch"}]
  /\ shutdown \in BOOLEAN
  /\ destroyed \in BOOLEAN
  /\ duplicateDetected \in BOOLEAN
  /\ workerUrgentAtStart \in [1..MaxWorkers -> BOOLEAN]
  /\ admittedCount \in Nat
  /\ admittedAtShutdown \in Nat

Init ==
  /\ state = [k \in Keys |-> "Idle"]
  /\ compiledKey = [k \in Keys |-> 0]
  /\ workerKey = [w \in 1..MaxWorkers |-> 0]
  /\ workerKind = [w \in 1..MaxWorkers |-> "None"]
  /\ shutdown = FALSE
  /\ destroyed = FALSE
  /\ duplicateDetected = FALSE
  /\ workerUrgentAtStart = [w \in 1..MaxWorkers |-> FALSE]
  /\ admittedCount = 0
  /\ admittedAtShutdown = 0

SubmitPrefetch(k) ==
  /\ k \in Keys
  /\ ~destroyed
  /\ \/ /\ ~shutdown
        /\ \/ /\ state[k] = "Idle"
              /\ (PrefetchPendingCount < MaxPrefetch \/ FaultPrefetchOverflow)
              /\ state' = [state EXCEPT ![k] = "QueuedPrefetch"]
              /\ admittedCount' = admittedCount + 1
              /\ UNCHANGED duplicateDetected
           \/ /\ FaultDuplicateCompile
              /\ state[k] = "Compiling"
              /\ duplicateDetected' = TRUE
              /\ UNCHANGED <<state, admittedCount>>
     \/ /\ FaultAdmitAfterShutdown
        /\ shutdown
        /\ state[k] = "Idle"
        /\ PrefetchPendingCount < MaxPrefetch
        /\ state' = [state EXCEPT ![k] = "QueuedPrefetch"]
        /\ admittedCount' = admittedCount + 1
        /\ UNCHANGED duplicateDetected
  /\ UNCHANGED <<compiledKey, workerKey, workerKind, shutdown, destroyed,
                 workerUrgentAtStart, admittedAtShutdown>>

SubmitUrgent(k) ==
  /\ k \in Keys
  /\ ~destroyed
  /\ \/ /\ ~shutdown
        /\ \/ /\ state[k] \in {"Idle", "QueuedPrefetch"}
              /\ state' = [state EXCEPT ![k] = "QueuedUrgent"]
              /\ admittedCount' = admittedCount + 1
              /\ UNCHANGED duplicateDetected
           \/ /\ FaultDuplicateCompile
              /\ state[k] = "Compiling"
              /\ duplicateDetected' = TRUE
              /\ UNCHANGED <<state, admittedCount>>
     \/ /\ FaultAdmitAfterShutdown
        /\ shutdown
        /\ state[k] \in {"Idle", "QueuedPrefetch"}
        /\ state' = [state EXCEPT ![k] = "QueuedUrgent"]
        /\ admittedCount' = admittedCount + 1
        /\ UNCHANGED duplicateDetected
  /\ UNCHANGED <<compiledKey, workerKey, workerKind, shutdown, destroyed,
                 workerUrgentAtStart, admittedAtShutdown>>

WorkerStart(w) ==
  /\ w \in 1..MaxWorkers
  /\ ~destroyed
  /\ workerKey[w] = 0
  /\ LET urgentKeys == {k \in Keys : state[k] = "QueuedUrgent"}
         prefetchKeys == {k \in Keys : state[k] = "QueuedPrefetch"}
     IN
     \/ /\ urgentKeys # {}
        /\ \E k \in urgentKeys :
             /\ state' = [state EXCEPT ![k] = "Compiling"]
             /\ workerKey' = [workerKey EXCEPT ![w] = k]
             /\ workerKind' = [workerKind EXCEPT ![w] = "Urgent"]
             /\ workerUrgentAtStart' = [workerUrgentAtStart EXCEPT ![w] = FALSE]
     \/ /\ urgentKeys = {}
        /\ prefetchKeys # {}
        /\ \E k \in prefetchKeys :
             /\ state' = [state EXCEPT ![k] = "Compiling"]
             /\ workerKey' = [workerKey EXCEPT ![w] = k]
             /\ workerKind' = [workerKind EXCEPT ![w] = "Prefetch"]
             /\ workerUrgentAtStart' = [workerUrgentAtStart EXCEPT ![w] = (urgentKeys # {})]
     \/ /\ FaultFifoStarvesUrgent
        /\ urgentKeys # {}
        /\ prefetchKeys # {}
        /\ \E k \in prefetchKeys :
             /\ state' = [state EXCEPT ![k] = "Compiling"]
             /\ workerKey' = [workerKey EXCEPT ![w] = k]
             /\ workerKind' = [workerKind EXCEPT ![w] = "Prefetch"]
             /\ workerUrgentAtStart' = [workerUrgentAtStart EXCEPT ![w] = (urgentKeys # {})]
  /\ UNCHANGED <<compiledKey, shutdown, destroyed, duplicateDetected,
                 admittedCount, admittedAtShutdown>>

WorkerComplete(w) ==
  /\ w \in 1..MaxWorkers
  /\ ~destroyed
  /\ workerKey[w] # 0
  /\ LET k == workerKey[w] IN
     /\ state' = [state EXCEPT ![k] = "Ready"]
     /\ compiledKey' = [compiledKey EXCEPT ![k] = k]
     /\ workerKey' = [workerKey EXCEPT ![w] = 0]
     /\ workerKind' = [workerKind EXCEPT ![w] = "None"]
     /\ workerUrgentAtStart' = [workerUrgentAtStart EXCEPT ![w] = FALSE]
  /\ UNCHANGED <<shutdown, destroyed, duplicateDetected, admittedCount, admittedAtShutdown>>

BeginShutdown ==
  /\ ~shutdown
  /\ ~destroyed
  /\ shutdown' = TRUE
  /\ admittedAtShutdown' = admittedCount
  /\ state' = [k \in Keys |-> IF state[k] = "QueuedPrefetch" THEN "Idle" ELSE state[k]]
  /\ UNCHANGED <<compiledKey, workerKey, workerKind, destroyed,
                 duplicateDetected, workerUrgentAtStart, admittedCount>>

Destroy ==
  /\ shutdown
  /\ ~destroyed
  /\ \A w \in 1..MaxWorkers : workerKey[w] = 0
  /\ \A k \in Keys : state[k] \notin {"QueuedUrgent", "QueuedPrefetch", "Compiling"}
  /\ destroyed' = TRUE
  /\ UNCHANGED <<state, compiledKey, workerKey, workerKind, shutdown,
                 duplicateDetected, workerUrgentAtStart, admittedCount, admittedAtShutdown>>

TerminalStutter ==
  /\ destroyed
  /\ UNCHANGED vars

Next ==
  \/ \E k \in Keys : SubmitPrefetch(k) \/ SubmitUrgent(k)
  \/ \E w \in 1..MaxWorkers : WorkerStart(w) \/ WorkerComplete(w)
  \/ BeginShutdown
  \/ Destroy
  \/ TerminalStutter

Spec == Init /\ [][Next]_vars

SingleFlight ==
  /\ ~duplicateDetected
  /\ \A w1, w2 \in 1..MaxWorkers :
       (w1 # w2 /\ workerKey[w1] # 0) => workerKey[w1] # workerKey[w2]

PrefetchCapBounded ==
  PrefetchPendingCount <= MaxPrefetch

UrgentNoHeadOfLineBlock ==
  ~(\E w \in 1..MaxWorkers : workerKind[w] = "Prefetch" /\ workerUrgentAtStart[w])

NoAdmitAfterShutdown ==
  shutdown => (admittedCount = admittedAtShutdown)

QuiescentShutdown ==
  destroyed =>
    /\ shutdown
    /\ \A w \in 1..MaxWorkers : workerKey[w] = 0
    /\ \A k \in Keys : state[k] \notin {"QueuedUrgent", "QueuedPrefetch", "Compiling"}

ReadyImpliesPublished ==
  \A k \in Keys : state[k] = "Ready" => compiledKey[k] = k

FairSpec ==
  /\ Spec
  /\ (\A w \in 1..MaxWorkers : WF_vars(WorkerStart(w)) /\ WF_vars(WorkerComplete(w)))
  /\ WF_vars(Destroy)

StalledWorkerSpec ==
  /\ Spec
  /\ WF_vars(Destroy)

UrgentEventuallyReady ==
  \A k \in Keys : (state[k] = "QueuedUrgent") ~> (state[k] = "Ready")

ShutdownEventuallyDestroys ==
  shutdown ~> destroyed

====
