/-!
# D3D8 `D3DVSD_*` Declaration Parser & `vs_1_1` `D3DSIO_DCL` Synthesis (`F-D3D8-1.1`)

Pure `Init`/`Std` formalization tracing to `R-D3D8-3.11` and `R-D3D8-4.1`–`4.7`.
Models raw `DWORD` tokens directly over `Nat` arithmetic so bitfield shifts,
`SKIP` strides, `CONSTMEM`/`EXT` payload skips, and `D3DSIO_DCL` synthesis are
proven total and bounded independently of C++ code.
-/

namespace Dxmt9D3d8.Decl

def kVsdtCount : Nat := 8

def vsdtSize (dataType : Nat) : Option Nat :=
  match dataType with
  | 0 => some 4   -- FLOAT1
  | 1 => some 8   -- FLOAT2
  | 2 => some 12  -- FLOAT3
  | 3 => some 16  -- FLOAT4
  | 4 => some 4   -- D3DCOLOR
  | 5 => some 4   -- UBYTE4
  | 6 => some 4   -- SHORT2
  | 7 => some 8   -- SHORT4
  | _ => none

/-- Maps D3D8 `D3DVSDE_*` register index (`0..16`) to D3D9 `(Usage, UsageIndex)`. -/
def d3dvsdeUsageIndex? (vsReg : Nat) : Option (Nat × Nat) :=
  match vsReg with
  | 0 => some (0, 0)   -- POSITION, 0
  | 1 => some (1, 0)   -- BLENDWEIGHT, 0
  | 2 => some (2, 0)   -- BLENDINDICES, 0
  | 3 => some (3, 0)   -- NORMAL, 0
  | 4 => some (4, 0)   -- PSIZE, 0
  | 5 => some (10, 0)  -- COLOR, 0
  | 6 => some (10, 1)  -- COLOR, 1
  | 7 => some (5, 0)   -- TEXCOORD, 0
  | 8 => some (5, 1)   -- TEXCOORD, 1
  | 9 => some (5, 2)   -- TEXCOORD, 2
  | 10 => some (5, 3)  -- TEXCOORD, 3
  | 11 => some (5, 4)  -- TEXCOORD, 4
  | 12 => some (5, 5)  -- TEXCOORD, 5
  | 13 => some (5, 6)  -- TEXCOORD, 6
  | 14 => some (5, 7)  -- TEXCOORD, 7
  | 15 => some (0, 1)  -- POSITION, 1
  | 16 => some (3, 1)  -- NORMAL, 1
  | _ => none

def tokenType (tok : Nat) : Nat := (tok >>> 29) &&& 0x7
def tokenFlag28 (tok : Nat) : Bool := ((tok >>> 28) &&& 0x1) != 0
def regIndex (tok : Nat) : Nat := tok &&& 0x1F
def regDataType (tok : Nat) : Nat := (tok >>> 16) &&& 0xF
def skipCount (tok : Nat) : Nat := (tok >>> 16) &&& 0xF
def constAddress (tok : Nat) : Nat := tok &&& 0x7F
def constCount (tok : Nat) : Nat := (tok >>> 25) &&& 0xF
def extCount (tok : Nat) : Nat := (tok >>> 24) &&& 0x1F

/-- Negative-control broken `REG` extractor (inverted shifts). -/
def buggyRegIndex (tok : Nat) : Nat := (tok >>> 16) &&& 0xF
def buggyRegDataType (tok : Nat) : Nat := tok &&& 0x1F

/-- Negative-control broken `SKIP` byte advance (`(count + 1) * 4`). -/
def buggySkipBytes (count : Nat) : Nat := (count + 1) * 4
def skipBytes (count : Nat) : Nat := count * 4

structure VertexElement where
  stream : Nat
  offset : Nat
  dataType : Nat
  vsReg : Nat
  usage : Nat
  usageIndex : Nat
  deriving DecidableEq, Repr

structure ConstPatch where
  address : Nat
  count : Nat
  words : List Nat
  deriving DecidableEq, Repr

def kMaxVertexOffset : Nat := 65535

inductive DeclError where
  | missingEnd
  | streamTessUnsupported
  | tessellatorUnsupported
  | reservedToken
  | badRegister
  | badDataType
  | truncatedConst
  | truncatedExt
  | offsetOverflow
  deriving DecidableEq, Repr

structure ParseState where
  stream : Nat := 0
  offset : Nat := 0
  elements : List VertexElement := []
  consts : List ConstPatch := []
  deriving DecidableEq, Repr

def parseTokensFuel : Nat → List Nat → ParseState → Except DeclError ParseState
  | 0, _, _ => .error .missingEnd
  | _ + 1, [], _ => .error .missingEnd
  | fuel + 1, tok :: rest, st =>
    match tokenType tok with
    | 0 => parseTokensFuel fuel rest st  -- NOP
    | 1 =>
      if tokenFlag28 tok then
        .error .streamTessUnsupported
      else
        parseTokensFuel fuel rest { st with stream := tok &&& 0xF, offset := 0 }
    | 2 =>
      if tokenFlag28 tok then
        let cnt := skipCount tok
        let nextOff := st.offset + skipBytes cnt
        if nextOff > kMaxVertexOffset then
          .error .offsetOverflow
        else
          parseTokensFuel fuel rest { st with offset := nextOff }
      else
        let r := regIndex tok
        let dt := regDataType tok
        match d3dvsdeUsageIndex? r, vsdtSize dt with
        | none, _ => .error .badRegister
        | _, none => .error .badDataType
        | some (u, ui), some sz =>
          let nextOff := st.offset + sz
          if nextOff > kMaxVertexOffset then
            .error .offsetOverflow
          else
            let el : VertexElement := {
              stream := st.stream
              offset := st.offset
              dataType := dt
              vsReg := r
              usage := u
              usageIndex := ui
            }
            parseTokensFuel fuel rest { st with offset := nextOff, elements := st.elements ++ [el] }
    | 3 => .error .tessellatorUnsupported
    | 4 =>
      let addr := constAddress tok
      let cnt := constCount tok
      let need := cnt * 4
      if rest.length < need then
        .error .truncatedConst
      else
        let payload := rest.take need
        let tail := rest.drop need
        let patch : ConstPatch := { address := addr, count := cnt, words := payload }
        parseTokensFuel fuel tail { st with consts := st.consts ++ [patch] }
    | 5 =>
      let need := extCount tok
      if rest.length < need then
        .error .truncatedExt
      else
        parseTokensFuel fuel (rest.drop need) st
    | 6 => .error .reservedToken
    | 7 => .ok st
    | _ => .error .reservedToken

def parseD3dvsd (tokens : List Nat) : Except DeclError ParseState :=
  parseTokensFuel (tokens.length + 1) tokens {}

/-- Version token normalization for D3D8 vertex shaders (`vs_1_0` -> `vs_1_1`). -/
def normalizeVsVersionToken (ver : Nat) : Nat :=
  if ver == 0xFFFE0100 then 0xFFFE0101 else ver

def dclRecordWords (el : VertexElement) : List Nat :=
  [ 0x0000001F
  , 0x80000000 ||| (el.usageIndex <<< 16) ||| el.usage
  , 0x900F0000 ||| el.vsReg
  ]

def synthesizeDclHeader (elements : List VertexElement) : List Nat :=
  elements.flatMap dclRecordWords

def synthesizeVs11Dcl (elements : List VertexElement) (rawBytecode : List Nat) : Option (List Nat) :=
  match rawBytecode with
  | [] => none
  | ver :: body =>
    some (normalizeVsVersionToken ver :: (synthesizeDclHeader elements ++ body))

-- ============================================================================
-- Theorems (`F-D3D8-1.1`)
-- ============================================================================

theorem skip_bytes_exact (count : Nat) :
    skipBytes count = count * 4 := rfl

theorem skip_token_advances_exact_4n (count : Nat) (h : count < 16) :
    let tok := (2 <<< 29) ||| (1 <<< 28) ||| (count <<< 16)
    tokenType tok = 2 ∧ tokenFlag28 tok = true ∧ skipCount tok = count ∧
    skipBytes (skipCount tok) = 4 * count := by
  have h16 : ∀ c : Fin 16,
      tokenType ((2 <<< 29) ||| (1 <<< 28) ||| (c.val <<< 16)) = 2 ∧
      tokenFlag28 ((2 <<< 29) ||| (1 <<< 28) ||| (c.val <<< 16)) = true ∧
      skipCount ((2 <<< 29) ||| (1 <<< 28) ||| (c.val <<< 16)) = c.val ∧
      skipBytes (skipCount ((2 <<< 29) ||| (1 <<< 28) ||| (c.val <<< 16))) = 4 * c.val := by
    decide
  exact h16 ⟨count, h⟩

theorem buggy_skip_bytes_refuted :
    ∃ count, buggySkipBytes count ≠ skipBytes count :=
  ⟨2, by decide⟩

theorem reg_bitfield_roundtrip (vsReg dataType : Nat) (hr : vsReg < 32) (hd : dataType < 16) :
    let tok := (2 <<< 29) ||| (dataType <<< 16) ||| vsReg
    tokenType tok = 2 ∧ tokenFlag28 tok = false ∧
    regIndex tok = vsReg ∧ regDataType tok = dataType := by
  have hfin : ∀ r : Fin 32, ∀ d : Fin 16,
      tokenType ((2 <<< 29) ||| (d.val <<< 16) ||| r.val) = 2 ∧
      tokenFlag28 ((2 <<< 29) ||| (d.val <<< 16) ||| r.val) = false ∧
      regIndex ((2 <<< 29) ||| (d.val <<< 16) ||| r.val) = r.val ∧
      regDataType ((2 <<< 29) ||| (d.val <<< 16) ||| r.val) = d.val := by
    decide
  exact hfin ⟨vsReg, hr⟩ ⟨dataType, hd⟩

theorem buggy_reg_shifts_refuted :
    let tok := (2 <<< 29) ||| (2 <<< 16) ||| 7  -- REG(vsReg=7, FLOAT3=2)
    buggyRegIndex tok ≠ regIndex tok ∧ buggyRegDataType tok ≠ regDataType tok := by
  decide

theorem const_payload_truncated_rejected :
    let tok := (4 <<< 29) ||| (1 <<< 25) ||| 0  -- CONST(addr=0, count=1 -> 4 words)
    parseD3dvsd [tok, 1, 2, 3] = .error .truncatedConst ∧
    parseD3dvsd [tok, 1, 2, 3, 0xFFFFFFFF] = .error .missingEnd := by
  exact ⟨rfl, rfl⟩

theorem const_payload_skipped_cleanly :
    let tok := (4 <<< 29) ||| (1 <<< 25) ||| 3  -- CONST(addr=3, count=1)
    parseD3dvsd [tok, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF] =
      .ok { stream := 0, offset := 0, elements := []
          , consts := [{ address := 3, count := 1
                       , words := [0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF] }] } := by
  rfl

theorem stream_tess_and_reserved_rejected :
    parseD3dvsd [(1 <<< 29) ||| (1 <<< 28), 0xFFFFFFFF] = .error .streamTessUnsupported ∧
    parseD3dvsd [(6 <<< 29), 0xFFFFFFFF] = .error .reservedToken ∧
    parseD3dvsd [(3 <<< 29), 0xFFFFFFFF] = .error .tessellatorUnsupported := by
  exact ⟨rfl, rfl, rfl⟩

theorem d3dvsde_usage_total_on_valid :
    ∀ r : Fin 17, (d3dvsdeUsageIndex? r.val).isSome = true := by
  decide

theorem d3dvsde_usage_injective :
    ∀ a b : Fin 17,
      d3dvsdeUsageIndex? a.val = d3dvsdeUsageIndex? b.val → a = b := by
  decide

theorem synthesize_dcl_header_length (elements : List VertexElement) :
    (synthesizeDclHeader elements).length = 3 * elements.length := by
  induction elements with
  | nil => rfl
  | cons el rest ih =>
    unfold synthesizeDclHeader at ih ⊢
    simp only [List.flatMap_cons, List.length_append, dclRecordWords, List.length_cons, List.length_nil]
    omega

private theorem parse_skip15_overflow :
    ∀ n fuel st rest,
      fuel ≥ n + 1 →
      st.offset ≤ kMaxVertexOffset →
      st.offset + 60 * n > kMaxVertexOffset →
      parseTokensFuel fuel (List.replicate n ((2 <<< 29) ||| (1 <<< 28) ||| (15 <<< 16)) ++ rest) st =
        .error .offsetOverflow := by
  intro n
  induction n with
  | zero =>
    intro _ st _ _ hLe hOv
    omega
  | succ k ih =>
    intro fuel st rest hFuel _ hOv
    cases fuel with
    | zero => omega
    | succ f =>
      simp only [List.replicate_succ, List.cons_append, parseTokensFuel]
      have hTok : tokenType ((2 <<< 29) ||| (1 <<< 28) ||| (15 <<< 16)) = 2 := by decide
      have hFlag : tokenFlag28 ((2 <<< 29) ||| (1 <<< 28) ||| (15 <<< 16)) = true := by decide
      have hSkip : skipBytes (skipCount ((2 <<< 29) ||| (1 <<< 28) ||| (15 <<< 16))) = 60 := by decide
      rw [hTok, hFlag, hSkip]
      by_cases hNow : st.offset + 60 > kMaxVertexOffset
      · simp [hNow]
      · simp only [hNow, ↓reduceIte]
        apply ih f { st with offset := st.offset + 60 } rest (by omega)
        · dsimp only; omega
        · dsimp only; omega

theorem offset_overflow_rejected :
    let skip15 := (2 <<< 29) ||| (1 <<< 28) ||| (15 <<< 16)
    parseD3dvsd (List.replicate 1093 skip15 ++ [0xFFFFFFFF]) = .error .offsetOverflow := by
  unfold parseD3dvsd
  apply parse_skip15_overflow 1093
  · rw [List.length_append, List.length_replicate, List.length_cons, List.length_nil]
    omega
  · dsimp only; unfold kMaxVertexOffset; omega
  · dsimp only; unfold kMaxVertexOffset; omega

theorem synthesize_vs11_preserves_body (elements : List VertexElement) (ver : Nat) (body : List Nat) :
    synthesizeVs11Dcl elements (ver :: body) =
      some (normalizeVsVersionToken ver :: (synthesizeDclHeader elements ++ body)) := rfl

end Dxmt9D3d8.Decl
