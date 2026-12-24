import Dxmt9Semantics.Rat

/-!
# Priority 1: Coordinate, Rasterization & Screen-Space Semantic Soundness (`R-VERIF-18`)

Independent source-API (`Sem_D3D9`) and target-API (`Sem_Metal`) coordinate
models proving commutative semantic preservation for:
- `halfPixelFixup(W, H) = (+1/W, -1/H)` (Prog VS and FFP)
- `POSITIONT` screen-to-clip conversion equivalence
- `VPOS` exact pixel-center inversion
- `CullMode` + `VFACE` orientation under `MTLWindingClockwise`
- Viewport-clamped scissor containment
- Clip-space Z `[0, 1]` preservation and logical depth-bias scaling
-/

namespace Dxmt9Semantics.Coord

open RatQ

structure Viewport where
  vx : Int
  vy : Int
  width : Nat
  height : Nat
  wPos : 0 < width
  hPos : 0 < height

-- ============================================================================
-- Independent Source API Semantics: Direct3D 9 (`Sem_D3D9`)
-- ============================================================================

/-- Independent D3D9 NDC -> top-down screen coordinate mapping:
    `x_d3d = vx + (1 + x_ndc) * W / 2`, `y_d3d = vy + (1 - y_ndc) * H / 2`.
    In D3D9, pixel `(i, j)` has its sampling center at integral `(i, j)`. -/
def semD3d9NdcToScreen (vp : Viewport) (nx ny : RatQ) : RatQ × RatQ :=
  let sx := RatQ.add (RatQ.ofInt vp.vx)
    (RatQ.divPosNat (RatQ.mul (RatQ.add RatQ.one nx) (RatQ.ofNat vp.width)) 2 (by omega))
  let sy := RatQ.add (RatQ.ofInt vp.vy)
    (RatQ.divPosNat (RatQ.mul (RatQ.sub RatQ.one ny) (RatQ.ofNat vp.height)) 2 (by omega))
  (sx, sy)

/-- Inverse of `semD3d9NdcToScreen`: D3D9 screen coordinates `(sx, sy)` -> D3D9 NDC. -/
def d3d9ScreenToNdc (vp : Viewport) (sx sy : RatQ) : RatQ × RatQ :=
  let nx := RatQ.sub
    (RatQ.divPosNat (RatQ.mul (RatQ.ofInt 2) (RatQ.sub sx (RatQ.ofInt vp.vx)))
      vp.width vp.wPos)
    RatQ.one
  let ny := RatQ.sub
    RatQ.one
    (RatQ.divPosNat (RatQ.mul (RatQ.ofInt 2) (RatQ.sub sy (RatQ.ofInt vp.vy)))
      vp.height vp.hPos)
  (nx, ny)

/-- Exact D3D9 -> Metal pixel-center lift: D3D9 integral center `(i, j)` must
    land on Metal half-pixel center `(i + 0.5, j + 0.5)`. -/
def liftD3d9ScreenToMetalFb (p : RatQ × RatQ) : RatQ × RatQ :=
  (RatQ.add p.1 RatQ.half, RatQ.add p.2 RatQ.half)

-- ============================================================================
-- Independent Target API Semantics: Metal (`Sem_Metal`)
-- ============================================================================

/-- Independent Metal NDC -> top-down framebuffer coordinate mapping:
    `x_fb = vx + (1 + x_m) * W / 2`, `y_fb = vy + (1 - y_m) * H / 2`.
    Metal pixel `(i, j)` has its sampling center at `(i + 0.5, j + 0.5)`. -/
def semMetalNdcToFb (vp : Viewport) (mx my : RatQ) : RatQ × RatQ :=
  let fx := RatQ.add (RatQ.ofInt vp.vx)
    (RatQ.divPosNat (RatQ.mul (RatQ.add RatQ.one mx) (RatQ.ofNat vp.width)) 2 (by omega))
  let fy := RatQ.add (RatQ.ofInt vp.vy)
    (RatQ.divPosNat (RatQ.mul (RatQ.sub RatQ.one my) (RatQ.ofNat vp.height)) 2 (by omega))
  (fx, fy)

-- ============================================================================
-- dxmt9 Translation Operations (`Translate`)
-- ============================================================================

/-- Production `halfPixelFixup(W, H) = (+1/W, -1/H)` in `core_format.cpp` and
    `dxmt9_direct_metal_constants.cpp` (`progVsFixupConstants`, `ffpVertexConstants`). -/
def halfPixelFixup (vp : Viewport) : RatQ × RatQ :=
  (⟨1, vp.width, vp.wPos⟩, ⟨-1, vp.height, vp.hPos⟩)

/-- NDC-level effect of `out.position.xy += halfPixelFixup * out.position.w`. -/
def applyHalfPixelFixupNdc (vp : Viewport) (nx ny : RatQ) : RatQ × RatQ :=
  let (fx, fy) := halfPixelFixup vp
  (RatQ.add nx fx, RatQ.add ny fy)

/-- Clip-space transform `out.position = (cx + fx*cw, cy + fy*cw, cz, cw)`. -/
def applyHalfPixelFixupClip (vp : Viewport) (cx cy cz cw : RatQ) :
    RatQ × RatQ × RatQ × RatQ :=
  let (fx, fy) := halfPixelFixup vp
  (RatQ.add cx (RatQ.mul fx cw), RatQ.add cy (RatQ.mul fy cw), cz, cw)

/-- Production `POSITIONT` screen-to-Metal-NDC conversion in `dxmt9_ffp_shaders.cpp`:
    `screenPos = inPos.xy + 0.5`,
    `ndc = ((screenPos.x - vx) / W * 2 - 1, 1 - (screenPos.y - vy) / H * 2)`. -/
def positionTToMetalNdc (vp : Viewport) (px py : RatQ) : RatQ × RatQ :=
  let sx := RatQ.add px RatQ.half
  let sy := RatQ.add py RatQ.half
  let nx := RatQ.sub
    (RatQ.divPosNat (RatQ.mul (RatQ.ofInt 2) (RatQ.sub sx (RatQ.ofInt vp.vx)))
      vp.width vp.wPos)
    RatQ.one
  let ny := RatQ.sub
    RatQ.one
    (RatQ.divPosNat (RatQ.mul (RatQ.ofInt 2) (RatQ.sub sy (RatQ.ofInt vp.vy)))
      vp.height vp.hPos)
  (nx, ny)

/-- Production fragment `VPOS` translation (`in.position.xy - 0.5f`). -/
def vposFromMetalFrag (p : RatQ × RatQ) : RatQ × RatQ :=
  (RatQ.sub p.1 RatQ.half, RatQ.sub p.2 RatQ.half)

/-- **R-VERIF-18.2 (1)**: Commutative soundness of `halfPixelFixup(W, H) = (+1/W, -1/H)`.
    For ALL positive viewports and ALL rational D3D9 NDC positions `(nx, ny)`,
    `Sem_Metal(applyHalfPixelFixupNdc(nx, ny)) = Sem_D3D9(nx, ny) + (0.5, 0.5)`. -/
theorem half_pixel_fixup_lifts_d3d9_to_metal_center (vp : Viewport) (nx ny : RatQ) :
    let m := semMetalNdcToFb vp (applyHalfPixelFixupNdc vp nx ny).1
                                (applyHalfPixelFixupNdc vp nx ny).2
    let l := liftD3d9ScreenToMetalFb (semD3d9NdcToScreen vp nx ny)
    (m.1 ≈ l.1) ∧ (m.2 ≈ l.2) := by
  dsimp [semMetalNdcToFb, applyHalfPixelFixupNdc, halfPixelFixup,
         liftD3d9ScreenToMetalFb, semD3d9NdcToScreen, RatQ.eqv,
         RatQ.add, RatQ.sub, RatQ.neg, RatQ.mul, RatQ.divPosNat,
         RatQ.ofInt, RatQ.ofNat, RatQ.one, RatQ.half]
  push_cast
  constructor <;> grind

/-- Negative control theorem: the inverted sign `+1/H` shifts Y UP by `-0.5`
    instead of DOWN by `+0.5` (a full `-1.0` pixel error!). -/
theorem wrong_positive_y_fixup_shifts_up_by_half (vp : Viewport) (ny : RatQ) :
    let badNy := RatQ.add ny ⟨1, vp.height, vp.hPos⟩
    let badFbY := (semMetalNdcToFb vp RatQ.zero badNy).2
    let d3dY := (semD3d9NdcToScreen vp RatQ.zero ny).2
    badFbY ≈ RatQ.sub d3dY RatQ.half := by
  dsimp [semMetalNdcToFb, semD3d9NdcToScreen, RatQ.eqv,
         RatQ.add, RatQ.sub, RatQ.neg, RatQ.mul, RatQ.divPosNat,
         RatQ.ofInt, RatQ.ofNat, RatQ.one, RatQ.half]
  push_cast
  grind

/-- **R-VERIF-18.2 (2)**: Perspective-divide equivalence between clip-space
    `cx' = cx + fx * cw` and NDC-space `nx' = cx/cw + fx` (for positive `cw`). -/
theorem half_pixel_fixup_clip_div_equiv (vp : Viewport) (cx cy cz cw : RatQ)
    (hcw : 0 < cw.num) :
    let (cx', cy', _, _) := applyHalfPixelFixupClip vp cx cy cz cw
    let nx := RatQ.divPos cx cw (by omega)
    let ny := RatQ.divPos cy cw (by omega)
    let nx' := RatQ.divPos cx' cw (by omega)
    let ny' := RatQ.divPos cy' cw (by omega)
    (nx' ≈ (applyHalfPixelFixupNdc vp nx ny).1) ∧
    (ny' ≈ (applyHalfPixelFixupNdc vp nx ny).2) := by
  have htoNat : (cw.num.toNat : Int) = cw.num := by omega
  dsimp [applyHalfPixelFixupClip, applyHalfPixelFixupNdc, halfPixelFixup,
         RatQ.divPos, RatQ.eqv, RatQ.add, RatQ.mul]
  rw [dite_eq_left hcw, dite_eq_left hcw, dite_eq_left hcw, dite_eq_left hcw]
  push_cast
  rw [htoNat]
  constructor <;> grind

/-- **R-VERIF-18.2 (3)**: Full-screen quad boundary coverage: D3D9 top-left
    screen pixel `(vx, vy)` lands at Metal `(vx + 0.5, vy + 0.5)`, and bottom-right
    pixel `(vx + W - 1, vy + H - 1)` lands at Metal `(vx + W - 0.5, vy + H - 0.5)`
    with zero row loss. -/
theorem fullscreen_quad_covers_exact_viewport_rows (vp : Viewport) :
    let tlNdc := d3d9ScreenToNdc vp (RatQ.ofInt vp.vx) (RatQ.ofInt vp.vy)
    let brNdc := d3d9ScreenToNdc vp (RatQ.ofInt (vp.vx + vp.width - 1))
                                    (RatQ.ofInt (vp.vy + vp.height - 1))
    let tlM := semMetalNdcToFb vp (applyHalfPixelFixupNdc vp tlNdc.1 tlNdc.2).1
                                  (applyHalfPixelFixupNdc vp tlNdc.1 tlNdc.2).2
    let brM := semMetalNdcToFb vp (applyHalfPixelFixupNdc vp brNdc.1 brNdc.2).1
                                  (applyHalfPixelFixupNdc vp brNdc.1 brNdc.2).2
    (tlM.1 ≈ RatQ.add (RatQ.ofInt vp.vx) RatQ.half) ∧
    (tlM.2 ≈ RatQ.add (RatQ.ofInt vp.vy) RatQ.half) ∧
    (brM.1 ≈ RatQ.add (RatQ.ofInt (vp.vx + vp.width - 1)) RatQ.half) ∧
    (brM.2 ≈ RatQ.add (RatQ.ofInt (vp.vy + vp.height - 1)) RatQ.half) := by
  dsimp [d3d9ScreenToNdc, semMetalNdcToFb, applyHalfPixelFixupNdc, halfPixelFixup,
         RatQ.eqv, RatQ.add, RatQ.sub, RatQ.neg, RatQ.mul, RatQ.divPosNat,
         RatQ.ofInt, RatQ.ofNat, RatQ.one, RatQ.half]
  push_cast
  refine ⟨by grind, by grind, by grind, by grind⟩

/-- **R-VERIF-18.2 (4)**: `POSITIONT` screen-to-clip conversion lands at the
    exact same Metal framebuffer coordinate `(px + 0.5, py + 0.5)` as
    programmable VS / FFP `halfPixelFixup`. -/
theorem positiont_matches_half_pixel_fixup (vp : Viewport) (px py : RatQ) :
    let posTM := semMetalNdcToFb vp (positionTToMetalNdc vp px py).1
                                    (positionTToMetalNdc vp px py).2
    let target := liftD3d9ScreenToMetalFb (px, py)
    (posTM.1 ≈ target.1) ∧ (posTM.2 ≈ target.2) := by
  dsimp [positionTToMetalNdc, semMetalNdcToFb, liftD3d9ScreenToMetalFb,
         RatQ.eqv, RatQ.add, RatQ.sub, RatQ.neg, RatQ.mul, RatQ.divPosNat,
         RatQ.ofInt, RatQ.ofNat, RatQ.one, RatQ.half]
  push_cast
  constructor <;> grind

/-- **R-VERIF-18.3 (1)**: Fragment `VPOS` (`metalPos - 0.5`) is the exact
    inverse of the `+0.5` pixel-center lift, recovering exact D3D9 screen coords. -/
theorem vpos_recovers_d3d9_pixel_coord (sx sy : RatQ) :
    let vpos := vposFromMetalFrag (liftD3d9ScreenToMetalFb (sx, sy))
    (vpos.1 ≈ sx) ∧ (vpos.2 ≈ sy) := by
  dsimp [vposFromMetalFrag, liftD3d9ScreenToMetalFb, RatQ.eqv, RatQ.add, RatQ.sub,
         RatQ.neg, RatQ.half]
  push_cast
  constructor <;> grind

-- ============================================================================
-- CullMode, Winding & VFACE Orientation (`R-VERIF-18.3 (2)`)
-- ============================================================================

inductive D3dCullMode where
  | none | cw | ccw
  deriving DecidableEq, Repr

inductive MetalCullMode where
  | none | front | back
  deriving DecidableEq, Repr

/-- Independent D3D9 culling semantics: D3DCULL_CW culls clockwise triangles;
    D3DCULL_CCW culls counter-clockwise triangles. -/
def semD3d9CullsTriangle (mode : D3dCullMode) (isClockwise : Bool) : Bool :=
  match mode with
  | .none => false
  | .cw => isClockwise
  | .ccw => !isClockwise

/-- Independent D3D9 VFACE semantics: clockwise = front (+1), CCW = back (-1)
    under default D3D9 front-facing clockwise convention. -/
def semD3d9VfaceSign (isClockwise : Bool) : Int :=
  if isClockwise then 1 else -1

/-- Production `dxmt9::convert::toCullMode` under `MTLWindingClockwise`. -/
def toMetalCullMode (mode : D3dCullMode) : MetalCullMode :=
  match mode with
  | .none => .none
  | .cw => .front
  | .ccw => .back

/-- Independent Metal culling semantics with `frontFacingWinding = Clockwise`. -/
def semMetalCullsTriangle (mode : MetalCullMode) (isClockwise : Bool) : Bool :=
  let metalFrontFacing := isClockwise
  match mode with
  | .none => false
  | .front => metalFrontFacing
  | .back => !metalFrontFacing

/-- Production `VFACE` emission (`frontFacing ? 1.0f : -1.0f`) under `MTLWindingClockwise`. -/
def semMetalVfaceSign (isClockwise : Bool) : Int :=
  let metalFrontFacing := isClockwise
  if metalFrontFacing then 1 else -1

theorem cull_and_vface_preserve_d3d9_orientation (mode : D3dCullMode) (isCw : Bool) :
    semMetalCullsTriangle (toMetalCullMode mode) isCw = semD3d9CullsTriangle mode isCw ∧
    semMetalVfaceSign isCw = semD3d9VfaceSign isCw := by
  cases mode <;> cases isCw <;> exact ⟨rfl, rfl⟩

-- ============================================================================
-- Scissor Clipping Containment (`R-VERIF-18.3 (3)`)
-- ============================================================================

structure ScissorRect where
  x : Nat
  y : Nat
  w : Nat
  h : Nat
  deriving DecidableEq, Repr

def clipScissorRect (attW attH : Nat) (l t r b : Int) : ScissorRect :=
  let x0 : Nat := min attW (max 0 l).toNat
  let y0 : Nat := min attH (max 0 t).toNat
  let x1 : Nat := min attW (max 0 r).toNat
  let y1 : Nat := min attH (max 0 b).toNat
  let w := if x1 > x0 then x1 - x0 else 0
  let h := if y1 > y0 then y1 - y0 else 0
  { x := x0, y := y0, w := w, h := h }

theorem scissor_clip_contained (attW attH : Nat) (l t r b : Int) :
    let sc := clipScissorRect attW attH l t r b
    sc.x + sc.w ≤ attW ∧ sc.y + sc.h ≤ attH := by
  dsimp only [clipScissorRect]
  constructor
  · split <;> omega
  · split <;> omega

-- ============================================================================
-- Clip-Space Z & Logical Depth-Bias Scaling (`R-VERIF-18.4`)
-- ============================================================================

theorem clip_z_preserved (vp : Viewport) (cx cy cz cw : RatQ) :
    (applyHalfPixelFixupClip vp cx cy cz cw).2.2.1 = cz := rfl

inductive LogicalDepthFmt where
  | d16 | d24s8 | d24x8 | df16 | df24 | d32 | d32f | intz
  deriving DecidableEq, Repr

inductive MetalDepthFmt where
  | depth16Unorm | depth24UnormStencil8 | depth32Float | depth32FloatStencil8
  deriving DecidableEq, Repr

/-- Production `toMetalDepthBiasConstant` scale factor (`dxmt9_format_convert.cpp`).
    Fixed-point 24/32-bit D3D9 depth formats (`DF24`, `D24X8`, `D24S8`, `D32`, `INTZ`)
    all scale by `2^24` even when Apple Silicon backs them with `Depth32Float`. -/
def depthBiasScale (logical : LogicalDepthFmt) (metal : MetalDepthFmt) : Nat :=
  let metalScale :=
    match metal with
    | .depth16Unorm => 65536
    | .depth24UnormStencil8 => 16777216
    | .depth32Float => 8388608
    | .depth32FloatStencil8 => 8388608
  match logical with
  | .d16 => metalScale
  | .df16 => metalScale
  | .df24 => 16777216
  | .d24x8 => 16777216
  | .d24s8 => 16777216
  | .d32 => 16777216
  | .d32f => metalScale
  | .intz => 16777216

theorem depth_bias_scale_positive (logical : LogicalDepthFmt) (metal : MetalDepthFmt) :
    0 < depthBiasScale logical metal := by
  cases logical <;> cases metal <;> decide

theorem depth_bias_preserves_sign_and_zero (bias : Int)
    (logical : LogicalDepthFmt) (metal : MetalDepthFmt) :
    let s : Int := (depthBiasScale logical metal : Int)
    (bias = 0 → bias * s = 0) ∧
    (0 < bias → 0 < bias * s) ∧
    (bias < 0 → bias * s < 0) := by
  have hs : 0 < (depthBiasScale logical metal : Int) := by
    have := depth_bias_scale_positive logical metal
    omega
  refine ⟨?_, ?_, ?_⟩
  · intro h; simp [h]
  · intro h; exact Int.mul_pos h hs
  · intro h
    have hneg : 0 < -bias := by omega
    have hm := Int.mul_pos hneg hs
    have hmul : (-bias) * (depthBiasScale logical metal : Int) =
        -(bias * (depthBiasScale logical metal : Int)) := Int.neg_mul ..
    omega

theorem fixed24_depth_bias_uses_24bit_scale (metal : MetalDepthFmt) :
    depthBiasScale .df24 metal = 16777216 ∧
    depthBiasScale .d24x8 metal = 16777216 ∧
    depthBiasScale .d24s8 metal = 16777216 ∧
    depthBiasScale .d32 metal = 16777216 ∧
    depthBiasScale .intz metal = 16777216 := by
  cases metal <;> decide

end Dxmt9Semantics.Coord
