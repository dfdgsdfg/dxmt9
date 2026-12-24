import Dxmt9AirValidator.Oracle
import Dxmt9AirValidator.IrLang

/-!
# Certified MSL Validator — Metal ABI Binding Contract & Slot Disjointness (`F-SHADER-4.3`)

Mirrors `dxmt9_vs_const_banks.hpp`, `dxmt9_shader_semantics_tables.generated.hpp`,
and `dxmt9_shader_runtime_msl.cpp` buffer/texture/sampler/tile/FC binding layout.
Proves pairwise disjointness of every VS and PS Metal buffer slot and bridges
direct-bank indexing roundtrips to `Dxmt9AirValidator.Oracle`.
-/

namespace Dxmt9MslValidator

open Dxmt9AirValidator

/-- Canonical Metal buffer slot for the 11-bank direct VS float layout
    (`kVsDirectBankMetalSlots` in `dxmt9_vs_const_banks.hpp`). -/
def mslVsDirectBankSlot (bank : Nat) : Nat :=
  match bank with
  | 0 => 21
  | 1 => 2
  | 2 => 4
  | 3 => 29
  | 4 => 22
  | 5 => 23
  | 6 => 24
  | 7 => 25
  | 8 => 26
  | 9 => 27
  | 10 => 28
  | _ => 21

/-- Canonical Metal buffer slot for VS raw vertex streams (`ffpStreamBufferSlot`). -/
def mslVsStreamSlot (stream : Nat) : Nat :=
  if stream == 0 then 1 else 5 + stream

/-- Canonical Metal buffer slot for the 7-bank direct PS float layout. -/
def mslPsDirectBankSlot (bank : Nat) : Nat :=
  6 + bank

/-- Roles of Metal `[[buffer(slot)]]` parameters emitted by `tryEmitRuntimeMsl`. -/
inductive MslBufferRole where
  | vsConsts
  | vsIntConsts
  | vsBank
  | rawStream
  | ffpVs
  | drawVolatile
  | psConsts
  | psIntConsts
  | psBank
  | ffpPs
  | samplerLodBias
  | fsVolatile
  deriving DecidableEq, Repr, BEq, Inhabited

def MslBufferRole.ofNat? : Nat → Option MslBufferRole
  | 0  => some .vsConsts
  | 1  => some .vsIntConsts
  | 2  => some .vsBank
  | 3  => some .rawStream
  | 4  => some .ffpVs
  | 5  => some .drawVolatile
  | 6  => some .psConsts
  | 7  => some .psIntConsts
  | 8  => some .psBank
  | 9  => some .ffpPs
  | 10 => some .samplerLodBias
  | 11 => some .fsVolatile
  | _  => none

def canonicalBufferSlot (isVs : Bool) (role : MslBufferRole) (idx : Nat) : Option Nat :=
  if isVs then
    match role with
    | .vsConsts | .vsIntConsts => some 0
    | .vsBank => if idx < 11 then some (mslVsDirectBankSlot idx) else none
    | .rawStream => if idx < 16 then some (mslVsStreamSlot idx) else none
    | .ffpVs => some 3
    | .drawVolatile => some 5
    | _ => none
  else
    match role with
    | .psConsts | .psIntConsts => some 0
    | .psBank => if idx < 7 then some (mslPsDirectBankSlot idx) else none
    | .ffpPs => some 3
    | .samplerLodBias => some 4
    | .fsVolatile => some 5
    | _ => none

/-- All canonical VS buffer slots (`consts=0`, `stream0=1`, `ffpVs=3`, `drawVolatile=5`,
    `stream 1..15 = 6..20`, `vsBank 0..10 = {21,2,4,29,22..28}`). -/
def allVsBufferSlots : List Nat :=
  [0, 3, 5] ++ (List.range 16).map mslVsStreamSlot ++ (List.range 11).map mslVsDirectBankSlot

/-- All canonical PS buffer slots (`consts=0`, `ffpPs=3`, `samplerLodBias=4`,
    `fsVolatile=5`, `psBank 0..6 = 6..12`). -/
def allPsBufferSlots : List Nat :=
  [0, 3, 4, 5] ++ (List.range 7).map mslPsDirectBankSlot

/-- Pairwise disjointness and `< 30` bound for all 30 VS Metal buffer slots. -/
theorem vsBufferSlots_pairwise_disjoint :
    allVsBufferSlots.Nodup ∧ allVsBufferSlots.all (· < 30) = true := by
  decide

/-- Pairwise disjointness and `< 13` bound for all 11 PS Metal buffer slots. -/
theorem psBufferSlots_pairwise_disjoint :
    allPsBufferSlots.Nodup ∧ allPsBufferSlots.all (· < 13) = true := by
  decide

/-- Bridge to `Dxmt9AirValidator.Oracle.vsDirectBank_bitvec_roundtrip`. -/
theorem mslVsDirectBank_roundtrip (reg : UInt32) (h : reg.toNat < 256) :
    vsDirectBankBaseReg (vsDirectBankForReg reg) + vsDirectBankLocalOffset reg = reg :=
  vsDirectBank_bitvec_roundtrip reg h

/-- Bridge to `Dxmt9AirValidator.Oracle.psDirectBank_bitvec_roundtrip`. -/
theorem mslPsDirectBank_roundtrip (reg : UInt32) (h : reg.toNat < 256) :
    (reg >>> 5) * 32 + (reg &&& 31) = reg :=
  psDirectBank_bitvec_roundtrip reg h

theorem mslVsDirectBank_lt_11 (reg : UInt32) (h : reg.toNat < 256) :
    (vsDirectBankForReg reg).toNat < 11 :=
  vsDirectBankForReg_lt_11 reg h

inductive MslParamBinding where
  | buf (role : MslBufferRole) (index slot : Nat)
  | tex (stage : Nat) (isDepth isShadow isHalf : Bool) (texType : TexType)
  | smp (stage : Nat)
  | tile (sampler logicalSlot : Nat)
  | fc (fcId : FunctionConstantId)
  deriving DecidableEq, Repr, BEq, Inhabited

structure MslOutputField where
  idx : Nat
  ty : ValueType
  deriving DecidableEq, Repr, BEq, Inhabited

structure MslAbiDecl where
  isVs : Bool
  colorOutputCount : Nat
  halfColorOutputMask : Nat
  writesDepth : Bool
  multisampleMaskActive : Bool
  hasPointCoord : Bool
  hasVFace : Bool
  useFunctionConstants : Bool
  usesDirectBanks : Bool
  usesCompactInt : Bool
  params : Array MslParamBinding
  outFields : Array MslOutputField
  predeclared : List Nat
  deriving DecidableEq, Repr, BEq, Inhabited

private def bufSlotsOf (params : Array MslParamBinding) : List Nat :=
  params.toList.filterMap fun
    | .buf _ _ s => some s
    | _ => none

private def texStagesOf (params : Array MslParamBinding) : List Nat :=
  params.toList.filterMap fun
    | .tex s _ _ _ _ => some s
    | _ => none

private def smpStagesOf (params : Array MslParamBinding) : List Nat :=
  params.toList.filterMap fun
    | .smp s => some s
    | _ => none

private def tileSlotsOf (params : Array MslParamBinding) : List Nat :=
  params.toList.filterMap fun
    | .tile _ slot => some slot
    | _ => none

private def fcIdsOf (params : Array MslParamBinding) : List FunctionConstantId :=
  params.toList.filterMap fun
    | .fc id => some id
    | _ => none

def hasBufRole (decl : MslAbiDecl) (role : MslBufferRole) (idx : Nat) : Bool :=
  decl.params.any fun
    | .buf r i _ => r == role && i == idx
    | _ => false

def hasTexDecl (decl : MslAbiDecl) (stage : Nat) (isDepth isHalf : Bool) (tt : TexType) : Bool :=
  decl.params.any fun
    | .tex s isD _ isH t => s == stage && isD == isDepth && isH == isHalf && t == tt
    | _ => false

def hasSmpDecl (decl : MslAbiDecl) (stage : Nat) : Bool :=
  decl.params.any fun
    | .smp s => s == stage
    | _ => false

def hasTileDecl (decl : MslAbiDecl) (sampler logicalSlot : Nat) : Bool :=
  decl.params.any fun
    | .tile s slot => s == sampler && slot == logicalSlot
    | _ => false

def hasFcDecl (decl : MslAbiDecl) (fcId : FunctionConstantId) : Bool :=
  decl.params.any fun
    | .fc id => id == fcId
    | _ => false

def listNodupB {α : Type} [DecidableEq α] : List α → Bool
  | [] => true
  | x :: xs => !xs.contains x && listNodupB xs

theorem listNodupB_iff {α : Type} [DecidableEq α] :
    ∀ (xs : List α), listNodupB xs = true ↔ xs.Nodup
  | [] => by simp [listNodupB]
  | x :: xs => by
    simp [listNodupB, listNodupB_iff xs, List.nodup_cons]

/-- Checks whether a single `IrInst`'s referenced runtime resources are covered
    by `decl` with matching canonical slots and types. -/
def checkInstBindingCoverage (ir : IrModule) (decl : MslAbiDecl) (inst : IrInst) : Bool :=
  if inst.dead then true
  else match inst.payload with
    | .loadConstFloat idx relOpt =>
      let isDef := !ir.hasRuntimeConstWrites && !relOpt.isSome &&
                   (lookupDefFloat ir.defFloats idx).isSome
      if isDef then true
      else if decl.usesDirectBanks then
        let bankRole := if decl.isVs then MslBufferRole.vsBank else MslBufferRole.psBank
        match relOpt with
        | some _ =>
          let cnt := if decl.isVs then 11 else 7
          (List.range cnt).all (fun b => hasBufRole decl bankRole b)
        | none =>
          let c := min idx ir.maxConstIdx
          let b := if decl.isVs then (vsDirectBankForReg (UInt32.ofNat c)).toNat else c / 32
          hasBufRole decl bankRole b
      else
        hasBufRole decl (if decl.isVs then .vsConsts else .psConsts) 0
    | .loadConstInt _ =>
      if decl.usesDirectBanks && decl.usesCompactInt then
        hasBufRole decl (if decl.isVs then .vsIntConsts else .psIntConsts) 0
      else
        hasBufRole decl (if decl.isVs then .vsConsts else .psConsts) 0
    | .loadConstBool _ =>
      hasBufRole decl (if decl.isVs then .drawVolatile else .fsVolatile) 0
    | .loadVertexStream stream _ _ _ _ =>
      hasBufRole decl .rawStream stream && hasBufRole decl .drawVolatile 0
    | .loadRuntimeUniform src _ _ =>
      match src with
      | .progVsFixupConsts | .ffpVsConsts => hasBufRole decl .ffpVs 0
      | .ffpPsConsts => hasBufRole decl .ffpPs 0
      | .drawVolatile => hasBufRole decl .drawVolatile 0
      | .fsVolatile => hasBufRole decl .fsVolatile 0
      | .samplerLodBias => hasBufRole decl .samplerLodBias 0
      | .vsConsts => hasBufRole decl (if decl.usesDirectBanks && decl.usesCompactInt then .vsIntConsts else .vsConsts) 0
      | .psConsts => hasBufRole decl (if decl.usesDirectBanks && decl.usesCompactInt then .psIntConsts else .psConsts) 0
    | .loadFunctionConstant fcId =>
      decl.useFunctionConstants && hasFcDecl decl fcId
    | .loadInput iid =>
      if decl.isVs || ir.isRawBufferPull then true
      else match ir.inputs[iid]? with
        | none => true
        | some info =>
          if info.kindTag == 2 then decl.hasVFace
          else if info.kindTag == 3 then decl.hasPointCoord
          else true
    | .sampleTex sid kind _ _ _ _ _ _ _ _ =>
      match ir.samplers[sid]? with
      | none => false
      | some sd =>
        match sd.fusedTileSlot with
        | some slot => hasTileDecl decl sd.index slot
        | none =>
          let useHalf := !sd.isDepth && kind != .fetch4 && sd.isHalf
          hasTexDecl decl sd.index sd.isDepth useHalf sd.texType &&
          hasSmpDecl decl sd.index
    | .storeOutput outId _ =>
      match ir.outputs[outId]? with
      | none => false
      | some oi =>
        decl.outFields.any fun f => f.idx == oi.outFieldIdx && f.ty == oi.ty
    | _ => true

/-- Checks that every binding in `decl` uses its canonical Metal slot, has zero
    slot/stage/FC collisions, has disjoint half/depth/fetch4 sampler declarations,
    and covers every resource referenced by live instructions of `ir`. -/
def validateMslBindingsWithReason (ir : IrModule) (decl : MslAbiDecl) : Except String Unit :=
  if ir.isVs != decl.isVs then .error "msl abi stage mismatch"
  else if !decl.params.toList.all (fun
    | .buf role idx slot => canonicalBufferSlot decl.isVs role idx == some slot
    | .tex s isD isSh isH _ =>
      !(isH && isD) && !(isH && isSh) && s < 16
    | .smp s => s < 16
    | .tile s slot => s < 16 && slot < 8
    | .fc _ => decl.useFunctionConstants) then
    .error "msl abi non-canonical or invalid slot binding"
  else if !listNodupB (bufSlotsOf decl.params) then
    .error "msl abi duplicate buffer slot"
  else if !listNodupB (texStagesOf decl.params) then
    .error "msl abi duplicate texture slot"
  else if !listNodupB (smpStagesOf decl.params) then
    .error "msl abi duplicate sampler slot"
  else if !listNodupB (tileSlotsOf decl.params) then
    .error "msl abi duplicate tile color slot"
  else if !listNodupB (fcIdsOf decl.params) then
    .error "msl abi duplicate function constant id"
  else if !decl.isVs && decl.halfColorOutputMask >= (1 <<< decl.colorOutputCount) then
    .error "msl abi halfColorOutputMask out of range"
  else if !ir.insts.toList.all (checkInstBindingCoverage ir decl) then
    .error "msl abi missing binding for live ir instruction"
  else
    .ok ()

def validateMslBindings (ir : IrModule) (decl : MslAbiDecl) : Bool :=
  match validateMslBindingsWithReason ir decl with
  | .ok () => true
  | .error _ => false

private theorem validateMslBindings_ok_iff (ir : IrModule) (decl : MslAbiDecl) :
    validateMslBindings ir decl = true ↔ validateMslBindingsWithReason ir decl = .ok () := by
  unfold validateMslBindings
  cases validateMslBindingsWithReason ir decl <;> simp

theorem validateMslBindings_sound (ir : IrModule) (decl : MslAbiDecl)
    (h : validateMslBindings ir decl = true) :
    ir.isVs = decl.isVs ∧
    (bufSlotsOf decl.params).Nodup ∧
    (texStagesOf decl.params).Nodup ∧
    (smpStagesOf decl.params).Nodup ∧
    (tileSlotsOf decl.params).Nodup ∧
    (fcIdsOf decl.params).Nodup ∧
    (∀ p ∈ decl.params.toList, match p with
      | .buf role idx slot => canonicalBufferSlot decl.isVs role idx = some slot
      | .tex s isD isSh isH _ => !(isH && isD) && !(isH && isSh) && s < 16
      | .smp s => s < 16
      | .tile s slot => s < 16 && slot < 8
      | .fc _ => decl.useFunctionConstants = true) ∧
    (∀ inst ∈ ir.insts.toList, checkInstBindingCoverage ir decl inst = true) := by
  have hOk := (validateMslBindings_ok_iff ir decl).mp h
  unfold validateMslBindingsWithReason at hOk
  split at hOk
  · cases hOk
  · rename_i hStage
    split at hOk
    · cases hOk
    · rename_i hCanon
      split at hOk
      · cases hOk
      · rename_i hBuf
        split at hOk
        · cases hOk
        · rename_i hTex
          split at hOk
          · cases hOk
          · rename_i hSmp
            split at hOk
            · cases hOk
            · rename_i hTile
              split at hOk
              · cases hOk
              · rename_i hFc
                split at hOk
                · cases hOk
                · split at hOk
                  · cases hOk
                  · rename_i hCov
                    have boolTrueOfNotNot : ∀ (b : Bool), ¬((!b) = true) → b = true := by
                      intro b hb; cases b <;> simp at hb ⊢
                    refine ⟨?_, ?_, ?_, ?_, ?_, ?_, ?_, ?_⟩
                    · cases hb : (ir.isVs == decl.isVs) with
                      | true => exact beq_iff_eq.mp hb
                      | false => exfalso; exact hStage (by simp [bne, hb])
                    · exact (listNodupB_iff _).mp (boolTrueOfNotNot _ hBuf)
                    · exact (listNodupB_iff _).mp (boolTrueOfNotNot _ hTex)
                    · exact (listNodupB_iff _).mp (boolTrueOfNotNot _ hSmp)
                    · exact (listNodupB_iff _).mp (boolTrueOfNotNot _ hTile)
                    · exact (listNodupB_iff _).mp (boolTrueOfNotNot _ hFc)
                    · intro p hp
                      have hAll := boolTrueOfNotNot _ hCanon
                      have hp' := List.all_eq_true.mp hAll p hp
                      cases p with
                      | buf role idx slot => simpa using hp'
                      | tex s isD isSh isH tt => simpa using hp'
                      | smp s => simpa using hp'
                      | tile s slot => simpa using hp'
                      | fc id => simpa using hp'
                    · intro inst hi
                      exact List.all_eq_true.mp (boolTrueOfNotNot _ hCov) inst hi

end Dxmt9MslValidator
