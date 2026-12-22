import Dxmt9Semantics.ApiConstants
import Dxmt9TbdrValidator.PsCoordValidator

/-!
# Certified Validator for 1:1 Geometry & Fullscreen Opaque Coverage (`Dxmt9TbdrValidator.GeomAlignValidator`)

Independently checks `GEOM_ALIGN_TRACE_V1` using exact rationals (`PsRat`):
1. `alphaTestIsAlwaysPass`
2. `blendIsOpaqueOverwrite`
3. `ffpStageTileInputTexcoordOrd`
4. `isFullscreenRectCoveredByPixels` (1-triangle or convex/shared-diagonal 2-triangle quad)
-/

namespace Dxmt9TbdrValidator

open Dxmt9Semantics.ApiConstants

structure GeomPt where
  x : PsRat := { num := 0, den := 1 }
  y : PsRat := { num := 0, den := 1 }
  deriving Repr, DecidableEq, Inhabited

structure GeomAlignTrace where
  alphaTestEnable : Nat := 0
  alphaFunc : Nat := 8
  claimedAlphaAlways : Bool := true
  blendEnable : Nat := 0
  srcBlend : Nat := 2
  dstBlend : Nat := 1
  blendOp : Nat := 1
  sepAlphaEnable : Nat := 0
  srcBlendAlpha : Nat := 2
  dstBlendAlpha : Nat := 1
  blendOpAlpha : Nat := 1
  claimedBlendOpaque : Bool := true
  colorOp : Nat := 4
  texCoordIndex : Nat := 0
  texTransformFlags : Nat := 0
  pointSpriteEnable : Bool := false
  hasProgrammableVs : Bool := false
  stage : Nat := 0
  claimedFfpTexcoordOrd : Nat := 0
  isTriangleStrip : Bool := false
  rtWidth : Nat := 0
  rtHeight : Nat := 0
  cullMode : Nat := 1
  pts : List GeomPt := []
  claimedCovered : Bool := false
  claimedOpaqueOverwrite : Bool := false
  deriving Repr, DecidableEq, Inhabited

def expectedAlphaAlways (enable func : Nat) : Bool :=
  enable == 0 || func == kD3DCMP_ALWAYS

def expectedBlendOpaque (en sb db bo sep sba dba boa : Nat) : Bool :=
  if en == 0 then true
  else if sb != kD3DBLEND_ONE || db != kD3DBLEND_ZERO || bo != kD3DBLENDOP_ADD then false
  else if sep == 0 then true
  else sba == kD3DBLEND_ONE && dba == kD3DBLEND_ZERO && boa == kD3DBLENDOP_ADD

def expectedFfpTexcoordOrd (colorOp tci ttf : Nat) (ptSprite hasProgVs : Bool) (stage : Nat) : Nat :=
  if stage >= 8 || ptSprite then 255
  else if colorOp == kD3DTOP_DISABLE || colorOp == kD3DTOP_BUMPENVMAP ||
          colorOp == kD3DTOP_BUMPENVMAPLUMINANCE then 255
  else if hasProgVs then stage
  else if (ttf &&& 255) != 0 then 255
  else if (tci &&& 4294901760) != 0 then 255
  else tci &&& 7

def ratSub (a b : PsRat) : PsRat :=
  ratAdd a (ratNeg b)

def ratAbsGe (r : PsRat) (num : Nat) (den : Nat) : Bool :=
  r.den > 0 && den > 0 && r.num.natAbs * den >= num * r.den

def ratAbsLe (r : PsRat) (num : Nat) (den : Nat) : Bool :=
  r.den > 0 && den > 0 && r.num.natAbs * den <= num * r.den

def ratIsPos (r : PsRat) : Bool := r.den > 0 && r.num > 0
def ratIsNeg (r : PsRat) : Bool := r.den > 0 && r.num < 0
def ratIsNonNeg (r : PsRat) : Bool := r.den > 0 && r.num >= 0
def ratIsNonPos (r : PsRat) : Bool := r.den > 0 && r.num <= 0

def cross2Rat (a b p : GeomPt) : PsRat :=
  ratSub (ratMul (ratSub b.x a.x) (ratSub p.y a.y))
         (ratMul (ratSub b.y a.y) (ratSub p.x a.x))

def windingVisibleRat (cullMode : Nat) (area : PsRat) : Bool :=
  if !ratAbsGe area 1 1000 then false
  else if cullMode == kD3DCULL_CCW then ratIsPos area
  else if cullMode == kD3DCULL_CW then ratIsNeg area
  else if cullMode == kD3DCULL_NONE then ratIsPos area || ratIsNeg area
  else false

def pointInTriRat (a b c p : GeomPt) : Bool :=
  let area := cross2Rat a b c
  if !ratAbsGe area 1 1000 then false
  else
    let e0 := cross2Rat a b p
    let e1 := cross2Rat b c p
    let e2 := cross2Rat c a p
    if ratIsPos area then ratIsNonNeg e0 && ratIsNonNeg e1 && ratIsNonNeg e2
    else ratIsNonPos e0 && ratIsNonPos e1 && ratIsNonPos e2

def samePtRat (a b : GeomPt) : Bool :=
  ratAbsLe (ratSub a.x b.x) 1 100000 && ratAbsLe (ratSub a.y b.y) 1 100000

private def findSharedDiag (t0 t1 : List GeomPt) : Option (Nat × Nat × Nat × Nat) :=
  let diagMatches :=
    (List.range 3).foldl (fun acc i =>
      match (List.range 3).find? (fun j => samePtRat (t0[i]!) (t1[j]!)) with
      | some j => acc.push (i, j)
      | none => acc) (#[] : Array (Nat × Nat))
  if diagMatches.size == 2 then
    let (i0, j0) := diagMatches[0]!
    let (i1, j1) := diagMatches[1]!
    some (i0, i1, j0, j1)
  else none

def expectedFullscreenCovered (isStrip : Bool) (w h cullMode : Nat) (pts : List GeomPt) : Bool :=
  if w == 0 || h == 0 then false
  else if cullMode != kD3DCULL_NONE && cullMode != kD3DCULL_CW && cullMode != kD3DCULL_CCW then false
  else if !pts.all (fun p => ratIsFinite p.x && ratIsFinite p.y) then false
  else
    let x0 : PsRat := ratNorm 5001 10000   -- 0.5 + 1e-4
    let y0 : PsRat := ratNorm 5001 10000
    let x1 : PsRat := ratNorm ((w : Int) * 20 - 9) 20  -- W - 0.45
    let y1 : PsRat := ratNorm ((h : Int) * 20 - 9) 20  -- H - 0.45
    let corners : List GeomPt := [
      { x := x0, y := y0 },
      { x := x1, y := y0 },
      { x := x1, y := y1 },
      { x := x0, y := y1 }
    ]
    if pts.length == 3 then
      let p0 := pts[0]!; let p1 := pts[1]!; let p2 := pts[2]!
      windingVisibleRat cullMode (cross2Rat p0 p1 p2) &&
      corners.all (fun c => pointInTriRat p0 p1 p2 c)
    else
      let triOpt : Option (GeomPt × GeomPt × GeomPt × GeomPt × GeomPt × GeomPt) :=
        if isStrip && pts.length == 4 then
          some (pts[0]!, pts[1]!, pts[2]!, pts[1]!, pts[3]!, pts[2]!)
        else if !isStrip && pts.length == 6 then
          some (pts[0]!, pts[1]!, pts[2]!, pts[3]!, pts[4]!, pts[5]!)
        else none
      match triOpt with
      | none => false
      | some (a0, a1, a2, b0, b1, b2) =>
        if !windingVisibleRat cullMode (cross2Rat a0 a1 a2) ||
           !windingVisibleRat cullMode (cross2Rat b0 b1 b2) then false
        else
          let t0 := [a0, a1, a2]
          let t1 := [b0, b1, b2]
          match findSharedDiag t0 t1 with
          | none => false
          | some (si0, si1, sj0, sj1) =>
            let opp0Idx := 3 - si0 - si1
            let opp1Idx := 3 - sj0 - sj1
            let d0 := t0[si0]!; let d1 := t0[si1]!
            let opp0 := t0[opp0Idx]!; let opp1 := t1[opp1Idx]!
            let side0 := cross2Rat d0 d1 opp0
            let side1 := cross2Rat d0 d1 opp1
            let prod := ratMul side0 side1
            if !ratIsFinite prod || !ratIsNeg prod || !ratAbsGe prod 1 1000 then false
            else
              let q0 := d0; let q1 := opp0; let q2 := d1; let q3 := opp1
              let turn0 := cross2Rat q0 q1 q2
              let turn1 := cross2Rat q1 q2 q3
              let turn2 := cross2Rat q2 q3 q0
              let turn3 := cross2Rat q3 q0 q1
              let convexPos := ratIsPos turn0 && ratAbsGe turn0 1 1000 &&
                               ratIsPos turn1 && ratAbsGe turn1 1 1000 &&
                               ratIsPos turn2 && ratAbsGe turn2 1 1000 &&
                               ratIsPos turn3 && ratAbsGe turn3 1 1000
              let convexNeg := ratIsNeg turn0 && ratAbsGe turn0 1 1000 &&
                               ratIsNeg turn1 && ratAbsGe turn1 1 1000 &&
                               ratIsNeg turn2 && ratAbsGe turn2 1 1000 &&
                               ratIsNeg turn3 && ratAbsGe turn3 1 1000
              if convexPos || convexNeg then
                corners.all (fun c =>
                  let e0 := cross2Rat q0 q1 c
                  let e1 := cross2Rat q1 q2 c
                  let e2 := cross2Rat q2 q3 c
                  let e3 := cross2Rat q3 q0 c
                  if convexPos then ratIsNonNeg e0 && ratIsNonNeg e1 && ratIsNonNeg e2 && ratIsNonNeg e3
                  else ratIsNonPos e0 && ratIsNonPos e1 && ratIsNonPos e2 && ratIsNonPos e3)
              else
                corners.all (fun c => pointInTriRat a0 a1 a2 c || pointInTriRat b0 b1 b2 c)

def validateGeomAlignWithReason (tr : GeomAlignTrace) : Except String Unit := do
  let expAlpha := expectedAlphaAlways tr.alphaTestEnable tr.alphaFunc
  if tr.claimedAlphaAlways != expAlpha then
    throw s!"geom_align: alphaTestIsAlwaysPass mismatch (expected {expAlpha}, got {tr.claimedAlphaAlways})"
  let expBlend := expectedBlendOpaque tr.blendEnable tr.srcBlend tr.dstBlend tr.blendOp
    tr.sepAlphaEnable tr.srcBlendAlpha tr.dstBlendAlpha tr.blendOpAlpha
  if tr.claimedBlendOpaque != expBlend then
    throw s!"geom_align: blendIsOpaqueOverwrite mismatch (expected {expBlend}, got {tr.claimedBlendOpaque})"
  let expFfp := expectedFfpTexcoordOrd tr.colorOp tr.texCoordIndex tr.texTransformFlags
    tr.pointSpriteEnable tr.hasProgrammableVs tr.stage
  if tr.claimedFfpTexcoordOrd != expFfp then
    throw s!"geom_align: ffpTexcoordOrd mismatch (expected {expFfp}, got {tr.claimedFfpTexcoordOrd})"
  let expCov := expectedFullscreenCovered tr.isTriangleStrip tr.rtWidth tr.rtHeight tr.cullMode tr.pts
  if tr.claimedCovered != expCov then
    throw s!"geom_align: fullscreen coverage mismatch (expected {expCov}, got {tr.claimedCovered})"
  let expOpaque := expAlpha && expBlend && expCov
  if tr.claimedOpaqueOverwrite != expOpaque then
    throw s!"geom_align: opaque overwrite mismatch (expected {expOpaque}, got {tr.claimedOpaqueOverwrite})"
  pure ()

theorem validateGeomAlign_alpha_eq (tr : GeomAlignTrace)
    (h : validateGeomAlignWithReason tr = .ok ()) :
    tr.claimedAlphaAlways = expectedAlphaAlways tr.alphaTestEnable tr.alphaFunc := by
  unfold validateGeomAlignWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  · rename_i hc
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hc
    exact hc

theorem validateGeomAlign_blend_eq (tr : GeomAlignTrace)
    (h : validateGeomAlignWithReason tr = .ok ()) :
    tr.claimedBlendOpaque = expectedBlendOpaque tr.blendEnable tr.srcBlend tr.dstBlend tr.blendOp
      tr.sepAlphaEnable tr.srcBlendAlpha tr.dstBlendAlpha tr.blendOpAlpha := by
  unfold validateGeomAlignWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  · rename_i hc
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hc
    exact hc

theorem validateGeomAlign_ffp_eq (tr : GeomAlignTrace)
    (h : validateGeomAlignWithReason tr = .ok ()) :
    tr.claimedFfpTexcoordOrd = expectedFfpTexcoordOrd tr.colorOp tr.texCoordIndex tr.texTransformFlags
      tr.pointSpriteEnable tr.hasProgrammableVs tr.stage := by
  unfold validateGeomAlignWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  · rename_i hc
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hc
    exact hc

theorem validateGeomAlign_cull_mode_valid (tr : GeomAlignTrace)
    (h : validateGeomAlignWithReason tr = .ok ())
    (hCov : tr.claimedCovered = true) :
    tr.cullMode = 1 ∨ tr.cullMode = 2 ∨ tr.cullMode = 3 := by
  unfold validateGeomAlignWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  · rename_i hc
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hc
    rw [hCov] at hc
    unfold expectedFullscreenCovered at hc
    split at hc; · simp at hc
    split at hc; · simp at hc
    · rename_i hCull
      simp only [Bool.and_eq_true, bne_iff_ne, ne_eq, not_and, Decidable.not_not] at hCull
      by_cases h1 : tr.cullMode = 1
      · exact Or.inl h1
      · by_cases h2 : tr.cullMode = 2
        · exact Or.inr (Or.inl h2)
        · exact Or.inr (Or.inr (hCull ⟨h1, h2⟩))

theorem validateGeomAlign_opaque_requires_coverage (tr : GeomAlignTrace)
    (h : validateGeomAlignWithReason tr = .ok ())
    (hOp : tr.claimedOpaqueOverwrite = true) :
    tr.claimedCovered = true := by
  unfold validateGeomAlignWithReason at h
  simp only [Bind.bind, Except.bind] at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  split at h; · simp at h
  · rename_i _ _ _ hCovEq hOpEq
    simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hCovEq hOpEq
    rw [hOp] at hOpEq
    have hAnd : (expectedAlphaAlways tr.alphaTestEnable tr.alphaFunc &&
                 expectedBlendOpaque tr.blendEnable tr.srcBlend tr.dstBlend tr.blendOp
                   tr.sepAlphaEnable tr.srcBlendAlpha tr.dstBlendAlpha tr.blendOpAlpha &&
                 expectedFullscreenCovered tr.isTriangleStrip tr.rtWidth tr.rtHeight tr.cullMode tr.pts) = true :=
      hOpEq.symm
    rw [Bool.and_eq_true] at hAnd
    rw [hCovEq, hAnd.2]

end Dxmt9TbdrValidator
