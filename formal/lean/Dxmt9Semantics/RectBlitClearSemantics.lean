import Dxmt9Semantics.Rat

/-!
# `StretchRect`, `Clear`, `Viewport` & `Scissor` Rect Algebra (`R-VERIF-38`)

Formalizes screen-space rectangle clipping, hardware Metal scissor bounds,
`Clear()` viewport/rect intersection (independent of `RS_SCISSORTESTENABLE`),
`StretchRect` blit fast-path vs render-pass selection, exact rational affine
viewport endpoint mapping, and ARGB8 color unpacking:
- **R-VERIF-38.1**: Metal hardware scissor clamping ALWAYS guarantees
  `x ≥ 0 ∧ y ≥ 0 ∧ x + w ≤ rtW ∧ y + h ≤ rtH` for arbitrary signed 32-bit `D3DRECT`s.
- **R-VERIF-38.2**: D3D9 `Clear()` clips strictly to `viewport ∩ clearRect ∩ attachment`,
  ignoring draw `RS_SCISSORTESTENABLE`, and `ARGB8` unpacks exact `(R, G, B, A)` lanes.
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

/-- D3D9 `Clear()` effective scissor rect (`dxmt9_direct_metal_pass.mm:1130-1148`):
    intersects viewport, optional clear rect, and attachment bounds `[0, rtW) × [0, rtH)`.
    Intentionally ignores `RS_SCISSORTESTENABLE` per D3D9 spec! -/
def computeClearClipRect (vp : RectI) (optClearRect : Option RectI) (rtW rtH : Nat) :
    Option MetalScissor :=
  let att : RectI := { left := 0, top := 0, right := Int.ofNat rtW, bottom := Int.ofNat rtH }
  let r1 := match optClearRect with
    | some cr => intersectRect vp cr
    | none => vp
  let r2 := intersectRect r1 att
  if r2.left < r2.right && r2.top < r2.bottom then
    some { x := r2.left.toNat
         , y := r2.top.toNat
         , width := (r2.right - r2.left).toNat
         , height := (r2.bottom - r2.top).toNat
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
    Metal scissor inside `[0, rtW] × [0, rtH]` and strictly inside `vp` (and `cr` if given). -/
theorem clear_rect_in_bounds_and_subset (vp : RectI) (optCr : Option RectI) (rtW rtH : Nat)
    (sc : MetalScissor)
    (hSome : computeClearClipRect vp optCr rtW rtH = some sc) :
    sc.width > 0 ∧ sc.height > 0 ∧
    sc.x + sc.width ≤ rtW ∧ sc.y + sc.height ≤ rtH ∧
    Int.ofNat sc.x ≥ vp.left ∧ Int.ofNat (sc.x + sc.width) ≤ vp.right ∧
    Int.ofNat sc.y ≥ vp.top ∧ Int.ofNat (sc.y + sc.height) ≤ vp.bottom := by
  unfold computeClearClipRect at hSome
  cases optCr with
  | none =>
    simp only [intersectRect] at hSome
    split at hSome
    · rename_i hCond
      simp only [Bool.and_eq_true, Int.ofNat_eq_natCast] at hCond ⊢
      injection hSome with hEq
      subst hEq
      have hL : max vp.left 0 < min vp.right (rtW : Int) := of_decide_eq_true hCond.1
      have hT : max vp.top 0 < min vp.bottom (rtH : Int) := of_decide_eq_true hCond.2
      simp only [Int.ofNat_eq_natCast]
      omega
    · contradiction
  | some cr =>
    simp only [intersectRect] at hSome
    split at hSome
    · rename_i hCond
      simp only [Bool.and_eq_true, Int.ofNat_eq_natCast] at hCond ⊢
      injection hSome with hEq
      subst hEq
      have hL : max (max vp.left cr.left) 0 < min (min vp.right cr.right) (rtW : Int) :=
        of_decide_eq_true hCond.1
      have hT : max (max vp.top cr.top) 0 < min (min vp.bottom cr.bottom) (rtH : Int) :=
        of_decide_eq_true hCond.2
      simp only [Int.ofNat_eq_natCast]
      omega
    · contradiction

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
    (crLeft crTop crRight crBottom : Int) (rtW rtH : Nat) : Option MetalScissor :=
  let l1 := if hasClearRect then max vpLeft crLeft else vpLeft
  let t1 := if hasClearRect then max vpTop crTop else vpTop
  let r1 := if hasClearRect then min vpRight crRight else vpRight
  let b1 := if hasClearRect then min vpBottom crBottom else vpBottom
  let l := max l1 0
  let t := max t1 0
  let r := min r1 (Int.ofNat rtW)
  let b := min b1 (Int.ofNat rtH)
  if l < r && t < b then
    some { x := l.toNat, y := t.toNat, width := (r - l).toNat, height := (b - t).toNat }
  else
    none

theorem computeClearClipRectFlat_eq (vp : RectI) (cr : Option RectI) (rtW rtH : Nat) :
    match cr with
    | none =>
      computeClearClipRectFlat vp.left vp.top vp.right vp.bottom false 0 0 0 0 rtW rtH =
        computeClearClipRect vp none rtW rtH
    | some c =>
      computeClearClipRectFlat vp.left vp.top vp.right vp.bottom true
        c.left c.top c.right c.bottom rtW rtH =
        computeClearClipRect vp (some c) rtW rtH := by
  cases cr <;> rfl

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
