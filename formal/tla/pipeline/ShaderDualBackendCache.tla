---- MODULE ShaderDualBackendCache ----
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS
  ShaderPairs,
  OmitBackendFromKey,
  CacheFailedAir,
  AliasArchiveCrossBackend

VARIABLES
  libCache,
  libCompileCount,
  psoCache,
  archiveCache,
  lastServed,
  archiveCrossBackendHit

vars == <<libCache, libCompileCount, psoCache, archiveCache, lastServed, archiveCrossBackendHit>>

L2Key(pair, backendTag) ==
  IF OmitBackendFromKey
  THEN <<pair, "SHARED">>
  ELSE <<pair, backendTag>>

LibKey(pair, backendTag) ==
  IF OmitBackendFromKey
  THEN <<pair, "SHARED">>
  ELSE <<pair, backendTag>>

ArchiveKey(pair, backendTag) ==
  IF AliasArchiveCrossBackend
  THEN <<pair, "SHARED">>
  ELSE <<pair, backendTag>>

Init ==
  /\ libCache = [k \in {} |-> {}]
  /\ libCompileCount = [k \in {} |-> 0]
  /\ psoCache = [k \in {} |-> {}]
  /\ archiveCache = [k \in {} |-> {}]
  /\ lastServed = <<>>
  /\ archiveCrossBackendHit = FALSE

RequestDraw(pair, reqAir, airCanLoad) ==
  LET resolvedBackend == IF reqAir /\ airCanLoad THEN "AIR" ELSE "MSL"
      brokenAirAttempt == reqAir /\ ~airCanLoad /\ CacheFailedAir
      actualBackend == IF brokenAirAttempt THEN "BROKEN_AIR" ELSE resolvedBackend
      actualLibState == IF brokenAirAttempt THEN "BrokenAir"
                        ELSE IF actualBackend = "AIR" THEN "ValidAir"
                        ELSE "ValidMsl"
      actualLibValid == ~brokenAirAttempt
      keyBackendTag == IF actualBackend = "AIR" THEN "AIR"
                       ELSE IF brokenAirAttempt THEN "AIR"
                       ELSE "MSL"
      psoK == L2Key(pair, keyBackendTag)
      libK == LibKey(pair, keyBackendTag)
      archK == ArchiveKey(pair, keyBackendTag)
  IN IF psoK \in DOMAIN psoCache
     THEN /\ lastServed' = <<[pair |-> pair, reqAir |-> reqAir, pso |-> psoCache[psoK]]>>
          /\ UNCHANGED <<libCache, libCompileCount, psoCache, archiveCache, archiveCrossBackendHit>>
     ELSE LET libExists == libK \in DOMAIN libCache
              newLibCache == IF libExists THEN libCache ELSE libCache @@ (libK :> actualLibState)
              newLibCnt == IF libExists THEN libCompileCount ELSE libCompileCount @@ (libK :> 1)
              newPso == [
                          pair |-> pair,
                          actualBackend |-> actualBackend,
                          libValid |-> actualLibValid
                        ]
              archExists == archK \in DOMAIN archiveCache
              crossHit == archExists /\ (archiveCache[archK].actualBackend # actualBackend)
              newArchCache == IF archExists
                              THEN archiveCache
                              ELSE archiveCache @@ (archK :> [pair |-> pair, actualBackend |-> actualBackend])
          IN /\ libCache' = newLibCache
             /\ libCompileCount' = newLibCnt
             /\ psoCache' = psoCache @@ (psoK :> newPso)
             /\ archiveCache' = newArchCache
             /\ archiveCrossBackendHit' = (archiveCrossBackendHit \/ crossHit)
             /\ lastServed' = <<[pair |-> pair, reqAir |-> reqAir, pso |-> newPso]>>

Next ==
  \E pair \in ShaderPairs, reqAir \in BOOLEAN, airCanLoad \in BOOLEAN :
    RequestDraw(pair, reqAir, airCanLoad)

Spec == Init /\ [][Next]_vars

\* Invariant 1: Requesting default MSL mode (reqAir = FALSE) never serves an AIR PSO.
BackendKeyIsolation ==
  Len(lastServed) > 0 =>
    ((~lastServed[1].reqAir) => (lastServed[1].pso.actualBackend = "MSL"))

\* Invariant 2: Failed AIR emit/load never caches BrokenAir and fails closed to ValidMsl.
FailClosedFallbackSafety ==
  /\ \A hk \in DOMAIN libCache : libCache[hk] # "BrokenAir"
  /\ \A pk \in DOMAIN psoCache : psoCache[pk].libValid

\* Invariant 3: Binary archive entries from AIR and MSL never collide cross-backend.
ArchiveNoCrossBackendPollution ==
  ~archiveCrossBackendHit

\* Invariant 4: Distinct backend lib keys are compiled at most once per cache lifetime.
SingleL1CompilePerBackendKey ==
  \A hk \in DOMAIN libCompileCount : libCompileCount[hk] <= 1

====
