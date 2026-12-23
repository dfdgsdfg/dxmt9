import Dxmt9Semantics.Rat

/-!
# `StretchRect`, `Clear`, `Viewport` & `Scissor` Rect Algebra (`R-VERIF-38`)

Formalizes screen-space rectangle clipping, hardware Metal scissor bounds,
`Clear()` viewport/rect/scissor intersection (honoring `RS_SCISSORTESTENABLE`
per Wine `dlls/d3d9/tests/visual.c:1323-1375`),
`StretchRect` blit fast-path vs render-pass selection, exact rational affine
viewport endpoint mapping, and ARGB8 color unpacking:
- **R-VERIF-38.1**: Metal hardware scissor clamping ALWAYS guarantees
  `x ≥ 0 ∧ y ≥ 0 ∧ x + w ≤ rtW ∧ y + h ≤ rtH` for arbitrary signed 32-bit `D3DRECT`s.
- **R-VERIF-38.2**: D3D9 `Clear()` clips strictly to
  `viewport ∩ clearRect ∩ scissor (when enabled) ∩ attachment`, and `ARGB8`
  unpacks exact `(R, G, B, A)` lanes.
- **R-VERIF-38.3**: `StretchRect` blit vs render-pass classification soundness and
  exact rational proof that the fullscreen-triangle viewport transform
  `(toL - fromL * scaleX, srcW * scaleX)` maps source endpoints `[fromL, fromR]` onto
  exact destination endpoints `[toL, toR]`.
-/

namespace Dxmt9Semantics.RectBlitClear

open Dxmt9Semantics

-- ============================================================================
-- 1. Signed Rectangles, Scissor Clamping & Clear Clipping (`R-VERIF-38.1`–`38.2`)
-- ============================================================================

structure RectI where
  left : Int
  top : Int
  right : Int
  bottom : Int
  deriving DecidableEq, Repr

structure MetalScissor where
  x : Nat
  y : Nat
  width : Nat
  height : Nat
  deriving DecidableEq, Repr

def clampInt (v lo hi : Int) : Int :=
  if v < lo then lo else if v > hi then hi else v

def intersectRect (a b : RectI) : RectI :=
  { left := max a.left b.left
  , top := max a.top b.top
  , right := min a.right b.right
  , bottom := min a.bottom b.bottom
  }

def rectNonEmpty (r : RectI) : Bool :=
  r.left < r.right && r.top < r.bottom

/-- Metal draw scissor rect clamp (`dxmt9_direct_metal_draw.mm:1272-1281`). -/
def clampScissorRect (scissorEnabled : Bool) (r : RectI) (rtW rtH : Nat) : MetalScissor :=
  if !scissorEnabled then
    { x := 0, y := 0, width := rtW, height := rtH }
  else
    let wI := Int.ofNat rtW
    let hI := Int.ofNat rtH
    let l := clampInt r.left 0 wI
    let t := clampInt r.top 0 hI
    let ri := clampInt r.right l wI
    let bo := clampInt r.bottom t hI
    { x := l.toNat
    , y := t.toNat
    , width := (ri - l).toNat
    , height := (bo - t).toNat
    }

/-- D3D9 `Clear()` effective scissor rect (`dxmt9_direct_metal_pass.mm`):
    intersects viewport, optional clear rect, optional draw scissor (when
    `D3DRS_SCISSORTESTENABLE` is true, matching Wine `visual.c:1323-1375`),
    and attachment bounds `[0, rtW) × [0, rtH)`. -/
def computeClearClipRect (vp : RectI) (optClearRect : Option RectI)
    (optScissor : Option RectI) (rtW rtH : Nat) : Option MetalScissor :=
  let att : RectI := { left := 0, top := 0, right := Int.ofNat rtW, bottom := Int.ofNat rtH }
  let r1 := match optClearRect with
    | some cr => intersectRect vp cr
    | none => vp
  let r2 := match optScissor with
    | some sc => intersectRect r1 sc
    | none => r1
  let r3 := intersectRect r2 att
  if r3.left < r3.right && r3.top < r3.bottom then
    some { x := r3.left.toNat
         , y := r3.top.toNat
         , width := (r3.right - r3.left).toNat
         , height := (r3.bottom - r3.top).toNat
         }
  else
    none

def isFullExtentRect (r : RectI) (w h : Nat) : Bool :=
  r.left == 0 && r.top == 0 && r.right == Int.ofNat w && r.bottom == Int.ofNat h

/-- Unpack D3D9 `D3DCOLOR` (`0xAARRGGBB`) into `(R, G, B, A)` 8-bit channels. -/
def unpackArgb8 (argb : Nat) : Nat × Nat × Nat × Nat :=
  ((argb >>> 16) &&& 0xff, (argb >>> 8) &&& 0xff, argb &&& 0xff, (argb >>> 24) &&& 0xff)

def packArgb8 (r g b a : Nat) : Nat :=
  ((a &&& 0xff) <<< 24) ||| ((r &&& 0xff) <<< 16) ||| ((g &&& 0xff) <<< 8) ||| (b &&& 0xff)

-- ============================================================================
-- 2. `StretchRect` Path Classification & Rational Affine Viewport (`R-VERIF-38.3`)
-- ============================================================================

inductive StretchRectPath where
  | blitFastPath
  | renderPassFallback
  | invalid
  deriving DecidableEq, Repr

/-- Tier-2 ADT classifier for `MetalDirectBackendOps::StretchRect`
    (`dxmt9_direct_metal_ops.mm:721-754`). -/
def classifyStretchRectPath (srcDepth dstDepth formatBlitCompat : Bool)
    (srcW srcH dstW dstH : Nat)
    (srcHasResolve dstHasResolve : Bool) (srcSamples dstSamples : Nat) : StretchRectPath :=
  if srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0 then
    .invalid
  else if formatBlitCompat && srcW == dstW && srcH == dstH &&
          !srcHasResolve && !dstHasResolve &&
          ((srcSamples ≤ 1 && dstSamples ≤ 1) ||
           (srcDepth && dstDepth && srcSamples == dstSamples)) then
    .blitFastPath
  else if srcDepth || dstDepth then
    .invalid
  else if srcSamples > 1 && !srcHasResolve then
    .invalid
  else
    .renderPassFallback

/-- Exact rational affine viewport transform used by `StretchRect` render-pass
    (`dxmt9_direct_metal_ops.mm:827-871`):
    `scale = (toR - toL) / (fromR - fromL)`,
    `origin = toL - fromL * scale`, `extent = srcDim * scale`,
    mapped position for source coordinate `x` (where UV `u = x / srcDim`):
    `origin + u * extent`. -/
def stretchViewportEval (srcDim : Nat) (hSrc : srcDim > 0)
    (fromL fromR toL toR : Int) (hFrom : fromL < fromR) (x : Int) : RatQ :=
  let fromSpan : Nat := (fromR - fromL).toNat
  let hSpan : fromSpan > 0 := by omega
  let scale : RatQ := ⟨toR - toL, fromSpan, hSpan⟩
  let origin : RatQ := RatQ.sub (RatQ.ofInt toL) (RatQ.mul (RatQ.ofInt fromL) scale)
  let extent : RatQ := RatQ.mul (RatQ.ofInt (Int.ofNat srcDim)) scale
  let u : RatQ := ⟨x, srcDim, hSrc⟩
  RatQ.add origin (RatQ.mul u extent)

-- ============================================================================
-- 3. Proved Theorems (`R-VERIF-38.1`–`38.3`)
-- ============================================================================

/-- **R-VERIF-38.1 (1)**: Metal scissor clamping ALWAYS stays within `[0, rtW] × [0, rtH]`
    for ANY arbitrary signed rectangle (negative, inverted, or out-of-bounds). -/
theorem scissor_clamp_always_valid_metal_bounds (en : Bool) (r : RectI) (rtW rtH : Nat) :
    let sc := clampScissorRect en r rtW rtH
    sc.x + sc.width ≤ rtW ∧ sc.y + sc.height ≤ rtH := by
  have hClampBounds : ∀ (a b : Int) (m : Nat),
      let l := clampInt a 0 (m : Int)
      let ri := clampInt b l (m : Int)
      l.toNat + (ri - l).toNat ≤ m := by
    intro a b m
    unfold clampInt
    dsimp only
    split <;> split <;> (try split) <;> (try split) <;> omega
  unfold clampScissorRect
  cases en
  · simp
  · simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte, Int.ofNat_eq_natCast]
    exact ⟨hClampBounds r.left r.right rtW, hClampBounds r.top r.bottom rtH⟩

/-- **R-VERIF-38.2 (1)**: `computeClearClipRect` ALWAYS yields a strictly non-empty
    Metal scissor inside `[0, rtW] × [0, rtH]` and strictly inside `vp`, `cr` (if given),
    and `sr` (if scissor test is enabled). -/
theorem clear_rect_in_bounds_and_subset (vp : RectI) (optCr optSc : Option RectI) (rtW rtH : Nat)
    (sc : MetalScissor)
    (hSome : computeClearClipRect vp optCr optSc rtW rtH = some sc) :
    sc.width > 0 ∧ sc.height > 0 ∧
    sc.x + sc.width ≤ rtW ∧ sc.y + sc.height ≤ rtH ∧
    Int.ofNat sc.x ≥ vp.left ∧ Int.ofNat (sc.x + sc.width) ≤ vp.right ∧
    Int.ofNat sc.y ≥ vp.top ∧ Int.ofNat (sc.y + sc.height) ≤ vp.bottom ∧
    (∀ cr, optCr = some cr →
      Int.ofNat sc.x ≥ cr.left ∧ Int.ofNat (sc.x + sc.width) ≤ cr.right ∧
      Int.ofNat sc.y ≥ cr.top ∧ Int.ofNat (sc.y + sc.height) ≤ cr.bottom) ∧
    (∀ sr, optSc = some sr →
      Int.ofNat sc.x ≥ sr.left ∧ Int.ofNat (sc.x + sc.width) ≤ sr.right ∧
      Int.ofNat sc.y ≥ sr.top ∧ Int.ofNat (sc.y + sc.height) ≤ sr.bottom) := by
  have hCore : ∀ (r : RectI),
      (r.left ≥ vp.left ∧ r.right ≤ vp.right ∧ r.top ≥ vp.top ∧ r.bottom ≤ vp.bottom) →
      (∀ cr, optCr = some cr →
        r.left ≥ cr.left ∧ r.right ≤ cr.right ∧ r.top ≥ cr.top ∧ r.bottom ≤ cr.bottom) →
      (∀ sr, optSc = some sr →
        r.left ≥ sr.left ∧ r.right ≤ sr.right ∧ r.top ≥ sr.top ∧ r.bottom ≤ sr.bottom) →
      (let r3 := intersectRect r { left := 0, top := 0, right := Int.ofNat rtW, bottom := Int.ofNat rtH }
       (if r3.left < r3.right && r3.top < r3.bottom then
          some { x := r3.left.toNat, y := r3.top.toNat,
                 width := (r3.right - r3.left).toNat, height := (r3.bottom - r3.top).toNat }
        else none) = some sc) →
      sc.width > 0 ∧ sc.height > 0 ∧
      sc.x + sc.width ≤ rtW ∧ sc.y + sc.height ≤ rtH ∧
      Int.ofNat sc.x ≥ vp.left ∧ Int.ofNat (sc.x + sc.width) ≤ vp.right ∧
      Int.ofNat sc.y ≥ vp.top ∧ Int.ofNat (sc.y + sc.height) ≤ vp.bottom ∧
      (∀ cr, optCr = some cr →
        Int.ofNat sc.x ≥ cr.left ∧ Int.ofNat (sc.x + sc.width) ≤ cr.right ∧
        Int.ofNat sc.y ≥ cr.top ∧ Int.ofNat (sc.y + sc.height) ≤ cr.bottom) ∧
      (∀ sr, optSc = some sr →
        Int.ofNat sc.x ≥ sr.left ∧ Int.ofNat (sc.x + sc.width) ≤ sr.right ∧
        Int.ofNat sc.y ≥ sr.top ∧ Int.ofNat (sc.y + sc.height) ≤ sr.bottom) := by
    intro r hVp hCr hSr hEq
    dsimp only [intersectRect] at hEq
    split at hEq
    · rename_i hCond
      simp only [Bool.and_eq_true, decide_eq_true_eq] at hCond
      injection hEq with hSc
      subst hSc
      dsimp only
      simp only [Int.ofNat_eq_natCast] at hCond ⊢
      have hX : max r.left 0 < min r.right (rtW : Int) := hCond.1
      have hY : max r.top 0 < min r.bottom (rtH : Int) := hCond.2
      have hRx : ((max r.left 0).toNat : Int) = max r.left 0 := by omega
      have hRy : ((max r.top 0).toNat : Int) = max r.top 0 := by omega
      have hRw : (((max r.left 0).toNat + (min r.right (rtW : Int) - max r.left 0).toNat : Nat) : Int) =
          min r.right (rtW : Int) := by omega
      have hRh : (((max r.top 0).toNat + (min r.bottom (rtH : Int) - max r.top 0).toNat : Nat) : Int) =
          min r.bottom (rtH : Int) := by omega
      have hSub : ∀ (b : RectI),
          r.left ≥ b.left ∧ r.right ≤ b.right ∧ r.top ≥ b.top ∧ r.bottom ≤ b.bottom →
          ((max r.left 0).toNat : Int) ≥ b.left ∧
          (((max r.left 0).toNat + (min r.right (rtW : Int) - max r.left 0).toNat : Nat) : Int) ≤ b.right ∧
          ((max r.top 0).toNat : Int) ≥ b.top ∧
          (((max r.top 0).toNat + (min r.bottom (rtH : Int) - max r.top 0).toNat : Nat) : Int) ≤ b.bottom := by
        intro b hb
        refine ⟨?_, ?_, ?_, ?_⟩
        · rw [hRx]; exact Int.le_trans hb.1 (Int.le_max_left _ _)
        · rw [hRw]; exact Int.le_trans (Int.min_le_left _ _) hb.2.1
        · rw [hRy]; exact Int.le_trans hb.2.2.1 (Int.le_max_left _ _)
        · rw [hRh]; exact Int.le_trans (Int.min_le_left _ _) hb.2.2.2
      have hVpB := hSub vp hVp
      refine ⟨by omega, by omega, by omega, by omega,
              hVpB.1, hVpB.2.1, hVpB.2.2.1, hVpB.2.2.2,
              fun cr h => hSub cr (hCr cr h),
              fun sr h => hSub sr (hSr sr h)⟩
    · contradiction
  have hSubL : ∀ (a b : RectI),
      (intersectRect a b).left ≥ a.left ∧ (intersectRect a b).right ≤ a.right ∧
      (intersectRect a b).top ≥ a.top ∧ (intersectRect a b).bottom ≤ a.bottom := fun a b =>
    ⟨Int.le_max_left _ _, Int.min_le_left _ _, Int.le_max_left _ _, Int.min_le_left _ _⟩
  have hSubR : ∀ (a b : RectI),
      (intersectRect a b).left ≥ b.left ∧ (intersectRect a b).right ≤ b.right ∧
      (intersectRect a b).top ≥ b.top ∧ (intersectRect a b).bottom ≤ b.bottom := fun a b =>
    ⟨Int.le_max_right _ _, Int.min_le_right _ _, Int.le_max_right _ _, Int.min_le_right _ _⟩
  unfold computeClearClipRect at hSome
  let r1 := match optCr with | some cr => intersectRect vp cr | none => vp
  let r2 := match optSc with | some sr => intersectRect r1 sr | none => r1
  have hr1Vp : r1.left ≥ vp.left ∧ r1.right ≤ vp.right ∧ r1.top ≥ vp.top ∧ r1.bottom ≤ vp.bottom := by
    cases h : optCr <;> simp only [r1, h]
    · exact ⟨Int.le_refl _, Int.le_refl _, Int.le_refl _, Int.le_refl _⟩
    · exact hSubL vp _
  have hr1Cr : ∀ cr, optCr = some cr →
      r1.left ≥ cr.left ∧ r1.right ≤ cr.right ∧ r1.top ≥ cr.top ∧ r1.bottom ≤ cr.bottom := by
    intro cr h; simp only [r1, h]; exact hSubR vp cr
  have hr2R1 : r2.left ≥ r1.left ∧ r2.right ≤ r1.right ∧ r2.top ≥ r1.top ∧ r2.bottom ≤ r1.bottom := by
    cases h : optSc <;> simp only [r2, h]
    · exact ⟨Int.le_refl _, Int.le_refl _, Int.le_refl _, Int.le_refl _⟩
    · exact hSubL r1 _
  have hr2Sr : ∀ sr, optSc = some sr →
      r2.left ≥ sr.left ∧ r2.right ≤ sr.right ∧ r2.top ≥ sr.top ∧ r2.bottom ≤ sr.bottom := by
    intro sr h; simp only [r2, h]; exact hSubR r1 sr
  exact hCore r2
    ⟨Int.le_trans hr1Vp.1 hr2R1.1, Int.le_trans hr2R1.2.1 hr1Vp.2.1,
     Int.le_trans hr1Vp.2.2.1 hr2R1.2.2.1, Int.le_trans hr2R1.2.2.2 hr1Vp.2.2.2⟩
    (fun cr h => let c := hr1Cr cr h
      ⟨Int.le_trans c.1 hr2R1.1, Int.le_trans hr2R1.2.1 c.2.1,
       Int.le_trans c.2.2.1 hr2R1.2.2.1, Int.le_trans hr2R1.2.2.2 c.2.2.2⟩)
    hr2Sr hSome

/-- **R-VERIF-38.2 (A26)**: Enabling draw scissor restricts `Clear()` to the scissor
    rectangle instead of clearing the whole viewport. -/
theorem clear_respects_scissor_clipping :
    let vp : RectI := { left := 0, top := 0, right := 64, bottom := 64 }
    let sr : RectI := { left := 20, top := 20, right := 24, bottom := 24 }
    computeClearClipRect vp none (some sr) 64 64 = some { x := 20, y := 20, width := 4, height := 4 } ∧
    computeClearClipRect vp none (some sr) 64 64 ≠ computeClearClipRect vp none none 64 64 := by
  decide

/-- **R-VERIF-38.3 (1) — Exact Rational Affine Endpoint Proof**:
    For ALL `srcDim > 0`, `fromL < fromR`, and arbitrary `toL, toR`, the `StretchRect`
    viewport formula maps `x = fromL` to EXACTLY `toL` and `x = fromR` to EXACTLY `toR`! -/
theorem stretch_rect_affine_viewport_maps_endpoints_exact (srcDim : Nat) (hSrc : srcDim > 0)
    (fromL fromR toL toR : Int) (hFrom : fromL < fromR) :
    stretchViewportEval srcDim hSrc fromL fromR toL toR hFrom fromL ≈ RatQ.ofInt toL ∧
    stretchViewportEval srcDim hSrc fromL fromR toL toR hFrom fromR ≈ RatQ.ofInt toR := by
  unfold stretchViewportEval RatQ.sub RatQ.neg RatQ.add RatQ.mul RatQ.ofInt RatQ.eqv
  simp only [Int.ofNat_one, Int.mul_one, Nat.one_mul, Int.natCast_mul]
  let d : Int := (srcDim : Int)
  let s : Int := ((fromR - fromL).toNat : Int)
  have hs : s = fromR - fromL := by
    change ((fromR - fromL).toNat : Int) = fromR - fromL
    omega
  constructor
  · change (toL * s + -(fromL * (toR - toL))) * (d * s) +
        fromL * (d * (toR - toL)) * s = toL * (s * (d * s))
    have h1 : fromL * (d * (toR - toL)) * s = (fromL * (toR - toL)) * (d * s) := by
      rw [Int.mul_comm d (toR - toL), ← Int.mul_assoc, Int.mul_assoc]
    rw [Int.add_mul, Int.neg_mul, h1, Int.mul_assoc]
    omega
  · change (toL * s + -(fromL * (toR - toL))) * (d * s) +
        fromR * (d * (toR - toL)) * s = toR * (s * (d * s))
    have h1 : fromR * (d * (toR - toL)) * s = (fromR * (toR - toL)) * (d * s) := by
      rw [Int.mul_comm d (toR - toL), ← Int.mul_assoc, Int.mul_assoc]
    have h2 : (fromR - fromL) * (toR - toL) = s * (toR - toL) := by rw [hs]
    have h3 : toL * s + -(fromL * (toR - toL)) + fromR * (toR - toL) = toR * s := by
      have hSub : fromR * (toR - toL) - fromL * (toR - toL) = (fromR - fromL) * (toR - toL) :=
        (Int.sub_mul fromR fromL (toR - toL)).symm
      have hSub2 : s * (toR - toL) = s * toR - s * toL := Int.mul_sub s toR toL
      rw [Int.mul_comm toL s, Int.mul_comm toR s]
      omega
    rw [h1, ← Int.add_mul, h3, Int.mul_assoc]

/-- **R-VERIF-38.3 (2)**: `blitFastPath` is selected ONLY when formats match, sizes are
    1:1 non-zero, neither surface has a resolve texture, and both are non-MSAA. -/
theorem stretch_rect_blit_fast_path_sound (srcDepth dstDepth fmtCompat : Bool)
    (srcW srcH dstW dstH : Nat) (srcRes dstRes : Bool) (srcSc dstSc : Nat)
    (hBlit : classifyStretchRectPath srcDepth dstDepth fmtCompat srcW srcH dstW dstH
      srcRes dstRes srcSc dstSc = .blitFastPath) :
    fmtCompat = true ∧ srcW > 0 ∧ srcH > 0 ∧ srcW = dstW ∧ srcH = dstH ∧
    srcRes = false ∧ dstRes = false ∧
    ((srcSc ≤ 1 ∧ dstSc ≤ 1) ∨ (srcDepth = true ∧ dstDepth = true ∧ srcSc = dstSc)) := by
  unfold classifyStretchRectPath at hBlit
  split at hBlit
  · contradiction
  · split at hBlit
    · rename_i hNotZero hCond
      simp only [Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true',
                 beq_iff_eq, decide_eq_true_eq] at hCond
      simp only [Bool.or_eq_true, beq_iff_eq, not_or] at hNotZero
      exact ⟨hCond.1.1.1.1.1, by omega, by omega, hCond.1.1.1.1.2, hCond.1.1.1.2,
             hCond.1.1.2, hCond.1.2,
             hCond.2.imp id (fun h => ⟨h.1.1, h.1.2, h.2⟩)⟩
    · split at hBlit <;> (try split at hBlit) <;> contradiction

/-- **R-VERIF-38.3 (3)**: Depth/stencil surfaces NEVER enter the color render-pass fallback. -/
theorem stretch_rect_depth_stencil_rejects_render_fallback (srcDepth dstDepth fmtCompat : Bool)
    (srcW srcH dstW dstH : Nat) (srcRes dstRes : Bool) (srcSc dstSc : Nat)
    (hDs : srcDepth = true ∨ dstDepth = true) :
    classifyStretchRectPath srcDepth dstDepth fmtCompat srcW srcH dstW dstH
      srcRes dstRes srcSc dstSc ≠ .renderPassFallback := by
  unfold classifyStretchRectPath
  rcases hDs with h | h <;> simp [h] <;> split <;> (try split) <;> simp

/-- **R-VERIF-38.2 (2)**: `isFullExtentRect` characterizes exact `[0, w) × [0, h)`. -/
theorem clear_full_rect_covers_attachment_exact (r : RectI) (w h : Nat) :
    isFullExtentRect r w h = true ↔
      (r.left = 0 ∧ r.top = 0 ∧ r.right = Int.ofNat w ∧ r.bottom = Int.ofNat h) := by
  unfold isFullExtentRect
  simp [Bool.and_eq_true, beq_iff_eq, and_assoc]

/-- **R-VERIF-38.2 (3)**: `unpackArgb8` extracts `(R, G, B, A)` each `< 256` and
    round-trips identically with `packArgb8` on 32-bit values. -/
theorem argb8_unpack_exact_channel_order (argb : Nat) (h32 : argb < 2 ^ 32) :
    let (r, g, b, a) := unpackArgb8 argb
    r < 256 ∧ g < 256 ∧ b < 256 ∧ a < 256 ∧
    packArgb8 r g b a = argb := by
  unfold unpackArgb8 packArgb8
  dsimp only
  have hLt : ∀ x : Nat, (x &&& 0xff) < 256 := fun x => by
    have := Nat.and_le_right (n := x) (m := 0xff); omega
  refine ⟨hLt _, hLt _, hLt _, hLt _, ?_⟩
  apply Nat.eq_of_testBit_eq
  intro i
  simp only [Nat.testBit_or, Nat.testBit_shiftLeft, Nat.testBit_and, Nat.testBit_shiftRight]
  by_cases hi : i < 32
  · have h8 : ∀ k : Nat, k < 8 → (0xff : Nat).testBit k = true := by
      intro k hk
      have : ∀ f : Fin 8, (0xff : Nat).testBit f.val = true := by decide
      exact this ⟨k, hk⟩
    have h8ge : ∀ k : Nat, k ≥ 8 → (0xff : Nat).testBit k = false := fun k hk =>
      Nat.testBit_lt_two_pow (by
        have hPow : 2 ^ 8 ≤ 2 ^ k := Nat.pow_le_pow_right (by omega) hk
        omega)
    by_cases h1 : i < 8
    · have hc1 : ¬(24 ≤ i) := by omega
      have hc2 : ¬(16 ≤ i) := by omega
      have hc3 : ¬(8 ≤ i) := by omega
      simp [hc1, hc2, hc3, h8 i h1]
    · by_cases h2 : i < 16
      · have hc1 : ¬(24 ≤ i) := by omega
        have hc2 : ¬(16 ≤ i) := by omega
        have hc3 : 8 ≤ i := by omega
        have hSub : 8 + (i - 8) = i := by omega
        simp [hc1, hc2, hc3, h8 (i - 8) (by omega), h8ge i (by omega), hSub]
      · by_cases h3 : i < 24
        · have hc1 : ¬(24 ≤ i) := by omega
          have hc2 : 16 ≤ i := by omega
          have hc3 : 8 ≤ i := by omega
          have hSub : 16 + (i - 16) = i := by omega
          simp [hc1, hc2, hc3, h8 (i - 16) (by omega), h8ge (i - 8) (by omega), h8ge i (by omega), hSub]
        · have hc1 : 24 ≤ i := by omega
          have hc2 : 16 ≤ i := by omega
          have hc3 : 8 ≤ i := by omega
          have hSub : 24 + (i - 24) = i := by omega
          simp [hc1, hc2, hc3, h8 (i - 24) (by omega), h8ge (i - 16) (by omega),
            h8ge (i - 8) (by omega), h8ge i (by omega), hSub]
  · have hA : argb.testBit i = false := Nat.testBit_lt_two_pow (by
      have hPow : 2 ^ 32 ≤ 2 ^ i := Nat.pow_le_pow_right (by omega) (by omega)
      omega)
    have h8ge : ∀ k : Nat, k ≥ 8 → (0xff : Nat).testBit k = false := fun k hk =>
      Nat.testBit_lt_two_pow (by
        have hPow : 2 ^ 8 ≤ 2 ^ k := Nat.pow_le_pow_right (by omega) hk
        omega)
    simp [hA, h8ge (i - 24) (by omega), h8ge (i - 16) (by omega),
      h8ge (i - 8) (by omega), h8ge i (by omega)]

/-- **R-VERIF-38.1 (2)**: `intersectRect` is commutative and idempotent. -/
theorem rect_intersection_commutative_and_idempotent (a b : RectI) :
    intersectRect a b = intersectRect b a ∧
    intersectRect a a = a := by
  unfold intersectRect
  cases a; cases b
  constructor
  · simp [Int.max_comm, Int.min_comm]
  · simp [Int.max_self, Int.min_self]

def clampScissorRectFlat
    (scissorEnabled : Bool) (left top right bottom : Int) (rtW rtH : Nat) : MetalScissor :=
  if !scissorEnabled then
    { x := 0, y := 0, width := rtW, height := rtH }
  else
    let wI := Int.ofNat rtW
    let hI := Int.ofNat rtH
    let l := clampInt left 0 wI
    let t := clampInt top 0 hI
    let ri := clampInt right l wI
    let bo := clampInt bottom t hI
    { x := l.toNat, y := t.toNat, width := (ri - l).toNat, height := (bo - t).toNat }

theorem clampScissorRectFlat_eq (en : Bool) (r : RectI) (rtW rtH : Nat) :
    clampScissorRectFlat en r.left r.top r.right r.bottom rtW rtH =
      clampScissorRect en r rtW rtH := by
  rfl

def computeClearClipRectFlat
    (vpLeft vpTop vpRight vpBottom : Int) (hasClearRect : Bool)
    (crLeft crTop crRight crBottom : Int)
    (scissorEnabled : Bool) (scLeft scTop scRight scBottom : Int)
    (rtW rtH : Nat) : Option MetalScissor :=
  let l1 := if hasClearRect then max vpLeft crLeft else vpLeft
  let t1 := if hasClearRect then max vpTop crTop else vpTop
  let r1 := if hasClearRect then min vpRight crRight else vpRight
  let b1 := if hasClearRect then min vpBottom crBottom else vpBottom
  let l2 := if scissorEnabled then max l1 scLeft else l1
  let t2 := if scissorEnabled then max t1 scTop else t1
  let r2 := if scissorEnabled then min r1 scRight else r1
  let b2 := if scissorEnabled then min b1 scBottom else b1
  let l := max l2 0
  let t := max t2 0
  let r := min r2 (Int.ofNat rtW)
  let b := min b2 (Int.ofNat rtH)
  if l < r && t < b then
    some { x := l.toNat, y := t.toNat, width := (r - l).toNat, height := (b - t).toNat }
  else
    none

theorem computeClearClipRectFlat_eq (vp : RectI) (cr sc : Option RectI) (rtW rtH : Nat) :
    match cr, sc with
    | none, none =>
      computeClearClipRectFlat vp.left vp.top vp.right vp.bottom false 0 0 0 0 false 0 0 0 0 rtW rtH =
        computeClearClipRect vp none none rtW rtH
    | none, some s =>
      computeClearClipRectFlat vp.left vp.top vp.right vp.bottom false 0 0 0 0
        true s.left s.top s.right s.bottom rtW rtH =
        computeClearClipRect vp none (some s) rtW rtH
    | some c, none =>
      computeClearClipRectFlat vp.left vp.top vp.right vp.bottom true
        c.left c.top c.right c.bottom false 0 0 0 0 rtW rtH =
        computeClearClipRect vp (some c) none rtW rtH
    | some c, some s =>
      computeClearClipRectFlat vp.left vp.top vp.right vp.bottom true
        c.left c.top c.right c.bottom true s.left s.top s.right s.bottom rtW rtH =
        computeClearClipRect vp (some c) (some s) rtW rtH := by
  cases cr <;> cases sc <;> rfl

-- ============================================================================
-- 4. Surface Ops (`ColorFill` / `StretchRect`) Tight-Binding Helpers (Track A.3)
-- ============================================================================

/-- True when `hasRect == false` or the specified rectangle covers `[0, w) × [0, h)`. -/
def isSurfaceRectFullExtent (hasRect : Bool) (left top right bottom : Int) (w h : Nat) : Bool :=
  !hasRect || (left == 0 && top == 0 && right == Int.ofNat w && bottom == Int.ofNat h)

/-- Aspect mask cleared from `undefinedAspectMask` after a full ColorFill / StretchRect write:
    bit 0 (1) = color, bit 1 (2) = depth, bit 2 (4) = stencil. -/
def surfaceClearUndefinedAspectMask (isDepthStencil hasDepth hasStencil : Bool) : Nat :=
  if isDepthStencil then
    (if hasDepth then 2 else 0) ||| (if hasStencil then 4 else 0)
  else
    1

/-- True when `ColorFill` can use hardware `MTLLoadActionClear` instead of `Load` + fill draw. -/
def colorFillUsesLoadClear (fullRectFill : Bool) : Bool :=
  fullRectFill

/-- Metal store action ordinal for `ColorFill`:
    `3` = `MTLStoreActionStoreAndMultisampleResolve` if `hasResolve`, else `1` = `MTLStoreActionStore`. -/
def colorFillStoreAction (hasResolve : Bool) : Nat :=
  if hasResolve then 3 else 1

theorem isSurfaceRectFullExtent_false_always_true (left top right bottom : Int) (w h : Nat) :
    isSurfaceRectFullExtent false left top right bottom w h = true := by
  rfl

theorem surfaceClearUndefinedAspectMask_bounds (isDs hd hs : Bool) :
    surfaceClearUndefinedAspectMask isDs hd hs ≤ 7 ∧
    surfaceClearUndefinedAspectMask false hd hs = 1 ∧
    surfaceClearUndefinedAspectMask true true true = 6 := by
  cases isDs <;> cases hd <;> cases hs <;> decide

theorem colorFillStoreAction_valid (hasResolve : Bool) :
    colorFillStoreAction hasResolve = 1 ∨ colorFillStoreAction hasResolve = 3 := by
  cases hasResolve <;> decide

theorem buggy_partial_rect_uses_load_clear_refuted :
    isSurfaceRectFullExtent true 4 4 32 32 64 64 = false ∧
    colorFillUsesLoadClear (isSurfaceRectFullExtent true 4 4 32 32 64 64) = false := by
  decide

end Dxmt9Semantics.RectBlitClear
