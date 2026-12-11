---- MODULE DualMaskConstUploadAndHazardRetirement ----
EXTENDS Naturals, FiniteSets

(*
 * Bounded formal safety model for Cycle 1 structural fixes:
 *   1. Dual stale constant float masks (`staleBank`, `staleFlat`) isolating
 *      11-bank/7-bank direct constant uploads from flat `indexedFloat` uploads
 *      (`dxmt9_direct_metal_draw.mm`).
 *   2. GPU-completed CB epoch retirement in `CbHazardTracker::onCommandBufferCommitted`
 *      (`dxmt9_tbdr_barrier_tracker.hpp`) so completed entries retire ONLY after
 *      `cbSeq <= completedSeq` without dropping live in-flight hazard tracking.
 *
 * Broken-premise flags (all FALSE in safety cfg):
 *   - AllowSharedStaleMask: share one stale mask between bank and flat paths
 *     (reproduces two-way silent stale-constant GPU corruption).
 *   - AllowPrematureHazardRetirement: advance `gpuCompletedEpoch` using
 *     `submittedSeq` instead of `completedSeq` (drops live in-flight hazard).
 *   - AllowSkipPresentFenceFallback: skip fence on Present without fallback.
 *)

CONSTANTS
  AllowSharedStaleMask,
  AllowPrematureHazardRetirement,
  AllowSkipPresentFenceFallback

ASSUME
  /\ AllowSharedStaleMask \in BOOLEAN
  /\ AllowPrematureHazardRetirement \in BOOLEAN
  /\ AllowSkipPresentFenceFallback \in BOOLEAN

VARIABLES
  hostVal,             \* 0..2 latest host float constant value
  bankUploadedVal,     \* 0..2 last value uploaded to banked slice
  flatUploadedVal,     \* 0..2 last value uploaded to flat slice
  staleBank,           \* BOOLEAN
  staleFlat,           \* BOOLEAN
  faultStaleConst,     \* BOOLEAN
  cbSeq,               \* 0..3 latest submitted CB seq
  completedSeq,        \* 0..3 latest GPU-completed CB seq
  liveHazardSeq,       \* 0..3 CB seq of a tracked in-flight resource write (0 = none)
  hazardTracked,       \* BOOLEAN whether liveHazardSeq is still tracked
  presentReadUncovered,\* BOOLEAN whether Present read is neither fenced nor barrier-tracked
  faultDroppedHazard   \* BOOLEAN

vars == <<hostVal, bankUploadedVal, flatUploadedVal, staleBank, staleFlat,
          faultStaleConst, cbSeq, completedSeq, liveHazardSeq, hazardTracked,
          presentReadUncovered, faultDroppedHazard>>

Init ==
  /\ hostVal = 0
  /\ bankUploadedVal = 0
  /\ flatUploadedVal = 0
  /\ staleBank = FALSE
  /\ staleFlat = FALSE
  /\ faultStaleConst = FALSE
  /\ cbSeq = 0
  /\ completedSeq = 0
  /\ liveHazardSeq = 0
  /\ hazardTracked = FALSE
  /\ presentReadUncovered = FALSE
  /\ faultDroppedHazard = FALSE

HostWriteConst(v) ==
  /\ v \in 1..2
  /\ v /= hostVal
  /\ hostVal' = v
  /\ staleBank' = TRUE
  /\ staleFlat' = TRUE
  /\ UNCHANGED <<bankUploadedVal, flatUploadedVal, faultStaleConst,
                 cbSeq, completedSeq, liveHazardSeq, hazardTracked,
                 presentReadUncovered, faultDroppedHazard>>

DrawBanked ==
  /\ LET doUpload == staleBank
         nextBankVal == IF doUpload THEN hostVal ELSE bankUploadedVal
         nextStaleFlat == IF AllowSharedStaleMask /\ doUpload THEN FALSE ELSE staleFlat
     IN /\ bankUploadedVal' = nextBankVal
        /\ staleBank' = FALSE
        /\ staleFlat' = nextStaleFlat
        /\ faultStaleConst' = (faultStaleConst \/ (nextBankVal /= hostVal))
        /\ UNCHANGED <<hostVal, flatUploadedVal, cbSeq, completedSeq,
                       liveHazardSeq, hazardTracked, presentReadUncovered, faultDroppedHazard>>

DrawFlat ==
  /\ LET doUpload == staleFlat
         nextFlatVal == IF doUpload THEN hostVal ELSE flatUploadedVal
         nextStaleBank == IF AllowSharedStaleMask /\ doUpload THEN FALSE ELSE staleBank
     IN /\ flatUploadedVal' = nextFlatVal
        /\ staleFlat' = FALSE
        /\ staleBank' = nextStaleBank
        /\ faultStaleConst' = (faultStaleConst \/ (nextFlatVal /= hostVal))
        /\ UNCHANGED <<hostVal, bankUploadedVal, cbSeq, completedSeq,
                       liveHazardSeq, hazardTracked, presentReadUncovered, faultDroppedHazard>>

SubmitCbWithHazard ==
  /\ cbSeq < 3
  /\ LET nextSeq == cbSeq + 1
         retireCutoff == IF AllowPrematureHazardRetirement THEN nextSeq ELSE completedSeq
         retired == nextSeq <= retireCutoff
     IN /\ cbSeq' = nextSeq
        /\ liveHazardSeq' = nextSeq
        /\ hazardTracked' = ~retired
        /\ faultDroppedHazard' = (faultDroppedHazard \/ (retired /\ nextSeq > completedSeq))
  /\ UNCHANGED <<hostVal, bankUploadedVal, flatUploadedVal, staleBank, staleFlat,
                 faultStaleConst, completedSeq, presentReadUncovered>>

RetireHazardCheck ==
  /\ cbSeq < 3
  /\ LET nextSeq == cbSeq + 1
         retireCutoff == IF AllowPrematureHazardRetirement THEN nextSeq ELSE completedSeq
         dropLive == hazardTracked /\ liveHazardSeq <= retireCutoff
         stillInFlight == liveHazardSeq > completedSeq
     IN /\ cbSeq' = nextSeq
        /\ hazardTracked' = IF dropLive THEN FALSE ELSE hazardTracked
        /\ faultDroppedHazard' = (faultDroppedHazard \/ (dropLive /\ stillInFlight))
        /\ UNCHANGED <<hostVal, bankUploadedVal, flatUploadedVal, staleBank, staleFlat,
                       faultStaleConst, completedSeq, liveHazardSeq, presentReadUncovered>>

GpuComplete ==
  /\ completedSeq < cbSeq
  /\ LET nextCompleted == completedSeq + 1
         dropCompleted == hazardTracked /\ liveHazardSeq <= nextCompleted
     IN /\ completedSeq' = nextCompleted
        /\ hazardTracked' = IF dropCompleted THEN FALSE ELSE hazardTracked
        /\ UNCHANGED <<hostVal, bankUploadedVal, flatUploadedVal, staleBank, staleFlat,
                       faultStaleConst, cbSeq, liveHazardSeq,
                       presentReadUncovered, faultDroppedHazard>>

EncodePresent ==
  /\ LET uncovered == AllowSkipPresentFenceFallback
     IN /\ presentReadUncovered' = (presentReadUncovered \/ uncovered)
        /\ faultDroppedHazard' = (faultDroppedHazard \/ uncovered)
        /\ UNCHANGED <<hostVal, bankUploadedVal, flatUploadedVal, staleBank, staleFlat,
                       faultStaleConst, cbSeq, completedSeq, liveHazardSeq, hazardTracked>>

Idle ==
  /\ UNCHANGED vars

Next ==
  \/ \E v \in 1..2 : HostWriteConst(v)
  \/ DrawBanked
  \/ DrawFlat
  \/ SubmitCbWithHazard
  \/ RetireHazardCheck
  \/ GpuComplete
  \/ EncodePresent
  \/ Idle

Spec == Init /\ [][Next]_vars

NoStaleConstOrDroppedHazard ==
  /\ ~faultStaleConst
  /\ ~faultDroppedHazard
  /\ ~presentReadUncovered
  /\ ((liveHazardSeq > completedSeq) => hazardTracked)

====
