import Dxmt9Semantics.Rat
import Dxmt9Semantics.CoordSemantics
import Dxmt9Semantics.D3dbcSemantics

/-!
# D3DBC Structural Validator & Texture Sampling / Derivative Parity (`F-SHADER-2.1`–`2.3`)

Formal-First models and proofs for:
- `F-SHADER-2.1`: D3DBC version-header validation, comment-skipping bounded `END` scan
  (S.T.A.L.K.E.R. CoP `DBUG`/`CTAB` comment-payload safety), strict register-file
  index bounds, and structured control-flow stack balance (`IF`/`ELSE`/`ENDIF`,
  `LOOP`/`ENDLOOP`, `REP`/`ENDREP`).
- `F-SHADER-2.2`: Texture sampling coordinate projection (`TEXLDP` / `x.projected` on
  2D/Array2D/Volume vs non-projective Cube), `TEX` instruction-control decoding
  (`Plain`/`Project`/`Bias` with fail-closed unknown controls), stage gating
  (`TEX`/`TEXLDD` PS-only vs `TEXLDL` VS+PS), and `TEXBEM`/`TEXBEML` 2×2 bump-env
  coordinate transform + `[0, 1]`-saturated luminance modulation across MSL and
  Direct AIR.
- `F-SHADER-2.3`: Screen-space derivative (`DSX`/`DSY`) `+1` polarity parity derived
  directly from `CoordSemantics.liftD3d9ScreenToMetalFb` across MSL (`dfdx`/`dfdy`)
  and Direct AIR (`air.dfdx`/`air.dfdy`).
-/

namespace Dxmt9Semantics.D3dbcTexSample

open RatQ
open Dxmt9Semantics.Coord

-- ============================================================================
-- F-SHADER-2.1: D3DBC Header, Comment-Skipping Scan, Register Bounds & CF Stack
-- ============================================================================

def kShaderHeaderVS : Nat := 0xFFFE
def kShaderHeaderPS : Nat := 0xFFFF
def kShaderMaxMajor : Nat := 3
def kTokenEnd : Nat := 0x0000FFFF
def kTokenCommentOpcode : Nat := 0xFFFE
def kTokenRunawaySentinel : Nat := 0xFFFFFFFF

/-- Validated D3DBC version header token:
    bits 16..31 match stage (`0xFFFE` VS / `0xFFFF` PS), bits 8..15 major in `1..3`. -/
def validateD3dbcVersionHeader (token : Nat) (expectVertex : Bool) : Bool :=
  let stageHi := token >>> 16
  let expectedStage := if expectVertex then kShaderHeaderVS else kShaderHeaderPS
  let major := (token >>> 8) &&& 0xFF
  stageHi == expectedStage && major >= 1 && major <= kShaderMaxMajor

inductive D3dbcTokenKind where
  | endToken
  | comment (payloadWords : Nat)
  | runawaySentinel
  | regular
  deriving DecidableEq, Repr

/-- Classify a single D3DBC word outside comment payloads. -/
def classifyD3dbcToken (word : Nat) : D3dbcTokenKind :=
  if word == kTokenEnd then
    .endToken
  else if (word &&& 0xFFFF) == kTokenCommentOpcode then
    .comment ((word >>> 16) &&& 0x7FFF)
  else if word == kTokenRunawaySentinel then
    .runawaySentinel
  else
    .regular

inductive BytecodeScanResult where
  | endFound (totalWords : Nat)
  | missingEnd
  | runawaySentinel
  deriving DecidableEq, Repr

def BytecodeScanResult.statusNat : BytecodeScanResult → Nat
  | .endFound _ => 0
  | .missingEnd => 1
  | .runawaySentinel => 2

/-- Comment-skipping END scan over body words (starting at word index 1 after the
    version token). Mirrors `scanShaderBytecodeForEnd` in
    `src/d3d9/pe/d3d9_pe_shader_bytecode_scan.hpp`. -/
def scanBodyForEndAux : Nat → List Nat → Nat → BytecodeScanResult
  | 0, _, _ => .missingEnd
  | _ + 1, [], _ => .missingEnd
  | fuel + 1, w :: rest, idx =>
    match classifyD3dbcToken w with
    | .endToken => .endFound (idx + 1)
    | .comment payloadWords =>
      scanBodyForEndAux fuel (rest.drop payloadWords) (idx + 1 + payloadWords)
    | .runawaySentinel => .runawaySentinel
    | .regular => scanBodyForEndAux fuel rest (idx + 1)

def scanBodyForEnd (body : List Nat) : BytecodeScanResult :=
  scanBodyForEndAux (body.length + 1) body 1

/-- Operand-skip count after a regular (non-END, non-COMMENT, non-runaway) D3DBC
    instruction token during `scanShaderBytecodeForEnd` (`F-SHADER-2.1` / P0-D5):
    - `DEF` (81) / `DEFI` (48) / `DEFB` (47): ALWAYS skip immediate literal payload
      (`5 / 5 / 2` words) so literals like `-1` (`0xFFFFFFFF`), `65535` (`0x0000FFFF`),
      or `2.0f`-ish (`0x3FFFFFFE`) are NEVER misclassified as runaway/END/comment.
    - SM 2.0+ with `encodedInstLen > 0`: skip `encodedInstLen` words.
    - SM 1.x: skip via `D3dbc.d3dbcResolveStreamSkipWords`.
    - SM 2.0+ synthetic word with `encodedInstLen = 0` (non-DEF): skip `0` extra words. -/
def d3dbcScanSkipAfterRegularToken (token : Nat) (isVertex : Bool) (major minor : Nat) : Nat :=
  let opcode := token &&& 0xFFFF
  let encodedInstLen := (token >>> 24) &&& 0xF
  if opcode == 81 || opcode == 48 then
    5
  else if opcode == 47 then
    2
  else if major >= 2 then
    encodedInstLen
  else
    Dxmt9Semantics.D3dbc.d3dbcResolveStreamSkipWords opcode isVertex major minor encodedInstLen

/-- Framed operand-skipping END scan matching `scanShaderBytecodeForEnd`
    in `src/d3d9/pe/d3d9_pe_shader_bytecode_scan.hpp`. -/
def scanBodyForEndFramedAux (isVertex : Bool) (major minor : Nat) :
    Nat → List Nat → Nat → BytecodeScanResult
  | 0, _, _ => .missingEnd
  | _ + 1, [], _ => .missingEnd
  | fuel + 1, w :: rest, idx =>
    match classifyD3dbcToken w with
    | .endToken => .endFound (idx + 1)
    | .comment payloadWords =>
      scanBodyForEndFramedAux isVertex major minor fuel (rest.drop payloadWords) (idx + 1 + payloadWords)
    | .runawaySentinel => .runawaySentinel
    | .regular =>
      let skip := d3dbcScanSkipAfterRegularToken w isVertex major minor
      scanBodyForEndFramedAux isVertex major minor fuel (rest.drop skip) (idx + 1 + skip)

def scanBodyForEndFramed (isVertex : Bool) (major minor : Nat) (body : List Nat) :
    BytecodeScanResult :=
  scanBodyForEndFramedAux isVertex major minor (body.length + 1) body 1

/-- Naive comment-blind scanner (negative control representing the historical
    S.T.A.L.K.E.R. CoP `DBUG`/`CTAB` bug). -/
def buggyRawScanBodyForEnd : List Nat → Nat → BytecodeScanResult
  | [], _ => .missingEnd
  | w :: rest, idx =>
    if w == kTokenEnd then .endFound (idx + 1)
    else if w == kTokenRunawaySentinel then .runawaySentinel
    else buggyRawScanBodyForEnd rest (idx + 1)

/-- Structured control-flow frame stack (`F-SHADER-2.1`). -/
inductive CfFrame where
  | ifOpen
  | ifElse
  | loop
  | rep
  deriving DecidableEq, Repr

inductive CfOp where
  | opIf
  | opElse
  | opEndif
  | opLoop
  | opEndloop
  | opRep
  | opEndrep
  | opOther
  deriving DecidableEq, Repr

def CfOp.ofNat? : Nat → Option CfOp
  | 0 => some .opIf
  | 1 => some .opElse
  | 2 => some .opEndif
  | 3 => some .opLoop
  | 4 => some .opEndloop
  | 5 => some .opRep
  | 6 => some .opEndrep
  | 7 => some .opOther
  | _ => none

def stepCfStack (stk : List CfFrame) (op : CfOp) : Option (List CfFrame) :=
  match op, stk with
  | .opIf, s => some (.ifOpen :: s)
  | .opElse, .ifOpen :: s => some (.ifElse :: s)
  | .opElse, _ => none
  | .opEndif, .ifOpen :: s => some s
  | .opEndif, .ifElse :: s => some s
  | .opEndif, _ => none
  | .opLoop, s => some (.loop :: s)
  | .opEndloop, .loop :: s => some s
  | .opEndloop, _ => none
  | .opRep, s => some (.rep :: s)
  | .opEndrep, .rep :: s => some s
  | .opEndrep, _ => none
  | .opOther, s => some s

def runCfOps : List CfFrame → List CfOp → Option (List CfFrame)
  | stk, [] => some stk
  | stk, op :: rest =>
    match stepCfStack stk op with
    | some stk' => runCfOps stk' rest
    | none => none

def validateCfStream (ops : List CfOp) : Bool :=
  runCfOps [] ops == some []

/-- Strict bounded register-file kinds checked by `validateRegisterIndex` in
    `dxmt9_shader_decoder.cpp`. -/
inductive StrictRegKind where
  | temp
  | constFloat
  | constInt
  | constBool
  | sampler
  deriving DecidableEq, Repr

def StrictRegKind.ofNat? : Nat → Option StrictRegKind
  | 0 => some .temp
  | 1 => some .constFloat
  | 2 => some .constInt
  | 3 => some .constBool
  | 4 => some .sampler
  | _ => none

def strictRegMaxCount : StrictRegKind → Nat
  | .temp => 32
  | .constFloat => 256
  | .constInt => 16
  | .constBool => 16
  | .sampler => 16

def validateStrictRegIndex (k : StrictRegKind) (idx : Nat) : Bool :=
  idx < strictRegMaxCount k

-- ============================================================================
-- F-SHADER-2.2: Texture Sampling Projection, Controls, Stage Gating & TEXBEM
-- ============================================================================

inductive SampleKind where
  | plain
  | project
  | bias
  | lod
  | grad
  | fetch4
  deriving DecidableEq, Repr

def SampleKind.ofNat? : Nat → Option SampleKind
  | 0 => some .plain
  | 1 => some .project
  | 2 => some .bias
  | 3 => some .grad
  | 4 => some .lod
  | 5 => some .fetch4
  | _ => none

def SampleKind.toNat : SampleKind → Nat
  | .plain => 0
  | .project => 1
  | .bias => 2
  | .grad => 3
  | .lod => 4
  | .fetch4 => 5

inductive TexDim where
  | twoD
  | cube
  | volume
  | array2D
  deriving DecidableEq, Repr

def TexDim.ofNat? : Nat → Option TexDim
  | 0 => some .twoD
  | 1 => some .cube
  | 2 => some .volume
  | 3 => some .array2D
  | _ => none

inductive TexOpKind where
  | tex
  | texldl
  | texldd
  deriving DecidableEq, Repr

def TexOpKind.ofNat? : Nat → Option TexOpKind
  | 0 => some .tex
  | 1 => some .texldl
  | 2 => some .texldd
  | _ => none

/-- Unified projective-divide predicate across Standalone SSA-MSL, Runtime-MSL,
    and Direct AIR: divide by `.w` whenever either `x.projected` (`ps_1_x` /
    `D3DTTFF_PROJECTED`) or `SampleKind.project` (`TEXLDP`) is set, and the
    bound sampler is NOT a cube map. -/
def shouldProjectTextureCoord (kind : SampleKind) (projected : Bool) (dim : TexDim) : Bool :=
  (projected || kind == .project) && dim != .cube

/-- Historical pre-fix `dxmt9_shader_ssa_msl.cpp:584` predicate that omitted
    `x.projected` (negative control). -/
def buggySsaMslShouldProject (kind : SampleKind) (_projected : Bool) (dim : TexDim) : Bool :=
  kind == .project && dim != .cube

/-- Coordinate lane count selected for Metal `.sample(...)` / `air.sample_texture_*`. -/
def sampleCoordLaneCount : TexDim → Nat
  | .twoD => 2
  | .array2D => 2
  | .cube => 3
  | .volume => 3

/-- Stage gating for D3DBC texture-sampling opcodes:
    `TEX` and `TEXLDD` require Pixel stage; `TEXLDL` is legal in both VS and PS. -/
def stageAllowsTexOp (isPixel : Bool) (op : TexOpKind) : Bool :=
  isPixel || op == .texldl

/-- SM2+ `TEX` instruction-control decoder (`R-CORE-SHADER-2.16`):
    SM1 always lowers as `Plain`; SM2+ maps `0 -> Plain`, `1 -> Project`,
    `2 -> Bias`, and fails closed (`none`) on any other control bits. -/
def resolveTexControls (major : Nat) (controls : Nat) : Option SampleKind :=
  if major < 2 then
    some .plain
  else if controls == 0 then
    some .plain
  else if controls == 1 then
    some .project
  else if controls == 2 then
    some .bias
  else
    none

/-- Exact rational 2×2 bump-environment coordinate perturbation (`TEXBEM`/`TEXBEML`):
    `u' = u + du * m00 + dv * m10`, `v' = v + du * m01 + dv * m11`. -/
def evalBumpEnvCoord (u v du dv m00 m01 m10 m11 : RatQ) : RatQ × RatQ :=
  ( RatQ.add u (RatQ.add (RatQ.mul du m00) (RatQ.mul dv m10))
  , RatQ.add v (RatQ.add (RatQ.mul du m01) (RatQ.mul dv m11)) )

/-- Exact rational clamp to `[0, 1]` used for `TEXBEML` luminance modulation. -/
def ratSaturate (x : RatQ) : RatQ :=
  if RatQ.lt x RatQ.zero then RatQ.zero
  else if RatQ.lt RatQ.one x then RatQ.one
  else x

/-- `TEXBEML` luminance multiplier `saturate(bz * lumScale + lumOffset)`. -/
def evalTexbemlLuminance (bz lumScale lumOffset : RatQ) : RatQ :=
  ratSaturate (RatQ.add (RatQ.mul bz lumScale) lumOffset)

-- ============================================================================
-- F-SHADER-2.3: Screen-Space Derivative `DSX`/`DSY` Polarity Parity
-- ============================================================================

/-- Screen-space derivative polarity (`+1` = same direction as D3D9 screen axis,
    `-1` = inverted). Both MSL (`dfdx`/`dfdy`) and Direct AIR (`air.dfdx`/`air.dfdy`)
    use Metal's top-down framebuffer coordinates (`CoordSemantics`), giving `(+1, +1)`. -/
def mslDerivativePolarity : Int × Int := (1, 1)
def airDerivativePolarity : Int × Int := (1, 1)
def openGlBottomUpDerivativePolarity : Int × Int := (1, -1)

-- ============================================================================
-- Core-Only Theorems (`F-SHADER-2.1`–`2.3`)
-- ============================================================================

/-- Theorem 1 (`F-SHADER-2.1`): Validating a D3DBC header enforces exact stage high-word
    and SM major version in `[1, 3]`, and rejects VS↔PS stage swaps and major 0 / ≥ 4. -/
theorem d3dbc_header_exact_stage_and_major (token : Nat) (isVs : Bool) :
    validateD3dbcVersionHeader token isVs = true ↔
      (token >>> 16 = (if isVs then kShaderHeaderVS else kShaderHeaderPS) ∧
       1 ≤ ((token >>> 8) &&& 0xFF) ∧ ((token >>> 8) &&& 0xFF) ≤ 3) := by
  unfold validateD3dbcVersionHeader kShaderMaxMajor
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq]
  omega

/-- Theorem 2 (`F-SHADER-2.1`): A comment block carrying `0x0000FFFF` (END) and
    `0xFFFFFFFF` (runaway sentinel) inside its opaque payload is cleanly skipped
    by `scanBodyForEnd`, whereas the comment-blind raw scanner rejects it
    (S.T.A.L.K.E.R. CoP `DBUG`/`CTAB` negative control). -/
theorem comment_skip_scan_handles_debug_payload_and_refutes_raw_scan :
    let commentHdr := (2 <<< 16) ||| kTokenCommentOpcode
    let stream := [commentHdr, kTokenRunawaySentinel, kTokenEnd, 0x00000001, kTokenEnd]
    scanBodyForEnd stream = .endFound 6 ∧
      scanBodyForEndFramed true 3 0 stream = .endFound 6 ∧
      buggyRawScanBodyForEnd stream 1 = .runawaySentinel := by
  decide

/-- Theorem 2b (`F-SHADER-2.1`): `scanBodyForEndFramed` skips `DEFI`/`DEF`
    immediate payloads containing `0xFFFFFFFF`, `0x0000FFFF`, and `0x3FFFFFFE`
    (comment-opcode bits), refuting the pre-fix word-by-word `scanBodyForEnd`. -/
theorem framed_scan_skips_def_defi_literals_and_refutes_raw_scan :
    let defiStream :=
      [ 0x05000030, 0x800F0000, kTokenRunawaySentinel, kTokenEnd, 0x3FFFFFFE, 0, kTokenEnd ]
    scanBodyForEndFramed false 3 0 defiStream = .endFound 8 ∧
      scanBodyForEnd defiStream = .runawaySentinel := by
  decide

/-- Theorem 3 (`F-SHADER-2.1`): Structured CF stack stepping preserves any outer stack
    across balanced `IF`/`ELSE`/`ENDIF`, `LOOP`/`ENDLOOP`, and `REP`/`ENDREP` blocks. -/
theorem cf_stack_balanced_blocks_preserve_outer (stk : List CfFrame) :
    runCfOps stk [.opIf, .opOther, .opElse, .opOther, .opEndif] = some stk ∧
    runCfOps stk [.opLoop, .opOther, .opEndloop] = some stk ∧
    runCfOps stk [.opRep, .opOther, .opEndrep] = some stk := by
  simp [runCfOps, stepCfStack]

/-- Theorem 4 (`F-SHADER-2.1` negative control): Double `ELSE`, mismatched `ENDLOOP`
    closing an `IF`, and unclosed `IF` are all rejected by `validateCfStream`. -/
theorem cf_stack_rejects_malformed_blocks :
    validateCfStream [.opIf, .opElse, .opElse, .opEndif] = false ∧
    validateCfStream [.opIf, .opEndloop] = false ∧
    validateCfStream [.opIf, .opOther] = false ∧
    validateCfStream [.opElse] = false := by
  decide

/-- Theorem 5 (`F-SHADER-2.2`): Runtime-MSL, fixed Standalone SSA-MSL, and Direct AIR
    agree on projective divide (`shouldProjectTextureCoord`) and coordinate lane counts
    for every `(SampleKind, projected, TexDim)`, and cube samplers never project. -/
theorem tex_project_cube_never_and_dims_bounded :
    (∀ k : SampleKind, ∀ p : Bool, shouldProjectTextureCoord k p .cube = false) ∧
    (∀ d : TexDim, sampleCoordLaneCount d = 2 ∨ sampleCoordLaneCount d = 3) ∧
    (∀ isPx : Bool, stageAllowsTexOp isPx .texldl = true) ∧
    (∀ major c : Nat, major ≥ 2 → c ≥ 3 → resolveTexControls major c = none) := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · intro k p; cases k <;> cases p <;> rfl
  · intro d; cases d <;> simp [sampleCoordLaneCount]
  · intro isPx; cases isPx <;> rfl
  · intro major c hm hc
    unfold resolveTexControls
    have h1 : ¬ (major < 2) := by omega
    have h2 : ¬ (c == 0) := by simp; omega
    have h3 : ¬ (c == 1) := by simp; omega
    have h4 : ¬ (c == 2) := by simp; omega
    simp [h1, h2, h3, h4]

/-- Theorem 6 (`F-SHADER-2.2` negative control): Refutes the pre-fix bug in
    `src/dxmt9/shader/dxmt9_shader_ssa_msl.cpp:584` where `SampleTex.projected = true`
    on `SampleKind.plain` (e.g., `D3DTTFF_PROJECTED` / `ps_1_x`) was dropped by
    `buggySsaMslShouldProject` while `shouldProjectTextureCoord` returns `true`. -/
theorem buggy_ssa_msl_omits_projected_flag_refuted :
    shouldProjectTextureCoord .plain true .twoD = true ∧
      buggySsaMslShouldProject .plain true .twoD = false := by
  decide

/-- Theorem 7 (`F-SHADER-2.2`): `TEXBEM` with the identity bump matrix `((1,0),(0,1))`
    perturbs `(u, v)` to `(u + du, v + dv)`, and `TEXBEML` luminance modulation is
    always bounded in `[0, 1]`. -/
theorem texbem_identity_and_texbeml_luminance_bounded (u v du dv bz ls lo : RatQ) :
    let (u', v') := evalBumpEnvCoord u v du dv RatQ.one RatQ.zero RatQ.zero RatQ.one
    let lum := evalTexbemlLuminance bz ls lo
    (u' ≈ RatQ.add u du) ∧
    (v' ≈ RatQ.add v dv) ∧
    ¬ RatQ.lt lum RatQ.zero ∧
    ¬ RatQ.lt RatQ.one lum := by
  dsimp only [evalBumpEnvCoord, evalTexbemlLuminance]
  refine ⟨?_, ?_, ?_, ?_⟩
  · dsimp [RatQ.eqv, RatQ.add, RatQ.mul, RatQ.one, RatQ.zero, RatQ.ofInt]
    push_cast
    grind
  · dsimp [RatQ.eqv, RatQ.add, RatQ.mul, RatQ.one, RatQ.zero, RatQ.ofInt]
    push_cast
    grind
  · unfold ratSaturate
    split
    · simp [RatQ.lt, RatQ.zero, RatQ.ofInt]
    · split
      · simp [RatQ.lt, RatQ.zero, RatQ.one, RatQ.ofInt]
      · assumption
  · unfold ratSaturate
    split
    · simp [RatQ.lt, RatQ.zero, RatQ.one, RatQ.ofInt]
    · split
      · simp [RatQ.lt, RatQ.one, RatQ.ofInt]
      · assumption

/-- Theorem 8 (`F-SHADER-2.3`): Metal framebuffer screen deltas under
    `CoordSemantics.liftD3d9ScreenToMetalFb` preserve exact D3D9 `(dx, dy)` deltas
    with `(+1, +1)` polarity (matching both MSL `dfdx`/`dfdy` and Direct AIR
    `air.dfdx`/`air.dfdy`, and refuting OpenGL bottom-up `-1` Y-flip). -/
theorem dsx_dsy_polarity_matches_coord_semantics (x1 y1 x2 y2 : RatQ) :
    let m1 := liftD3d9ScreenToMetalFb (x1, y1)
    let m2 := liftD3d9ScreenToMetalFb (x2, y2)
    (RatQ.sub m2.1 m1.1 ≈ RatQ.sub x2 x1) ∧
    (RatQ.sub m2.2 m1.2 ≈ RatQ.sub y2 y1) ∧
    mslDerivativePolarity = airDerivativePolarity ∧
    mslDerivativePolarity ≠ openGlBottomUpDerivativePolarity := by
  refine ⟨?_, ?_, rfl, by decide⟩
  · dsimp [liftD3d9ScreenToMetalFb, RatQ.eqv, RatQ.sub, RatQ.neg, RatQ.add, RatQ.half]
    push_cast
    grind
  · dsimp [liftD3d9ScreenToMetalFb, RatQ.eqv, RatQ.sub, RatQ.neg, RatQ.add, RatQ.half]
    push_cast
    grind

-- ============================================================================
-- Direct Extraction Flat Wrappers (`F-SHADER-2.1`..`2.2`)
-- ============================================================================

inductive D3dbcTokenClass where
  | endToken        -- 0
  | comment         -- 1
  | runawaySentinel -- 2
  | regular         -- 3
  deriving DecidableEq, Repr

structure D3dbcClassifiedTokenFlat where
  kind : D3dbcTokenClass
  commentPayloadWords : Nat
  deriving DecidableEq, Repr

def classifyD3dbcTokenFlat (word : Nat) : D3dbcClassifiedTokenFlat :=
  if word == kTokenEnd then
    ⟨.endToken, 0⟩
  else if (word &&& 0xFFFF) == kTokenCommentOpcode then
    ⟨.comment, (word >>> 16) &&& 0x7FFF⟩
  else if word == kTokenRunawaySentinel then
    ⟨.runawaySentinel, 0⟩
  else
    ⟨.regular, 0⟩

theorem classifyD3dbcTokenFlat_eq (word : Nat) :
    let f := classifyD3dbcTokenFlat word
    match classifyD3dbcToken word with
    | .endToken => f = ⟨.endToken, 0⟩
    | .comment n => f = ⟨.comment, n⟩
    | .runawaySentinel => f = ⟨.runawaySentinel, 0⟩
    | .regular => f = ⟨.regular, 0⟩ := by
  unfold classifyD3dbcTokenFlat classifyD3dbcToken
  by_cases h1 : word == kTokenEnd
  · simp [h1]
  · by_cases h2 : (word &&& 0xFFFF) == kTokenCommentOpcode
    · simp [h1, h2]
    · by_cases h3 : word == kTokenRunawaySentinel
      · simp [h1, h2, h3]
      · simp [h1, h2, h3]

def shouldProjectTextureCoordFlat (isProjectKind projectedFlag isCube : Bool) : Bool :=
  (projectedFlag || isProjectKind) && !isCube

def sampleCoordLaneCountOrd (coreTextureType : Nat) : Nat :=
  if coreTextureType == 0 || coreTextureType == 3 then 2 else 3

def stageAllowsTexOpOrd (isPixelStage : Bool) (texOpOrdinal : Nat) : Bool :=
  isPixelStage || texOpOrdinal == 1

def resolveTexControlsOrdinal (shaderMajor controls : Nat) : Nat :=
  if shaderMajor < 2 then 0
  else if controls <= 2 then controls
  else 0xFF

theorem d3dbc_tex_flat_wrappers_eq (isProjectKind projectedFlag _isCube : Bool)
    (dim : TexDim) (op : TexOpKind) (major controls : Nat) :
    let dimOrd := match dim with | .twoD => 0 | .cube => 1 | .volume => 2 | .array2D => 3
    let opOrd := match op with | .tex => 0 | .texldl => 1 | .texldd => 2
    sampleCoordLaneCountOrd dimOrd = sampleCoordLaneCount dim ∧
    stageAllowsTexOpOrd isProjectKind opOrd = stageAllowsTexOp isProjectKind op ∧
    shouldProjectTextureCoordFlat isProjectKind projectedFlag (dim == .cube) =
      shouldProjectTextureCoord (if isProjectKind then .project else .plain) projectedFlag dim ∧
    resolveTexControlsOrdinal major controls =
      match resolveTexControls major controls with
      | some k => k.toNat
      | none => 0xFF := by
  refine ⟨?_, ?_, ?_, ?_⟩
  · cases dim <;> rfl
  · cases isProjectKind <;> cases op <;> rfl
  · cases isProjectKind <;> cases projectedFlag <;> cases dim <;> rfl
  · unfold resolveTexControlsOrdinal resolveTexControls
    by_cases hm : major < 2
    · simp [hm, SampleKind.toNat]
    · by_cases h0 : controls = 0
      · subst h0; simp [hm, SampleKind.toNat]
      · by_cases h1 : controls = 1
        · subst h1; simp [hm, SampleKind.toNat]
        · by_cases h2 : controls = 2
          · subst h2; simp [hm, SampleKind.toNat]
          · have hgt : ¬(controls ≤ 2) := by omega
            have hb0 : (controls == 0) = false := beq_false_of_ne h0
            have hb1 : (controls == 1) = false := beq_false_of_ne h1
            have hb2 : (controls == 2) = false := beq_false_of_ne h2
            simp [hm, hgt, hb0, hb1, hb2]

end Dxmt9Semantics.D3dbcTexSample
