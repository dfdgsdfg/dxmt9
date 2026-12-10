---- MODULE UnifiedShaderIrPipeline ----
EXTENDS Naturals

CONSTANTS
  AllowBypassAbi,
  AllowDualClipDistance,
  AllowAirBypassFallback

VARIABLES
  irStage,
  abiApplied,
  hasClipPlanes,
  clipDeclCount,
  argbufMode,
  usedSlots,
  airEligible,
  coreIrEpoch,
  backendChoice,
  cacheCommitted

vars == <<
  irStage, abiApplied, hasClipPlanes, clipDeclCount, argbufMode,
  usedSlots, airEligible, coreIrEpoch, backendChoice, cacheCommitted
>>

Stages == {"Decoded", "CoreIr", "OptimizedIr", "PostAbiIr", "Emitted"}

Init ==
  /\ irStage = "Decoded"
  /\ abiApplied = FALSE
  /\ hasClipPlanes \in BOOLEAN
  /\ clipDeclCount = 0
  /\ argbufMode \in BOOLEAN
  /\ usedSlots = {}
  /\ airEligible = ~argbufMode
  /\ coreIrEpoch = 1
  /\ backendChoice = "None"
  /\ cacheCommitted = "None"

LowerCore ==
  /\ irStage = "Decoded"
  /\ irStage' = "CoreIr"
  /\ UNCHANGED <<
       abiApplied, hasClipPlanes, clipDeclCount, argbufMode,
       usedSlots, airEligible, coreIrEpoch, backendChoice, cacheCommitted
     >>

OptimizeCore ==
  /\ irStage = "CoreIr"
  /\ irStage' = "OptimizedIr"
  /\ UNCHANGED <<
       abiApplied, hasClipPlanes, clipDeclCount, argbufMode,
       usedSlots, airEligible, coreIrEpoch, backendChoice, cacheCommitted
     >>

LowerRuntimeAbi ==
  /\ irStage = "OptimizedIr"
  /\ irStage' = "PostAbiIr"
  /\ abiApplied' = TRUE
  /\ clipDeclCount' = IF hasClipPlanes THEN 1 ELSE 0
  /\ usedSlots' = IF argbufMode THEN {"buf30", "buf5"} ELSE {"buf0", "buf3", "buf5"}
  /\ UNCHANGED <<hasClipPlanes, argbufMode, airEligible, coreIrEpoch, backendChoice, cacheCommitted>>

FaultDualClip ==
  /\ AllowDualClipDistance
  /\ irStage = "PostAbiIr"
  /\ clipDeclCount = 1
  /\ clipDeclCount' = 2
  /\ UNCHANGED <<
       irStage, abiApplied, hasClipPlanes, argbufMode,
       usedSlots, airEligible, coreIrEpoch, backendChoice, cacheCommitted
     >>

EmitMsl ==
  /\ (irStage = "PostAbiIr" \/ (AllowBypassAbi /\ irStage = "OptimizedIr"))
  /\ irStage' = "Emitted"
  /\ backendChoice' = "MSL"
  /\ cacheCommitted' = "MSL"
  /\ UNCHANGED <<abiApplied, hasClipPlanes, clipDeclCount, argbufMode, usedSlots, airEligible, coreIrEpoch>>

EmitAirOrFailClosed ==
  /\ (irStage = "PostAbiIr" \/ (AllowBypassAbi /\ irStage = "OptimizedIr"))
  /\ irStage' = "Emitted"
  /\ IF airEligible \/ AllowAirBypassFallback
     THEN /\ backendChoice' = "AIR"
          /\ cacheCommitted' = "AIR"
     ELSE /\ backendChoice' = "MSL"
          /\ cacheCommitted' = "MSL"
  /\ UNCHANGED <<abiApplied, hasClipPlanes, clipDeclCount, argbufMode, usedSlots, airEligible, coreIrEpoch>>

Next ==
  \/ LowerCore
  \/ OptimizeCore
  \/ LowerRuntimeAbi
  \/ FaultDualClip
  \/ EmitMsl
  \/ EmitAirOrFailClosed
  \/ UNCHANGED vars

Spec == Init /\ [][Next]_vars

SingleIrIdentity ==
  (cacheCommitted /= "None") => (abiApplied /\ coreIrEpoch = 1)

NoBypassAbiContract ==
  (irStage = "Emitted") => abiApplied

SingleClipDistanceInvariant ==
  clipDeclCount <= 1

FailClosedAirFallback ==
  (cacheCommitted = "AIR") => airEligible

SlotDisjointnessInvariant ==
  ~("buf30" \in usedSlots /\ ("buf0" \in usedSlots \/ "buf3" \in usedSlots))

====
