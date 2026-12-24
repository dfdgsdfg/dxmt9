---- MODULE PeRecorderCommit ----
(***************************************************************************
 * Bounded commit settlement model (Wave 2: dead Capture*/Alias*/Parent*
 * ceremony removed; PoisonReopen negative control added).
 ***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences, TLC, PeRecorderCommitTable

CONSTANTS ByteTokens, HandleTokens, PinTokens, PendingTokens, AliasTokens,
          Mutation, MaxOperations

ASSUME ByteTokens # {} /\ HandleTokens # {} /\ PinTokens # {} /\
       PendingTokens # {} /\ AliasTokens # {}
ASSUME Mutation \in {"Guarded", "EarlyReset", "StuckSuccess", "PoisonReopen"}
ASSUME MaxOperations \in Nat \ {0}

Phases == {"Unsealed", "Sealed", "Accepted", "Draining", "Drained",
           "Reset", "WarmAdvanced", "Poisoned", "Discarded"}

VARIABLES phase, bytes, sealedBytes, recordCount, handleCount, pins,
          pendingRefs, aliases, parentPending, destroyed, bridgeFailures,
          commandAccepted, poisonSeen

vars == <<phase, bytes, sealedBytes, recordCount, handleCount, pins,
          pendingRefs, aliases, parentPending, destroyed, bridgeFailures,
          commandAccepted, poisonSeen>>

Init ==
  /\ phase = "Unsealed"
  /\ bytes = ByteTokens
  /\ sealedBytes = ByteTokens
  /\ recordCount = Cardinality(HandleTokens)
  /\ handleCount = Cardinality(HandleTokens)
  /\ pins = PinTokens
  /\ pendingRefs = PendingTokens
  /\ aliases = AliasTokens
  /\ parentPending = TRUE
  /\ destroyed = <<>>
  /\ bridgeFailures = 0
  /\ commandAccepted = FALSE
  /\ poisonSeen = FALSE

SealSuccess ==
  /\ phase = "Unsealed"
  /\ CommitMatches("Unsealed", "SealAccepted", "Sealed", "Seal",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Sealed"
  /\ sealedBytes' = bytes
  /\ UNCHANGED <<bytes, recordCount, handleCount, pins, pendingRefs,
                 aliases, parentPending, destroyed, bridgeFailures,
                 commandAccepted, poisonSeen>>

SealFailure ==
  /\ phase = "Unsealed"
  /\ bridgeFailures < MaxOperations
  /\ CommitMatches("Unsealed", "SealFailed", "Unsealed", "Retry",
                   TRUE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Unsealed"
  /\ bridgeFailures' = bridgeFailures + 1
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pins,
                 pendingRefs, aliases, parentPending, destroyed,
                 commandAccepted, poisonSeen>>

BridgePreEffectFailure ==
  /\ phase = "Sealed"
  /\ bridgeFailures < MaxOperations
  /\ CommitMatches("Sealed", "BridgePreEffectFailed", "Sealed", "Retry",
                   TRUE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Sealed"
  /\ bridgeFailures' = bridgeFailures + 1
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pins,
                 pendingRefs, aliases, parentPending, destroyed,
                 commandAccepted, poisonSeen>>

BridgeEffectUnknown ==
  /\ phase = "Sealed"
  /\ bridgeFailures < MaxOperations
  /\ CommitMatches("Sealed", "BridgeEffectUnknown", "Poisoned", "FailStop",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Poisoned"
  /\ poisonSeen' = TRUE
  /\ bridgeFailures' = bridgeFailures + 1
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pins,
                 pendingRefs, aliases, parentPending, destroyed,
                 commandAccepted>>

PoisonReopen ==
  /\ Mutation = "PoisonReopen"
  /\ phase = "Poisoned"
  /\ phase' = "Unsealed"
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pins,
                 pendingRefs, aliases, parentPending, destroyed,
                 bridgeFailures, commandAccepted, poisonSeen>>

BridgeSuccess ==
  /\ phase = "Sealed"
  /\ CommitMatches("Sealed", "BridgeAccepted", "Accepted", "AcceptCommand",
                   FALSE, TRUE, FALSE, FALSE, FALSE)
  /\ phase' = "Accepted"
  /\ commandAccepted' = TRUE
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pins,
                 pendingRefs, aliases, parentPending, destroyed,
                 bridgeFailures, poisonSeen>>

BeginDrain ==
  /\ phase = "Accepted"
  /\ CommitMatches("Accepted", "DrainPending", "Draining", "BeginDrain",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Draining"
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pins,
                 pendingRefs, aliases, parentPending, destroyed,
                 bridgeFailures, commandAccepted, poisonSeen>>

DrainComplete ==
  /\ phase = "Draining"
  /\ CommitMatches("Draining", "DrainComplete", "Drained", "FinishDrain",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Drained"
  /\ aliases' = {}
  /\ parentPending' = FALSE
  /\ pendingRefs' = {}
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pins,
                 destroyed, bridgeFailures, commandAccepted, poisonSeen>>

BuilderReset ==
  /\ ((phase = "Drained" /\
       CommitMatches("Drained", "BuilderReset", "Reset", "ResetBuilder",
                     FALSE, FALSE, FALSE, TRUE, FALSE))
      \/ (phase = "Draining" /\ Mutation = "EarlyReset"))
  /\ phase' = "Reset"
  /\ bytes' = {}
  /\ recordCount' = 0
  /\ handleCount' = 0
  /\ UNCHANGED <<sealedBytes, pins, pendingRefs, aliases, parentPending,
                 destroyed, bridgeFailures, commandAccepted, poisonSeen>>

WarmEpochAdvance ==
  /\ phase = "Reset"
  /\ CommitMatches("Reset", "WarmEpochAdvance", "WarmAdvanced",
                   "AdvanceWarmEpoch", FALSE, FALSE, FALSE, FALSE, TRUE)
  /\ phase' = "WarmAdvanced"
  /\ pins' = {}
  /\ UNCHANGED <<bytes, sealedBytes, recordCount, handleCount, pendingRefs,
                 aliases, parentPending, destroyed, bridgeFailures,
                 commandAccepted, poisonSeen>>

Complete ==
  /\ phase = "WarmAdvanced"
  /\ CommitMatches("WarmAdvanced", "DrainComplete", "Unsealed", "NoOp",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = IF Mutation = "StuckSuccess" THEN "WarmAdvanced" ELSE "Unsealed"
  /\ sealedBytes' = {}
  /\ bytes' = ByteTokens
  /\ recordCount' = Cardinality(HandleTokens)
  /\ handleCount' = Cardinality(HandleTokens)
  /\ pins' = PinTokens
  /\ pendingRefs' = PendingTokens
  /\ aliases' = AliasTokens
  /\ parentPending' = TRUE
  /\ destroyed' = <<>>
  /\ bridgeFailures' = 0
  /\ commandAccepted' = IF Mutation = "StuckSuccess"
                            THEN commandAccepted ELSE FALSE
  /\ poisonSeen' = FALSE

Discard ==
  /\ phase # "Discarded"
  /\ ~(Mutation = "StuckSuccess" /\ phase = "WarmAdvanced")
  /\ (CommitMatches(phase, "ExplicitDiscard", "Discarded", "DiscardAll",
                    FALSE, FALSE, FALSE, TRUE, FALSE)
      \/ CommitMatches(phase, "DeviceReset", "Discarded", "DiscardAll",
                       FALSE, FALSE, FALSE, TRUE, FALSE))
  /\ phase' = "Discarded"
  /\ bytes' = {}
  /\ sealedBytes' = {}
  /\ recordCount' = 0
  /\ handleCount' = 0
  /\ pins' = {}
  /\ pendingRefs' = {}
  /\ aliases' = {}
  /\ parentPending' = FALSE
  /\ commandAccepted' = FALSE
  /\ poisonSeen' = FALSE
  /\ UNCHANGED <<destroyed, bridgeFailures>>

Next ==
  SealSuccess \/ SealFailure \/ BridgePreEffectFailure \/
  BridgeEffectUnknown \/ PoisonReopen \/ BridgeSuccess \/
  BeginDrain \/ DrainComplete \/ BuilderReset \/
  WarmEpochAdvance \/ Complete \/ Discard

TypeOK ==
  /\ phase \in Phases
  /\ bytes \subseteq ByteTokens
  /\ sealedBytes \subseteq ByteTokens
  /\ recordCount \in Nat
  /\ handleCount \in Nat
  /\ pins \subseteq PinTokens
  /\ pendingRefs \subseteq PendingTokens
  /\ aliases \subseteq AliasTokens
  /\ parentPending \in BOOLEAN
  /\ bridgeFailures \in Nat
  /\ commandAccepted \in BOOLEAN
  /\ poisonSeen \in BOOLEAN

RetryProjectionStable == phase = "Sealed" /\ bridgeFailures > 0 =>
  /\ bytes = sealedBytes
  /\ recordCount = Cardinality(HandleTokens)
  /\ handleCount = Cardinality(HandleTokens)
  /\ pins = PinTokens
  /\ pendingRefs = PendingTokens

NoEarlyDrainReset == Cardinality(pendingRefs) > 0 =>
  phase \notin {"Reset", "WarmAdvanced", "Discarded"}

AcceptedCommandStable == commandAccepted =>
  phase \notin {"Unsealed", "Sealed"}

PoisonedStaysPoisoned ==
  poisonSeen => phase \in {"Poisoned", "Discarded"}

DiscardDrains == phase = "Discarded" =>
  /\ bytes = {}
  /\ pins = {}
  /\ pendingRefs = {}

ReusableWarmCompletion ==
  []((phase = "WarmAdvanced") ~>
      ((phase = "Unsealed" /\ ~commandAccepted) \/ phase = "Discarded"))

SuccessfulInternalSettlement ==
  []((phase = "Accepted") ~>
      ((phase = "Unsealed" /\ ~commandAccepted) \/ phase = "Discarded"))

Spec == Init /\ [][Next]_vars /\
        WF_vars(BeginDrain) /\ WF_vars(DrainComplete) /\
        WF_vars(BuilderReset) /\ WF_vars(WarmEpochAdvance) /\
        WF_vars(Complete)

Progress == [](phase = "Draining" ~> (phase = "Drained" \/ phase = "Discarded"))

THEOREM Spec => []TypeOK /\ []RetryProjectionStable /\ []NoEarlyDrainReset /\
                 []AcceptedCommandStable /\ []PoisonedStaysPoisoned /\
                 []DiscardDrains

====
