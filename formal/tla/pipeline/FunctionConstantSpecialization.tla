---- MODULE FunctionConstantSpecialization ----
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS
  SourceHashes,
  X8Masks,
  AlphaTestModes,
  FogModes,
  OmitFcFromL2Key,
  IgnoreAlphaTestFc

VARIABLES
  libCache,
  libCompileCount,
  psoCache,
  lastServed

vars == <<libCache, libCompileCount, psoCache, lastServed>>

Variant ==
  [source: SourceHashes, x8Mask: X8Masks, alphaTest: AlphaTestModes, fog: FogModes]

L2Key(v) ==
  IF OmitFcFromL2Key
  THEN <<v.source, 0, 0, 0>>
  ELSE <<v.source, v.x8Mask, v.alphaTest, v.fog>>

Init ==
  /\ libCache = [s \in SourceHashes |-> "None"]
  /\ libCompileCount = [s \in SourceHashes |-> 0]
  /\ psoCache = [k \in {} |-> {}]
  /\ lastServed = <<>>

CompileL1(s) ==
  /\ libCache[s] = "None"
  /\ libCache' = [libCache EXCEPT ![s] = "Ready"]
  /\ libCompileCount' = [libCompileCount EXCEPT ![s] = @ + 1]

KeepL1 ==
  /\ UNCHANGED <<libCache, libCompileCount>>

RequestPso(v) ==
  /\ IF libCache[v.source] = "None"
     THEN CompileL1(v.source)
     ELSE KeepL1
  /\ LET k == L2Key(v)
     IN IF k \in DOMAIN psoCache
        THEN /\ psoCache' = psoCache
             /\ lastServed' = <<[variant |-> v, pso |-> psoCache[k]]>>
        ELSE LET pso == [
                    source |-> v.source,
                    x8Mask |-> v.x8Mask,
                    alphaTest |-> v.alphaTest,
                    fog |-> v.fog,
                    hasDiscard |-> IF IgnoreAlphaTestFc THEN TRUE ELSE (v.alphaTest # 0)
                 ]
             IN /\ psoCache' = psoCache @@ (k :> pso)
                /\ lastServed' = <<[variant |-> v, pso |-> pso]>>

Next ==
  \E v \in Variant : RequestPso(v)

Spec == Init /\ [][Next]_vars

L1ReuseAcrossFunctionConstants ==
  \A s \in SourceHashes : libCompileCount[s] <= 1

SpecializedPsoMatchesVariant ==
  Len(lastServed) > 0 =>
    /\ lastServed[1].pso.source = lastServed[1].variant.source
    /\ lastServed[1].pso.x8Mask = lastServed[1].variant.x8Mask
    /\ lastServed[1].pso.alphaTest = lastServed[1].variant.alphaTest
    /\ lastServed[1].pso.fog = lastServed[1].variant.fog

EarlyZPreservedWhenAlphaTestOff ==
  \A k \in DOMAIN psoCache :
    (psoCache[k].alphaTest = 0) => ~psoCache[k].hasDiscard

====
