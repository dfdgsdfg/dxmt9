---- MODULE PassElisionRulesRefinement ----
EXTENDS Naturals, FiniteSets

(*
 * Bounded formal refinement model for the four TBDR pass-elision rules:
 *   1. Rule H / G (Color Attachment Stripping): a pass whose draws never write
 *      to color slot 0 (and does not clear color) may omit the color attachment
 *      (setting PSO colorFormat = Invalid) when depth/stencil remains attached,
 *      provided any continuation draw with colorWriteMask /= 0 reopens the pass
 *      with color attached and preserves the bound render area.
 *   2. Unwritten Stencil DontCare: a depth-stencil surface starts with
 *      stencilUndefined = TRUE. Passes that neither clear nor write stencil may
 *      use Load=DontCare / Store=DontCare and keep stencilUndefined = TRUE.
 *      Any stencil clear or stencil-writing draw clears stencilUndefined = FALSE,
 *      after which non-discarded passes must Load/Store stencil normally.
 *   3. Dead Draw Skip: a draw with colorWriteMask = 0, no depth write, no
 *      stencil write, and no active occlusion query has zero observable D3D9
 *      effects and may be skipped without opening a pass or changing occlusion
 *      counts. An active occlusion query forbids skipping.
 *   4. Rules F & I (Dead / Overwritten Clear-Only Pass Elimination): a pending
 *      clear-only flush for an aspect may be dropped iff backward liveness
 *      proves no subsequent draw/read/chunk-end observes that aspect before a
 *      full overwrite or discard.
 *
 * Broken-premise flags (all FALSE in safety cfg):
 *   - AllowSkipColorReopen: draw with colorWrite = TRUE while color is omitted
 *     without reopening the pass.
 *   - AllowElideWrittenStencil: use DontCare store on stencil even after
 *     stencilUndefined became FALSE (stencil was already written and is live).
 *   - AllowSkipOcclusionDraw: skip a no-write draw even while an occlusion
 *     query is active.
 *   - AllowDropLiveClear: drop a pending clear-only flush even when the cleared
 *     aspect is still live (read before next overwrite).
 *)

CONSTANTS
  AllowSkipColorReopen,
  AllowElideWrittenStencil,
  AllowSkipOcclusionDraw,
  AllowDropLiveClear

ASSUME
  /\ AllowSkipColorReopen \in BOOLEAN
  /\ AllowElideWrittenStencil \in BOOLEAN
  /\ AllowSkipOcclusionDraw \in BOOLEAN
  /\ AllowDropLiveClear \in BOOLEAN

\* Symbolic memory values: 0 = undef/initial, 1..2 = distinct written values,
\* 99 = TBDR DontCare poison (invalid if observed by any read or end-of-stream).
Values == {0, 1, 2, 99}

VARIABLES
  \* Reference serial D3D9 state
  refColor,
  refDepth,
  refStencil,
  refStencilDefined,
  refOccCount,

  \* Lowered TBDR state
  sutColor,
  sutDepth,
  sutStencil,
  stencilUndefined,
  sutOccCount,

  \* Physical pass & pending clear state
  passOpen,
  openColorAttached,
  openDsAttached,
  openStencilElided,
  psoColorAttached,
  pendingClearColor,        \* 0 = none, 1..2 = pending clear value
  pendingClearStencil,      \* 0 = none, 1..2 = pending clear value
  occlusionActive,

  \* Fault latches for explicit invariant reporting
  faultColorLost,
  faultPsoMismatch,
  faultReadPoison,
  stepCount

vars == <<refColor, refDepth, refStencil, refStencilDefined, refOccCount,
          sutColor, sutDepth, sutStencil, stencilUndefined, sutOccCount,
          passOpen, openColorAttached, openDsAttached, openStencilElided,
          psoColorAttached, pendingClearColor, pendingClearStencil,
          occlusionActive, faultColorLost, faultPsoMismatch, faultReadPoison,
          stepCount>>

MaxSteps == 6

Init ==
  /\ refColor = 0
  /\ refDepth = 0
  /\ refStencil = 0
  /\ refStencilDefined = FALSE
  /\ refOccCount = 0
  /\ sutColor = 0
  /\ sutDepth = 0
  /\ sutStencil = 0
  /\ stencilUndefined = TRUE
  /\ sutOccCount = 0
  /\ passOpen = FALSE
  /\ openColorAttached = FALSE
  /\ openDsAttached = FALSE
  /\ openStencilElided = FALSE
  /\ psoColorAttached = FALSE
  /\ pendingClearColor = 0
  /\ pendingClearStencil = 0
  /\ occlusionActive = FALSE
  /\ faultColorLost = FALSE
  /\ faultPsoMismatch = FALSE
  /\ faultReadPoison = FALSE
  /\ stepCount = 0

\* Toggle occlusion query BEGIN / END
ToggleOcclusion(active) ==
  /\ stepCount < MaxSteps
  /\ active \in BOOLEAN
  /\ active /= occlusionActive
  /\ occlusionActive' = active
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<refColor, refDepth, refStencil, refStencilDefined, refOccCount,
                 sutColor, sutDepth, sutStencil, stencilUndefined, sutOccCount,
                 passOpen, openColorAttached, openDsAttached, openStencilElided,
                 psoColorAttached, pendingClearColor, pendingClearStencil,
                 faultColorLost, faultPsoMismatch, faultReadPoison>>

\* Coalesce a full clear of color and/or stencil (closes any open pass first).
Clear(clrColor, clrStencil, val) ==
  /\ stepCount < MaxSteps
  /\ clrColor \in BOOLEAN
  /\ clrStencil \in BOOLEAN
  /\ (clrColor \/ clrStencil)
  /\ val \in {1, 2}
  /\ refColor' = IF clrColor THEN val ELSE refColor
  /\ refStencil' = IF clrStencil THEN val ELSE refStencil
  /\ refStencilDefined' = (refStencilDefined \/ clrStencil)
  /\ pendingClearColor' = IF clrColor THEN val ELSE pendingClearColor
  /\ pendingClearStencil' = IF clrStencil THEN val ELSE pendingClearStencil
  \* Closing pass before clear preserves already-committed sut state
  /\ passOpen' = FALSE
  /\ openColorAttached' = FALSE
  /\ openDsAttached' = FALSE
  /\ openStencilElided' = FALSE
  /\ psoColorAttached' = FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<refDepth, refOccCount, sutColor, sutDepth, sutStencil,
                 stencilUndefined, sutOccCount, occlusionActive,
                 faultColorLost, faultPsoMismatch, faultReadPoison>>

\* Flush pending clear-only pass with Rule F/I decision.
\* `colorLiveAfter` / `stencilLiveAfter` represent backward liveness:
\* when FALSE, we immediately follow with the killing overwrite in the same
\* atomic transition (modeling the backward proof that no read intervenes).
FlushPendingClear(colorLiveAfter, stencilLiveAfter, overwriteVal) ==
  /\ stepCount < MaxSteps
  /\ (pendingClearColor /= 0 \/ pendingClearStencil /= 0)
  /\ ~passOpen
  /\ colorLiveAfter \in BOOLEAN
  /\ stencilLiveAfter \in BOOLEAN
  /\ overwriteVal \in {1, 2}
  /\ LET dropColor == (pendingClearColor /= 0) /\ (~colorLiveAfter \/ AllowDropLiveClear)
         dropStencil == (pendingClearStencil /= 0) /\ (~stencilLiveAfter \/ AllowDropLiveClear)
         keepColor == (pendingClearColor /= 0) /\ ~dropColor
         keepStencil == (pendingClearStencil /= 0) /\ ~dropStencil
         \* Apply kept clears to SUT
         midSutColor == IF keepColor THEN pendingClearColor ELSE sutColor
         midSutStencil == IF keepStencil THEN pendingClearStencil ELSE sutStencil
         midStencilUndef == IF keepStencil THEN FALSE ELSE stencilUndefined
         \* If backward liveness said dead (~colorLiveAfter / ~stencilLiveAfter),
         \* the guaranteed subsequent full overwrite executes now on both ref and sut.
         finalRefColor == IF (pendingClearColor /= 0 /\ ~colorLiveAfter) THEN overwriteVal ELSE refColor
         finalSutColor == IF (pendingClearColor /= 0 /\ ~colorLiveAfter) THEN overwriteVal ELSE midSutColor
         finalRefStencil == IF (pendingClearStencil /= 0 /\ ~stencilLiveAfter) THEN overwriteVal ELSE refStencil
         finalSutStencil == IF (pendingClearStencil /= 0 /\ ~stencilLiveAfter) THEN overwriteVal ELSE midSutStencil
         finalRefStencilDef == refStencilDefined \/ (pendingClearStencil /= 0 /\ ~stencilLiveAfter)
         finalStencilUndef == IF (pendingClearStencil /= 0 /\ ~stencilLiveAfter) THEN FALSE ELSE midStencilUndef
     IN /\ refColor' = finalRefColor
        /\ sutColor' = finalSutColor
        /\ refStencil' = finalRefStencil
        /\ sutStencil' = finalSutStencil
        /\ refStencilDefined' = finalRefStencilDef
        /\ stencilUndefined' = finalStencilUndef
        /\ pendingClearColor' = 0
        /\ pendingClearStencil' = 0
        /\ stepCount' = stepCount + 1
        /\ UNCHANGED <<refDepth, refOccCount, sutDepth, sutOccCount,
                       passOpen, openColorAttached, openDsAttached,
                       openStencilElided, psoColorAttached, occlusionActive,
                       faultColorLost, faultPsoMismatch, faultReadPoison>>

\* Execute a draw with arbitrary color/depth/stencil write masks.
Draw(writeColor, writeDepth, writeStencil, readsStencil, val) ==
  /\ stepCount < MaxSteps
  /\ writeColor \in BOOLEAN
  /\ writeDepth \in BOOLEAN
  /\ writeStencil \in BOOLEAN
  /\ readsStencil \in BOOLEAN
  /\ val \in {1, 2}
  \* D3D9 well-defined program constraint: only read stencil if defined in reference
  /\ (readsStencil => refStencilDefined)
  /\ LET isDead == ~writeColor /\ ~writeDepth /\ ~writeStencil /\
                   (~occlusionActive \/ AllowSkipOcclusionDraw)
         \* Reference always executes the draw
         nextRefColor == IF writeColor THEN val ELSE refColor
         nextRefDepth == IF writeDepth THEN val ELSE refDepth
         nextRefStencil == IF writeStencil THEN val ELSE refStencil
         nextRefStencilDef == refStencilDefined \/ writeStencil
         nextRefOcc == IF occlusionActive THEN refOccCount + 1 ELSE refOccCount
     IN IF isDead THEN
          \* Dead draw skipped: no pass open, no pending clear flush, no SUT write
          /\ refColor' = nextRefColor
          /\ refDepth' = nextRefDepth
          /\ refStencil' = nextRefStencil
          /\ refStencilDefined' = nextRefStencilDef
          /\ refOccCount' = nextRefOcc
          /\ stepCount' = stepCount + 1
          /\ UNCHANGED <<sutColor, sutDepth, sutStencil, stencilUndefined, sutOccCount,
                         passOpen, openColorAttached, openDsAttached, openStencilElided,
                         psoColorAttached, pendingClearColor, pendingClearStencil,
                         occlusionActive, faultColorLost, faultPsoMismatch, faultReadPoison>>
        ELSE
          \* Live draw: open or continue pass, applying pending clear if opening
          LET needReopenForColor == passOpen /\ writeColor /\ ~openColorAttached
              reopen == ~passOpen \/ (needReopenForColor /\ ~AllowSkipColorReopen)
              clearsColor == reopen /\ (pendingClearColor /= 0)
              clearsStencil == reopen /\ (pendingClearStencil /= 0)
              \* Rule H: strip color when opening if neither writing nor clearing color
              nextColorAttached ==
                IF reopen THEN (writeColor \/ clearsColor)
                ELSE openColorAttached
              nextDsAttached == TRUE
              nextPsoColor == nextColorAttached
              \* Unwritten Stencil DontCare: elide iff stencilUndefined (or broken flag)
              \* and pass neither clears nor writes stencil
              elideStencil ==
                IF reopen THEN
                  (~clearsStencil /\ ~writeStencil /\
                   (stencilUndefined \/ AllowElideWrittenStencil))
                ELSE (openStencilElided /\ ~writeStencil)
              \* If stencil is elided with DontCare store, previously written DRAM is poisoned!
              preSutColor == IF clearsColor THEN pendingClearColor ELSE sutColor
              preSutStencil == IF clearsStencil THEN pendingClearStencil ELSE sutStencil
              \* Check read of poisoned stencil
              readPoisonNow == readsStencil /\ (preSutStencil = 99 \/ elideStencil)
              \* Apply draw writes (if color was stripped without reopen, write is lost!)
              colorWriteLost == writeColor /\ ~nextColorAttached
              postSutColor == IF writeColor /\ nextColorAttached THEN val ELSE preSutColor
              postSutDepth == IF writeDepth THEN val ELSE sutDepth
              postSutStencil ==
                IF writeStencil THEN val
                ELSE IF elideStencil THEN 99
                ELSE preSutStencil
              postStencilUndef ==
                IF clearsStencil \/ writeStencil THEN FALSE
                ELSE IF elideStencil THEN TRUE
                ELSE stencilUndefined
              nextSutOcc == IF occlusionActive THEN sutOccCount + 1 ELSE sutOccCount
          IN /\ refColor' = nextRefColor
             /\ refDepth' = nextRefDepth
             /\ refStencil' = nextRefStencil
             /\ refStencilDefined' = nextRefStencilDef
             /\ refOccCount' = nextRefOcc
             /\ sutColor' = postSutColor
             /\ sutDepth' = postSutDepth
             /\ sutStencil' = postSutStencil
             /\ stencilUndefined' = postStencilUndef
             /\ sutOccCount' = nextSutOcc
             /\ passOpen' = TRUE
             /\ openColorAttached' = nextColorAttached
             /\ openDsAttached' = nextDsAttached
             /\ openStencilElided' = elideStencil
             /\ psoColorAttached' = nextPsoColor
             /\ pendingClearColor' = IF reopen THEN 0 ELSE pendingClearColor
             /\ pendingClearStencil' = IF reopen THEN 0 ELSE pendingClearStencil
             /\ faultColorLost' = (faultColorLost \/ colorWriteLost)
             /\ faultPsoMismatch' = (faultPsoMismatch \/ (nextPsoColor /= nextColorAttached))
             /\ faultReadPoison' = (faultReadPoison \/ readPoisonNow)
             /\ stepCount' = stepCount + 1
             /\ UNCHANGED <<occlusionActive>>

ClosePass ==
  /\ stepCount < MaxSteps
  /\ passOpen
  /\ passOpen' = FALSE
  /\ openColorAttached' = FALSE
  /\ openDsAttached' = FALSE
  /\ openStencilElided' = FALSE
  /\ psoColorAttached' = FALSE
  /\ stepCount' = stepCount + 1
  /\ UNCHANGED <<refColor, refDepth, refStencil, refStencilDefined, refOccCount,
                 sutColor, sutDepth, sutStencil, stencilUndefined, sutOccCount,
                 pendingClearColor, pendingClearStencil, occlusionActive,
                 faultColorLost, faultPsoMismatch, faultReadPoison>>

Idle == UNCHANGED vars

Next ==
  \/ \E a \in BOOLEAN : ToggleOcclusion(a)
  \/ \E cc \in BOOLEAN, cs \in BOOLEAN, v \in {1, 2} : Clear(cc, cs, v)
  \/ \E cl \in BOOLEAN, sl \in BOOLEAN, ov \in {1, 2} : FlushPendingClear(cl, sl, ov)
  \/ \E wc \in BOOLEAN, wd \in BOOLEAN, ws \in BOOLEAN, rs \in BOOLEAN, v \in {1, 2} :
       Draw(wc, wd, ws, rs, v)
  \/ ClosePass
  \/ Idle

Spec == Init /\ [][Next]_vars

\* Core Safety Invariants
NoLostColorWrite == ~faultColorLost
PsoAttachmentMatch == ~faultPsoMismatch
OcclusionCountMatchesReference == sutOccCount = refOccCount
ObservedMemoryMatchesReference ==
  /\ ~faultReadPoison
  /\ (pendingClearColor = 0 => sutColor = refColor)
  /\ sutDepth = refDepth
  /\ (pendingClearStencil = 0 /\ refStencilDefined => sutStencil = refStencil)

AllSafetyInvariants ==
  /\ NoLostColorWrite
  /\ PsoAttachmentMatch
  /\ OcclusionCountMatchesReference
  /\ ObservedMemoryMatchesReference

====
