------------------------- MODULE TracingBatchTransport -------------------------
EXTENDS Naturals, FiniteSets, TLC

(* Executable binding: tracing/batch_transport.hpp. Publication exposes only
   initialized records; recycling follows synchronous persistence; deadline
   expiry retains storage and blocks generation reuse until all owners finish.
   Finite safety model, not a filesystem progress or performance claim. *)
CONSTANT Mode
Blocks == {1, 2}
States == {"Free", "ProducerOwned", "Published", "ConsumerOwned"}
VARIABLES state, initialized, persisted, blockGeneration, generation,
          closed, timedout, stale, earlyRead, earlyRecycle, publishedSnap
vars == <<state, initialized, persisted, blockGeneration, generation,
          closed, timedout, stale, earlyRead, earlyRecycle, publishedSnap>>
Init ==
  /\ state = [b \in Blocks |-> "Free"]
  /\ initialized = [b \in Blocks |-> FALSE]
  /\ persisted = [b \in Blocks |-> FALSE]
  /\ blockGeneration = [b \in Blocks |-> 1]
  /\ generation = 1
  /\ closed = FALSE
  /\ timedout = FALSE
  /\ stale = FALSE
  /\ earlyRead = FALSE
  /\ earlyRecycle = FALSE
  /\ publishedSnap = [b \in Blocks |-> FALSE]
Claim(b) ==
  /\ ~closed /\ state[b] = "Free"
  /\ state' = [state EXCEPT ![b] = "ProducerOwned"]
  /\ initialized' = [initialized EXCEPT ![b] = FALSE]
  /\ persisted' = [persisted EXCEPT ![b] = FALSE]
  /\ blockGeneration' = [blockGeneration EXCEPT ![b] = generation]
  /\ UNCHANGED <<generation, closed, timedout, stale, earlyRead, earlyRecycle, publishedSnap>>
Write(b) ==
  /\ state[b] = "ProducerOwned" /\ ~initialized[b]
  /\ initialized' = [initialized EXCEPT ![b] = TRUE]
  /\ UNCHANGED <<state, persisted, blockGeneration, generation, closed,
                 timedout, stale, earlyRead, earlyRecycle, publishedSnap>>
Publish(b) ==
  /\ state[b] = "ProducerOwned"
  /\ (initialized[b] \/ Mode = "EarlyPublication")
  /\ state' = [state EXCEPT ![b] = "Published"]
  /\ publishedSnap' = [publishedSnap EXCEPT ![b] = TRUE]
  /\ UNCHANGED <<initialized, persisted, blockGeneration, generation, closed,
                 timedout, stale, earlyRead, earlyRecycle>>
Take(b) ==
  /\ state[b] = "Published"
  /\ state' = [state EXCEPT ![b] = "ConsumerOwned"]
  /\ earlyRead' = (earlyRead \/ ~initialized[b])
  /\ UNCHANGED <<initialized, persisted, blockGeneration, generation, closed,
                 timedout, stale, earlyRecycle, publishedSnap>>
Persist(b) ==
  /\ state[b] = "ConsumerOwned" /\ ~persisted[b]
  /\ persisted' = [persisted EXCEPT ![b] = TRUE]
  /\ UNCHANGED <<state, initialized, blockGeneration, generation, closed,
                 timedout, stale, earlyRead, earlyRecycle, publishedSnap>>
Recycle(b) ==
  /\ state[b] = "ConsumerOwned"
  /\ (persisted[b] \/ Mode = "EarlyRecycle")
  /\ state' = [state EXCEPT ![b] = "Free"]
  /\ publishedSnap' = [publishedSnap EXCEPT ![b] = FALSE]
  /\ earlyRecycle' = (earlyRecycle \/ ~persisted[b])
  /\ UNCHANGED <<initialized, persisted, blockGeneration, generation, closed,
                 timedout, stale, earlyRead>>
Close ==
  /\ ~closed /\ closed' = TRUE
  /\ UNCHANGED <<state, initialized, persisted, blockGeneration, generation,
                 timedout, stale, earlyRead, earlyRecycle, publishedSnap>>
Deadline ==
  /\ closed /\ ~timedout /\ timedout' = TRUE
  /\ UNCHANGED <<state, initialized, persisted, blockGeneration, generation,
                 closed, stale, earlyRead, earlyRecycle, publishedSnap>>
Restart ==
  /\ closed /\ generation = 1
  /\ ((\A b \in Blocks : state[b] = "Free") \/ Mode = "LiveReuse")
  /\ generation' = 2
  /\ closed' = FALSE /\ timedout' = FALSE
  /\ stale' = (stale \/ (\E b \in Blocks : state[b] # "Free"))
  /\ UNCHANGED <<state, initialized, persisted, blockGeneration,
                 earlyRead, earlyRecycle, publishedSnap>>
Next == (\E b \in Blocks : Claim(b) \/ Write(b) \/ Publish(b) \/ Take(b) \/
                            Persist(b) \/ Recycle(b)) \/ Close \/ Deadline \/ Restart
TypeOK == /\ state \in [Blocks -> States]
          /\ initialized \in [Blocks -> BOOLEAN]
          /\ persisted \in [Blocks -> BOOLEAN]
          /\ publishedSnap \in [Blocks -> BOOLEAN]
          /\ blockGeneration \in [Blocks -> {1, 2}]
          /\ generation \in {1, 2}
NoUninitializedRead == ~earlyRead
NoRecycleBeforePersistence == ~earlyRecycle
NoLiveGenerationReuse == ~stale
LiveBlocksHaveCurrentGeneration ==
  \A b \in Blocks : state[b] # "Free" => blockGeneration[b] = generation
ProducerStartsUnpersisted ==
  \A b \in Blocks : state[b] = "ProducerOwned" => ~persisted[b]
PublishedSnapshotMatchesOwner ==
  \A b \in Blocks : publishedSnap[b] => state[b] \in {"Published", "ConsumerOwned"}
FreeUnpersistedNotInitialized ==
  \A b \in Blocks : (state[b] = "Free" /\ ~persisted[b]) => ~initialized[b]
PublishedEventuallyFree ==
  \A b \in Blocks : (state[b] = "Published") ~> (state[b] = "Free")
Spec == Init /\ [][Next]_vars
ProgressSpec == Spec /\ (\A b \in Blocks : WF_vars(Take(b)) /\ WF_vars(Persist(b)) /\ WF_vars(Recycle(b)))
=============================================================================
