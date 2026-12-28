---- MODULE FfpPsoMemoCache ----
(***************************************************************************
 * F-BACK-47.1: Unified 4-mode DirectPsoMemo & dirty-tracked FFP key cache.
 *
 * Models:
 *   - All 4 shader modes: (Prog+Prog, Ffp+Prog, Prog+Ffp, Ffp+Ffp).
 *   - Dirty-tracked FfpVertexKey cache keyed by (resetGen, rsVsVer, tssVer,
 *     lightVer).
 *   - Dirty-tracked FfpPixelKey cache keyed by (resetGen, rsPsVer, tssVer,
 *     texShapeVer, isPoint, hasProgVs).
 *   - 2-way single-set DirectPsoMemo storing unified 4-mode inputs with
 *     structural equality (TagOnly = FALSE).
 *
 * Named negative controls verify that omitting tssVer, texShapeVer, or
 * hasProgVs from the FFP key cache produces a stale draw key / cross-mode
 * collision.
 ***************************************************************************)
EXTENDS Naturals

CONSTANTS
  OmitTssCheck,
  OmitTexShapeCheck,
  OmitProgVsCheck

VARIABLES
  vsMode, psMode,
  rsVs, rsPs, tss, light, texShape, isPoint,
  rsVsVer, rsPsVer, tssVer, lightVer, texShapeVer,
  vsCacheValid, vsCacheTok, vsCacheKey,
  psCacheValid, psCacheTok, psCacheKey,
  memoWays, memoVictim,
  drawDone, drawnVsKey, drawnPsKey, drawnPso,
  oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw

vars == <<
  vsMode, psMode,
  rsVs, rsPs, tss, light, texShape, isPoint,
  rsVsVer, rsPsVer, tssVer, lightVer, texShapeVer,
  vsCacheValid, vsCacheTok, vsCacheKey,
  psCacheValid, psCacheTok, psCacheKey,
  memoWays, memoVictim,
  drawDone, drawnVsKey, drawnPsKey, drawnPso,
  oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw
>>

EmptyKey == <<"none", 0, 0, 0, 0>>
EmptyPso == <<"empty", "empty", EmptyKey, EmptyKey>>

LiveVsKey ==
  IF vsMode = "prog" THEN <<"prog", 0, 0, 0, 0>>
  ELSE <<"ffp", rsVs, tss, light, 0>>

LivePsKey ==
  IF psMode = "prog" THEN <<"prog", 0, 0, 0, 0>>
  ELSE <<"ffp", rsPs, tss, texShape, <<isPoint, vsMode>>>>

LivePso == <<vsMode, psMode, LiveVsKey, LivePsKey>>

LiveVsTok == <<rsVsVer, tssVer, lightVer>>
LivePsTok == <<rsPsVer, tssVer, texShapeVer, isPoint, vsMode = "prog">>

VsCacheHit ==
  /\ vsCacheValid
  /\ vsCacheTok[1] = rsVsVer
  /\ (OmitTssCheck \/ vsCacheTok[2] = tssVer)
  /\ vsCacheTok[3] = lightVer

PsCacheHit ==
  /\ psCacheValid
  /\ psCacheTok[1] = rsPsVer
  /\ (OmitTssCheck \/ psCacheTok[2] = tssVer)
  /\ (OmitTexShapeCheck \/ psCacheTok[3] = texShapeVer)
  /\ psCacheTok[4] = isPoint
  /\ (OmitProgVsCheck \/ psCacheTok[5] = (vsMode = "prog"))

Init ==
  /\ vsMode = "ffp" /\ psMode = "ffp"
  /\ rsVs = 0 /\ rsPs = 0 /\ tss = 0 /\ light = 0 /\ texShape = 0 /\ isPoint = 0
  /\ rsVsVer = 0 /\ rsPsVer = 0 /\ tssVer = 0 /\ lightVer = 0 /\ texShapeVer = 0
  /\ vsCacheValid = FALSE /\ vsCacheTok = <<0, 0, 0>> /\ vsCacheKey = EmptyKey
  /\ psCacheValid = FALSE /\ psCacheTok = <<0, 0, 0, 0, FALSE>> /\ psCacheKey = EmptyKey
  /\ memoWays = [i \in 0..1 |-> <<EmptyPso, EmptyPso>>]
  /\ memoVictim = 0
  /\ drawDone = FALSE
  /\ drawnVsKey = EmptyKey /\ drawnPsKey = EmptyKey /\ drawnPso = EmptyPso
  /\ oracleVsKeyAtDraw = EmptyKey /\ oraclePsKeyAtDraw = EmptyKey /\ oraclePsoAtDraw = EmptyPso

MutateRsVs ==
  /\ rsVsVer = 0
  /\ rsVs' = 1 - rsVs /\ rsVsVer' = 1
  /\ UNCHANGED <<vsMode, psMode, rsPs, tss, light, texShape, isPoint,
                 rsPsVer, tssVer, lightVer, texShapeVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

MutateRsPs ==
  /\ rsPsVer = 0
  /\ rsPs' = 1 - rsPs /\ rsPsVer' = 1
  /\ UNCHANGED <<vsMode, psMode, rsVs, tss, light, texShape, isPoint,
                 rsVsVer, tssVer, lightVer, texShapeVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

MutateTss ==
  /\ tssVer = 0
  /\ tss' = 1 - tss /\ tssVer' = 1
  /\ UNCHANGED <<vsMode, psMode, rsVs, rsPs, light, texShape, isPoint,
                 rsVsVer, rsPsVer, lightVer, texShapeVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

MutateLight ==
  /\ lightVer = 0
  /\ light' = 1 - light /\ lightVer' = 1
  /\ UNCHANGED <<vsMode, psMode, rsVs, rsPs, tss, texShape, isPoint,
                 rsVsVer, rsPsVer, tssVer, texShapeVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

MutateTexShape ==
  /\ texShapeVer = 0
  /\ texShape' = 1 - texShape /\ texShapeVer' = 1
  /\ UNCHANGED <<vsMode, psMode, rsVs, rsPs, tss, light, isPoint,
                 rsVsVer, rsPsVer, tssVer, lightVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

SwitchVsMode ==
  /\ vsMode' = IF vsMode = "ffp" THEN "prog" ELSE "ffp"
  /\ UNCHANGED <<psMode, rsVs, rsPs, tss, light, texShape, isPoint,
                 rsVsVer, rsPsVer, tssVer, lightVer, texShapeVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

SwitchPsMode ==
  /\ psMode' = IF psMode = "ffp" THEN "prog" ELSE "ffp"
  /\ UNCHANGED <<vsMode, rsVs, rsPs, tss, light, texShape, isPoint,
                 rsVsVer, rsPsVer, tssVer, lightVer, texShapeVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

SwitchPoint ==
  /\ isPoint' = 1 - isPoint
  /\ UNCHANGED <<vsMode, psMode, rsVs, rsPs, tss, light, texShape,
                 rsVsVer, rsPsVer, tssVer, lightVer, texShapeVer,
                 vsCacheValid, vsCacheTok, vsCacheKey,
                 psCacheValid, psCacheTok, psCacheKey,
                 memoWays, memoVictim,
                 drawDone, drawnVsKey, drawnPsKey, drawnPso,
                 oracleVsKeyAtDraw, oraclePsKeyAtDraw, oraclePsoAtDraw>>

Draw ==
  LET effVsKey ==
        IF vsMode = "prog" THEN <<"prog", 0, 0, 0, 0>>
        ELSE IF VsCacheHit THEN vsCacheKey ELSE LiveVsKey
      effPsKey ==
        IF psMode = "prog" THEN <<"prog", 0, 0, 0, 0>>
        ELSE IF PsCacheHit THEN psCacheKey ELSE LivePsKey
      memoInput == <<vsMode, psMode, effVsKey, effPsKey>>
      hits == {i \in 0..1 : memoWays[i][1] = memoInput}
      hit == hits # {}
      pso == IF hit THEN memoWays[CHOOSE i \in hits : TRUE][2] ELSE memoInput
  IN /\ vsCacheValid' = IF vsMode = "ffp" THEN TRUE ELSE vsCacheValid
     /\ vsCacheTok' = IF vsMode = "ffp" /\ ~VsCacheHit THEN LiveVsTok ELSE vsCacheTok
     /\ vsCacheKey' = IF vsMode = "ffp" /\ ~VsCacheHit THEN LiveVsKey ELSE vsCacheKey
     /\ psCacheValid' = IF psMode = "ffp" THEN TRUE ELSE psCacheValid
     /\ psCacheTok' = IF psMode = "ffp" /\ ~PsCacheHit THEN LivePsTok ELSE psCacheTok
     /\ psCacheKey' = IF psMode = "ffp" /\ ~PsCacheHit THEN LivePsKey ELSE psCacheKey
     /\ memoWays' = IF hit THEN memoWays ELSE [memoWays EXCEPT ![memoVictim] = <<memoInput, memoInput>>]
     /\ memoVictim' = IF hit THEN memoVictim ELSE 1 - memoVictim
     /\ drawDone' = TRUE
     /\ drawnVsKey' = effVsKey
     /\ drawnPsKey' = effPsKey
     /\ drawnPso' = pso
     /\ oracleVsKeyAtDraw' = LiveVsKey
     /\ oraclePsKeyAtDraw' = LivePsKey
     /\ oraclePsoAtDraw' = LivePso
     /\ UNCHANGED <<vsMode, psMode, rsVs, rsPs, tss, light, texShape, isPoint,
                    rsVsVer, rsPsVer, tssVer, lightVer, texShapeVer>>

Next ==
  \/ MutateRsVs \/ MutateRsPs \/ MutateTss \/ MutateLight \/ MutateTexShape
  \/ SwitchVsMode \/ SwitchPsMode \/ SwitchPoint
  \/ Draw

TypeOK ==
  /\ vsMode \in {"prog", "ffp"}
  /\ psMode \in {"prog", "ffp"}
  /\ rsVs \in 0..1 /\ rsPs \in 0..1 /\ tss \in 0..1
  /\ light \in 0..1 /\ texShape \in 0..1 /\ isPoint \in 0..1
  /\ rsVsVer \in 0..1 /\ rsPsVer \in 0..1 /\ tssVer \in 0..1
  /\ lightVer \in 0..1 /\ texShapeVer \in 0..1
  /\ memoVictim \in 0..1

CachedKeysMatchOracle ==
  drawDone => (drawnVsKey = oracleVsKeyAtDraw /\ drawnPsKey = oraclePsKeyAtDraw)

DrawUsesSerialPso ==
  drawDone => (drawnPso = oraclePsoAtDraw)

NoCrossModeCollision ==
  drawDone =>
    /\ drawnPso[1] = oraclePsoAtDraw[1]
    /\ drawnPso[2] = oraclePsoAtDraw[2]
    /\ (oraclePsoAtDraw[2] = "ffp" => drawnPso[4][5] = oraclePsoAtDraw[4][5])

Safety ==
  /\ TypeOK
  /\ CachedKeysMatchOracle
  /\ DrawUsesSerialPso
  /\ NoCrossModeCollision

Spec == Init /\ [][Next]_vars
====
