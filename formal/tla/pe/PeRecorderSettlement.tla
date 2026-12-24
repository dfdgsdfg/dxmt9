---- MODULE PeRecorderSettlement ----
(***************************************************************************
 * Composed producer settlement model (Wave 2: dead Capture*/Alias*/Parent*
 * ceremony removed to match 5-state PeChunkCommitFsm and pe_tables.toml).
 ***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences, PeRecorderCommitTable,
        PeRecorderSettlementTable

CONSTANTS Mutation
ASSUME Mutation \in {"Guarded", "BridgeRetry", "CapacityPreConsume",
                     "EarlyReset"}

PriorToken == [ordinal |-> 0]
Token == [ordinal |-> 1]
Phases == {"CapacityPre", "Sealed", "BridgeAccepted", "Draining",
           "Drained", "Reset", "Warm", "Emit", "CapacityPost", "Done",
           "PostFailed", "Poisoned", "Recovered"}

VARIABLES phase, pending, durable, builderOrdinal, recordCount, handleCount,
          payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
          pendingRefs, aliases, parentPending, effectUnknownSeen,
          unattemptedConsumed, warmAdvanced

vars == <<phase, pending, durable, builderOrdinal, recordCount, handleCount,
          payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
          pendingRefs, aliases, parentPending, effectUnknownSeen,
          unattemptedConsumed, warmAdvanced>>

Init ==
  /\ phase = "CapacityPre" /\ pending = {Token} /\ durable = {PriorToken}
  /\ builderOrdinal = 0 /\ recordCount = 0 /\ handleCount = 0
  /\ payloadBytes = 0 /\ acceptedRecord = FALSE /\ acceptedEver = FALSE
  /\ commandAccepted = FALSE
  /\ pendingRefs = {"parent"} /\ aliases = {"alias0"} /\ parentPending = TRUE
  /\ effectUnknownSeen = FALSE /\ unattemptedConsumed = FALSE
  /\ warmAdvanced = FALSE

CapacityPreFailure ==
  /\ phase = "CapacityPre"
  /\ SettlementMatches("CapacityPre", "FailedPreEffect", "RetryUnattempted",
                       FALSE, TRUE, FALSE, FALSE)
  /\ unattemptedConsumed' = (Mutation = "CapacityPreConsume")
  /\ UNCHANGED <<phase, pending, durable, builderOrdinal, recordCount,
                 handleCount, payloadBytes, acceptedRecord, acceptedEver,
                 commandAccepted, pendingRefs, aliases, parentPending,
                 effectUnknownSeen, warmAdvanced>>

Seal ==
  /\ phase = "CapacityPre"
  /\ CommitMatches("Unsealed", "SealAccepted", "Sealed", "Seal",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Sealed" /\ pending' = {Token}
  /\ UNCHANGED <<durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, effectUnknownSeen,
                 unattemptedConsumed, warmAdvanced>>

BridgePreEffectFailure ==
  /\ phase = "Sealed"
  /\ CommitMatches("Sealed", "BridgePreEffectFailed", "Sealed", "Retry",
                   TRUE, FALSE, FALSE, FALSE, FALSE)
  /\ UNCHANGED vars

BridgeEffectUnknown ==
  /\ phase = "Sealed"
  /\ SettlementMatches("Bridge", "FailedEffectUnknown", "PoisonFailStop",
                       FALSE, FALSE, FALSE, TRUE)
  /\ CommitMatches("Sealed", "BridgeEffectUnknown", "Poisoned", "FailStop",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = IF Mutation = "BridgeRetry" THEN "CapacityPre" ELSE "Poisoned"
  /\ effectUnknownSeen' = TRUE
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, unattemptedConsumed,
                 warmAdvanced>>

BridgeAccepted ==
  /\ phase = "Sealed"
  /\ SettlementMatches("Bridge", "Succeeded", "Continue",
                       TRUE, FALSE, FALSE, FALSE)
  /\ CommitMatches("Sealed", "BridgeAccepted", "Accepted", "AcceptCommand",
                   FALSE, TRUE, FALSE, FALSE, FALSE)
  /\ phase' = "BridgeAccepted" /\ commandAccepted' = TRUE
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, pendingRefs,
                 aliases, parentPending, effectUnknownSeen,
                 unattemptedConsumed, warmAdvanced>>

BeginDrain ==
  /\ phase = "BridgeAccepted"
  /\ CommitMatches("Accepted", "DrainPending", "Draining",
                   "BeginDrain", FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Draining"
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, effectUnknownSeen,
                 unattemptedConsumed, warmAdvanced>>

DrainComplete ==
  /\ phase = "Draining"
  /\ CommitMatches("Draining", "DrainComplete", "Drained", "FinishDrain",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Drained" /\ aliases' = {} /\ parentPending' = FALSE
  /\ pendingRefs' = {}
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 effectUnknownSeen, unattemptedConsumed, warmAdvanced>>

BuilderReset ==
  /\ (phase = "Drained" \/ (phase = "BridgeAccepted" /\ Mutation = "EarlyReset"))
  /\ phase' = "Reset" /\ recordCount' = 0 /\ handleCount' = 0
  /\ payloadBytes' = 0 /\ acceptedRecord' = FALSE
  /\ UNCHANGED <<pending, durable, builderOrdinal, acceptedEver,
                 commandAccepted, pendingRefs, aliases, parentPending,
                 effectUnknownSeen, unattemptedConsumed, warmAdvanced>>

WarmAdvance ==
  /\ phase = "Reset"
  /\ CommitMatches("Reset", "WarmEpochAdvance", "WarmAdvanced",
                   "AdvanceWarmEpoch", FALSE, FALSE, FALSE, FALSE, TRUE)
  /\ phase' = "Warm" /\ warmAdvanced' = TRUE
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, effectUnknownSeen,
                 unattemptedConsumed>>

CapacityPreSuccess ==
  /\ phase = "Warm"
  /\ CommitMatches("WarmAdvanced", "DrainComplete", "Unsealed", "NoOp",
                   FALSE, FALSE, FALSE, FALSE, FALSE)
  /\ SettlementMatches("CapacityPre", "Succeeded", "Continue",
                       FALSE, FALSE, FALSE, FALSE)
  /\ phase' = "Emit"
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, effectUnknownSeen,
                 unattemptedConsumed, warmAdvanced>>

EmitterFailure ==
  /\ phase = "Emit"
  /\ SettlementMatches("Emitter", "FailedPreEffect", "RollbackEmitter",
                       FALSE, TRUE, TRUE, FALSE)
  /\ phase' = "Emit"
  /\ UNCHANGED vars

EmitterAccepted ==
  /\ phase = "Emit"
  /\ SettlementMatches("Emitter", "Succeeded", "KeepAccepted",
                       TRUE, FALSE, FALSE, FALSE)
  /\ phase' = "CapacityPost" /\ pending' = {}
  /\ durable' = durable \union {Token}
  /\ builderOrdinal' = Token.ordinal /\ recordCount' = 1
  /\ handleCount' = 1 /\ payloadBytes' = 1 /\ acceptedRecord' = TRUE
  /\ acceptedEver' = TRUE
  /\ UNCHANGED <<commandAccepted, pendingRefs, aliases, parentPending,
                 effectUnknownSeen, unattemptedConsumed, warmAdvanced>>

CapacityPostAccepted ==
  /\ phase = "CapacityPost"
  /\ SettlementMatches("CapacityPost", "Succeeded", "Continue",
                       TRUE, FALSE, FALSE, FALSE)
  /\ phase' = "Done"
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, effectUnknownSeen,
                 unattemptedConsumed, warmAdvanced>>

CapacityPostPreEffectFailure ==
  /\ phase = "CapacityPost"
  /\ SettlementMatches("CapacityPost", "FailedPreEffect", "KeepAccepted",
                       TRUE, TRUE, FALSE, FALSE)
  /\ phase' = "PostFailed"
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, effectUnknownSeen,
                 unattemptedConsumed, warmAdvanced>>

CapacityPostEffectUnknown ==
  /\ phase = "CapacityPost"
  /\ SettlementMatches("CapacityPost", "FailedEffectUnknown", "PoisonFailStop",
                       TRUE, FALSE, FALSE, TRUE)
  /\ phase' = "Poisoned" /\ effectUnknownSeen' = TRUE
  /\ UNCHANGED <<pending, durable, builderOrdinal, recordCount, handleCount,
                 payloadBytes, acceptedRecord, acceptedEver, commandAccepted,
                 pendingRefs, aliases, parentPending, unattemptedConsumed,
                 warmAdvanced>>

DeviceResetRecovery ==
  /\ phase = "Poisoned"
  /\ CommitMatches("Poisoned", "DeviceReset", "Discarded", "DiscardAll",
                   FALSE, FALSE, FALSE, TRUE, FALSE)
  /\ phase' = "Recovered" /\ pending' = {} /\ durable' = {}
  /\ recordCount' = 0 /\ handleCount' = 0 /\ payloadBytes' = 0
  /\ acceptedRecord' = FALSE /\ commandAccepted' = FALSE
  /\ pendingRefs' = {} /\ aliases' = {} /\ parentPending' = FALSE
  /\ warmAdvanced' = FALSE
  /\ UNCHANGED <<builderOrdinal, acceptedEver, effectUnknownSeen,
                 unattemptedConsumed>>

Next == CapacityPreFailure \/ Seal \/ BridgePreEffectFailure \/
        BridgeEffectUnknown \/ BridgeAccepted \/ BeginDrain \/
        DrainComplete \/ BuilderReset \/ WarmAdvance \/ CapacityPreSuccess \/
        EmitterFailure \/ EmitterAccepted \/ CapacityPostAccepted \/
        CapacityPostPreEffectFailure \/ CapacityPostEffectUnknown \/
        DeviceResetRecovery

TypeOK == phase \in Phases /\ pending \subseteq {Token} /\
          durable \subseteq {PriorToken, Token}
CapacityPreDoesNotConsume == ~unattemptedConsumed
ExactPendingConservation ==
  phase \in {"CapacityPre", "Sealed", "BridgeAccepted",
             "Draining", "Drained", "Reset", "Warm", "Emit"} =>
    pending = {Token} /\ durable = {PriorToken}
CapacityPostSettlementPreservesAccepted ==
  phase \in {"CapacityPost", "Done", "PostFailed"} =>
    pending = {} /\ Token \in durable /\ acceptedRecord
BridgeEffectUnknownFailStop ==
  effectUnknownSeen => phase \in {"Poisoned", "Recovered"}
NoEarlyDrainReset ==
  phase \in {"Reset", "Warm", "Emit", "CapacityPost", "Done", "PostFailed"} =>
    pendingRefs = {} /\ aliases = {} /\ ~parentPending

FairSettlement == WF_vars(BeginDrain) /\ WF_vars(DrainComplete) /\
                  WF_vars(BuilderReset) /\ WF_vars(WarmAdvance) /\
                  WF_vars(CapacityPreSuccess)
SuccessfulCapacityFlushProgress == phase = "BridgeAccepted" ~> phase = "Emit"

Spec == Init /\ [][Next]_vars /\ FairSettlement
====
