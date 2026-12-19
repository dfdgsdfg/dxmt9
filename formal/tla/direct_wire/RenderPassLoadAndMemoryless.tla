---- MODULE RenderPassLoadAndMemoryless ----
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS
  SkipPromoteOnLoadOrStore,
  ForceDontCareAfterStore,
  AllowPartialFullscreenOverwrite

Aspects == {"Color", "Depth"}
MaxWrites == 3

VARIABLES
  storageMode,
  residencyAdded,
  undefinedAspects,
  hasValidData,
  logicalVal,
  dramVal,
  nextWriteVal,
  invalidOpObserved,
  observedMismatch

vars == <<
  storageMode, residencyAdded, undefinedAspects, hasValidData,
  logicalVal, dramVal, nextWriteVal, invalidOpObserved, observedMismatch
>>

Init ==
  /\ storageMode = "Memoryless"
  /\ residencyAdded = FALSE
  /\ undefinedAspects = Aspects
  /\ hasValidData = [a \in Aspects |-> FALSE]
  /\ logicalVal = [a \in Aspects |-> 0]
  /\ dramVal = [a \in Aspects |-> 0]
  /\ nextWriteVal = 1
  /\ invalidOpObserved = FALSE
  /\ observedMismatch = FALSE

RunPass ==
  /\ nextWriteVal <= MaxWrites
  /\ \E useMask \in (SUBSET Aspects) \ {{}},
        clearMask \in SUBSET Aspects,
        fullscreenOpaqueMask \in SUBSET Aspects,
        liveAfterMask \in SUBSET Aspects :
       LET loadAction == [a \in useMask |->
             IF ForceDontCareAfterStore /\ (a \notin undefinedAspects)
             THEN "DontCare"
             ELSE IF a \in clearMask
                  THEN "Clear"
                  ELSE IF a \in undefinedAspects
                       THEN "DontCare"
                       ELSE IF a \in fullscreenOpaqueMask
                            THEN "DontCare"
                            ELSE IF AllowPartialFullscreenOverwrite
                                 THEN "DontCare"
                                 ELSE "Load"]
           storeAction == [a \in useMask |->
             IF a \in liveAfterMask
             THEN "Store"
             ELSE "DontCare"]
           needsPrivate ==
             \E a \in useMask :
               loadAction[a] = "Load" \/ storeAction[a] = "Store"
           nextStorage ==
             IF storageMode = "Memoryless" /\ needsPrivate /\ ~SkipPromoteOnLoadOrStore
             THEN "Private"
             ELSE storageMode
           invalidNow ==
             nextStorage = "Memoryless" /\ needsPrivate
           mismatchNow ==
             \E a \in useMask :
               /\ hasValidData[a]
               /\ a \notin clearMask
               /\ a \notin fullscreenOpaqueMask
               /\ (loadAction[a] = "DontCare" \/
                   (loadAction[a] = "Load" /\ dramVal[a] # logicalVal[a]))
       IN /\ storageMode' = nextStorage
          /\ residencyAdded' = (residencyAdded \/ (nextStorage = "Private"))
          /\ invalidOpObserved' = (invalidOpObserved \/ invalidNow)
          /\ observedMismatch' = (observedMismatch \/ mismatchNow)
          /\ hasValidData' = [a \in Aspects |->
               IF a \in useMask THEN (storeAction[a] = "Store") ELSE hasValidData[a]]
          /\ logicalVal' = [a \in Aspects |->
               IF a \in useMask THEN nextWriteVal ELSE logicalVal[a]]
          /\ dramVal' = [a \in Aspects |->
               IF a \in useMask /\ storeAction[a] = "Store" /\ nextStorage = "Private"
               THEN nextWriteVal
               ELSE dramVal[a]]
          /\ undefinedAspects' =
               {a \in Aspects :
                  IF a \in useMask
                  THEN storeAction[a] # "Store"
                  ELSE a \in undefinedAspects}
          /\ nextWriteVal' = nextWriteVal + 1

PresentDiscard ==
  /\ undefinedAspects' = Aspects
  /\ hasValidData' = [a \in Aspects |-> FALSE]
  /\ UNCHANGED <<storageMode, residencyAdded, logicalVal, dramVal,
                 nextWriteVal, invalidOpObserved, observedMismatch>>

Next ==
  \/ RunPass
  \/ PresentDiscard

TypeOK ==
  /\ storageMode \in {"Memoryless", "Private"}
  /\ residencyAdded = (storageMode = "Private")
  /\ undefinedAspects \subseteq Aspects

NoInvalidMemorylessLoadOrStore == ~invalidOpObserved

ObservedMatchesReference == ~observedMismatch

Spec == Init /\ [][Next]_vars
====
