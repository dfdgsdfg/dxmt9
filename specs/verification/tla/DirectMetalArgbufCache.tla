---- MODULE DirectMetalArgbufCache ----
(*
 * Safety & residency model for Zero-msgSend Direct Metal 3.2 Argument Buffer
 * Table Cache (`DirectArgbufTableCache` + `MTLResidencySet` + per-encoder
 * `useResource`).
 *
 * Models:
 *   - Per-command-buffer ArgBuf cache keyed by `(cbufOffset, texGpuId)`
 *   - Cache invalidation on every CB boundary (`CommitOrResetCb`)
 *   - Cached resource GPU ID update upon resource recreation / rotation
 *   - Mandatory residency via either `committedResidency` or `encoderUsed`
 *     before `CommitCb` submits to Metal GPU
 *)
EXTENDS Naturals, Sequences

CONSTANT Mode
ASSUME Mode \in {"Normal", "StaleCrossCbReuse", "MissingResidency"}

ResIds == {1, 2}
MaxGen == 3
MaxEpoch == 3
CbufVals == {1, 2}

VARIABLES cbEpoch,
          resGen, liveGpuId, pendingResidency, committedResidency,
          argbufCache,
          cbDraws, encoderUsed,
          staleCbHit, badGpuIdDraw, missingResidencyCommit

vars == <<cbEpoch,
          resGen, liveGpuId, pendingResidency, committedResidency,
          argbufCache,
          cbDraws, encoderUsed,
          staleCbHit, badGpuIdDraw, missingResidencyCommit>>

Init ==
  /\ cbEpoch = 1
  /\ resGen = [r \in ResIds |-> 1]
  /\ liveGpuId = [r \in ResIds |-> [gen |-> 1, id |-> r]]
  /\ pendingResidency = [r \in ResIds |-> TRUE]
  /\ committedResidency = [r \in ResIds |-> FALSE]
  /\ argbufCache = {}
  /\ cbDraws = <<>>
  /\ encoderUsed = [r \in ResIds |-> FALSE]
  /\ staleCbHit = FALSE
  /\ badGpuIdDraw = FALSE
  /\ missingResidencyCommit = FALSE

(* Recreate or rotate a resource: bumps its generation & GPU ID, queues residency add *)
RecreateResource(r) ==
  /\ r \in ResIds
  /\ resGen[r] < MaxGen
  /\ LET ng == resGen[r] + 1
     IN /\ resGen' = [resGen EXCEPT ![r] = ng]
        /\ liveGpuId' = [liveGpuId EXCEPT ![r] = [gen |-> ng, id |-> r]]
        /\ pendingResidency' = [pendingResidency EXCEPT ![r] = TRUE]
        /\ committedResidency' = [committedResidency EXCEPT ![r] = FALSE]
  /\ UNCHANGED <<cbEpoch, argbufCache, cbDraws, encoderUsed,
                 staleCbHit, badGpuIdDraw, missingResidencyCommit>>

CommitResidency ==
  /\ committedResidency' = [r \in ResIds |-> committedResidency[r] \/ pendingResidency[r]]
  /\ pendingResidency' = [r \in ResIds |-> FALSE]
  /\ UNCHANGED <<cbEpoch, resGen, liveGpuId, argbufCache, cbDraws, encoderUsed,
                 staleCbHit, badGpuIdDraw, missingResidencyCommit>>

(* Bind ArgBuf via per-CB cache & encode draw using cached GPU IDs *)
BindArgbufAndDraw(cbuf, r, useResSet) ==
  /\ cbuf \in CbufVals
  /\ r \in ResIds
  /\ Len(cbDraws) < 3
  /\ LET gpuId == liveGpuId[r]
         matches == {e \in argbufCache : e.cbuf = cbuf /\ e.gpuId = gpuId}
         hitExists == matches /= {}
         chosen == IF hitExists
                   THEN CHOOSE e \in matches : TRUE
                   ELSE [epoch |-> cbEpoch, cbuf |-> cbuf, gpuId |-> gpuId, res |-> r]
     IN /\ IF hitExists /\ chosen.epoch /= cbEpoch
           THEN staleCbHit' = TRUE
           ELSE staleCbHit' = staleCbHit
        /\ IF chosen.gpuId /= liveGpuId[r]
           THEN badGpuIdDraw' = TRUE
           ELSE badGpuIdDraw' = badGpuIdDraw
        /\ argbufCache' = IF hitExists THEN argbufCache ELSE argbufCache \cup {chosen}
        /\ cbDraws' = Append(cbDraws, [res |-> r, gpuId |-> chosen.gpuId, viaResSet |-> useResSet])
        /\ IF Mode /= "MissingResidency" /\ ~useResSet
           THEN encoderUsed' = [encoderUsed EXCEPT ![r] = TRUE]
           ELSE UNCHANGED encoderUsed
  /\ UNCHANGED <<cbEpoch, resGen, liveGpuId, pendingResidency, committedResidency,
                 missingResidencyCommit>>

(* Commit current CB and advance epoch; must commit pending residency for ResSet draws *)
CommitCb ==
  /\ cbDraws /= <<>>
  /\ cbEpoch < MaxEpoch
  /\ LET nextCommitted ==
           IF Mode = "MissingResidency"
           THEN committedResidency
           ELSE [r \in ResIds |-> committedResidency[r] \/ pendingResidency[r]]
         nextPending ==
           IF Mode = "MissingResidency"
           THEN pendingResidency
           ELSE [r \in ResIds |-> FALSE]
         unresidentDraw ==
           \E k \in 1..Len(cbDraws) :
             LET d == cbDraws[k]
             IN ~nextCommitted[d.res] /\ ~encoderUsed[d.res]
     IN /\ committedResidency' = nextCommitted
        /\ pendingResidency' = nextPending
        /\ missingResidencyCommit' = (missingResidencyCommit \/ unresidentDraw)
        /\ cbEpoch' = cbEpoch + 1
        /\ cbDraws' = <<>>
        /\ encoderUsed' = [r \in ResIds |-> FALSE]
        /\ IF Mode = "StaleCrossCbReuse"
           THEN UNCHANGED argbufCache
           ELSE argbufCache' = {}
  /\ UNCHANGED <<resGen, liveGpuId, staleCbHit, badGpuIdDraw>>

Next ==
  \/ \E r \in ResIds : RecreateResource(r)
  \/ CommitResidency
  \/ \E cbuf \in CbufVals, r \in ResIds, useResSet \in BOOLEAN :
       BindArgbufAndDraw(cbuf, r, useResSet)
  \/ CommitCb

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ cbEpoch \in 1..MaxEpoch
  /\ \A r \in ResIds : resGen[r] \in 1..MaxGen

NoCrossCbArgbufReuse == ~staleCbHit
DrawSeesExactDescriptorTable == ~badGpuIdDraw
EveryArgbufResourceResident == ~missingResidencyCommit

Safety ==
  /\ TypeOK
  /\ NoCrossCbArgbufReuse
  /\ DrawSeesExactDescriptorTable
  /\ EveryArgbufResourceResident

====
