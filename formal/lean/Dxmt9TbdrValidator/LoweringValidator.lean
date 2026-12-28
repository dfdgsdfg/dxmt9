import Dxmt9TbdrValidator.LoweringLang
import Std.Data.HashMap

/-!
# Certified End-to-End TBDR Translation Validator (`Dxmt9TbdrValidator.LoweringValidator`)

Verifies that an emitted `Metal4Op` trace (including pass merging, store elision,
`DontCare` loads, shadow-pass reordering, multi-subpass fusion, Memoryless promotion,
Rule H color stripping, Gate 1 unwritten stencil, Gate 3 dead draw skip, Rules F/I
dead clear culling, subresource `(mip, slice)` bitmask hazards, bound PSO
`[[color(k)]]` tile-input slot linkage, mandatory `FullscreenWitness` (`DFW`)
verification for `fullOver`, and barrier/fence synchronization):
1. Checks every `D3d9Op.draw` claiming `fullOver` carries a valid `FullscreenWitness`.
2. Triggers zero Metal 4 hard-constraint faults (`fault = none`).
3. Leaves no render pass open and no `StoreActionUnknown` unresolved.
4. Matches the serial `D3d9Op` observation sequence (`present`, `readback`, `query`)
   under EVERY `GpuAlgebra α` and every conforming initial memory state.
5. Preserves exact memory equality on every live output `(texId, aspect, subIdx) ∈ liveOut`.
-/

namespace Dxmt9TbdrValidator

/-- Subresource-indexed memory: `texId → aspect → subIdx → α`. -/
abbrev Mem (α : Type) := Nat → Nat → Nat → α

/-- Subresource mask convention: `0` = all subresources; nonzero = 64-bit `(mip, slice)` mask. -/
def subMaskHas (mask s : Nat) : Bool :=
  (mask == 0) || (s < 64 && (((mask >>> s) &&& 1) != 0))

def subMaskOverlap (m1 m2 : Nat) : Bool :=
  (m1 == 0) || (m2 == 0) || ((m1 &&& m2) != 0)

private def firstSubBitAux (mask idx : Nat) : Nat → Nat
  | 0 => 0
  | fuel + 1 => if ((mask >>> idx) &&& 1) != 0 then idx else firstSubBitAux mask (idx + 1) fuel

def firstSubBit (mask : Nat) : Nat :=
  if mask == 0 then 0 else firstSubBitAux mask 0 64

def memUpdateSub {α : Type} (m : Mem α) (tex asp subMask : Nat) (val : α) : Mem α :=
  fun t a s => if t == tex && a == asp && subMaskHas subMask s then val else m t a s

def memMapSub {α : Type} (m : Mem α) (tex asp subMask : Nat) (f : α → α) : Mem α :=
  fun t a s => if t == tex && a == asp && subMaskHas subMask s then f (m t a s) else m t a s

def symInitMem (initUndef : List (Nat × Nat)) : Mem SymMemVal :=
  fun t a s => if initUndef.contains (t, a) then .undef else .init t a s

private def insertNatSorted (x : Nat) : List Nat → List Nat
  | [] => [x]
  | y :: ys =>
    if x == y then y :: ys
    else if x < y then x :: y :: ys
    else y :: insertNatSorted x ys

private def addSubFromMaskAux (acc : List Nat) (mask idx : Nat) : Nat → List Nat
  | 0 => acc
  | fuel + 1 =>
    if mask == 0 then acc
    else
      let acc' := if (mask &&& 1) != 0 then insertNatSorted idx acc else acc
      addSubFromMaskAux acc' (mask >>> 1) (idx + 1) fuel

private def addSubFromMask (acc : List Nat) (mask : Nat) : List Nat :=
  addSubFromMaskAux acc mask 0 64

/-- Finite universe of subresource indices observed in `tr` plus sentinel `64`
    (representing every untouched subresource outside explicit masks). -/
def collectTraceSubs (tr : LoweringTrace) : List Nat :=
  let s0 : List Nat := [0, 64]
  let s1 := tr.liveOut.foldl (fun a (_, _, s) => insertNatSorted s a) s0
  let s2 := tr.d3d9Ops.foldl (fun a op =>
    match op with
    | .clear _ _ _ _ _ _ _ _ rtSubs dsSub =>
      addSubFromMask (rtSubs.foldl addSubFromMask a) dsSub
    | .draw _ _ _ _ _ _ _ _ _ _ _ samp _ rtSubs dsSub _ =>
      let a1 := samp.foldl (fun acc (_, _, sm) => addSubFromMask acc sm) a
      addSubFromMask (rtSubs.foldl addSubFromMask a1) dsSub
    | .surfaceOp _ _ _ _ _ _ _ ssm dsm =>
      addSubFromMask (addSubFromMask a ssm) dsm
    | .query _ => a
    | .readback _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm
    | .present _ _ _ _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm) s1
  tr.metal4Ops.foldl (fun a op =>
    match op with
    | .openPass cols dsOpt _ =>
      let a1 := cols.foldl (fun acc c => addSubFromMask acc c.subMask) a
      match dsOpt with
      | some ds => addSubFromMask a1 ds.subMask
      | none => a1
    | .draw _ _ _ _ _ _ _ _ _ ext _ _ _ =>
      ext.foldl (fun acc (_, _, sm) => addSubFromMask acc sm) a
    | .computeBlit _ _ _ _ _ _ _ _ ssm dsm =>
      addSubFromMask (addSubFromMask a ssm) dsm
    | .readback _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm
    | .present _ _ _ _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm
    | _ => a) s2

private def depLt3 (a b : Nat × Nat × Nat) : Bool :=
  a.1 < b.1 || (a.1 == b.1 && (a.2.1 < b.2.1 || (a.2.1 == b.2.1 && a.2.2 < b.2.2)))

private def insertDep3 (x : Nat × Nat × Nat) : List (Nat × Nat × Nat) → List (Nat × Nat × Nat)
  | [] => [x]
  | y :: ys =>
    if x == y then y :: ys
    else if depLt3 x y then x :: y :: ys
    else y :: insertDep3 x ys

def canonDeps3 (deps : List (Nat × Nat × Nat)) : List (Nat × Nat × Nat) :=
  deps.foldl (fun acc (t, a, s) => if t == 0 then acc else insertDep3 (t, a, s) acc) []

private def expandSubDeps (subs : List Nat) (deps : List (Nat × Nat × Nat)) :
    List (Nat × Nat × Nat) :=
  deps.flatMap fun (t, a, sm) =>
    if t == 0 then []
    else subs.filterMap fun s => if subMaskHas sm s then some (t, a, s) else none

-- ── Independent Fullscreen Witness Verification (Track 3b) ──────────────────

def expectedStencilAlways (en fn twoS ccw cull : Nat) : Bool :=
  en == 0 || (fn == 8 && (twoS == 0 || cull != 1 || ccw == 8))

def validateFullscreenWitness (w : FullscreenWitness) (rts : List Nat) (ds foC : Nat)
    (foD foS : Bool) : Bool :=
  if (foC &&& 0xf) != foC || foS then false
  else
    let stateOk :=
      expectedAlphaAlways w.alphaTestEnable w.alphaFunc &&
      expectedStencilAlways w.stencilEnable w.stencilFunc w.twoSided w.stencilCcwFunc w.cullMode &&
      w.clipPlaneEnable == 0 &&
      w.fillMode == 3 &&
      (w.cullMode == 1 || w.cullMode == 2 || w.cullMode == 3) &&
      (w.zEnable == 0 || w.zFunc == 8)
    let blendOpaque :=
      expectedBlendOpaque w.blendEnable w.srcBlend w.dstBlend w.blendOp
        w.sepAlpha w.srcBlendAlpha w.dstBlendAlpha w.blendOpAlpha
    let vpOk :=
      w.rtW > 0 && w.rtH > 0 &&
      w.vpX == 0 && w.vpY == 0 && w.vpW >= w.rtW && w.vpH >= w.rtH
    let scOk :=
      w.scEnable == 0 ||
      (w.scLeft <= 0 && w.scTop <= 0 &&
       w.scRight >= (w.rtW : Int) && w.scBottom >= (w.rtH : Int))
    let colorOk := (List.range 4).all fun s =>
      if !hasBit foC s then true
      else
        blendOpaque &&
        getNatAt rts s 0 != 0 &&
        (getNatAt w.cwe s 0 &&& 0xf) == 0xf &&
        hasBit w.psWrittenMask s
    let depthOk :=
      !foD ||
      (ds != 0 && w.hasDepth && w.zEnable != 0 && w.zWriteEnable != 0 && w.zFunc == 8)
    let covOk := expectedFullscreenCovered w.isStrip w.rtW w.rtH w.cullMode w.pts
    stateOk && vpOk && scOk && !w.psUsesDiscard && w.vsPassThroughOrPosT && colorOk && depthOk && covOk

def checkD3d9DrawWitnesses : List D3d9Op → Except String Unit
  | [] => .ok ()
  | .draw opId rts ds _ _ _ foC foD foS _ _ _ _ _ _ fw :: rest =>
    if foC != 0 || foD || foS then
      match fw with
      | none => .error s!"lowering: draw op={opId} claims fullOver without FullscreenWitness"
      | some w =>
        if !validateFullscreenWitness w rts ds foC foD foS then
          .error s!"lowering: draw op={opId} FullscreenWitness rejected"
        else
          checkD3d9DrawWitnesses rest
    else
      checkD3d9DrawWitnesses rest
  | _ :: rest => checkD3d9DrawWitnesses rest

structure D3d9State (α : Type) where
  mem : Mem α
  obs : List (ObsVal α) := []
  drawCount : Nat := 0

-- ── Factored Memory-Update Helpers (Shared by Semantics & Hom Proofs) ────────

private def applyClearAspect {α : Type} (alg : GpuAlgebra α) (opId tag tex asp subMask : Nat)
    (enabled fullCov : Bool) (m : Mem α) : Mem α :=
  if enabled then
    if fullCov then memUpdateSub m tex asp subMask (alg.mkClear opId tag)
    else memMapSub m tex asp subMask (alg.mkPartialClear opId tag)
  else m

private def applyD3d9ClearColors {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (rts rtSubs : List Nat) (slots : List Nat) (m : Mem α) : Mem α :=
  slots.foldl (fun cur s =>
    let tex := getNatAt rts s 0
    if tex == 0 then cur
    else
      let sm := getNatAt rtSubs s 0
      if fullCov then memUpdateSub cur tex 0 sm (alg.mkClear opId cTag)
      else memMapSub cur tex 0 sm (alg.mkPartialClear opId cTag)) m

private def applyDrawColorSlots {α : Type} (slotTex : Nat → Nat) (slotSub : Nat → Nat)
    (mask : Nat) (val : α) (slots : List Nat) (m : Mem α) : Mem α :=
  slots.foldl (fun cur s =>
    let t := slotTex s
    if t != 0 && hasBit mask s then memUpdateSub cur t 0 (slotSub s) val else cur) m

private def applyDrawAspect {α : Type} (enabled : Bool) (tex asp subMask : Nat) (val : α)
    (m : Mem α) : Mem α :=
  if enabled then memUpdateSub m tex asp subMask val else m

def applySurfaceCopySub {α : Type} (alg : GpuAlgebra α)
    (opId srcTex srcAsp srcSubMask dstTex dstAsp dstSubMask : Nat)
    (fullOver : Bool) (valTag : Nat) (m : Mem α) : Mem α :=
  if srcTex == 0 then
    memUpdateSub m dstTex dstAsp dstSubMask (alg.mkClear opId valTag)
  else
    let srcIsWhole := (srcSubMask == 0)
    fun t a s =>
      if t == dstTex && a == dstAsp && subMaskHas dstSubMask s then
        let srcVal := m srcTex srcAsp (if srcIsWhole then s else firstSubBit srcSubMask)
        let prevOpt := if fullOver then none else some (m dstTex dstAsp s)
        alg.mkSurfaceCopy opId srcVal prevOpt
      else m t a s

private def applyPresentMem {α : Type} (alg : GpuAlgebra α) (srcTex autoDs srcSubMask : Nat)
    (discardBb discardDs : Bool) (m : Mem α) : Mem α :=
  let m1 := if discardBb && srcTex != 0 then memUpdateSub m srcTex 0 srcSubMask alg.mkUndef else m
  if discardDs && autoDs != 0 then
    memUpdateSub (memUpdateSub m1 autoDs 1 0 alg.mkUndef) autoDs 2 0 alg.mkUndef
  else m1

def stepD3d9 {α : Type} (alg : GpuAlgebra α) (subs : List Nat) (st : D3d9State α) (op : D3d9Op) :
    D3d9State α :=
  match op with
  | .clear opId rts ds aspects fullCov cTag zTag sTag rtSubs dsSub =>
    let m1 := if (aspects &&& 1) != 0 then
      applyD3d9ClearColors alg opId cTag fullCov rts rtSubs (List.range 4) st.mem
    else st.mem
    let m2 := applyClearAspect alg opId zTag ds 1 dsSub ((aspects &&& 2) != 0 && ds != 0) fullCov m1
    let m3 := applyClearAspect alg opId sTag ds 2 dsSub ((aspects &&& 4) != 0 && ds != 0) fullCov m2
    { st with mem := m3 }
  | .draw opId rts ds colorWriteMask writesDepth writesStencil
          fullOverColorMask fullOverDepth fullOverStencil readsDepth readsStencil
          sampled hasActiveQuery rtSubs dsSub _fw =>
    let activeColor := (List.range 4).any (fun s => hasBit colorWriteMask s && getNatAt rts s 0 != 0)
    let activeDepth := writesDepth && ds != 0
    let activeStencil := writesStencil && ds != 0
    if !activeColor && !activeDepth && !activeStencil && !hasActiveQuery then
      st
    else
      let colorDeps := (List.range 4).filterMap fun s =>
        let t := getNatAt rts s 0
        if t != 0 && hasBit colorWriteMask s && !hasBit fullOverColorMask s then
          some (t, 0, getNatAt rtSubs s 0)
        else none
      let depthDeps :=
        if ds != 0 && (readsDepth || (writesDepth && !fullOverDepth)) then [(ds, 1, dsSub)] else []
      let stencilDeps :=
        if ds != 0 && (readsStencil || (writesStencil && !fullOverStencil)) then [(ds, 2, dsSub)] else []
      let deps := canonDeps3 (expandSubDeps subs (sampled ++ colorDeps ++ depthDeps ++ stencilDeps))
      let val := alg.mkDraw opId (deps.map fun (t, a, s) => (t, a, s, st.mem t a s))
      let m1 := applyDrawColorSlots (fun s => getNatAt rts s 0) (fun s => getNatAt rtSubs s 0)
                  colorWriteMask val (List.range 4) st.mem
      let m2 := applyDrawAspect activeDepth ds 1 dsSub val m1
      let m3 := applyDrawAspect activeStencil ds 2 dsSub val m2
      { st with mem := m3, drawCount := st.drawCount + 1 }
  | .surfaceOp opId srcTex srcAsp dstTex dstAsp fullOver valTag ssm dsm =>
    if dstTex == 0 then st
    else
      let m' := applySurfaceCopySub alg opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag st.mem
      { st with mem := m' }
  | .query opId =>
    { st with obs := st.obs ++ [.query opId st.drawCount] }
  | .readback opId srcTex srcSub _srcSubMask =>
    { st with obs := st.obs ++ [.readback opId srcTex (st.mem srcTex 0 srcSub)] }
  | .present opId srcTex autoDs discardBb discardDs srcSub srcSubMask =>
    let obs' := st.obs ++ [.present opId srcTex (st.mem srcTex 0 srcSub)]
    { st with mem := applyPresentMem alg srcTex autoDs srcSubMask discardBb discardDs st.mem, obs := obs' }

def evalD3d9With {α : Type} (alg : GpuAlgebra α) (subs : List Nat) (ops : List D3d9Op) (m0 : Mem α) :
    D3d9State α :=
  ops.foldl (stepD3d9 alg subs) { mem := m0 }

-- ── Subresource-Indexed Per-Consumer-Stage Hazard Maps ──────────────────────

abbrev StageMap := Nat → Nat → Nat → Nat

def stageMapEmpty : StageMap := fun _ _ _ => 0

def stageMapOrSub (subs : List Nat) (m : StageMap) (t a subMask bits : Nat) : StageMap :=
  if t == 0 then m
  else fun x y s =>
    if x == t && y == a && subMaskHas subMask s && subs.contains s then m x y s ||| bits
    else m x y s

def stageMapAnySub (subs : List Nat) (m : StageMap) (t a subMask : Nat) : Bool :=
  t != 0 && subs.any (fun s => subMaskHas subMask s && m t a s != 0)

abbrev ConsumerStageMap := Nat → Nat → Nat → Nat → Nat

def cStageMapEmpty : ConsumerStageMap := fun _ _ _ _ => 0

def cStageMapOrSubAll (subs : List Nat) (m : ConsumerStageMap)
    (t a subMask prodBits : Nat) : ConsumerStageMap :=
  if t == 0 then m
  else fun c x y s =>
    if (c == 1 || c == 2 || c == 4) && x == t && y == a &&
       subMaskHas subMask s && subs.contains s then
      m c x y s ||| prodBits
    else m c x y s

def cStageMapClearBits (m : ConsumerStageMap) (prodMask consMask : Nat) : ConsumerStageMap :=
  let inv := 0xff ^^^ (prodMask &&& 0xff)
  fun c x y s =>
    if (consMask &&& c) != 0 then m c x y s &&& inv else m c x y s

def cStageMapClearSub (m snap : ConsumerStageMap) (consMask : Nat) : ConsumerStageMap :=
  fun c x y s =>
    if (consMask &&& c) != 0 then m c x y s &&& (0xff ^^^ (snap c x y s &&& 0xff))
    else m c x y s

def cStageMapMask (m : ConsumerStageMap) (prodMask : Nat) : ConsumerStageMap :=
  fun c x y s => m c x y s &&& (prodMask &&& 0xff)

def cStageMapAnySub (subs : List Nat) (m : ConsumerStageMap)
    (consStage t a subMask : Nat) : Bool :=
  t != 0 && subs.any (fun s => subMaskHas subMask s && m consStage t a s != 0)

structure FenceSnap where
  writes : ConsumerStageMap := cStageMapEmpty
  reads : ConsumerStageMap := cStageMapEmpty

structure Metal4State (α : Type) where
  dramMem : Mem α
  tileMem : Mem α
  passOpen : Bool := false
  physColors : List M4ColorAttach := []
  physDs : Option M4DsAttach := none
  logToPhys : List Nat := []
  tileReadPhys : List Nat := []
  memorylessIds : List Nat := []
  msaaResolveOnlyIds : List Nat := []
  dirtyWrite : ConsumerStageMap := cStageMapEmpty
  dirtyRead : ConsumerStageMap := cStageMapEmpty
  tileWritten : StageMap := stageMapEmpty
  fences : Nat → FenceSnap := fun _ => {}
  obs : List (ObsVal α) := []
  drawCount : Nat := 0
  fault : Option String := none

private def m4Fail {α : Type} (st : Metal4State α) (msg : String) : Metal4State α :=
  { st with fault := some msg }

private def listRemoveAll (xs : List Nat) (v : Nat) : List Nat :=
  xs.filter (· != v)

private def isValidLoadAct (a : Nat) : Bool := a == 0 || a == 1 || a == 2
private def isValidStoreAct (a : Nat) : Bool := a == 0 || a == 1 || a == 2 || a == 3

private def getColorAttachAt (xs : List M4ColorAttach) (i : Nat) : Option M4ColorAttach :=
  match xs.drop i with
  | x :: _ => some x
  | [] => none

private def colorsOverlap : List M4ColorAttach → Bool
  | [] => false
  | c :: rest =>
    rest.any (fun d => c.texId == d.texId && subMaskOverlap c.subMask d.subMask) ||
    colorsOverlap rest

private def logToPhysValid (nPhys : Nat) (lp : List Nat) : Bool :=
  let valid := lp.filter (· != 255)
  valid.all (· < nPhys) && valid.Nodup

private def tileReadPhysValid (nPhys : Nat) (tp : List Nat) : Bool :=
  tp.all (· < nPhys) && tp.Nodup

private def isAttachedColorSub (cols : List M4ColorAttach) (texId sub : Nat) : Bool :=
  texId != 0 && cols.any (fun c => c.texId == texId && subMaskHas c.subMask sub)

private def isAttachedColorSubMask (cols : List M4ColorAttach) (texId subMask : Nat) : Bool :=
  texId != 0 && cols.any (fun c => c.texId == texId && subMaskOverlap c.subMask subMask)

private def isActiveLogicalColorSubMask (cols : List M4ColorAttach) (lp : List Nat)
    (texId subMask : Nat) : Bool :=
  texId != 0 && (List.range 4).any (fun s =>
    let p := getNatAt lp s 255
    match getColorAttachAt cols p with
    | some c => c.texId == texId && subMaskOverlap c.subMask subMask
    | none => false)

private def isWrittenColorSubMask (cols : List M4ColorAttach) (lp : List Nat)
    (cwm texId subMask : Nat) : Bool :=
  texId != 0 && (List.range 4).any (fun s =>
    if !hasBit cwm s then false
    else match getColorAttachAt cols (getNatAt lp s 255) with
      | some c => c.texId == texId && subMaskOverlap c.subMask subMask
      | none => false)

private def isDontCareColorSubMask (cols : List M4ColorAttach) (texId subMask : Nat) : Bool :=
  texId != 0 && cols.any (fun c =>
    c.texId == texId && subMaskOverlap c.subMask subMask && c.loadAct == 0)

private def markOpenTileWritten (subs : List Nat) (cols : List M4ColorAttach)
    (dsOpt : Option M4DsAttach) : StageMap :=
  let tw1 := cols.foldl (fun tw c =>
    if c.loadAct == 2 then stageMapOrSub subs tw c.texId 0 c.subMask 4 else tw) stageMapEmpty
  match dsOpt with
  | none => tw1
  | some ds =>
    let t1 := if ds.hasDepth && ds.dLoad == 2 then stageMapOrSub subs tw1 ds.texId 1 ds.subMask 4 else tw1
    if ds.hasStencil && ds.sLoad == 2 then stageMapOrSub subs t1 ds.texId 2 ds.subMask 4 else t1

private def markDrawTileWritten (subs : List Nat) (cols : List M4ColorAttach) (lp : List Nat)
    (dsTex dsSub colorWriteMask : Nat) (activeDepth activeStencil : Bool)
    (tw : StageMap) : StageMap :=
  let tw1 := (List.range 4).foldl (fun cur s =>
    let t := match getColorAttachAt cols (getNatAt lp s 255) with
      | some c => c.texId
      | none => 0
    let sm := match getColorAttachAt cols (getNatAt lp s 255) with
      | some c => c.subMask
      | none => 0
    if t != 0 && hasBit colorWriteMask s then stageMapOrSub subs cur t 0 sm 4 else cur) tw
  let tw2 := if activeDepth then stageMapOrSub subs tw1 dsTex 1 dsSub 4 else tw1
  if activeStencil then stageMapOrSub subs tw2 dsTex 2 dsSub 4 else tw2

private def markPartialTileWritten (subs : List Nat) (cols : List M4ColorAttach) (lp : List Nat)
    (dsOpt : Option M4DsAttach) (aspects : Nat) (tw : StageMap) : StageMap :=
  let tw1 :=
    if (aspects &&& 1) != 0 then
      (List.range 4).foldl (fun cur s =>
        match getColorAttachAt cols (getNatAt lp s 255) with
        | some c => if c.texId != 0 then stageMapOrSub subs cur c.texId 0 c.subMask 4 else cur
        | none => cur) tw
    else tw
  match dsOpt with
  | none => tw1
  | some ds =>
    let tw2 := if (aspects &&& 2) != 0 && ds.hasDepth then
        stageMapOrSub subs tw1 ds.texId 1 ds.subMask 4 else tw1
    if (aspects &&& 4) != 0 && ds.hasStencil then
      stageMapOrSub subs tw2 ds.texId 2 ds.subMask 4 else tw2

private def isTileReadableTex (cols : List M4ColorAttach) (tp : List Nat) (texId : Nat) : Bool :=
  texId != 0 && tp.any (fun p =>
    match getColorAttachAt cols p with
    | some c => c.texId == texId
    | none => false)

private def isSrgbTileReadPhys (cols : List M4ColorAttach) (tp : List Nat) : Bool :=
  tp.any (fun p =>
    match getColorAttachAt cols p with
    | some c => c.isSrgb
    | none => false)

private def isSrgbTileReadInDraw (cols : List M4ColorAttach) (lp tp : List Nat)
    (tileReads : List Nat) (shaderTileInputs : Option (List (Nat × Nat))) : Bool :=
  tileReads.any (fun tid =>
    tp.any (fun p =>
      match getColorAttachAt cols p with
      | some c => c.texId == tid && c.isSrgb
      | none => false)) ||
  match shaderTileInputs with
  | none => false
  | some sti =>
    sti.any (fun (_samp, logSlot) =>
      match getColorAttachAt cols (getNatAt lp logSlot 255) with
      | some c => c.isSrgb
      | none => false)

private def isBoundDsSub (dsOpt : Option M4DsAttach) (texId asp sub : Nat) : Bool :=
  match dsOpt with
  | none => false
  | some ds =>
    texId != 0 && ds.texId == texId && subMaskHas ds.subMask sub &&
    ((asp == 1 && ds.hasDepth) || (asp == 2 && ds.hasStencil))

private def isBoundDsSubMask (dsOpt : Option M4DsAttach) (texId asp subMask : Nat) : Bool :=
  match dsOpt with
  | none => false
  | some ds =>
    texId != 0 && ds.texId == texId && subMaskOverlap ds.subMask subMask &&
    ((asp == 1 && ds.hasDepth) || (asp == 2 && ds.hasStencil))

private def shaderTileBindingsValid (cols : List M4ColorAttach) (lp tp : List Nat)
    (cwm : Nat) (tileReads : List Nat) (sti : List (Nat × Nat)) : Bool :=
  let entriesOk := sti.all fun (_samp, logSlot) =>
    if logSlot >= lp.length then false
    else
      let p := getNatAt lp logSlot 255
      p < cols.length && tp.contains p &&
      !(List.range 4).any (fun s => hasBit cwm s && getNatAt lp s 255 == p)
  let stiTexIds := sti.filterMap fun (_samp, logSlot) =>
    let p := getNatAt lp logSlot 255
    (getColorAttachAt cols p).map (·.texId)
  entriesOk &&
  tileReads.all (fun tid => stiTexIds.contains tid) &&
  stiTexIds.all (fun tid => tileReads.contains tid)

private def applyM4OpenColors {α : Type} (alg : GpuAlgebra α) (cols : List M4ColorAttach)
    (dm tm : Mem α) : Mem α :=
  cols.foldl (fun cur c =>
    if c.loadAct == 0 then memUpdateSub cur c.texId 0 c.subMask alg.mkUndef
    else if c.loadAct == 2 then memUpdateSub cur c.texId 0 c.subMask (alg.mkClear c.clearOpId c.clearTag)
    else fun t a s =>
      if t == c.texId && a == 0 && subMaskHas c.subMask s then dm t 0 s else cur t a s) tm

private def applyM4OpenDsAspect {α : Type} (alg : GpuAlgebra α) (tex asp subMask : Nat)
    (enabled : Bool) (loadAct clearOp clearTag : Nat) (dm tm : Mem α) : Mem α :=
  if enabled then
    if loadAct == 0 then memUpdateSub tm tex asp subMask alg.mkUndef
    else if loadAct == 2 then memUpdateSub tm tex asp subMask (alg.mkClear clearOp clearTag)
    else fun t a s =>
      if t == tex && a == asp && subMaskHas subMask s then dm t a s else tm t a s
  else tm

private def applyM4OpenDs {α : Type} (alg : GpuAlgebra α) (dsOpt : Option M4DsAttach)
    (dm tm : Mem α) : Mem α :=
  match dsOpt with
  | none => tm
  | some ds =>
    let tD := applyM4OpenDsAspect alg ds.texId 1 ds.subMask ds.hasDepth ds.dLoad ds.dClearOp ds.dClearTag dm tm
    applyM4OpenDsAspect alg ds.texId 2 ds.subMask ds.hasStencil ds.sLoad ds.sClearOp ds.sClearTag dm tD

private def partialColorStep {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (lp : List Nat) (cols : List M4ColorAttach) (cur : Mem α) (s : Nat) : Mem α :=
  let p := getNatAt lp s 255
  match getColorAttachAt cols p with
  | some c =>
    if c.texId != 0 then
      if fullCov then memUpdateSub cur c.texId 0 c.subMask (alg.mkClear opId cTag)
      else memMapSub cur c.texId 0 c.subMask (alg.mkPartialClear opId cTag)
    else cur
  | none => cur

private def applyM4PartialColors {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (lp : List Nat) (cols : List M4ColorAttach) (slots : List Nat) (tm : Mem α) : Mem α :=
  slots.foldl (partialColorStep alg opId cTag fullCov lp cols) tm

private def applyM4PartialDsAspect {α : Type} (alg : GpuAlgebra α) (opId tag tex asp subMask : Nat)
    (enabled fullCov : Bool) (tm : Mem α) : Mem α :=
  if enabled then
    if fullCov then memUpdateSub tm tex asp subMask (alg.mkClear opId tag)
    else memMapSub tm tex asp subMask (alg.mkPartialClear opId tag)
  else tm

private def applyM4PartialDs {α : Type} (alg : GpuAlgebra α) (opId aspects zTag sTag : Nat)
    (fullCov : Bool) (dsOpt : Option M4DsAttach) (tm : Mem α) : Mem α :=
  match dsOpt with
  | none => tm
  | some ds =>
    let tD := applyM4PartialDsAspect alg opId zTag ds.texId 1 ds.subMask ((aspects &&& 2) != 0 && ds.hasDepth) fullCov tm
    applyM4PartialDsAspect alg opId sTag ds.texId 2 ds.subMask ((aspects &&& 4) != 0 && ds.hasStencil) fullCov tD

private def applyM4CloseColors {α : Type} (alg : GpuAlgebra α)
    (cols : List (M4ColorAttach × Nat)) (tm dm : Mem α) : Mem α :=
  cols.foldl (fun cur (c, fs) =>
    if fs == 1 then
      fun t a s => if t == c.texId && a == 0 && subMaskHas c.subMask s then tm t 0 s else cur t a s
    else if fs == 3 then
      let m1 : Mem α :=
        if c.resolveTexId == 0 then cur
        else fun t a s =>
          if t == c.resolveTexId && a == 0 && subMaskHas c.subMask s then tm c.texId 0 s
          else cur t a s
      if c.resolveTexId != c.texId then memUpdateSub m1 c.texId 0 c.subMask alg.mkUndef
      else m1
    else if fs == 0 then memUpdateSub cur c.texId 0 c.subMask alg.mkUndef
    else cur) dm

private def applyM4CloseDsAspect {α : Type} (alg : GpuAlgebra α) (tex asp subMask : Nat)
    (enabled : Bool) (fs : Nat) (tm dm : Mem α) : Mem α :=
  if !enabled then dm
  else if fs == 1 then
    fun t a s => if t == tex && a == asp && subMaskHas subMask s then tm t a s else dm t a s
  else if fs == 0 || fs == 3 then memUpdateSub dm tex asp subMask alg.mkUndef
  else dm

private def applyM4CloseDs {α : Type} (alg : GpuAlgebra α)
    (dsRes : Option (M4DsAttach × Nat × Nat)) (tm dm : Mem α) : Mem α :=
  match dsRes with
  | none => dm
  | some (ds, fd, fst) =>
    let d1 := applyM4CloseDsAspect alg ds.texId 1 ds.subMask ds.hasDepth fd tm dm
    applyM4CloseDsAspect alg ds.texId 2 ds.subMask ds.hasStencil fst tm d1

private def m4SlotTex (cols : List M4ColorAttach) (lp : List Nat) (s : Nat) : Nat :=
  let p := getNatAt lp s 255
  if p == 255 then 0
  else match getColorAttachAt cols p with
    | some c => c.texId
    | none => 0

private def m4SlotSub (cols : List M4ColorAttach) (lp : List Nat) (s : Nat) : Nat :=
  let p := getNatAt lp s 255
  if p == 255 then 0
  else match getColorAttachAt cols p with
    | some c => c.subMask
    | none => 0

private def m4ReadVal {α : Type} (cols : List M4ColorAttach) (dsOpt : Option M4DsAttach)
    (tm dm : Mem α) (t a s : Nat) : α :=
  if a == 0 && isAttachedColorSub cols t s then tm t 0 s
  else if isBoundDsSub dsOpt t a s then tm t a s
  else dm t a s

def stepMetal4 {α : Type} (alg : GpuAlgebra α) (subs : List Nat) (st : Metal4State α)
    (op : Metal4Op) : Metal4State α :=
  if st.fault.isSome then st
  else match op with
  | .barrier prodMask consMask deviceVis =>
    let dr' := cStageMapClearBits st.dirtyRead prodMask consMask
    let dw' := if deviceVis then cStageMapClearBits st.dirtyWrite prodMask consMask else st.dirtyWrite
    { st with dirtyWrite := dw', dirtyRead := dr' }
  | .fenceUpdate slot prodMask =>
    let snap : FenceSnap := {
      writes := cStageMapMask st.dirtyWrite prodMask
      reads := cStageMapMask st.dirtyRead prodMask
    }
    let fences' := fun s => if s == slot then snap else st.fences s
    { st with fences := fences' }
  | .fenceWait slot consMask =>
    let snap := st.fences slot
    { st with
      dirtyWrite := cStageMapClearSub st.dirtyWrite snap.writes consMask
      dirtyRead := cStageMapClearSub st.dirtyRead snap.reads consMask }
  | .promoteMemoryless texId =>
    if texId == 0 then st
    else
      { st with
        memorylessIds := listRemoveAll st.memorylessIds texId
        dramMem :=
          memUpdateSub (memUpdateSub (memUpdateSub st.dramMem texId 0 0 alg.mkUndef) texId 1 0 alg.mkUndef)
            texId 2 0 alg.mkUndef }
  | .openPass colors dsOpt initialLp =>
    if st.passOpen then m4Fail st "openPass while pass already open"
    else
      let colIds := colors.map (·.texId)
      if colors.length > 8 then m4Fail st "openPass > 8 color attachments"
      else if colIds.any (· == 0) || colorsOverlap colors then
        m4Fail st "openPass null or overlapping physical color attachment"
      else if !colors.all (fun c => isValidLoadAct c.loadAct && isValidStoreAct c.storeAct) then
        m4Fail st "openPass invalid color load/store action"
      else if colors.any (fun c => c.storeAct == 3 && c.resolveTexId == 0) then
        m4Fail st "openPass MSAA resolve store missing resolveTexId"
      else if !logToPhysValid colors.length initialLp then
        m4Fail st "openPass invalid initial logToPhys"
      else
        let mlIds0 :=
          colors.foldl (fun acc c =>
            if c.isMemoryless && !acc.contains c.texId then c.texId :: acc else acc)
            st.memorylessIds
        let mlIds1 :=
          match dsOpt with
          | some ds =>
            if ds.isMemoryless && ds.texId != 0 && !mlIds0.contains ds.texId then
              ds.texId :: mlIds0
            else mlIds0
          | none => mlIds0
        let colMlBad := colors.any (fun c =>
          (c.isMemoryless || mlIds1.contains c.texId) &&
          (c.loadAct == 1 || c.storeAct == 1))
        let dsMlBad :=
          match dsOpt with
          | none => false
          | some ds =>
            (ds.isMemoryless || mlIds1.contains ds.texId) &&
            ((ds.hasDepth && (ds.dLoad == 1 || ds.dStore == 1 || ds.dStore == 3)) ||
             (ds.hasStencil && (ds.sLoad == 1 || ds.sStore == 1 || ds.sStore == 3)))
        let resolveLoadBad := colors.any (fun c =>
          c.loadAct == 1 && st.msaaResolveOnlyIds.contains c.texId)
        let colHzBad := colors.any (fun c =>
          (c.loadAct == 1 && cStageMapAnySub subs st.dirtyWrite 4 c.texId 0 c.subMask) ||
          (c.storeAct != 0 && (cStageMapAnySub subs st.dirtyWrite 4 c.texId 0 c.subMask ||
                               cStageMapAnySub subs st.dirtyRead 4 c.texId 0 c.subMask)) ||
          (c.storeAct == 3 && c.resolveTexId != c.texId &&
            (cStageMapAnySub subs st.dirtyWrite 4 c.resolveTexId 0 c.subMask ||
             cStageMapAnySub subs st.dirtyRead 4 c.resolveTexId 0 c.subMask)))
        let dsHzBad :=
          match dsOpt with
          | none => false
          | some ds =>
            if ds.texId == 0 then true
            else
              (ds.hasDepth && (!isValidLoadAct ds.dLoad || !isValidStoreAct ds.dStore ||
                (ds.dLoad == 1 && cStageMapAnySub subs st.dirtyWrite 4 ds.texId 1 ds.subMask) ||
                (ds.dStore != 0 && (cStageMapAnySub subs st.dirtyWrite 4 ds.texId 1 ds.subMask ||
                                    cStageMapAnySub subs st.dirtyRead 4 ds.texId 1 ds.subMask)))) ||
              (ds.hasStencil && (!isValidLoadAct ds.sLoad || !isValidStoreAct ds.sStore ||
                (ds.sLoad == 1 && cStageMapAnySub subs st.dirtyWrite 4 ds.texId 2 ds.subMask) ||
                (ds.sStore != 0 && (cStageMapAnySub subs st.dirtyWrite 4 ds.texId 2 ds.subMask ||
                                    cStageMapAnySub subs st.dirtyRead 4 ds.texId 2 ds.subMask))))
        if colMlBad || dsMlBad then m4Fail st "openPass Memoryless Load/Store forbidden"
        else if resolveLoadBad then m4Fail st "openPass Load after MSAA resolve-only discard"
        else if colHzBad then m4Fail st "openPass unsynced color attachment hazard"
        else if dsHzBad then m4Fail st "openPass unsynced DS attachment hazard"
        else
          let tm1 := applyM4OpenColors alg colors st.dramMem st.tileMem
          let tm2 := applyM4OpenDs alg dsOpt st.dramMem tm1
          let dr1 := colors.foldl (fun dr c =>
            if c.loadAct == 1 then cStageMapOrSubAll subs dr c.texId 0 c.subMask 4 else dr) st.dirtyRead
          let dr2 :=
            match dsOpt with
            | none => dr1
            | some ds =>
              let d1 := if ds.hasDepth && ds.dLoad == 1 then cStageMapOrSubAll subs dr1 ds.texId 1 ds.subMask 4 else dr1
              if ds.hasStencil && ds.sLoad == 1 then cStageMapOrSubAll subs d1 ds.texId 2 ds.subMask 4 else d1
          { st with
            tileMem := tm2
            passOpen := true
            physColors := colors
            physDs := dsOpt
            logToPhys := initialLp
            tileReadPhys := []
            memorylessIds := mlIds1
            dirtyRead := dr2
            tileWritten := markOpenTileWritten subs colors dsOpt }
  | .setSubpassMap lp tp =>
    if !st.passOpen then m4Fail st "setSubpassMap outside render pass"
    else if !logToPhysValid st.physColors.length lp then
      m4Fail st "setSubpassMap invalid logToPhys"
    else if !tileReadPhysValid st.physColors.length tp then
      m4Fail st "setSubpassMap invalid tileReadPhys"
    else if isSrgbTileReadPhys st.physColors tp then
      m4Fail st "setSubpassMap tile-read from sRGB color attachment"
    else
      { st with logToPhys := lp, tileReadPhys := tp }
  | .draw opId colorWriteMask writesDepth writesStencil
          fullOverColorMask fullOverDepth fullOverStencil readsDepth readsStencil
          extSampled tileReads hasActiveQuery shaderTileInputs =>
    if !st.passOpen then m4Fail st "draw outside render pass"
    else
      let slotTex := m4SlotTex st.physColors st.logToPhys
      let slotSub := m4SlotSub st.physColors st.logToPhys
      let dsTex := (st.physDs.map (·.texId)).getD 0
      let dsSub := (st.physDs.map (·.subMask)).getD 0
      let missingColor := (List.range 4).any (fun s => hasBit colorWriteMask s && slotTex s == 0)
      let missingDepth := (writesDepth || readsDepth) &&
        !(st.physDs.map (·.hasDepth)).getD false
      let missingStencil := (writesStencil || readsStencil) &&
        !(st.physDs.map (·.hasStencil)).getD false
      let badTile := tileReads.any (fun tid => !isTileReadableTex st.physColors st.tileReadPhys tid)
      let badTileSrgb := isSrgbTileReadInDraw st.physColors st.logToPhys st.tileReadPhys
        tileReads shaderTileInputs
      let badShaderTile :=
        match shaderTileInputs with
        | none => false
        | some sti =>
          !shaderTileBindingsValid st.physColors st.logToPhys st.tileReadPhys
            colorWriteMask tileReads sti
      let badExt := extSampled.any (fun (tid, asp, sm) =>
        tid != 0 &&
        ((st.memorylessIds.contains tid && !st.msaaResolveOnlyIds.contains tid) ||
         cStageMapAnySub subs st.dirtyWrite 4 tid asp sm ||
         stageMapAnySub subs st.tileWritten tid asp sm ||
         (asp == 0 && isAttachedColorSubMask st.physColors tid sm &&
           (!isActiveLogicalColorSubMask st.physColors st.logToPhys tid sm ||
            isWrittenColorSubMask st.physColors st.logToPhys colorWriteMask tid sm ||
            isDontCareColorSubMask st.physColors tid sm)) ||
         isBoundDsSubMask st.physDs tid asp sm))
      if missingColor then m4Fail st "draw writes unmapped color slot"
      else if missingDepth then m4Fail st "draw accesses omitted depth attachment"
      else if missingStencil then m4Fail st "draw accesses omitted stencil attachment"
      else if badTile then m4Fail st "draw tileRead not in active tileReadPhys"
      else if badTileSrgb then m4Fail st "draw tile-read from sRGB color attachment"
      else if badShaderTile then
        m4Fail st "draw shader [[color(k)]] binding mismatch with active colorAttachmentMap"
      else if badExt then m4Fail st "draw external sample alias, memoryless, or unsynced RAW"
      else
        let activeColor := (List.range 4).any (fun s => hasBit colorWriteMask s && slotTex s != 0)
        let activeDepth := writesDepth && dsTex != 0
        let activeStencil := writesStencil && dsTex != 0
        if !activeColor && !activeDepth && !activeStencil && !hasActiveQuery then
          st
        else
          let colorDeps := (List.range 4).filterMap fun s =>
            let t := slotTex s
            if t != 0 && hasBit colorWriteMask s && !hasBit fullOverColorMask s then
              some (t, 0, slotSub s)
            else none
          let depthDeps :=
            if dsTex != 0 && (readsDepth || (writesDepth && !fullOverDepth)) then
              [(dsTex, 1, dsSub)]
            else []
          let stencilDeps :=
            if dsTex != 0 && (readsStencil || (writesStencil && !fullOverStencil)) then
              [(dsTex, 2, dsSub)]
            else []
          let tileDeps :=
            match shaderTileInputs with
            | some sti =>
              sti.filterMap fun (_samp, logSlot) =>
                match getColorAttachAt st.physColors (getNatAt st.logToPhys logSlot 255) with
                | some c => some (c.texId, 0, c.subMask)
                | none => none
            | none =>
              let activeTileCols := st.tileReadPhys.filterMap (getColorAttachAt st.physColors)
              tileReads.map fun t =>
                let sm :=
                  match activeTileCols.find? (fun c => c.texId == t) with
                  | some c => c.subMask
                  | none => 0
                (t, 0, sm)
          let extSet := expandSubDeps subs extSampled
          let deps := canonDeps3 (expandSubDeps subs (extSampled ++ tileDeps ++ colorDeps ++ depthDeps ++ stencilDeps))
          let rv := fun t a s =>
            if extSet.contains (t, a, s) then st.dramMem t a s
            else m4ReadVal st.physColors st.physDs st.tileMem st.dramMem t a s
          let val := alg.mkDraw opId (deps.map fun (t, a, s) => (t, a, s, rv t a s))
          let tm1 := applyDrawColorSlots slotTex slotSub colorWriteMask val (List.range 4) st.tileMem
          let tm2 := applyDrawAspect activeDepth dsTex 1 dsSub val tm1
          let tm3 := applyDrawAspect activeStencil dsTex 2 dsSub val tm2
          let dr' := extSampled.foldl (fun dr (t, a, sm) => cStageMapOrSubAll subs dr t a sm 4) st.dirtyRead
          let tw' := markDrawTileWritten subs st.physColors st.logToPhys dsTex dsSub
                       colorWriteMask activeDepth activeStencil st.tileWritten
          { st with tileMem := tm3, dirtyRead := dr', tileWritten := tw', drawCount := st.drawCount + 1 }
  | .partialClear opId aspects cTag zTag sTag fullCov =>
    if !st.passOpen then m4Fail st "partialClear outside render pass"
    else
      let tm1 :=
        if (aspects &&& 1) != 0 then
          applyM4PartialColors alg opId cTag fullCov st.logToPhys st.physColors (List.range 4) st.tileMem
        else st.tileMem
      let tm2 := applyM4PartialDs alg opId aspects zTag sTag fullCov st.physDs tm1
      let tw' := markPartialTileWritten subs st.physColors st.logToPhys st.physDs aspects st.tileWritten
      { st with tileMem := tm2, tileWritten := tw' }
  | .closePass finalColorStores finalDepthStore finalStencilStore =>
    if !st.passOpen then m4Fail st "closePass while no pass open"
    else
      let resolvedColors := st.physColors.zipIdx.map fun (c, idx) =>
        let fs := if c.storeAct == 2 then getNatAt finalColorStores idx 2 else c.storeAct
        (c, fs)
      let badCol := resolvedColors.any (fun (c, fs) =>
        !isValidStoreAct fs || fs == 2 ||
        (fs == 3 && c.resolveTexId == 0) ||
        ((c.isMemoryless || st.memorylessIds.contains c.texId) && fs == 1))
      let dsRes :=
        st.physDs.map fun ds =>
          let fd := if ds.hasDepth && ds.dStore == 2 then finalDepthStore else ds.dStore
          let fst := if ds.hasStencil && ds.sStore == 2 then finalStencilStore else ds.sStore
          (ds, fd, fst)
      let badDs :=
        match dsRes with
        | none => false
        | some (ds, fd, fst) =>
          (ds.hasDepth && (!isValidStoreAct fd || fd == 2 ||
            ((ds.isMemoryless || st.memorylessIds.contains ds.texId) && (fd == 1 || fd == 3)))) ||
          (ds.hasStencil && (!isValidStoreAct fst || fst == 2 ||
            ((ds.isMemoryless || st.memorylessIds.contains ds.texId) && (fst == 1 || fst == 3))))
      if badCol || badDs then m4Fail st "closePass unresolved StoreActionUnknown or Memoryless store"
      else
        let dm1 := applyM4CloseColors alg resolvedColors st.tileMem st.dramMem
        let dm2 := applyM4CloseDs alg dsRes st.tileMem dm1
        let dw1 := resolvedColors.foldl (fun dw (c, fs) =>
          if fs == 1 then cStageMapOrSubAll subs dw c.texId 0 c.subMask 4
          else if fs == 3 then cStageMapOrSubAll subs dw c.resolveTexId 0 c.subMask 4
          else dw) st.dirtyWrite
        let dw2 :=
          match dsRes with
          | none => dw1
          | some (ds, fd, fst) =>
            let d1 := if ds.hasDepth && (fd == 1 || fd == 3) then cStageMapOrSubAll subs dw1 ds.texId 1 ds.subMask 4 else dw1
            if ds.hasStencil && (fst == 1 || fst == 3) then cStageMapOrSubAll subs d1 ds.texId 2 ds.subMask 4 else d1
        let msaaRO' := resolvedColors.foldl (fun acc (c, fs) =>
          if fs == 3 && c.resolveTexId == c.texId && !acc.contains c.texId then c.texId :: acc
          else if fs == 1 then listRemoveAll acc c.texId
          else acc) st.msaaResolveOnlyIds
        { st with
          dramMem := dm2
          passOpen := false
          physColors := []
          physDs := none
          logToPhys := []
          tileReadPhys := []
          msaaResolveOnlyIds := msaaRO'
          dirtyWrite := dw2
          tileWritten := stageMapEmpty }
  | .computeBlit opId srcTex srcAsp dstTex dstAsp fullOver valTag stageBit ssm dsm =>
    if st.passOpen then m4Fail st "computeBlit inside open render pass"
    else if dstTex == 0 then st
    else if st.memorylessIds.contains dstTex ||
            (srcTex != 0 && st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex) then
      m4Fail st "computeBlit references Memoryless texture"
    else
      let sb := if stageBit == 0 then 1 else stageBit
      if srcTex != 0 && cStageMapAnySub subs st.dirtyWrite sb srcTex srcAsp ssm then
        m4Fail st "computeBlit unsynced RAW hazard on src"
      else if cStageMapAnySub subs st.dirtyWrite sb dstTex dstAsp dsm ||
              cStageMapAnySub subs st.dirtyRead sb dstTex dstAsp dsm then
        m4Fail st "computeBlit unsynced WAW/WAR hazard on dst"
      else
        let dm' := applySurfaceCopySub alg opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag st.dramMem
        let dr' := if srcTex != 0 then cStageMapOrSubAll subs st.dirtyRead srcTex srcAsp ssm sb else st.dirtyRead
        let dw' := cStageMapOrSubAll subs st.dirtyWrite dstTex dstAsp dsm sb
        let mro' := if fullOver then listRemoveAll st.msaaResolveOnlyIds dstTex else st.msaaResolveOnlyIds
        { st with
          dramMem := dm'
          dirtyRead := dr'
          dirtyWrite := dw'
          msaaResolveOnlyIds := mro' }
  | .query opId =>
    { st with obs := st.obs ++ [.query opId st.drawCount] }
  | .readback opId srcTex srcSub srcSubMask =>
    if st.passOpen then m4Fail st "readback inside open render pass"
    else if !subMaskHas srcSubMask srcSub then m4Fail st "readback srcSub outside srcSubMask"
    else if st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex then
      m4Fail st "readback on Memoryless texture"
    else if srcTex != 0 && cStageMapAnySub subs st.dirtyWrite 1 srcTex 0 srcSubMask then
      m4Fail st "readback unsynced RAW hazard"
    else
      { st with obs := st.obs ++ [.readback opId srcTex (st.dramMem srcTex 0 srcSub)] }
  | .present opId srcTex autoDs discardBb discardDs srcSub srcSubMask =>
    if st.passOpen then m4Fail st "present inside open render pass"
    else if !subMaskHas srcSubMask srcSub then m4Fail st "present srcSub outside srcSubMask"
    else if st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex then
      m4Fail st "present on Memoryless texture"
    else if srcTex != 0 &&
            cStageMapAnySub subs st.dirtyWrite 1 srcTex 0 srcSubMask &&
            cStageMapAnySub subs st.dirtyWrite 4 srcTex 0 srcSubMask then
      m4Fail st "present unsynced RAW hazard"
    else
      let obs' := st.obs ++ [.present opId srcTex (st.dramMem srcTex 0 srcSub)]
      { st with dramMem := applyPresentMem alg srcTex autoDs srcSubMask discardBb discardDs st.dramMem, obs := obs' }

def evalMetal4With {α : Type} (alg : GpuAlgebra α) (subs : List Nat) (ops : List Metal4Op)
    (m0 : Mem α) (initMl : List Nat) : Metal4State α :=
  ops.foldl (stepMetal4 alg subs) { dramMem := m0, tileMem := m0, memorylessIds := initMl }

def checkLiveOut (m4 : Metal4State SymMemVal) (d3d9 : D3d9State SymMemVal) :
    List (Nat × Nat × Nat) → Except String Unit
  | [] => .ok ()
  | (t, a, s) :: rest =>
    if m4.dramMem t a s != d3d9.mem t a s then
      .error s!"lowering: liveOut mismatch at tex={t} aspect={a} sub={s}"
    else
      checkLiveOut m4 d3d9 rest

-- ── Hash-Consed Sparse `Std.HashMap` DAG Evaluator & Refinement Proof (`R33`) ──

inductive DagNode where
  | init (texId aspect sub : Nat)
  | undef
  | clear (opId tag : Nat)
  | draw (opId : Nat) (inputs : List (Nat × Nat × Nat × Nat))
  | partialClear (opId tag prev : Nat)
  | surfaceCopy (opId src : Nat) (prevOpt : Option Nat)
  deriving Repr, DecidableEq, BEq, Hashable, Inhabited

def DagNode.children : DagNode → List Nat
  | .init _ _ _ | .undef | .clear _ _ => []
  | .draw _ inputs => inputs.map (fun (_, _, _, v) => v)
  | .partialClear _ _ prev => [prev]
  | .surfaceCopy _ src prevOpt => src :: prevOpt.toList

def dagWf (nodes : Array DagNode) : Prop :=
  ∀ (i : Nat) (nd : DagNode), nodes[i]? = some nd → ∀ c ∈ nd.children, c < i

def dagExtends (a b : Array DagNode) : Prop :=
  a.size ≤ b.size ∧ ∀ i, i < a.size → b[i]? = a[i]?

private theorem dagExtends_refl (a : Array DagNode) : dagExtends a a :=
  ⟨Nat.le_refl _, fun _ _ => rfl⟩

private theorem dagExtends_trans {a b c : Array DagNode}
    (h1 : dagExtends a b) (h2 : dagExtends b c) : dagExtends a c :=
  ⟨Nat.le_trans h1.1 h2.1, fun i hi => by rw [h2.2 i (Nat.lt_of_lt_of_le hi h1.1), h1.2 i hi]⟩

private theorem dagExtends_push (a : Array DagNode) (nd : DagNode) :
    dagExtends a (a.push nd) :=
  ⟨by simp, fun i hi => by rw [Array.getElem?_push_lt hi, Array.getElem?_eq_getElem hi]⟩

def symOfDagNode (f : Nat → SymMemVal) : DagNode → SymMemVal
  | .init t a s => .init t a s
  | .undef => .undef
  | .clear op tag => .clear op tag
  | .draw op inputs => .draw op (inputs.map fun (t, a, s, v) => (t, a, s, f v))
  | .partialClear op tag p => .partialClear op tag (f p)
  | .surfaceCopy op s po => .surfaceCopy op (f s) (po.map f)

def decodeDagAt (nodes : Array DagNode) : Nat → Nat → SymMemVal
  | 0, _ => .undef
  | fuel + 1, id =>
    match nodes[id]? with
    | none => .undef
    | some nd => symOfDagNode (decodeDagAt nodes fuel) nd

def decodeDag (nodes : Array DagNode) (id : Nat) : SymMemVal :=
  decodeDagAt nodes (id + 1) id

private theorem decodeDagAt_fuel_irrel {nodes : Array DagNode} (hwf : dagWf nodes) :
    ∀ id f1 f2, id < f1 → id < f2 → decodeDagAt nodes f1 id = decodeDagAt nodes f2 id := by
  intro id
  induction id using Nat.strongRecOn with
  | _ id ih =>
    intro f1 f2 h1 h2
    cases f1 with
    | zero => omega
    | succ k1 =>
      cases f2 with
      | zero => omega
      | succ k2 =>
        unfold decodeDagAt
        cases hget : nodes[id]? with
        | none => rfl
        | some nd =>
          cases nd with
          | init _ _ _ | undef | clear _ _ => rfl
          | draw op inputs =>
            simp only [symOfDagNode, SymMemVal.draw.injEq, true_and]
            apply List.map_congr_left
            intro x hx
            have hc : x.2.2.2 ∈ (DagNode.draw op inputs).children := List.mem_map.mpr ⟨x, hx, rfl⟩
            have hlt := hwf id _ hget x.2.2.2 hc
            exact congrArg (fun v => (x.1, x.2.1, x.2.2.1, v))
              (ih x.2.2.2 hlt k1 k2 (by omega) (by omega))
          | partialClear op tag p =>
            simp only [symOfDagNode, SymMemVal.partialClear.injEq, true_and]
            have hlt := hwf id _ hget p (by simp [DagNode.children])
            exact ih p hlt k1 k2 (by omega) (by omega)
          | surfaceCopy op s po =>
            simp only [symOfDagNode, SymMemVal.surfaceCopy.injEq, true_and]
            have hsLt := hwf id _ hget s (by simp [DagNode.children])
            refine ⟨ih s hsLt k1 k2 (by omega) (by omega), ?_⟩
            cases po with
            | none => rfl
            | some pv =>
              simp only [Option.map_some, Option.some.injEq]
              have hpLt := hwf id _ hget pv (by simp [DagNode.children])
              exact ih pv hpLt k1 k2 (by omega) (by omega)

private theorem decodeDagAt_ext {a b : Array DagNode} (hwf : dagWf a) (hext : dagExtends a b) :
    ∀ id f, id < a.size → id < f → decodeDagAt b f id = decodeDagAt a f id := by
  intro id
  induction id using Nat.strongRecOn with
  | _ id ih =>
    intro f hsz hf
    cases f with
    | zero => omega
    | succ k =>
      unfold decodeDagAt
      rw [hext.2 id hsz]
      cases hget : a[id]? with
      | none => rfl
      | some nd =>
        cases nd with
        | init _ _ _ | undef | clear _ _ => rfl
        | draw op inputs =>
          simp only [symOfDagNode, SymMemVal.draw.injEq, true_and]
          apply List.map_congr_left
          intro x hx
          have hc : x.2.2.2 ∈ (DagNode.draw op inputs).children := List.mem_map.mpr ⟨x, hx, rfl⟩
          have hlt := hwf id _ hget x.2.2.2 hc
          exact congrArg (fun v => (x.1, x.2.1, x.2.2.1, v))
            (ih x.2.2.2 hlt k (Nat.lt_trans hlt hsz) (by omega))
        | partialClear op tag p =>
          simp only [symOfDagNode, SymMemVal.partialClear.injEq, true_and]
          have hlt := hwf id _ hget p (by simp [DagNode.children])
          exact ih p hlt k (Nat.lt_trans hlt hsz) (by omega)
        | surfaceCopy op s po =>
          simp only [symOfDagNode, SymMemVal.surfaceCopy.injEq, true_and]
          have hsLt := hwf id _ hget s (by simp [DagNode.children])
          refine ⟨ih s hsLt k (Nat.lt_trans hsLt hsz) (by omega), ?_⟩
          cases po with
          | none => rfl
          | some pv =>
            simp only [Option.map_some, Option.some.injEq]
            have hpLt := hwf id _ hget pv (by simp [DagNode.children])
            exact ih pv hpLt k (Nat.lt_trans hpLt hsz) (by omega)

private theorem decodeDag_ext {a b : Array DagNode} (hwf : dagWf a) (hext : dagExtends a b)
    {id : Nat} (hsz : id < a.size) :
    decodeDag b id = decodeDag a id :=
  decodeDagAt_ext hwf hext id (id + 1) hsz (Nat.lt_succ_self id)

private theorem decodeDag_eq_node {nodes : Array DagNode} (hwf : dagWf nodes)
    {id : Nat} {nd : DagNode} (hget : nodes[id]? = some nd) :
    decodeDag nodes id = symOfDagNode (decodeDag nodes) nd := by
  unfold decodeDag decodeDagAt
  rw [hget]
  cases nd with
  | init _ _ _ | undef | clear _ _ => rfl
  | draw op inputs =>
    simp only [symOfDagNode, SymMemVal.draw.injEq, true_and]
    apply List.map_congr_left
    intro x hx
    have hc : x.2.2.2 ∈ (DagNode.draw op inputs).children := List.mem_map.mpr ⟨x, hx, rfl⟩
    have hlt := hwf id _ hget x.2.2.2 hc
    exact congrArg (fun v => (x.1, x.2.1, x.2.2.1, v))
      (decodeDagAt_fuel_irrel hwf x.2.2.2 id (x.2.2.2 + 1) hlt (Nat.lt_succ_self _))
  | partialClear op tag p =>
    simp only [symOfDagNode, SymMemVal.partialClear.injEq, true_and]
    have hlt := hwf id _ hget p (by simp [DagNode.children])
    exact decodeDagAt_fuel_irrel hwf p id (p + 1) hlt (Nat.lt_succ_self _)
  | surfaceCopy op s po =>
    simp only [symOfDagNode, SymMemVal.surfaceCopy.injEq, true_and]
    have hsLt := hwf id _ hget s (by simp [DagNode.children])
    refine ⟨decodeDagAt_fuel_irrel hwf s id (s + 1) hsLt (Nat.lt_succ_self _), ?_⟩
    cases po with
    | none => rfl
    | some pv =>
      simp only [Option.map_some, Option.some.injEq]
      have hpLt := hwf id _ hget pv (by simp [DagNode.children])
      exact decodeDagAt_fuel_irrel hwf pv id (pv + 1) hpLt (Nat.lt_succ_self _)

structure DagStore where
  nodes : Array DagNode := #[]
  rev : Std.HashMap DagNode Nat := {}

def DagStore.intern (st : DagStore) (nd : DagNode) : Nat × DagStore :=
  match st.rev.get? nd with
  | some id =>
    if id < st.nodes.size && (match st.nodes[id]? with | some x => decide (x = nd) | none => false) then (id, st)
    else
      let id' := st.nodes.size
      (id', { nodes := st.nodes.push nd, rev := st.rev.insert nd id' })
  | none =>
    let id' := st.nodes.size
    (id', { nodes := st.nodes.push nd, rev := st.rev.insert nd id' })

private theorem intern_spec (st : DagStore) (nd : DagNode)
    (hwf : dagWf st.nodes) (hc : ∀ c ∈ nd.children, c < st.nodes.size) :
    dagWf (st.intern nd).2.nodes ∧
    dagExtends st.nodes (st.intern nd).2.nodes ∧
    (st.intern nd).1 < (st.intern nd).2.nodes.size ∧
    (st.intern nd).2.nodes[(st.intern nd).1]? = some nd ∧
    decodeDag (st.intern nd).2.nodes (st.intern nd).1 =
      symOfDagNode (decodeDag (st.intern nd).2.nodes) nd := by
  have hPush :
      dagWf (st.nodes.push nd) ∧
      dagExtends st.nodes (st.nodes.push nd) ∧
      st.nodes.size < (st.nodes.push nd).size ∧
      (st.nodes.push nd)[st.nodes.size]? = some nd := by
    refine ⟨?_, dagExtends_push st.nodes nd, by simp, Array.getElem?_push_size⟩
    intro i nd' hget c hcm
    by_cases hi : i < st.nodes.size
    · rw [Array.getElem?_push_lt hi] at hget
      have horig : st.nodes[i]? = some nd' := by rw [Array.getElem?_eq_getElem hi]; exact hget
      exact hwf i nd' horig c hcm
    · have hlt : i < (st.nodes.push nd).size := by
        cases h : (st.nodes.push nd)[i]? with
        | none => rw [h] at hget; cases hget
        | some _ => exact (Array.getElem?_eq_some_iff.mp h).1
      simp only [Array.size_push] at hlt
      have hieq : i = st.nodes.size := by omega
      subst hieq
      rw [Array.getElem?_push_size] at hget
      cases hget
      exact hc c hcm
  unfold DagStore.intern
  cases st.rev.get? nd with
  | none =>
    exact ⟨hPush.1, hPush.2.1, hPush.2.2.1, hPush.2.2.2,
           decodeDag_eq_node hPush.1 hPush.2.2.2⟩
  | some id =>
    dsimp only
    cases hgn : st.nodes[id]? with
    | none =>
      simp only [Bool.and_false, Bool.false_eq_true, ↓reduceIte]
      exact ⟨hPush.1, hPush.2.1, hPush.2.2.1, hPush.2.2.2,
             decodeDag_eq_node hPush.1 hPush.2.2.2⟩
    | some x =>
      by_cases hx : id < st.nodes.size ∧ x = nd
      · rcases hx with ⟨hsz, rfl⟩
        have hbt : (decide (id < st.nodes.size) && decide (x = x)) = true := by simp [hsz]
        rw [hbt]; simp only [↓reduceIte]
        exact ⟨hwf, dagExtends_refl st.nodes, hsz, hgn, decodeDag_eq_node hwf hgn⟩
      · have hbf : (decide (id < st.nodes.size) && decide (x = nd)) = false := by
          by_cases hsz : id < st.nodes.size
          · have hne : x ≠ nd := fun h => hx ⟨hsz, h⟩
            simp [hsz, hne]
          · simp [hsz]
        rw [hbf]; simp only [Bool.false_eq_true, ↓reduceIte]
        exact ⟨hPush.1, hPush.2.1, hPush.2.2.1, hPush.2.2.2,
               decodeDag_eq_node hPush.1 hPush.2.2.2⟩

-- Sparse hash-consed memory: absent entries implicitly equal `symInitMem initUndef`.
abbrev DagMem := Std.HashMap (Nat × Nat × Nat) Nat

def dagMemDecode (initUndef : List (Nat × Nat)) (nodes : Array DagNode) (dm : DagMem)
    (t a s : Nat) : SymMemVal :=
  match dm[(t, a, s)]? with
  | some id => decodeDag nodes id
  | none => symInitMem initUndef t a s

def dagMemGetId (initUndef : List (Nat × Nat)) (dm : DagMem) (ds : DagStore)
    (t a s : Nat) : Nat × DagStore :=
  match dm[(t, a, s)]? with
  | some id => (id, ds)
  | none =>
    if initUndef.contains (t, a) then ds.intern .undef
    else ds.intern (.init t a s)

private def dagMemMatches (initUndef : List (Nat × Nat)) (subs : List Nat)
    (nodes : Array DagNode) (dm : DagMem) (m : Mem SymMemVal) : Prop :=
  ∀ t a s, s ∈ subs →
    (∀ id, dm[(t, a, s)]? = some id → id < nodes.size) ∧
    dagMemDecode initUndef nodes dm t a s = m t a s

private theorem dagMemMatches_empty (initUndef : List (Nat × Nat)) (subs : List Nat)
    (nodes : Array DagNode) :
    dagMemMatches initUndef subs nodes {} (symInitMem initUndef) := by
  intro t a s _
  exact ⟨fun id h => by simp at h, by simp [dagMemDecode]⟩

private theorem dagMemMatches_ext {initUndef : List (Nat × Nat)} {subs : List Nat}
    {a b : Array DagNode} {dm : DagMem} {m : Mem SymMemVal}
    (hwf : dagWf a) (hext : dagExtends a b) (hm : dagMemMatches initUndef subs a dm m) :
    dagMemMatches initUndef subs b dm m := by
  intro t ap s hs
  have ⟨hb, hd⟩ := hm t ap s hs
  refine ⟨fun id hid => Nat.lt_of_lt_of_le (hb id hid) hext.1, ?_⟩
  unfold dagMemDecode at hd ⊢
  cases hget : dm[(t, ap, s)]? with
  | none => simpa [hget] using hd
  | some id =>
    simp only [hget] at hd ⊢
    rw [decodeDag_ext hwf hext (hb id hget), hd]

private theorem dagMemGetId_point_spec {initUndef : List (Nat × Nat)}
    {dm : DagMem} {ds : DagStore} {val : SymMemVal}
    (hwf : dagWf ds.nodes) (t a s : Nat)
    (hBnd : ∀ id, dm[(t, a, s)]? = some id → id < ds.nodes.size)
    (hDec : dagMemDecode initUndef ds.nodes dm t a s = val) :
    dagWf (dagMemGetId initUndef dm ds t a s).2.nodes ∧
    dagExtends ds.nodes (dagMemGetId initUndef dm ds t a s).2.nodes ∧
    (dagMemGetId initUndef dm ds t a s).1 < (dagMemGetId initUndef dm ds t a s).2.nodes.size ∧
    decodeDag (dagMemGetId initUndef dm ds t a s).2.nodes
      (dagMemGetId initUndef dm ds t a s).1 = val := by
  unfold dagMemGetId
  cases hget : dm[(t, a, s)]? with
  | some id =>
    simp only [dagMemDecode, hget] at hDec
    exact ⟨hwf, dagExtends_refl _, hBnd id hget, hDec⟩
  | none =>
    simp only [dagMemDecode, hget] at hDec
    cases hc : initUndef.contains (t, a) with
    | true =>
      simp only [↓reduceIte]
      have hSym : symInitMem initUndef t a s = .undef := by
        unfold symInitMem; simp [List.contains_iff_mem.mp hc]
      have hIS := intern_spec ds .undef hwf (by simp [DagNode.children])
      exact ⟨hIS.1, hIS.2.1, hIS.2.2.1,
             by rw [hIS.2.2.2.2]; simp only [symOfDagNode]; exact hSym.symm.trans hDec⟩
    | false =>
      simp only [Bool.false_eq_true, ↓reduceIte]
      have hSym : symInitMem initUndef t a s = .init t a s := by
        unfold symInitMem
        have hnm : (t, a) ∉ initUndef := fun hm => by rw [List.contains_iff_mem.mpr hm] at hc; cases hc
        simp [hnm]
      have hIS := intern_spec ds (.init t a s) hwf (by simp [DagNode.children])
      exact ⟨hIS.1, hIS.2.1, hIS.2.2.1,
             by rw [hIS.2.2.2.2]; simp only [symOfDagNode]; exact hSym.symm.trans hDec⟩

private theorem dagMemGetId_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dm : DagMem} {ds : DagStore} {m : Mem SymMemVal}
    (hwf : dagWf ds.nodes) (hm : dagMemMatches initUndef subs ds.nodes dm m)
    (t a s : Nat) (hs : s ∈ subs) :
    dagWf (dagMemGetId initUndef dm ds t a s).2.nodes ∧
    dagExtends ds.nodes (dagMemGetId initUndef dm ds t a s).2.nodes ∧
    (dagMemGetId initUndef dm ds t a s).1 < (dagMemGetId initUndef dm ds t a s).2.nodes.size ∧
    decodeDag (dagMemGetId initUndef dm ds t a s).2.nodes
      (dagMemGetId initUndef dm ds t a s).1 = m t a s :=
  dagMemGetId_point_spec hwf t a s (hm t a s hs).1 (hm t a s hs).2

private theorem triple_beq_symm (t a s x y z : Nat) :
    ((t, a, s) == (x, y, z)) = (x == t && y == a && z == s) := by
  apply Bool.eq_iff_iff.mpr
  simp only [Bool.and_eq_true, beq_iff_eq, Prod.mk.injEq]
  exact ⟨fun ⟨h1, h2, h3⟩ => ⟨⟨h1.symm, h2.symm⟩, h3.symm⟩,
         fun ⟨⟨h1, h2⟩, h3⟩ => ⟨h1.symm, h2.symm, h3.symm⟩⟩

private theorem dagMemInsert_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {nodes : Array DagNode} {dm : DagMem} {m : Mem SymMemVal}
    (hm : dagMemMatches initUndef subs nodes dm m)
    (t a s val : Nat) (symVal : SymMemVal)
    (hsz : val < nodes.size) (hval : decodeDag nodes val = symVal) :
    dagMemMatches initUndef subs nodes (dm.insert (t, a, s) val)
      (fun x y z => if x == t && y == a && z == s then symVal else m x y z) := by
  intro x y z hz
  have hIns : (dm.insert (t, a, s) val)[(x, y, z)]? =
      if ((t, a, s) == (x, y, z)) = true then some val else dm[(x, y, z)]? :=
    Std.HashMap.getElem?_insert
  refine ⟨fun id hid => ?_, ?_⟩
  · rw [hIns, triple_beq_symm] at hid
    cases hk : (x == t && y == a && z == s) with
    | true => simp [hk] at hid; subst hid; exact hsz
    | false => simp [hk] at hid; exact (hm x y z hz).1 id hid
  · unfold dagMemDecode
    rw [hIns, triple_beq_symm]
    cases hk : (x == t && y == a && z == s) with
    | true => simp [hk, hval]
    | false =>
      simp only [hk, Bool.false_eq_true, ↓reduceIte]
      exact (hm x y z hz).2

private def dagMemUpdateSub (subs : List Nat) (dm : DagMem) (tex asp subMask val : Nat) : DagMem :=
  subs.foldl (fun cur s => if subMaskHas subMask s then cur.insert (tex, asp, s) val else cur) dm

private theorem dagMemUpdateSub_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {nodes : Array DagNode} {dm : DagMem} {m : Mem SymMemVal}
    (hm : dagMemMatches initUndef subs nodes dm m)
    (tex asp subMask val : Nat) (symVal : SymMemVal)
    (hsz : val < nodes.size) (hval : decodeDag nodes val = symVal) :
    dagMemMatches initUndef subs nodes (dagMemUpdateSub subs dm tex asp subMask val)
      (memUpdateSub m tex asp subMask symVal) := by
  have hAux : ∀ (xs : List Nat) (cur : DagMem) (cm : Mem SymMemVal),
      dagMemMatches initUndef subs nodes cur cm →
      dagMemMatches initUndef subs nodes
        (xs.foldl (fun c s => if subMaskHas subMask s then c.insert (tex, asp, s) val else c) cur)
        (fun t a s =>
          if t == tex && a == asp && subMaskHas subMask s && xs.contains s then symVal else cm t a s) := by
    intro xs
    induction xs with
    | nil =>
      intro cur cm hcm t a s hs; simpa using hcm t a s hs
    | cons x xs ih =>
      intro cur cm hcm
      simp only [List.foldl_cons]
      cases hx : subMaskHas subMask x with
      | true =>
        simp only [↓reduceIte]
        have hstep := dagMemInsert_spec hcm tex asp x val symVal hsz hval
        have hrest := ih _ _ hstep
        intro t a s hs
        have ⟨hb, hd⟩ := hrest t a s hs
        refine ⟨hb, hd.trans ?_⟩
        by_cases h1 : t = tex <;> by_cases h2 : a = asp <;> by_cases h3 : s = x <;>
          cases hs' : subMaskHas subMask s <;> cases hm' : xs.contains s <;> simp_all
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        have hrest := ih cur cm hcm
        intro t a s hs
        have ⟨hb, hd⟩ := hrest t a s hs
        refine ⟨hb, hd.trans ?_⟩
        by_cases h1 : t = tex <;> by_cases h2 : a = asp <;> by_cases h3 : s = x <;>
          cases hs' : subMaskHas subMask s <;> cases hm' : xs.contains s <;> simp_all
  have hDone := hAux subs dm m hm
  intro t a s hs
  have ⟨hb, hd⟩ := hDone t a s hs
  refine ⟨hb, hd.trans ?_⟩
  by_cases h1 : t = tex <;> by_cases h2 : a = asp <;> cases hs' : subMaskHas subMask s <;>
    simp [memUpdateSub, h1, h2, hs', hs]

private def dagMemMapSub (initUndef : List (Nat × Nat)) (subs : List Nat)
    (dm : DagMem) (ds : DagStore) (tex asp subMask op tag : Nat) : DagMem × DagStore :=
  let res := subs.foldl (fun (acc, s0) s =>
    if subMaskHas subMask s then
      let (prev, s1) := dagMemGetId initUndef dm s0 tex asp s
      let (nid, s2) := s1.intern (.partialClear op tag prev)
      ((s, nid) :: acc, s2)
    else (acc, s0)) ([], ds)
  (res.1.foldl (fun cur (s, nid) => cur.insert (tex, asp, s) nid) dm, res.2)

private theorem dagMemApplyPairs_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {nodes : Array DagNode} {dm : DagMem} {m : Mem SymMemVal}
    (hm : dagMemMatches initUndef subs nodes dm m)
    (dstTex dstAsp : Nat) (fVal : Nat → SymMemVal) (ps : List (Nat × Nat))
    (hPs : ∀ p ∈ ps, p.2 < nodes.size ∧ decodeDag nodes p.2 = fVal p.1)
    (hNd : (ps.map Prod.fst).Nodup) :
    dagMemMatches initUndef subs nodes
      (ps.foldl (fun cur (s, nid) => cur.insert (dstTex, dstAsp, s) nid) dm)
      (fun t a s => if t == dstTex && a == dstAsp && s ∈ ps.map Prod.fst then fVal s else m t a s) := by
  induction ps generalizing dm m with
  | nil => intro t a s hs; simpa using hm t a s hs
  | cons p ps ih =>
    rcases p with ⟨px, pnid⟩
    rw [List.map_cons, List.nodup_cons] at hNd
    have ⟨hLt, hDec⟩ := hPs (px, pnid) (List.mem_cons_self ..)
    have hstep := dagMemInsert_spec hm dstTex dstAsp px pnid (fVal px) hLt hDec
    have hrest := ih hstep (fun q hq => hPs q (List.mem_cons_of_mem _ hq)) hNd.2
    intro t a s hs
    have ⟨hb, hd⟩ := hrest t a s hs
    refine ⟨hb, hd.trans ?_⟩
    by_cases h1 : t = dstTex <;> by_cases h2 : a = dstAsp <;>
      by_cases h3 : s = px <;> by_cases hm' : s ∈ ps.map Prod.fst <;> simp_all

private theorem dagMemMapSub_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dm : DagMem} {m : Mem SymMemVal} {ds : DagStore}
    (hwf : dagWf ds.nodes) (hm : dagMemMatches initUndef subs ds.nodes dm m)
    (hsNd : subs.Nodup) (tex asp subMask op tag : Nat) :
    dagWf (dagMemMapSub initUndef subs dm ds tex asp subMask op tag).2.nodes ∧
    dagExtends ds.nodes (dagMemMapSub initUndef subs dm ds tex asp subMask op tag).2.nodes ∧
    dagMemMatches initUndef subs (dagMemMapSub initUndef subs dm ds tex asp subMask op tag).2.nodes
      (dagMemMapSub initUndef subs dm ds tex asp subMask op tag).1
      (memMapSub m tex asp subMask (symAlgebra.mkPartialClear op tag)) := by
  let stepFn : (List (Nat × Nat) × DagStore) → Nat → (List (Nat × Nat) × DagStore) :=
    fun (a, s0) s =>
      if subMaskHas subMask s then
        let (prev, s1) := dagMemGetId initUndef dm s0 tex asp s
        let (nid, s2) := s1.intern (.partialClear op tag prev)
        ((s, nid) :: a, s2)
      else (a, s0)
  have hBuild : ∀ (xs : List Nat) (acc : List (Nat × Nat)) (sa : DagStore),
      xs ⊆ subs → xs.Nodup → (acc.map Prod.fst).Nodup → (∀ p ∈ acc, p.1 ∉ xs) →
      dagWf sa.nodes → dagExtends ds.nodes sa.nodes →
      (∀ p ∈ acc, p.2 < sa.nodes.size ∧
        decodeDag sa.nodes p.2 = symAlgebra.mkPartialClear op tag (m tex asp p.1)) →
      dagWf (xs.foldl stepFn (acc, sa)).2.nodes ∧
      dagExtends sa.nodes (xs.foldl stepFn (acc, sa)).2.nodes ∧
      ((xs.foldl stepFn (acc, sa)).1.map Prod.fst).Nodup ∧
      (∀ p ∈ (xs.foldl stepFn (acc, sa)).1, p.2 < (xs.foldl stepFn (acc, sa)).2.nodes.size ∧
        decodeDag (xs.foldl stepFn (acc, sa)).2.nodes p.2 =
          symAlgebra.mkPartialClear op tag (m tex asp p.1)) ∧
      (∀ s, s ∈ (xs.foldl stepFn (acc, sa)).1.map Prod.fst ↔
        s ∈ acc.map Prod.fst ∨ (s ∈ xs ∧ subMaskHas subMask s = true)) := by
    intro xs
    induction xs with
    | nil =>
      intro acc sa _ _ hnd _ hws _ hacc
      exact ⟨hws, dagExtends_refl _, hnd, hacc, fun _ => by simp⟩
    | cons x xs ih =>
      intro acc sa hsub hxsNd haccNd hdisj hws hext0 hacc
      rw [List.nodup_cons] at hxsNd
      have hxSub : x ∈ subs := hsub (List.mem_cons_self ..)
      have hxsSub : xs ⊆ subs := fun y hy => hsub (List.mem_cons_of_mem _ hy)
      have hdisj' : ∀ p ∈ acc, p.1 ∉ xs := fun p hp hm' => hdisj p hp (List.mem_cons_of_mem _ hm')
      simp only [List.foldl_cons]
      cases hx : subMaskHas subMask x with
      | false =>
        have hstepEq : stepFn (acc, sa) x = (acc, sa) := by simp [stepFn, hx]
        rw [hstepEq]
        have hR := ih acc sa hxsSub hxsNd.2 haccNd hdisj' hws hext0 hacc
        refine ⟨hR.1, hR.2.1, hR.2.2.1, hR.2.2.2.1, fun s => ?_⟩
        rw [hR.2.2.2.2 s]; simp only [List.mem_cons]
        constructor
        · rintro (ha | ⟨hs', hsm⟩); exact Or.inl ha; exact Or.inr ⟨Or.inr hs', hsm⟩
        · rintro (ha | ⟨rfl | hs', hsm⟩)
          · exact Or.inl ha
          · simp [hx] at hsm
          · exact Or.inr ⟨hs', hsm⟩
      | true =>
        have hmA := dagMemMatches_ext hwf hext0 hm
        have hGet := dagMemGetId_spec hws hmA tex asp x hxSub
        have hInt := intern_spec (dagMemGetId initUndef dm sa tex asp x).2
          (.partialClear op tag (dagMemGetId initUndef dm sa tex asp x).1) hGet.1
          (by intro c hc; simp [DagNode.children] at hc; subst hc; exact hGet.2.2.1)
        let prev := (dagMemGetId initUndef dm sa tex asp x).1
        let s1 := (dagMemGetId initUndef dm sa tex asp x).2
        let nid := (s1.intern (.partialClear op tag prev)).1
        let s2 := (s1.intern (.partialClear op tag prev)).2
        have hstepEq : stepFn (acc, sa) x = ((x, nid) :: acc, s2) := by
          simp [stepFn, hx, prev, s1, nid, s2]
        rw [hstepEq]
        have he12 := dagExtends_trans hGet.2.1 hInt.2.1
        have hxNot : x ∉ acc.map Prod.fst := by
          intro hmem; rcases List.mem_map.mp hmem with ⟨p, hp, hpx⟩
          exact hdisj p hp (hpx ▸ List.mem_cons_self ..)
        have hR := ih ((x, nid) :: acc) s2 hxsSub hxsNd.2
          (by simp only [List.map_cons, List.nodup_cons]; exact ⟨hxNot, haccNd⟩)
          (fun p hp => by
            rcases List.mem_cons.mp hp with rfl | htl
            · exact hxsNd.1
            · exact hdisj' p htl)
          hInt.1 (dagExtends_trans hext0 he12)
          (fun p hp => by
            rcases List.mem_cons.mp hp with rfl | htl
            · refine ⟨hInt.2.2.1, ?_⟩
              rw [hInt.2.2.2.2]; dsimp only [symOfDagNode, symAlgebra]
              rw [decodeDag_ext hGet.1 hInt.2.1 hGet.2.2.1, hGet.2.2.2]
            · have ⟨hl, hd⟩ := hacc p htl
              exact ⟨Nat.lt_of_lt_of_le hl he12.1, by rw [decodeDag_ext hws he12 hl, hd]⟩)
        refine ⟨hR.1, dagExtends_trans he12 hR.2.1, hR.2.2.1, hR.2.2.2.1, fun s => ?_⟩
        rw [hR.2.2.2.2 s]; simp only [List.map_cons, List.mem_cons]
        constructor
        · rintro ((rfl | ha) | ⟨hs', hsm⟩)
          · exact Or.inr ⟨Or.inl rfl, hx⟩
          · exact Or.inl ha
          · exact Or.inr ⟨Or.inr hs', hsm⟩
        · rintro (ha | ⟨rfl | hs', hsm⟩)
          · exact Or.inl (Or.inr ha)
          · exact Or.inl (Or.inl rfl)
          · exact Or.inr ⟨hs', hsm⟩
  have hRes := hBuild subs [] ds (fun _ h => h) hsNd (by simp) (by intro p hp; cases hp)
    hwf (dagExtends_refl _) (by intro p hp; cases hp)
  have hm1 := dagMemMatches_ext hwf hRes.2.1 hm
  have hAp := dagMemApplyPairs_spec hm1 tex asp
    (fun s => symAlgebra.mkPartialClear op tag (m tex asp s))
    (subs.foldl stepFn ([], ds)).1 hRes.2.2.2.1 hRes.2.2.1
  unfold dagMemMapSub
  change dagWf (subs.foldl stepFn ([], ds)).2.nodes ∧
    dagExtends ds.nodes (subs.foldl stepFn ([], ds)).2.nodes ∧
    dagMemMatches initUndef subs (subs.foldl stepFn ([], ds)).2.nodes
      ((subs.foldl stepFn ([], ds)).1.foldl (fun cur (s, nid) => cur.insert (tex, asp, s) nid) dm)
      (memMapSub m tex asp subMask (symAlgebra.mkPartialClear op tag))
  refine ⟨hRes.1, hRes.2.1, fun t a s hs => ?_⟩
  have ⟨hb, hd⟩ := hAp t a s hs
  refine ⟨hb, hd.trans ?_⟩
  have hiff : s ∈ (subs.foldl stepFn ([], ds)).1.map Prod.fst ↔ subMaskHas subMask s = true := by
    have hcov := hRes.2.2.2.2 s
    simp only [List.map_nil, List.not_mem_nil, false_or, hs, true_and] at hcov
    exact hcov
  by_cases h1 : t = tex <;> by_cases h2 : a = asp <;>
    cases hsm : subMaskHas subMask s <;> by_cases hm' : s ∈ (subs.foldl stepFn ([], ds)).1.map Prod.fst <;>
    simp_all [memMapSub]

private def dagMemCopySub (initUndef : List (Nat × Nat)) (subs : List Nat)
    (dm : DagMem) (ds : DagStore)
    (opId srcTex srcAsp srcSubMask dstTex dstAsp dstSubMask : Nat)
    (fullOver : Bool) (valTag : Nat) : DagMem × DagStore :=
  if srcTex == 0 then
    let (cid, ds') := ds.intern (.clear opId valTag)
    (dagMemUpdateSub subs dm dstTex dstAsp dstSubMask cid, ds')
  else
    let srcIsWhole := (srcSubMask == 0)
    let res := subs.foldl (fun (acc, s0) s =>
      if subMaskHas dstSubMask s then
        let (srcVal, s1) := dagMemGetId initUndef dm s0 srcTex srcAsp
                              (if srcIsWhole then s else firstSubBit srcSubMask)
        let (prevOpt, s2) :=
          if fullOver then (none, s1)
          else
            let (pv, s2') := dagMemGetId initUndef dm s1 dstTex dstAsp s
            (some pv, s2')
        let (nid, s3) := s2.intern (.surfaceCopy opId srcVal prevOpt)
        ((s, nid) :: acc, s3)
      else (acc, s0)) ([], ds)
    (res.1.foldl (fun cur (s, nid) => cur.insert (dstTex, dstAsp, s) nid) dm, res.2)

private theorem dagMemCopySub_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dm : DagMem} {m : Mem SymMemVal} {ds : DagStore}
    (hwf : dagWf ds.nodes) (hm : dagMemMatches initUndef subs ds.nodes dm m)
    (hsNd : subs.Nodup)
    (opId srcTex srcAsp ssm dstTex dstAsp dsm : Nat) (fullOver : Bool) (valTag : Nat)
    (hfirst : ssm ≠ 0 → firstSubBit ssm ∈ subs) :
    dagWf (dagMemCopySub initUndef subs dm ds opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag).2.nodes ∧
    dagExtends ds.nodes
      (dagMemCopySub initUndef subs dm ds opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag).2.nodes ∧
    dagMemMatches initUndef subs
      (dagMemCopySub initUndef subs dm ds opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag).2.nodes
      (dagMemCopySub initUndef subs dm ds opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag).1
      (applySurfaceCopySub symAlgebra opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag m) := by
  unfold dagMemCopySub applySurfaceCopySub
  cases hst0 : (srcTex == 0) with
  | true =>
    dsimp only
    have hIS := intern_spec ds (.clear opId valTag) hwf (by simp [DagNode.children])
    have hm1 := dagMemMatches_ext hwf hIS.2.1 hm
    exact ⟨hIS.1, hIS.2.1, dagMemUpdateSub_spec hm1 dstTex dstAsp dsm
      (ds.intern (.clear opId valTag)).1 (symAlgebra.mkClear opId valTag)
      hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)⟩
  | false =>
    dsimp only
    let fVal : Nat → SymMemVal := fun s =>
      symAlgebra.mkSurfaceCopy opId
        (m srcTex srcAsp (if ssm == 0 then s else firstSubBit ssm))
        (if fullOver then none else some (m dstTex dstAsp s))
    let stepFn : (List (Nat × Nat) × DagStore) → Nat → (List (Nat × Nat) × DagStore) :=
      fun (a, s0) s =>
        if subMaskHas dsm s then
          let (srcVal, s1) := dagMemGetId initUndef dm s0 srcTex srcAsp
                                (if ssm == 0 then s else firstSubBit ssm)
          let (prevOpt, s2) :=
            if fullOver then (none, s1)
            else
              let (pv, s2') := dagMemGetId initUndef dm s1 dstTex dstAsp s
              (some pv, s2')
          let (nid, s3) := s2.intern (.surfaceCopy opId srcVal prevOpt)
          ((s, nid) :: a, s3)
        else (a, s0)
    have hBuild : ∀ (xs : List Nat) (acc : List (Nat × Nat)) (sa : DagStore),
        xs ⊆ subs → xs.Nodup → (acc.map Prod.fst).Nodup → (∀ p ∈ acc, p.1 ∉ xs) →
        dagWf sa.nodes → dagExtends ds.nodes sa.nodes →
        (∀ p ∈ acc, p.2 < sa.nodes.size ∧ decodeDag sa.nodes p.2 = fVal p.1) →
        dagWf (xs.foldl stepFn (acc, sa)).2.nodes ∧
        dagExtends sa.nodes (xs.foldl stepFn (acc, sa)).2.nodes ∧
        ((xs.foldl stepFn (acc, sa)).1.map Prod.fst).Nodup ∧
        (∀ p ∈ (xs.foldl stepFn (acc, sa)).1,
          p.2 < (xs.foldl stepFn (acc, sa)).2.nodes.size ∧
          decodeDag (xs.foldl stepFn (acc, sa)).2.nodes p.2 = fVal p.1) ∧
        (∀ s, s ∈ (xs.foldl stepFn (acc, sa)).1.map Prod.fst ↔
          s ∈ acc.map Prod.fst ∨ (s ∈ xs ∧ subMaskHas dsm s = true)) := by
      intro xs
      induction xs with
      | nil =>
        intro acc sa _ _ hnd _ hws _ hacc
        exact ⟨hws, dagExtends_refl _, hnd, hacc, fun _ => by simp⟩
      | cons x xs ih =>
        intro acc sa hsub hxsNd haccNd hdisj hws hext0 hacc
        rw [List.nodup_cons] at hxsNd
        have hxSub : x ∈ subs := hsub (List.mem_cons_self ..)
        have hxsSub : xs ⊆ subs := fun y hy => hsub (List.mem_cons_of_mem _ hy)
        have hdisj' : ∀ p ∈ acc, p.1 ∉ xs := fun p hp hm' => hdisj p hp (List.mem_cons_of_mem _ hm')
        simp only [List.foldl_cons]
        cases hx : subMaskHas dsm x with
        | false =>
          have hstepEq : stepFn (acc, sa) x = (acc, sa) := by simp [stepFn, hx]
          rw [hstepEq]
          have hR := ih acc sa hxsSub hxsNd.2 haccNd hdisj' hws hext0 hacc
          refine ⟨hR.1, hR.2.1, hR.2.2.1, hR.2.2.2.1, fun s => ?_⟩
          rw [hR.2.2.2.2 s]; simp only [List.mem_cons]
          constructor
          · rintro (ha | ⟨hs', hsm⟩); exact Or.inl ha; exact Or.inr ⟨Or.inr hs', hsm⟩
          · rintro (ha | ⟨rfl | hs', hsm⟩)
            · exact Or.inl ha
            · simp [hx] at hsm
            · exact Or.inr ⟨hs', hsm⟩
        | true =>
          have hsrcS : (if ssm == 0 then x else firstSubBit ssm) ∈ subs := by
            cases h0 : (ssm == 0) with
            | true => exact hxSub
            | false => exact hfirst (fun hz => by simp [hz] at h0)
          have hmA := dagMemMatches_ext hwf hext0 hm
          have hG1 := dagMemGetId_spec hws hmA srcTex srcAsp _ hsrcS
          let sv := (dagMemGetId initUndef dm sa srcTex srcAsp (if ssm == 0 then x else firstSubBit ssm)).1
          let s1 := (dagMemGetId initUndef dm sa srcTex srcAsp (if ssm == 0 then x else firstSubBit ssm)).2
          let pPair : Option Nat × DagStore :=
            if fullOver then (none, s1)
            else
              let (pv, s2') := dagMemGetId initUndef dm s1 dstTex dstAsp x
              (some pv, s2')
          have hPrev : dagWf pPair.2.nodes ∧ dagExtends s1.nodes pPair.2.nodes ∧
              (∀ c ∈ pPair.1.toList, c < pPair.2.nodes.size) ∧
              pPair.1.map (decodeDag pPair.2.nodes) =
                (if fullOver then none else some (m dstTex dstAsp x)) := by
            dsimp only [pPair]
            cases fullOver with
            | true => exact ⟨hG1.1, dagExtends_refl _, by simp, rfl⟩
            | false =>
              have hm1 := dagMemMatches_ext hws hG1.2.1 hmA
              have hG2 := dagMemGetId_spec hG1.1 hm1 dstTex dstAsp x hxSub
              exact ⟨hG2.1, hG2.2.1, fun c hc => by simp at hc; subst hc; exact hG2.2.2.1,
                     by simp only [Bool.false_eq_true, ↓reduceIte, Option.map_some, Option.some.injEq]; exact hG2.2.2.2⟩
          have hInt := intern_spec pPair.2 (.surfaceCopy opId sv pPair.1) hPrev.1
            (fun c hc => by
              simp only [DagNode.children, List.mem_cons] at hc
              rcases hc with rfl | hpl
              · exact Nat.lt_of_lt_of_le hG1.2.2.1 hPrev.2.1.1
              · exact hPrev.2.2.1 c hpl)
          let nid := (pPair.2.intern (.surfaceCopy opId sv pPair.1)).1
          let s3 := (pPair.2.intern (.surfaceCopy opId sv pPair.1)).2
          have hstepEq : stepFn (acc, sa) x = ((x, nid) :: acc, s3) := by
            simp [stepFn, hx, sv, s1, pPair, nid, s3]
          rw [hstepEq]
          have he13 := dagExtends_trans hG1.2.1 (dagExtends_trans hPrev.2.1 hInt.2.1)
          have hxNot : x ∉ acc.map Prod.fst := by
            intro hmem; rcases List.mem_map.mp hmem with ⟨p, hp, hpx⟩
            exact hdisj p hp (hpx ▸ List.mem_cons_self ..)
          have hR := ih ((x, nid) :: acc) s3 hxsSub hxsNd.2
            (by simp only [List.map_cons, List.nodup_cons]; exact ⟨hxNot, haccNd⟩)
            (fun p hp => by
              rcases List.mem_cons.mp hp with rfl | htl
              · exact hxsNd.1
              · exact hdisj' p htl)
            hInt.1 (dagExtends_trans hext0 he13)
            (fun p hp => by
              rcases List.mem_cons.mp hp with rfl | htl
              · refine ⟨hInt.2.2.1, ?_⟩
                rw [hInt.2.2.2.2]; dsimp only [symOfDagNode, fVal, symAlgebra]
                congr 1
                · rw [decodeDag_ext hPrev.1 hInt.2.1 (Nat.lt_of_lt_of_le hG1.2.2.1 hPrev.2.1.1),
                      decodeDag_ext hG1.1 hPrev.2.1 hG1.2.2.1, hG1.2.2.2]
                · rw [← hPrev.2.2.2]
                  cases hpo : pPair.1 with
                  | none => rfl
                  | some pv =>
                    simp only [Option.map_some, Option.some.injEq]
                    have hpvLt : pv < pPair.2.nodes.size := hPrev.2.2.1 pv (by simp [hpo])
                    have hEx := decodeDag_ext hPrev.1 hInt.2.1 hpvLt
                    simpa [hpo] using hEx
              · have ⟨hl, hd⟩ := hacc p htl
                exact ⟨Nat.lt_of_lt_of_le hl he13.1, by rw [decodeDag_ext hws he13 hl, hd]⟩)
          refine ⟨hR.1, dagExtends_trans he13 hR.2.1, hR.2.2.1, hR.2.2.2.1, fun s => ?_⟩
          rw [hR.2.2.2.2 s]; simp only [List.map_cons, List.mem_cons]
          constructor
          · rintro ((rfl | ha) | ⟨hs', hsm⟩)
            · exact Or.inr ⟨Or.inl rfl, hx⟩
            · exact Or.inl ha
            · exact Or.inr ⟨Or.inr hs', hsm⟩
          · rintro (ha | ⟨rfl | hs', hsm⟩)
            · exact Or.inl (Or.inr ha)
            · exact Or.inl (Or.inl rfl)
            · exact Or.inr ⟨hs', hsm⟩
    have hRes := hBuild subs [] ds (fun _ h => h) hsNd (by simp) (by intro p hp; cases hp)
      hwf (dagExtends_refl _) (by intro p hp; cases hp)
    have hm1 := dagMemMatches_ext hwf hRes.2.1 hm
    have hAp := dagMemApplyPairs_spec hm1 dstTex dstAsp fVal
      (subs.foldl stepFn ([], ds)).1 hRes.2.2.2.1 hRes.2.2.1
    change dagWf (subs.foldl stepFn ([], ds)).2.nodes ∧
      dagExtends ds.nodes (subs.foldl stepFn ([], ds)).2.nodes ∧
      dagMemMatches initUndef subs (subs.foldl stepFn ([], ds)).2.nodes
        ((subs.foldl stepFn ([], ds)).1.foldl (fun cur (s, nid) => cur.insert (dstTex, dstAsp, s) nid) dm)
        (fun t a s =>
          if t == dstTex && a == dstAsp && subMaskHas dsm s then
            symAlgebra.mkSurfaceCopy opId
              (m srcTex srcAsp (if ssm == 0 then s else firstSubBit ssm))
              (if fullOver then none else some (m dstTex dstAsp s))
          else m t a s)
    refine ⟨hRes.1, hRes.2.1, fun t a s hs => ?_⟩
    have ⟨hb, hd⟩ := hAp t a s hs
    refine ⟨hb, hd.trans ?_⟩
    have hiff : s ∈ (subs.foldl stepFn ([], ds)).1.map Prod.fst ↔ subMaskHas dsm s = true := by
      have hcov := hRes.2.2.2.2 s
      simp only [List.map_nil, List.not_mem_nil, false_or, hs, true_and] at hcov
      exact hcov
    by_cases h1 : t = dstTex <;> by_cases h2 : a = dstAsp <;>
      cases hsm : subMaskHas dsm s <;> by_cases hm' : s ∈ (subs.foldl stepFn ([], ds)).1.map Prod.fst <;>
      simp_all [fVal]

private def dagCopyTexFromMem (initUndef : List (Nat × Nat)) (subs : List Nat)
    (src dst : DagMem) (ds : DagStore) (srcTex dstTex asp subMask : Nat) : DagMem × DagStore :=
  subs.foldl (fun (cur, s0) s =>
    if subMaskHas subMask s then
      let (id, s1) := dagMemGetId initUndef src s0 srcTex asp s
      (cur.insert (dstTex, asp, s) id, s1)
    else (cur, s0)) (dst, ds)

private theorem dagCopyTexFromMem_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {src dst : DagMem} {mSrc mDst : Mem SymMemVal} {ds : DagStore}
    (hwf : dagWf ds.nodes)
    (hSrc : dagMemMatches initUndef subs ds.nodes src mSrc)
    (hDst : dagMemMatches initUndef subs ds.nodes dst mDst)
    (srcTex dstTex asp subMask : Nat) :
    dagWf (dagCopyTexFromMem initUndef subs src dst ds srcTex dstTex asp subMask).2.nodes ∧
    dagExtends ds.nodes (dagCopyTexFromMem initUndef subs src dst ds srcTex dstTex asp subMask).2.nodes ∧
    dagMemMatches initUndef subs
      (dagCopyTexFromMem initUndef subs src dst ds srcTex dstTex asp subMask).2.nodes
      (dagCopyTexFromMem initUndef subs src dst ds srcTex dstTex asp subMask).1
      (fun t a s =>
        if t == dstTex && a == asp && subMaskHas subMask s then mSrc srcTex asp s else mDst t a s) := by
  let stepFn : (DagMem × DagStore) → Nat → (DagMem × DagStore) :=
    fun (c, s0) s =>
      if subMaskHas subMask s then
        let (id, s1) := dagMemGetId initUndef src s0 srcTex asp s
        (c.insert (dstTex, asp, s) id, s1)
      else (c, s0)
  have hAux : ∀ (xs : List Nat) (cur : DagMem) (sa : DagStore) (cm : Mem SymMemVal),
      xs ⊆ subs → dagWf sa.nodes → dagExtends ds.nodes sa.nodes →
      dagMemMatches initUndef subs sa.nodes cur cm →
      dagWf (xs.foldl stepFn (cur, sa)).2.nodes ∧
      dagExtends sa.nodes (xs.foldl stepFn (cur, sa)).2.nodes ∧
      dagMemMatches initUndef subs (xs.foldl stepFn (cur, sa)).2.nodes
        (xs.foldl stepFn (cur, sa)).1
        (fun t a s =>
          if t == dstTex && a == asp && subMaskHas subMask s && xs.contains s then mSrc srcTex asp s
          else cm t a s) := by
    intro xs
    induction xs with
    | nil =>
      intro cur sa cm _ hwa _ hcm
      exact ⟨hwa, dagExtends_refl _, fun t a s hs => by simpa using hcm t a s hs⟩
    | cons x xs ih =>
      intro cur sa cm hsub hwa hext0 hcm
      have hxSub : x ∈ subs := hsub (List.mem_cons_self ..)
      have hxsSub : xs ⊆ subs := fun y hy => hsub (List.mem_cons_of_mem _ hy)
      simp only [List.foldl_cons]
      cases hx : subMaskHas subMask x with
      | false =>
        have hstepEq : stepFn (cur, sa) x = (cur, sa) := by simp [stepFn, hx]
        rw [hstepEq]
        have hR := ih cur sa cm hxsSub hwa hext0 hcm
        refine ⟨hR.1, hR.2.1, fun t a s hs => ?_⟩
        have ⟨hb, hd⟩ := hR.2.2 t a s hs
        refine ⟨hb, hd.trans ?_⟩
        by_cases h1 : t = dstTex <;> by_cases h2 : a = asp <;> by_cases h3 : s = x <;>
          cases hs' : subMaskHas subMask s <;> cases hm' : xs.contains s <;> simp_all
      | true =>
        have hSrcA := dagMemMatches_ext hwf hext0 hSrc
        have hG := dagMemGetId_spec hwa hSrcA srcTex asp x hxSub
        let id := (dagMemGetId initUndef src sa srcTex asp x).1
        let s1 := (dagMemGetId initUndef src sa srcTex asp x).2
        have hstepEq : stepFn (cur, sa) x = (cur.insert (dstTex, asp, x) id, s1) := by
          simp [stepFn, hx, id, s1]
        rw [hstepEq]
        have hcm1 := dagMemMatches_ext hwa hG.2.1 hcm
        have hIns := dagMemInsert_spec hcm1 dstTex asp x id (mSrc srcTex asp x) hG.2.2.1 hG.2.2.2
        have hR := ih _ _ _ hxsSub hG.1 (dagExtends_trans hext0 hG.2.1) hIns
        refine ⟨hR.1, dagExtends_trans hG.2.1 hR.2.1, fun t a s hs => ?_⟩
        have ⟨hb, hd⟩ := hR.2.2 t a s hs
        refine ⟨hb, hd.trans ?_⟩
        by_cases h1 : t = dstTex <;> by_cases h2 : a = asp <;> by_cases h3 : s = x <;>
          cases hs' : subMaskHas subMask s <;> cases hm' : xs.contains s <;> simp_all
  have hRes := hAux subs dst ds mDst (fun _ h => h) hwf (dagExtends_refl _) hDst
  refine ⟨hRes.1, hRes.2.1, fun t a s hs => ?_⟩
  have ⟨hb, hd⟩ := hRes.2.2 t a s hs
  refine ⟨hb, hd.trans ?_⟩
  by_cases h1 : t = dstTex <;> by_cases h2 : a = asp <;> cases hs' : subMaskHas subMask s <;>
    simp [h1, h2, hs', hs]

private theorem dagCopyFromMem_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {src dst : DagMem} {mSrc mDst : Mem SymMemVal} {ds : DagStore}
    (hwf : dagWf ds.nodes)
    (hSrc : dagMemMatches initUndef subs ds.nodes src mSrc)
    (hDst : dagMemMatches initUndef subs ds.nodes dst mDst)
    (tex asp subMask : Nat) :
    dagWf (dagCopyTexFromMem initUndef subs src dst ds tex tex asp subMask).2.nodes ∧
    dagExtends ds.nodes (dagCopyTexFromMem initUndef subs src dst ds tex tex asp subMask).2.nodes ∧
    dagMemMatches initUndef subs
      (dagCopyTexFromMem initUndef subs src dst ds tex tex asp subMask).2.nodes
      (dagCopyTexFromMem initUndef subs src dst ds tex tex asp subMask).1
      (fun t a s =>
        if t == tex && a == asp && subMaskHas subMask s then mSrc t asp s else mDst t a s) := by
  have h := dagCopyTexFromMem_spec hwf hSrc hDst tex tex asp subMask
  refine ⟨h.1, h.2.1, fun t a s hs => ?_⟩
  have ⟨hb, hd⟩ := h.2.2 t a s hs
  refine ⟨hb, hd.trans ?_⟩
  by_cases h1 : t = tex <;> by_cases h2 : a = asp <;> cases h3 : subMaskHas subMask s <;> simp_all

private def dagApplyPresent (subs : List Nat) (dm : DagMem) (undefId srcTex autoDs srcSubMask : Nat)
    (discardBb discardDs : Bool) : DagMem :=
  let m1 := if discardBb && srcTex != 0 then dagMemUpdateSub subs dm srcTex 0 srcSubMask undefId else dm
  if discardDs && autoDs != 0 then
    dagMemUpdateSub subs (dagMemUpdateSub subs m1 autoDs 1 0 undefId) autoDs 2 0 undefId
  else m1

private def dagApplyD3d9ClearColors (initUndef : List (Nat × Nat)) (subs : List Nat)
    (dm : DagMem) (ds : DagStore) (opId cTag : Nat)
    (fullCov : Bool) (rts rtSubs : List Nat) : DagMem × DagStore :=
  (List.range 4).foldl (fun (cur, s0) s =>
    let tex := getNatAt rts s 0
    if tex == 0 then (cur, s0)
    else
      let sm := getNatAt rtSubs s 0
      if fullCov then
        let (cid, s1) := s0.intern (.clear opId cTag)
        (dagMemUpdateSub subs cur tex 0 sm cid, s1)
      else dagMemMapSub initUndef subs cur s0 tex 0 sm opId cTag) (dm, ds)

private def dagApplyDrawColorSlots (subs : List Nat) (slotTex slotSub : Nat → Nat) (mask val : Nat)
    (dm : DagMem) : DagMem :=
  (List.range 4).foldl (fun cur s =>
    let t := slotTex s
    if t != 0 && hasBit mask s then dagMemUpdateSub subs cur t 0 (slotSub s) val else cur) dm

private def dagApplyDrawAspect (subs : List Nat) (enabled : Bool) (tex asp subMask val : Nat)
    (dm : DagMem) : DagMem :=
  if enabled then dagMemUpdateSub subs dm tex asp subMask val else dm

private def dagCollectDrawInputs (initUndef : List (Nat × Nat))
    (readFrom : Nat → Nat → Nat → DagMem) (ds : DagStore)
    (deps : List (Nat × Nat × Nat)) : List (Nat × Nat × Nat × Nat) × DagStore :=
  deps.foldl (fun (acc, s0) (t, a, s) =>
    let (v, s1) := dagMemGetId initUndef (readFrom t a s) s0 t a s
    (acc ++ [(t, a, s, v)], s1)) ([], ds)

private theorem dagCollectDrawInputs_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    (readFrom : Nat → Nat → Nat → DagMem) (readMem : Nat → Nat → Nat → SymMemVal)
    {ds : DagStore} (hwf : dagWf ds.nodes)
    (hReads : ∀ t a s, s ∈ subs →
      (∀ id, (readFrom t a s)[(t, a, s)]? = some id → id < ds.nodes.size) ∧
      dagMemDecode initUndef ds.nodes (readFrom t a s) t a s = readMem t a s)
    (deps : List (Nat × Nat × Nat)) (hSubs : ∀ p ∈ deps, p.2.2 ∈ subs) :
    dagWf (dagCollectDrawInputs initUndef readFrom ds deps).2.nodes ∧
    dagExtends ds.nodes (dagCollectDrawInputs initUndef readFrom ds deps).2.nodes ∧
    (∀ x ∈ (dagCollectDrawInputs initUndef readFrom ds deps).1,
      x.2.2.2 < (dagCollectDrawInputs initUndef readFrom ds deps).2.nodes.size) ∧
    (dagCollectDrawInputs initUndef readFrom ds deps).1.map
      (fun (t, a, s, v) => (t, a, s, decodeDag (dagCollectDrawInputs initUndef readFrom ds deps).2.nodes v)) =
      deps.map (fun (t, a, s) => (t, a, s, readMem t a s)) := by
  let stepFn : (List (Nat × Nat × Nat × Nat) × DagStore) → (Nat × Nat × Nat) →
      (List (Nat × Nat × Nat × Nat) × DagStore) :=
    fun (a, s0) (t, ap, s) =>
      let (v, s1) := dagMemGetId initUndef (readFrom t ap s) s0 t ap s
      (a ++ [(t, ap, s, v)], s1)
  have hAux : ∀ (xs : List (Nat × Nat × Nat)) (acc : List (Nat × Nat × Nat × Nat)) (sa : DagStore),
      (∀ p ∈ xs, p.2.2 ∈ subs) → dagWf sa.nodes → dagExtends ds.nodes sa.nodes →
      (∀ x ∈ acc, x.2.2.2 < sa.nodes.size) →
      dagWf (xs.foldl stepFn (acc, sa)).2.nodes ∧
      dagExtends sa.nodes (xs.foldl stepFn (acc, sa)).2.nodes ∧
      (∀ x ∈ (xs.foldl stepFn (acc, sa)).1, x.2.2.2 < (xs.foldl stepFn (acc, sa)).2.nodes.size) ∧
      (xs.foldl stepFn (acc, sa)).1.map
        (fun (t, ap, s, v) => (t, ap, s, decodeDag (xs.foldl stepFn (acc, sa)).2.nodes v)) =
        acc.map (fun (t, ap, s, v) => (t, ap, s, decodeDag sa.nodes v)) ++
        xs.map (fun (t, ap, s) => (t, ap, s, readMem t ap s)) := by
    intro xs
    induction xs with
    | nil =>
      intro acc sa _ hwa _ hacc
      exact ⟨hwa, dagExtends_refl _, hacc, by simp⟩
    | cons p xs ih =>
      rcases p with ⟨t, ap, s⟩
      intro acc sa hxs hwa hext0 hacc
      have hsIn : s ∈ subs := hxs (t, ap, s) (List.mem_cons_self ..)
      have hxs' : ∀ q ∈ xs, q.2.2 ∈ subs := fun q hq => hxs q (List.mem_cons_of_mem _ hq)
      simp only [List.foldl_cons]
      have ⟨hB, hD⟩ := hReads t ap s hsIn
      have hB' : ∀ id, (readFrom t ap s)[(t, ap, s)]? = some id → id < sa.nodes.size :=
        fun id hid => Nat.lt_of_lt_of_le (hB id hid) hext0.1
      have hD' : dagMemDecode initUndef sa.nodes (readFrom t ap s) t ap s = readMem t ap s := by
        unfold dagMemDecode at hD ⊢
        cases hget : (readFrom t ap s)[(t, ap, s)]? with
        | none => simpa [hget] using hD
        | some id =>
          simp only [hget] at hD ⊢
          rw [decodeDag_ext hwf hext0 (hB id hget), hD]
      have hG := dagMemGetId_point_spec hwa t ap s hB' hD'
      let v := (dagMemGetId initUndef (readFrom t ap s) sa t ap s).1
      let s1 := (dagMemGetId initUndef (readFrom t ap s) sa t ap s).2
      have hstepEq : stepFn (acc, sa) (t, ap, s) = (acc ++ [(t, ap, s, v)], s1) := rfl
      rw [hstepEq]
      have hR := ih (acc ++ [(t, ap, s, v)]) s1 hxs' hG.1 (dagExtends_trans hext0 hG.2.1)
        (fun x hx => by
          rcases List.mem_append.mp hx with h1 | h2
          · exact Nat.lt_of_lt_of_le (hacc x h1) hG.2.1.1
          · simp at h2; subst h2; exact hG.2.2.1)
      refine ⟨hR.1, dagExtends_trans hG.2.1 hR.2.1, hR.2.2.1, ?_⟩
      rw [hR.2.2.2, List.map_append, List.map_singleton, List.map_cons, List.append_assoc]
      have hL : List.map (fun (xt, xa, xs', xv) => (xt, xa, xs', decodeDag s1.nodes xv)) acc =
          List.map (fun (xt, xa, xs', xv) => (xt, xa, xs', decodeDag sa.nodes xv)) acc := by
        apply List.map_congr_left
        intro x hx
        rcases x with ⟨xt, xa, xs', xv⟩
        exact congrArg (fun val => (xt, xa, xs', val)) (decodeDag_ext hwa hG.2.1 (hacc _ hx))
      have hvEq : decodeDag s1.nodes v = readMem t ap s := hG.2.2.2
      dsimp only; rw [hL, List.singleton_append, hvEq]
  have hRes := hAux deps [] ds hSubs hwf (dagExtends_refl _) (by intro x hx; cases hx)
  refine ⟨hRes.1, hRes.2.1, hRes.2.2.1, ?_⟩
  simpa [dagCollectDrawInputs, stepFn] using hRes.2.2.2

structure D3d9DagState where
  mem : DagMem := {}
  obs : List (ObsVal Nat) := []
  drawCount : Nat := 0

def stepD3d9Dag (initUndef : List (Nat × Nat)) (subs : List Nat)
    (st : D3d9DagState) (ds : DagStore) (op : D3d9Op) : D3d9DagState × DagStore :=
  match op with
  | .clear opId rts dsTex aspects fullCov cTag zTag sTag rtSubs dsSub =>
    let (m1, s1) := if (aspects &&& 1) != 0 then
      dagApplyD3d9ClearColors initUndef subs st.mem ds opId cTag fullCov rts rtSubs
    else (st.mem, ds)
    let (m2, s2) := if (aspects &&& 2) != 0 && dsTex != 0 then
      if fullCov then
        let (cid, s') := s1.intern (.clear opId zTag)
        (dagMemUpdateSub subs m1 dsTex 1 dsSub cid, s')
      else dagMemMapSub initUndef subs m1 s1 dsTex 1 dsSub opId zTag
    else (m1, s1)
    let (m3, s3) := if (aspects &&& 4) != 0 && dsTex != 0 then
      if fullCov then
        let (cid, s') := s2.intern (.clear opId sTag)
        (dagMemUpdateSub subs m2 dsTex 2 dsSub cid, s')
      else dagMemMapSub initUndef subs m2 s2 dsTex 2 dsSub opId sTag
    else (m2, s2)
    ({ st with mem := m3 }, s3)
  | .draw opId rts dsTex colorWriteMask writesDepth writesStencil
          fullOverColorMask fullOverDepth fullOverStencil readsDepth readsStencil
          sampled hasActiveQuery rtSubs dsSub _fw =>
    let activeColor := (List.range 4).any (fun s => hasBit colorWriteMask s && getNatAt rts s 0 != 0)
    let activeDepth := writesDepth && dsTex != 0
    let activeStencil := writesStencil && dsTex != 0
    if !activeColor && !activeDepth && !activeStencil && !hasActiveQuery then (st, ds)
    else
      let colorDeps := (List.range 4).filterMap fun s =>
        let t := getNatAt rts s 0
        if t != 0 && hasBit colorWriteMask s && !hasBit fullOverColorMask s then
          some (t, 0, getNatAt rtSubs s 0)
        else none
      let depthDeps :=
        if dsTex != 0 && (readsDepth || (writesDepth && !fullOverDepth)) then [(dsTex, 1, dsSub)] else []
      let stencilDeps :=
        if dsTex != 0 && (readsStencil || (writesStencil && !fullOverStencil)) then [(dsTex, 2, dsSub)] else []
      let deps := canonDeps3 (expandSubDeps subs (sampled ++ colorDeps ++ depthDeps ++ stencilDeps))
      let (inputs, s0) := dagCollectDrawInputs initUndef (fun _ _ _ => st.mem) ds deps
      let (vid, s1) := s0.intern (.draw opId inputs)
      let m1 := dagApplyDrawColorSlots subs (fun s => getNatAt rts s 0) (fun s => getNatAt rtSubs s 0)
                  colorWriteMask vid st.mem
      let m2 := dagApplyDrawAspect subs activeDepth dsTex 1 dsSub vid m1
      let m3 := dagApplyDrawAspect subs activeStencil dsTex 2 dsSub vid m2
      ({ st with mem := m3, drawCount := st.drawCount + 1 }, s1)
  | .surfaceOp opId srcTex srcAsp dstTex dstAsp fullOver valTag ssm dsm =>
    if dstTex == 0 then (st, ds)
    else
      let (m', s1) := dagMemCopySub initUndef subs st.mem ds opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag
      ({ st with mem := m' }, s1)
  | .query opId =>
    ({ st with obs := st.obs ++ [.query opId st.drawCount] }, ds)
  | .readback opId srcTex srcSub _ssm =>
    let (vid, s1) := dagMemGetId initUndef st.mem ds srcTex 0 srcSub
    ({ st with obs := st.obs ++ [.readback opId srcTex vid] }, s1)
  | .present opId srcTex autoDs discardBb discardDs srcSub srcSubMask =>
    let (vid, s0) := dagMemGetId initUndef st.mem ds srcTex 0 srcSub
    let (uid, s1) := s0.intern .undef
    let obs' := st.obs ++ [.present opId srcTex vid]
    ({ st with mem := dagApplyPresent subs st.mem uid srcTex autoDs srcSubMask discardBb discardDs,
               obs := obs' }, s1)

def runD3d9Dag (initUndef : List (Nat × Nat)) (subs : List Nat) (ops : List D3d9Op)
    (st : D3d9DagState) (ds : DagStore) : D3d9DagState × DagStore :=
  ops.foldl (fun (cur, s0) op => stepD3d9Dag initUndef subs cur s0 op) (st, ds)

structure Metal4DagState where
  dramMem : DagMem := {}
  tileMem : DagMem := {}
  passOpen : Bool := false
  physColors : List M4ColorAttach := []
  physDs : Option M4DsAttach := none
  logToPhys : List Nat := []
  tileReadPhys : List Nat := []
  memorylessIds : List Nat := []
  msaaResolveOnlyIds : List Nat := []
  dirtyWrite : ConsumerStageMap := cStageMapEmpty
  dirtyRead : ConsumerStageMap := cStageMapEmpty
  tileWritten : StageMap := stageMapEmpty
  fences : Nat → FenceSnap := fun _ => {}
  obs : List (ObsVal Nat) := []
  drawCount : Nat := 0
  fault : Option String := none

private def dagM4Fail (st : Metal4DagState) (msg : String) : Metal4DagState :=
  { st with fault := some msg }

private def dagApplyM4OpenColors (initUndef : List (Nat × Nat)) (subs : List Nat)
    (cols : List M4ColorAttach) (dm tm : DagMem) (ds : DagStore) : DagMem × DagStore :=
  cols.foldl (fun (cur, s0) c =>
    if c.loadAct == 0 then
      let (uid, s1) := s0.intern .undef
      (dagMemUpdateSub subs cur c.texId 0 c.subMask uid, s1)
    else if c.loadAct == 2 then
      let (cid, s1) := s0.intern (.clear c.clearOpId c.clearTag)
      (dagMemUpdateSub subs cur c.texId 0 c.subMask cid, s1)
    else dagCopyTexFromMem initUndef subs dm cur s0 c.texId c.texId 0 c.subMask) (tm, ds)

private def dagApplyM4OpenDsAspect (initUndef : List (Nat × Nat)) (subs : List Nat)
    (tex asp subMask : Nat) (enabled : Bool) (loadAct clearOp clearTag : Nat)
    (dm tm : DagMem) (ds : DagStore) : DagMem × DagStore :=
  if enabled then
    if loadAct == 0 then
      let (uid, s1) := ds.intern .undef
      (dagMemUpdateSub subs tm tex asp subMask uid, s1)
    else if loadAct == 2 then
      let (cid, s1) := ds.intern (.clear clearOp clearTag)
      (dagMemUpdateSub subs tm tex asp subMask cid, s1)
    else dagCopyTexFromMem initUndef subs dm tm ds tex tex asp subMask
  else (tm, ds)

private def dagApplyM4PartialColors (initUndef : List (Nat × Nat)) (subs : List Nat)
    (opId cTag : Nat) (fullCov : Bool) (lp : List Nat) (cols : List M4ColorAttach) (slots : List Nat)
    (tm : DagMem) (ds : DagStore) : DagMem × DagStore :=
  slots.foldl (fun (cur, s0) s =>
    match getColorAttachAt cols (getNatAt lp s 255) with
    | some ca =>
      if ca.texId != 0 then
        if fullCov then
          let (cid, s') := s0.intern (.clear opId cTag)
          (dagMemUpdateSub subs cur ca.texId 0 ca.subMask cid, s')
        else dagMemMapSub initUndef subs cur s0 ca.texId 0 ca.subMask opId cTag
      else (cur, s0)
    | none => (cur, s0)) (tm, ds)

private def dagApplyM4CloseColors (initUndef : List (Nat × Nat)) (subs : List Nat)
    (cols : List (M4ColorAttach × Nat)) (tm dm : DagMem) (ds : DagStore) : DagMem × DagStore :=
  cols.foldl (fun (cur, s0) (c, fs) =>
    if fs == 1 then dagCopyTexFromMem initUndef subs tm cur s0 c.texId c.texId 0 c.subMask
    else if fs == 3 then
      let (m1, s1) :=
        if c.resolveTexId == 0 then (cur, s0)
        else dagCopyTexFromMem initUndef subs tm cur s0 c.texId c.resolveTexId 0 c.subMask
      if c.resolveTexId != c.texId then
        let (uid, s2) := s1.intern .undef
        (dagMemUpdateSub subs m1 c.texId 0 c.subMask uid, s2)
      else (m1, s1)
    else if fs == 0 then
      let (uid, s1) := s0.intern .undef
      (dagMemUpdateSub subs cur c.texId 0 c.subMask uid, s1)
    else (cur, s0)) (dm, ds)

private def dagApplyM4CloseDsAspect (initUndef : List (Nat × Nat)) (subs : List Nat)
    (tex asp subMask : Nat) (enabled : Bool) (fs : Nat)
    (tm dm : DagMem) (ds : DagStore) : DagMem × DagStore :=
  if !enabled then (dm, ds)
  else if fs == 1 then dagCopyTexFromMem initUndef subs tm dm ds tex tex asp subMask
  else if fs == 0 || fs == 3 then
    let (uid, s1) := ds.intern .undef
    (dagMemUpdateSub subs dm tex asp subMask uid, s1)
  else (dm, ds)

def stepMetal4Dag (initUndef : List (Nat × Nat)) (subs : List Nat)
    (st : Metal4DagState) (ds : DagStore) (op : Metal4Op) : Metal4DagState × DagStore :=
  if st.fault.isSome then (st, ds)
  else match op with
  | .barrier prodMask consMask deviceVis =>
    let dr' := cStageMapClearBits st.dirtyRead prodMask consMask
    let dw' := if deviceVis then cStageMapClearBits st.dirtyWrite prodMask consMask else st.dirtyWrite
    ({ st with dirtyWrite := dw', dirtyRead := dr' }, ds)
  | .fenceUpdate slot prodMask =>
    let snap : FenceSnap := {
      writes := cStageMapMask st.dirtyWrite prodMask
      reads := cStageMapMask st.dirtyRead prodMask
    }
    ({ st with fences := fun s => if s == slot then snap else st.fences s }, ds)
  | .fenceWait slot consMask =>
    let snap := st.fences slot
    ({ st with
       dirtyWrite := cStageMapClearSub st.dirtyWrite snap.writes consMask
       dirtyRead := cStageMapClearSub st.dirtyRead snap.reads consMask }, ds)
  | .promoteMemoryless texId =>
    if texId == 0 then (st, ds)
    else
      let (uid, s1) := ds.intern .undef
      ({ st with
         memorylessIds := listRemoveAll st.memorylessIds texId
         dramMem := dagMemUpdateSub subs (dagMemUpdateSub subs
                      (dagMemUpdateSub subs st.dramMem texId 0 0 uid) texId 1 0 uid) texId 2 0 uid }, s1)
  | .openPass colors dsOpt initialLp =>
    if st.passOpen then (dagM4Fail st "openPass while pass already open", ds)
    else
      let colIds := colors.map (·.texId)
      if colors.length > 8 then (dagM4Fail st "openPass > 8 color attachments", ds)
      else if colIds.any (· == 0) || colorsOverlap colors then
        (dagM4Fail st "openPass null or overlapping physical color attachment", ds)
      else if !colors.all (fun c => isValidLoadAct c.loadAct && isValidStoreAct c.storeAct) then
        (dagM4Fail st "openPass invalid color load/store action", ds)
      else if colors.any (fun c => c.storeAct == 3 && c.resolveTexId == 0) then
        (dagM4Fail st "openPass MSAA resolve store missing resolveTexId", ds)
      else if !logToPhysValid colors.length initialLp then
        (dagM4Fail st "openPass invalid initial logToPhys", ds)
      else
        let mlIds0 :=
          colors.foldl (fun acc c =>
            if c.isMemoryless && !acc.contains c.texId then c.texId :: acc else acc)
            st.memorylessIds
        let mlIds1 :=
          match dsOpt with
          | some d =>
            if d.isMemoryless && d.texId != 0 && !mlIds0.contains d.texId then d.texId :: mlIds0 else mlIds0
          | none => mlIds0
        let colMlBad := colors.any (fun c =>
          (c.isMemoryless || mlIds1.contains c.texId) && (c.loadAct == 1 || c.storeAct == 1))
        let dsMlBad :=
          match dsOpt with
          | none => false
          | some d =>
            (d.isMemoryless || mlIds1.contains d.texId) &&
            ((d.hasDepth && (d.dLoad == 1 || d.dStore == 1 || d.dStore == 3)) ||
             (d.hasStencil && (d.sLoad == 1 || d.sStore == 1 || d.sStore == 3)))
        let resolveLoadBad := colors.any (fun c =>
          c.loadAct == 1 && st.msaaResolveOnlyIds.contains c.texId)
        let colHzBad := colors.any (fun c =>
          (c.loadAct == 1 && cStageMapAnySub subs st.dirtyWrite 4 c.texId 0 c.subMask) ||
          (c.storeAct != 0 && (cStageMapAnySub subs st.dirtyWrite 4 c.texId 0 c.subMask ||
                               cStageMapAnySub subs st.dirtyRead 4 c.texId 0 c.subMask)) ||
          (c.storeAct == 3 && c.resolveTexId != c.texId &&
            (cStageMapAnySub subs st.dirtyWrite 4 c.resolveTexId 0 c.subMask ||
             cStageMapAnySub subs st.dirtyRead 4 c.resolveTexId 0 c.subMask)))
        let dsHzBad :=
          match dsOpt with
          | none => false
          | some d =>
            if d.texId == 0 then true
            else
              (d.hasDepth && (!isValidLoadAct d.dLoad || !isValidStoreAct d.dStore ||
                (d.dLoad == 1 && cStageMapAnySub subs st.dirtyWrite 4 d.texId 1 d.subMask) ||
                (d.dStore != 0 && (cStageMapAnySub subs st.dirtyWrite 4 d.texId 1 d.subMask ||
                                    cStageMapAnySub subs st.dirtyRead 4 d.texId 1 d.subMask)))) ||
              (d.hasStencil && (!isValidLoadAct d.sLoad || !isValidStoreAct d.sStore ||
                (d.sLoad == 1 && cStageMapAnySub subs st.dirtyWrite 4 d.texId 2 d.subMask) ||
                (d.sStore != 0 && (cStageMapAnySub subs st.dirtyWrite 4 d.texId 2 d.subMask ||
                                    cStageMapAnySub subs st.dirtyRead 4 d.texId 2 d.subMask))))
        if colMlBad || dsMlBad then (dagM4Fail st "openPass Memoryless Load/Store forbidden", ds)
        else if resolveLoadBad then (dagM4Fail st "openPass Load after MSAA resolve-only discard", ds)
        else if colHzBad then (dagM4Fail st "openPass unsynced color attachment hazard", ds)
        else if dsHzBad then (dagM4Fail st "openPass unsynced DS attachment hazard", ds)
        else
          let (tm1, s1) := dagApplyM4OpenColors initUndef subs colors st.dramMem st.tileMem ds
          let (tm2, s2) := match dsOpt with
            | none => (tm1, s1)
            | some d =>
              let (tD, sD) := dagApplyM4OpenDsAspect initUndef subs d.texId 1 d.subMask d.hasDepth d.dLoad d.dClearOp d.dClearTag st.dramMem tm1 s1
              dagApplyM4OpenDsAspect initUndef subs d.texId 2 d.subMask d.hasStencil d.sLoad d.sClearOp d.sClearTag st.dramMem tD sD
          let dr1 := colors.foldl (fun dr c =>
            if c.loadAct == 1 then cStageMapOrSubAll subs dr c.texId 0 c.subMask 4 else dr) st.dirtyRead
          let dr2 :=
            match dsOpt with
            | none => dr1
            | some d =>
              let d1 := if d.hasDepth && d.dLoad == 1 then cStageMapOrSubAll subs dr1 d.texId 1 d.subMask 4 else dr1
              if d.hasStencil && d.sLoad == 1 then cStageMapOrSubAll subs d1 d.texId 2 d.subMask 4 else d1
          ({ st with
             tileMem := tm2, passOpen := true, physColors := colors, physDs := dsOpt,
             logToPhys := initialLp, tileReadPhys := [], memorylessIds := mlIds1,
             dirtyRead := dr2, tileWritten := markOpenTileWritten subs colors dsOpt }, s2)
  | .setSubpassMap lp tp =>
    if !st.passOpen then (dagM4Fail st "setSubpassMap outside render pass", ds)
    else if !logToPhysValid st.physColors.length lp then
      (dagM4Fail st "setSubpassMap invalid logToPhys", ds)
    else if !tileReadPhysValid st.physColors.length tp then
      (dagM4Fail st "setSubpassMap invalid tileReadPhys", ds)
    else if isSrgbTileReadPhys st.physColors tp then
      (dagM4Fail st "setSubpassMap tile-read from sRGB color attachment", ds)
    else ({ st with logToPhys := lp, tileReadPhys := tp }, ds)
  | .draw opId colorWriteMask writesDepth writesStencil
          fullOverColorMask fullOverDepth fullOverStencil readsDepth readsStencil
          extSampled tileReads hasActiveQuery shaderTileInputs =>
    if !st.passOpen then (dagM4Fail st "draw outside render pass", ds)
    else
      let slotTex := m4SlotTex st.physColors st.logToPhys
      let slotSub := m4SlotSub st.physColors st.logToPhys
      let dsTex := (st.physDs.map (·.texId)).getD 0
      let dsSub := (st.physDs.map (·.subMask)).getD 0
      let missingColor := (List.range 4).any (fun s => hasBit colorWriteMask s && slotTex s == 0)
      let missingDepth := (writesDepth || readsDepth) && !(st.physDs.map (·.hasDepth)).getD false
      let missingStencil := (writesStencil || readsStencil) && !(st.physDs.map (·.hasStencil)).getD false
      let badTile := tileReads.any (fun tid => !isTileReadableTex st.physColors st.tileReadPhys tid)
      let badTileSrgb := isSrgbTileReadInDraw st.physColors st.logToPhys st.tileReadPhys
        tileReads shaderTileInputs
      let badShaderTile :=
        match shaderTileInputs with
        | none => false
        | some sti =>
          !shaderTileBindingsValid st.physColors st.logToPhys st.tileReadPhys colorWriteMask tileReads sti
      let badExt := extSampled.any (fun (tid, asp, sm) =>
        tid != 0 &&
        ((st.memorylessIds.contains tid && !st.msaaResolveOnlyIds.contains tid) ||
         cStageMapAnySub subs st.dirtyWrite 4 tid asp sm ||
         stageMapAnySub subs st.tileWritten tid asp sm ||
         (asp == 0 && isAttachedColorSubMask st.physColors tid sm &&
           (!isActiveLogicalColorSubMask st.physColors st.logToPhys tid sm ||
            isWrittenColorSubMask st.physColors st.logToPhys colorWriteMask tid sm ||
            isDontCareColorSubMask st.physColors tid sm)) ||
         isBoundDsSubMask st.physDs tid asp sm))
      if missingColor then (dagM4Fail st "draw writes unmapped color slot", ds)
      else if missingDepth then (dagM4Fail st "draw accesses omitted depth attachment", ds)
      else if missingStencil then (dagM4Fail st "draw accesses omitted stencil attachment", ds)
      else if badTile then (dagM4Fail st "draw tileRead not in active tileReadPhys", ds)
      else if badTileSrgb then (dagM4Fail st "draw tile-read from sRGB color attachment", ds)
      else if badShaderTile then
        (dagM4Fail st "draw shader [[color(k)]] binding mismatch with active colorAttachmentMap", ds)
      else if badExt then (dagM4Fail st "draw external sample alias, memoryless, or unsynced RAW", ds)
      else
        let activeColor := (List.range 4).any (fun s => hasBit colorWriteMask s && slotTex s != 0)
        let activeDepth := writesDepth && dsTex != 0
        let activeStencil := writesStencil && dsTex != 0
        if !activeColor && !activeDepth && !activeStencil && !hasActiveQuery then (st, ds)
        else
          let colorDeps := (List.range 4).filterMap fun s =>
            let t := slotTex s
            if t != 0 && hasBit colorWriteMask s && !hasBit fullOverColorMask s then some (t, 0, slotSub s)
            else none
          let depthDeps :=
            if dsTex != 0 && (readsDepth || (writesDepth && !fullOverDepth)) then [(dsTex, 1, dsSub)] else []
          let stencilDeps :=
            if dsTex != 0 && (readsStencil || (writesStencil && !fullOverStencil)) then [(dsTex, 2, dsSub)] else []
          let tileDeps :=
            match shaderTileInputs with
            | some sti =>
              sti.filterMap fun (_samp, logSlot) =>
                match getColorAttachAt st.physColors (getNatAt st.logToPhys logSlot 255) with
                | some c => some (c.texId, 0, c.subMask)
                | none => none
            | none =>
              let activeTileCols := st.tileReadPhys.filterMap (getColorAttachAt st.physColors)
              tileReads.map fun t =>
                let sm := match activeTileCols.find? (fun c => c.texId == t) with
                  | some c => c.subMask | none => 0
                (t, 0, sm)
          let extSet := expandSubDeps subs extSampled
          let deps := canonDeps3 (expandSubDeps subs (extSampled ++ tileDeps ++ colorDeps ++ depthDeps ++ stencilDeps))
          let readFrom := fun t a s =>
            if extSet.contains (t, a, s) then st.dramMem
            else if a == 0 && isAttachedColorSub st.physColors t s then st.tileMem
            else if isBoundDsSub st.physDs t a s then st.tileMem
            else st.dramMem
          let (inputs, s0) := dagCollectDrawInputs initUndef readFrom ds deps
          let (vid, s1) := s0.intern (.draw opId inputs)
          let tm1 := dagApplyDrawColorSlots subs slotTex slotSub colorWriteMask vid st.tileMem
          let tm2 := dagApplyDrawAspect subs activeDepth dsTex 1 dsSub vid tm1
          let tm3 := dagApplyDrawAspect subs activeStencil dsTex 2 dsSub vid tm2
          let dr' := extSampled.foldl (fun dr (t, a, sm) => cStageMapOrSubAll subs dr t a sm 4) st.dirtyRead
          let tw' := markDrawTileWritten subs st.physColors st.logToPhys dsTex dsSub
                       colorWriteMask activeDepth activeStencil st.tileWritten
          ({ st with tileMem := tm3, dirtyRead := dr', tileWritten := tw', drawCount := st.drawCount + 1 }, s1)
  | .partialClear opId aspects cTag zTag sTag fullCov =>
    if !st.passOpen then (dagM4Fail st "partialClear outside render pass", ds)
    else
      let (tm1, s1) :=
        if (aspects &&& 1) != 0 then
          dagApplyM4PartialColors initUndef subs opId cTag fullCov st.logToPhys st.physColors (List.range 4) st.tileMem ds
        else (st.tileMem, ds)
      let (tm2, s2) := match st.physDs with
        | none => (tm1, s1)
        | some d =>
          let (tD, sD) := if (aspects &&& 2) != 0 && d.hasDepth then
            if fullCov then
              let (cid, s') := s1.intern (.clear opId zTag)
              (dagMemUpdateSub subs tm1 d.texId 1 d.subMask cid, s')
            else dagMemMapSub initUndef subs tm1 s1 d.texId 1 d.subMask opId zTag else (tm1, s1)
          if (aspects &&& 4) != 0 && d.hasStencil then
            if fullCov then
              let (cid, s') := sD.intern (.clear opId sTag)
              (dagMemUpdateSub subs tD d.texId 2 d.subMask cid, s')
            else dagMemMapSub initUndef subs tD sD d.texId 2 d.subMask opId sTag else (tD, sD)
      let tw' := markPartialTileWritten subs st.physColors st.logToPhys st.physDs aspects st.tileWritten
      ({ st with tileMem := tm2, tileWritten := tw' }, s2)
  | .closePass finalColorStores finalDepthStore finalStencilStore =>
    if !st.passOpen then (dagM4Fail st "closePass while no pass open", ds)
    else
      let resolvedColors := st.physColors.zipIdx.map fun (c, idx) =>
        let fs := if c.storeAct == 2 then getNatAt finalColorStores idx 2 else c.storeAct
        (c, fs)
      let badCol := resolvedColors.any (fun (c, fs) =>
        !isValidStoreAct fs || fs == 2 ||
        (fs == 3 && c.resolveTexId == 0) ||
        ((c.isMemoryless || st.memorylessIds.contains c.texId) && fs == 1))
      let dsRes :=
        st.physDs.map fun d =>
          let fd := if d.hasDepth && d.dStore == 2 then finalDepthStore else d.dStore
          let fst := if d.hasStencil && d.sStore == 2 then finalStencilStore else d.sStore
          (d, fd, fst)
      let badDs :=
        match dsRes with
        | none => false
        | some (d, fd, fst) =>
          (d.hasDepth && (!isValidStoreAct fd || fd == 2 ||
            ((d.isMemoryless || st.memorylessIds.contains d.texId) && (fd == 1 || fd == 3)))) ||
          (d.hasStencil && (!isValidStoreAct fst || fst == 2 ||
            ((d.isMemoryless || st.memorylessIds.contains d.texId) && (fst == 1 || fst == 3))))
      if badCol || badDs then (dagM4Fail st "closePass unresolved StoreActionUnknown or Memoryless store", ds)
      else
        let (dm1, s1) := dagApplyM4CloseColors initUndef subs resolvedColors st.tileMem st.dramMem ds
        let (dm2, s2) := match dsRes with
          | none => (dm1, s1)
          | some (d, fd, fst) =>
            let (d1, sd1) := dagApplyM4CloseDsAspect initUndef subs d.texId 1 d.subMask d.hasDepth fd st.tileMem dm1 s1
            dagApplyM4CloseDsAspect initUndef subs d.texId 2 d.subMask d.hasStencil fst st.tileMem d1 sd1
        let dw1 := resolvedColors.foldl (fun dw (c, fs) =>
          if fs == 1 then cStageMapOrSubAll subs dw c.texId 0 c.subMask 4
          else if fs == 3 then cStageMapOrSubAll subs dw c.resolveTexId 0 c.subMask 4
          else dw) st.dirtyWrite
        let dw2 :=
          match dsRes with
          | none => dw1
          | some (d, fd, fst) =>
            let d1 := if d.hasDepth && (fd == 1 || fd == 3) then cStageMapOrSubAll subs dw1 d.texId 1 d.subMask 4 else dw1
            if d.hasStencil && (fst == 1 || fst == 3) then cStageMapOrSubAll subs d1 d.texId 2 d.subMask 4 else d1
        let msaaRO' := resolvedColors.foldl (fun acc (c, fs) =>
          if fs == 3 && c.resolveTexId == c.texId && !acc.contains c.texId then c.texId :: acc
          else if fs == 1 then listRemoveAll acc c.texId
          else acc) st.msaaResolveOnlyIds
        ({ st with
           dramMem := dm2, passOpen := false, physColors := [], physDs := none,
           logToPhys := [], tileReadPhys := [], msaaResolveOnlyIds := msaaRO',
           dirtyWrite := dw2, tileWritten := stageMapEmpty }, s2)
  | .computeBlit opId srcTex srcAsp dstTex dstAsp fullOver valTag stageBit ssm dsm =>
    if st.passOpen then (dagM4Fail st "computeBlit inside open render pass", ds)
    else if dstTex == 0 then (st, ds)
    else if st.memorylessIds.contains dstTex ||
            (srcTex != 0 && st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex) then
      (dagM4Fail st "computeBlit references Memoryless texture", ds)
    else
      let sb := if stageBit == 0 then 1 else stageBit
      if srcTex != 0 && cStageMapAnySub subs st.dirtyWrite sb srcTex srcAsp ssm then
        (dagM4Fail st "computeBlit unsynced RAW hazard on src", ds)
      else if cStageMapAnySub subs st.dirtyWrite sb dstTex dstAsp dsm ||
              cStageMapAnySub subs st.dirtyRead sb dstTex dstAsp dsm then
        (dagM4Fail st "computeBlit unsynced WAW/WAR hazard on dst", ds)
      else
        let (dm', s1) := dagMemCopySub initUndef subs st.dramMem ds opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag
        let dr' := if srcTex != 0 then cStageMapOrSubAll subs st.dirtyRead srcTex srcAsp ssm sb else st.dirtyRead
        let dw' := cStageMapOrSubAll subs st.dirtyWrite dstTex dstAsp dsm sb
        let mro' := if fullOver then listRemoveAll st.msaaResolveOnlyIds dstTex else st.msaaResolveOnlyIds
        ({ st with dramMem := dm', dirtyRead := dr', dirtyWrite := dw', msaaResolveOnlyIds := mro' }, s1)
  | .query opId =>
    ({ st with obs := st.obs ++ [.query opId st.drawCount] }, ds)
  | .readback opId srcTex srcSub srcSubMask =>
    if st.passOpen then (dagM4Fail st "readback inside open render pass", ds)
    else if !subMaskHas srcSubMask srcSub then (dagM4Fail st "readback srcSub outside srcSubMask", ds)
    else if st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex then
      (dagM4Fail st "readback on Memoryless texture", ds)
    else if srcTex != 0 && cStageMapAnySub subs st.dirtyWrite 1 srcTex 0 srcSubMask then
      (dagM4Fail st "readback unsynced RAW hazard", ds)
    else
      let (vid, s1) := dagMemGetId initUndef st.dramMem ds srcTex 0 srcSub
      ({ st with obs := st.obs ++ [.readback opId srcTex vid] }, s1)
  | .present opId srcTex autoDs discardBb discardDs srcSub srcSubMask =>
    if st.passOpen then (dagM4Fail st "present inside open render pass", ds)
    else if !subMaskHas srcSubMask srcSub then (dagM4Fail st "present srcSub outside srcSubMask", ds)
    else if st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex then
      (dagM4Fail st "present on Memoryless texture", ds)
    else if srcTex != 0 &&
            cStageMapAnySub subs st.dirtyWrite 1 srcTex 0 srcSubMask &&
            cStageMapAnySub subs st.dirtyWrite 4 srcTex 0 srcSubMask then
      (dagM4Fail st "present unsynced RAW hazard", ds)
    else
      let (vid, s0) := dagMemGetId initUndef st.dramMem ds srcTex 0 srcSub
      let (uid, s1) := s0.intern .undef
      let obs' := st.obs ++ [.present opId srcTex vid]
      ({ st with dramMem := dagApplyPresent subs st.dramMem uid srcTex autoDs srcSubMask discardBb discardDs,
                 obs := obs' }, s1)

def runMetal4Dag (initUndef : List (Nat × Nat)) (subs : List Nat) (ops : List Metal4Op)
    (st : Metal4DagState) (ds : DagStore) : Metal4DagState × DagStore :=
  ops.foldl (fun (cur, s0) op => stepMetal4Dag initUndef subs cur s0 op) (st, ds)

def checkLiveOutDag (initUndef : List (Nat × Nat))
    (m4 : Metal4DagState) (d3d9 : D3d9DagState) (ds : DagStore) :
    List (Nat × Nat × Nat) → Except String Unit
  | [] => .ok ()
  | (t, a, s) :: rest =>
    let (idM, ds1) := dagMemGetId initUndef m4.dramMem ds t a s
    let (idD, ds2) := dagMemGetId initUndef d3d9.mem ds1 t a s
    if idM != idD then
      .error s!"lowering: liveOut mismatch at tex={t} aspect={a} sub={s}"
    else
      checkLiveOutDag initUndef m4 d3d9 ds2 rest


-- ── Compact Refinement Proof (`collectTraceSubs_spec` + `run*_refines`) ────

private theorem mem_insertNatSorted (x y : Nat) (xs : List Nat) :
    y ∈ insertNatSorted x xs ↔ y = x ∨ y ∈ xs := by
  induction xs with
  | nil => simp [insertNatSorted]
  | cons z zs ih =>
    unfold insertNatSorted
    by_cases h1 : (x == z) = true
    · have hx : x = z := beq_iff_eq.mp h1; subst hx; simp
    · simp only [h1, Bool.false_eq_true, ↓reduceIte]
      by_cases h2 : x < z
      · simp only [h2, ↓reduceIte, List.mem_cons]
      · simp only [h2, ↓reduceIte, List.mem_cons, ih]
        constructor
        · rintro (rfl | rfl | hm)
          · exact Or.inr (Or.inl rfl)
          · exact Or.inl rfl
          · exact Or.inr (Or.inr hm)
        · rintro (rfl | rfl | hm)
          · exact Or.inr (Or.inl rfl)
          · exact Or.inl rfl
          · exact Or.inr (Or.inr hm)

private theorem insertNatSorted_pairwise (x : Nat) {xs : List Nat}
    (hp : xs.Pairwise (· < ·)) : (insertNatSorted x xs).Pairwise (· < ·) := by
  induction xs with
  | nil => simp [insertNatSorted]
  | cons z zs ih =>
    unfold insertNatSorted
    rw [List.pairwise_cons] at hp
    by_cases h1 : (x == z) = true
    · simp only [h1, ↓reduceIte]; exact List.pairwise_cons.mpr hp
    · have hne : x ≠ z := fun h => h1 (beq_iff_eq.mpr h)
      simp only [h1, Bool.false_eq_true, ↓reduceIte]
      by_cases h2 : x < z
      · simp only [h2, ↓reduceIte, List.pairwise_cons]
        exact ⟨fun y hy => match List.mem_cons.mp hy with
          | Or.inl rfl => h2
          | Or.inr hmem => Nat.lt_trans h2 (hp.1 y hmem), hp⟩
      · have hgt : z < x := Nat.lt_of_le_of_ne (Nat.le_of_not_lt h2) (Ne.symm hne)
        simp only [h2, ↓reduceIte, List.pairwise_cons]
        refine ⟨fun y hy => ?_, ih hp.2⟩
        rcases (mem_insertNatSorted x y zs).mp hy with rfl | hmem
        · exact hgt
        · exact hp.1 y hmem

private theorem foldl_insertNatSorted_pairwise {α : Type} (f : α → Nat) (xs : List α)
    {init : List Nat} (hp : init.Pairwise (· < ·)) :
    (xs.foldl (fun acc a => insertNatSorted (f a) acc) init).Pairwise (· < ·) := by
  induction xs generalizing init with
  | nil => exact hp
  | cons hd tl ih => exact ih (insertNatSorted_pairwise (f hd) hp)

private theorem foldl_insertNatSorted_mono {α : Type} (f : α → Nat) (xs : List α)
    (init : List Nat) {y : Nat} (hy : y ∈ init) :
    y ∈ xs.foldl (fun acc a => insertNatSorted (f a) acc) init := by
  induction xs generalizing init with
  | nil => exact hy
  | cons hd tl ih => exact ih _ ((mem_insertNatSorted (f hd) y init).mpr (Or.inr hy))

private theorem foldl_insertNatSorted_mem {α : Type} (f : α → Nat) (xs : List α)
    (init : List Nat) (a : α) (ha : a ∈ xs) :
    f a ∈ xs.foldl (fun acc x => insertNatSorted (f x) acc) init := by
  induction xs generalizing init with
  | nil => cases ha
  | cons hd tl ih =>
    simp only [List.foldl_cons]
    cases List.mem_cons.mp ha with
    | inl heq =>
      subst heq
      exact foldl_insertNatSorted_mono f tl _ ((mem_insertNatSorted (f a) (f a) init).mpr (Or.inl rfl))
    | inr htl => exact ih _ htl

private theorem addSubFromMaskAux_pairwise (mask idx fuel : Nat)
    {acc : List Nat} (hp : acc.Pairwise (· < ·)) :
    (addSubFromMaskAux acc mask idx fuel).Pairwise (· < ·) := by
  induction fuel generalizing acc mask idx with
  | zero => exact hp
  | succ k ih =>
    unfold addSubFromMaskAux
    split
    · exact hp
    · split
      · exact ih _ _ (insertNatSorted_pairwise idx hp)
      · exact ih _ _ hp

private theorem addSubFromMaskAux_mono (mask idx fuel : Nat) (acc : List Nat)
    {y : Nat} (hy : y ∈ acc) : y ∈ addSubFromMaskAux acc mask idx fuel := by
  induction fuel generalizing acc mask idx with
  | zero => exact hy
  | succ k ih =>
    unfold addSubFromMaskAux
    split
    · exact hy
    · split
      · exact ih _ _ _ ((mem_insertNatSorted idx y acc).mpr (Or.inr hy))
      · exact ih _ _ _ hy

private theorem addSubFromMaskAux_mem_bit (mask idx fuel : Nat) (acc : List Nat) (k : Nat)
    (hk : k < fuel) (hbit : (((mask >>> k) &&& 1) != 0) = true) :
    idx + k ∈ addSubFromMaskAux acc mask idx fuel := by
  induction fuel generalizing acc mask idx k with
  | zero => omega
  | succ f ih =>
    have hnz : mask ≠ 0 := by intro hz; subst hz; simp at hbit
    have hz_ne : (mask == 0) = false := beq_false_of_ne hnz
    unfold addSubFromMaskAux
    simp only [hz_ne, Bool.false_eq_true, ↓reduceIte]
    cases k with
    | zero =>
      simp only [Nat.shiftRight_zero] at hbit
      simp only [hbit, ↓reduceIte, Nat.add_zero]
      exact addSubFromMaskAux_mono _ _ _ _ ((mem_insertNatSorted idx idx acc).mpr (Or.inl rfl))
    | succ k' =>
      have hbit' : ((((mask >>> 1) >>> k') &&& 1) != 0) = true := by
        have : (mask >>> 1) >>> k' = mask >>> (k' + 1) := by
          simp only [Nat.shiftRight_eq_div_pow, Nat.div_div_eq_div_mul, ← Nat.pow_add, Nat.add_comm]
        rw [this]; exact hbit
      rw [show idx + (k' + 1) = (idx + 1) + k' by omega]
      split
      · exact ih (mask >>> 1) (idx + 1) _ k' (by omega) hbit'
      · exact ih (mask >>> 1) (idx + 1) _ k' (by omega) hbit'

private theorem firstSubBitAux_spec (mask idx fuel : Nat) (h : firstSubBitAux mask idx fuel ≠ 0) :
    ∃ k, k < fuel ∧ firstSubBitAux mask idx fuel = idx + k ∧
      (((mask >>> (idx + k)) &&& 1) != 0) = true := by
  induction fuel generalizing idx with
  | zero => simp [firstSubBitAux] at h
  | succ f ih =>
    unfold firstSubBitAux at h ⊢
    cases hb : (((mask >>> idx) &&& 1) != 0) with
    | true => simp only [↓reduceIte]; exact ⟨0, Nat.zero_lt_succ f, by omega, by simpa using hb⟩
    | false =>
      simp only [hb, Bool.false_eq_true, ↓reduceIte] at h ⊢
      rcases ih (idx + 1) h with ⟨k, hk, heq, hbk⟩
      exact ⟨k + 1, Nat.succ_lt_succ hk, by omega, by
        rw [show idx + (k + 1) = idx + 1 + k by omega]; exact hbk⟩

private theorem firstSubBit_mem_addSubFromMask (acc : List Nat) (mask : Nat) (h0 : 0 ∈ acc) :
    firstSubBit mask ∈ addSubFromMask acc mask := by
  unfold firstSubBit addSubFromMask
  cases (mask == 0) with
  | true => exact addSubFromMaskAux_mono mask 0 64 acc h0
  | false =>
    simp only [Bool.false_eq_true, ↓reduceIte]
    by_cases hnz : firstSubBitAux mask 0 64 = 0
    · rw [hnz]; exact addSubFromMaskAux_mono mask 0 64 acc h0
    · rcases firstSubBitAux_spec mask 0 64 hnz with ⟨k, hk, heq, hbk⟩
      rw [heq]; exact addSubFromMaskAux_mem_bit mask 0 64 acc k hk (by simpa using hbk)

private theorem foldl_fn_insert_mono {α : Type} (step : List Nat → α → List Nat)
    (hMono : ∀ acc a y, y ∈ acc → y ∈ step acc a)
    (xs : List α) (init : List Nat) {y : Nat} (hy : y ∈ init) : y ∈ xs.foldl step init := by
  induction xs generalizing init with
  | nil => exact hy
  | cons hd tl ih => exact ih (step init hd) (hMono init hd y hy)

private theorem foldl_fn_insert_mem_inv {α : Type} (step : List Nat → α → List Nat)
    (P : List Nat → Prop)
    (hMono : ∀ acc a y, y ∈ acc → y ∈ step acc a)
    (hP : ∀ acc a, P acc → P (step acc a))
    (xs : List α) (init : List Nat) (hInit : P init) {a : α} (ha : a ∈ xs) {y : Nat}
    (hy : ∀ acc, P acc → y ∈ step acc a) : y ∈ xs.foldl step init := by
  induction xs generalizing init with
  | nil => cases ha
  | cons hd tl ih =>
    simp only [List.foldl_cons]
    cases List.mem_cons.mp ha with
    | inl heq => subst heq; exact foldl_fn_insert_mono step hMono tl _ (hy init hInit)
    | inr htl => exact ih _ (hP init hd hInit) htl

private theorem foldl_fn_pairwise {α : Type} (step : List Nat → α → List Nat)
    (hPw : ∀ acc a, acc.Pairwise (· < ·) → (step acc a).Pairwise (· < ·))
    (xs : List α) {init : List Nat} (hp : init.Pairwise (· < ·)) :
    (xs.foldl step init).Pairwise (· < ·) := by
  induction xs generalizing init with
  | nil => exact hp
  | cons hd tl ih => exact ih (hPw init hd hp)

private theorem addSubFromMask_pw (acc : List Nat) (m : Nat) (hp : acc.Pairwise (· < ·)) :
    (addSubFromMask acc m).Pairwise (· < ·) := addSubFromMaskAux_pairwise m 0 64 hp

private theorem addSubFromMask_mono' (acc : List Nat) (m : Nat) {y : Nat} (hy : y ∈ acc) :
    y ∈ addSubFromMask acc m := addSubFromMaskAux_mono m 0 64 acc hy

private def d3d9OpSubsOk (subs : List Nat) : D3d9Op → Prop
  | .surfaceOp _ _ _ _ _ _ _ ssm _ => ssm ≠ 0 → firstSubBit ssm ∈ subs
  | .readback _ _ ss _ => ss ∈ subs
  | .present _ _ _ _ _ ss _ => ss ∈ subs
  | _ => True

private def metal4OpSubsOk (subs : List Nat) : Metal4Op → Prop
  | .computeBlit _ _ _ _ _ _ _ _ ssm _ => ssm ≠ 0 → firstSubBit ssm ∈ subs
  | .readback _ _ ss _ => ss ∈ subs
  | .present _ _ _ _ _ ss _ => ss ∈ subs
  | _ => True

private theorem collectTraceSubs_spec (tr : LoweringTrace) :
    let subs := collectTraceSubs tr
    subs.Nodup ∧ 0 ∈ subs ∧
    (∀ p ∈ tr.liveOut, p.2.2 ∈ subs) ∧
    (∀ op ∈ tr.d3d9Ops, d3d9OpSubsOk subs op) ∧
    (∀ op ∈ tr.metal4Ops, metal4OpSubsOk subs op) := by
  let sStepD : List Nat → D3d9Op → List Nat := fun a op =>
    match op with
    | .clear _ _ _ _ _ _ _ _ rtSubs dsSub => addSubFromMask (rtSubs.foldl addSubFromMask a) dsSub
    | .draw _ _ _ _ _ _ _ _ _ _ _ samp _ rtSubs dsSub _ =>
      let a1 := samp.foldl (fun acc (_, _, sm) => addSubFromMask acc sm) a
      addSubFromMask (rtSubs.foldl addSubFromMask a1) dsSub
    | .surfaceOp _ _ _ _ _ _ _ ssm dsm => addSubFromMask (addSubFromMask a ssm) dsm
    | .query _ => a
    | .readback _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm
    | .present _ _ _ _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm
  let sStepM : List Nat → Metal4Op → List Nat := fun a op =>
    match op with
    | .openPass cols dsOpt _ =>
      let a1 := cols.foldl (fun acc c => addSubFromMask acc c.subMask) a
      match dsOpt with | some ds => addSubFromMask a1 ds.subMask | none => a1
    | .draw _ _ _ _ _ _ _ _ _ ext _ _ _ => ext.foldl (fun acc (_, _, sm) => addSubFromMask acc sm) a
    | .computeBlit _ _ _ _ _ _ _ _ ssm dsm => addSubFromMask (addSubFromMask a ssm) dsm
    | .readback _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm
    | .present _ _ _ _ _ ss ssm => addSubFromMask (insertNatSorted ss a) ssm
    | _ => a
  have hsD_mono : ∀ a op y, y ∈ a → y ∈ sStepD a op := by
    intro a op y hy; cases op <;> dsimp only [sStepD]
    · exact addSubFromMask_mono' _ _ (foldl_fn_insert_mono addSubFromMask (fun _ _ _ h => addSubFromMask_mono' _ _ h) _ _ hy)
    · exact addSubFromMask_mono' _ _ (foldl_fn_insert_mono addSubFromMask (fun _ _ _ h => addSubFromMask_mono' _ _ h) _ _
        (foldl_fn_insert_mono (fun acc (x : Nat × Nat × Nat) => addSubFromMask acc x.2.2) (fun _ _ _ h => addSubFromMask_mono' _ _ h) _ _ hy))
    · exact addSubFromMask_mono' _ _ (addSubFromMask_mono' _ _ hy)
    · exact hy
    · exact addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inr hy))
    · exact addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inr hy))
  have hsM_mono : ∀ a op y, y ∈ a → y ∈ sStepM a op := by
    intro a op y hy; cases op <;> dsimp only [sStepM] <;> try exact hy
    · rename_i cols dsOpt _
      have h1 := foldl_fn_insert_mono (fun acc (c : M4ColorAttach) => addSubFromMask acc c.subMask)
        (fun _ _ _ h => addSubFromMask_mono' _ _ h) cols a hy
      cases dsOpt
      · exact h1
      · exact addSubFromMask_mono' _ _ h1
    · exact foldl_fn_insert_mono (fun acc (x : Nat × Nat × Nat) => addSubFromMask acc x.2.2)
        (fun _ _ _ h => addSubFromMask_mono' _ _ h) _ _ hy
    · exact addSubFromMask_mono' _ _ (addSubFromMask_mono' _ _ hy)
    · exact addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inr hy))
    · exact addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inr hy))
  have hsD_pw : ∀ a op, a.Pairwise (· < ·) → (sStepD a op).Pairwise (· < ·) := by
    intro a op hp; cases op <;> dsimp only [sStepD]
    · exact addSubFromMask_pw _ _ (foldl_fn_pairwise addSubFromMask (fun _ _ h => addSubFromMask_pw _ _ h) _ hp)
    · exact addSubFromMask_pw _ _ (foldl_fn_pairwise addSubFromMask (fun _ _ h => addSubFromMask_pw _ _ h) _
        (foldl_fn_pairwise (fun acc (x : Nat × Nat × Nat) => addSubFromMask acc x.2.2) (fun _ _ h => addSubFromMask_pw _ _ h) _ hp))
    · exact addSubFromMask_pw _ _ (addSubFromMask_pw _ _ hp)
    · exact hp
    · exact addSubFromMask_pw _ _ (insertNatSorted_pairwise _ hp)
    · exact addSubFromMask_pw _ _ (insertNatSorted_pairwise _ hp)
  have hsM_pw : ∀ a op, a.Pairwise (· < ·) → (sStepM a op).Pairwise (· < ·) := by
    intro a op hp; cases op <;> dsimp only [sStepM] <;> try exact hp
    · rename_i cols dsOpt _
      have h1 := foldl_fn_pairwise (fun acc (c : M4ColorAttach) => addSubFromMask acc c.subMask)
        (fun _ _ h => addSubFromMask_pw _ _ h) cols hp
      cases dsOpt
      · exact h1
      · exact addSubFromMask_pw _ _ h1
    · exact foldl_fn_pairwise (fun acc (x : Nat × Nat × Nat) => addSubFromMask acc x.2.2)
        (fun _ _ h => addSubFromMask_pw _ _ h) _ hp
    · exact addSubFromMask_pw _ _ (addSubFromMask_pw _ _ hp)
    · exact addSubFromMask_pw _ _ (insertNatSorted_pairwise _ hp)
    · exact addSubFromMask_pw _ _ (insertNatSorted_pairwise _ hp)
  have hPw : (collectTraceSubs tr).Pairwise (· < ·) := by
    unfold collectTraceSubs
    exact foldl_fn_pairwise sStepM hsM_pw _
      (foldl_fn_pairwise sStepD hsD_pw _ (foldl_insertNatSorted_pairwise _ _ (by decide)))
  have h0_init : 0 ∈ tr.liveOut.foldl (fun a (_, _, s) => insertNatSorted s a) [0, 64] :=
    foldl_insertNatSorted_mono _ _ _ (by decide)
  have h0_afterD : 0 ∈ tr.d3d9Ops.foldl sStepD (tr.liveOut.foldl (fun a (_, _, s) => insertNatSorted s a) [0, 64]) :=
    foldl_fn_insert_mono sStepD hsD_mono _ _ h0_init
  refine ⟨hPw.imp Nat.ne_of_lt, foldl_fn_insert_mono sStepM hsM_mono _ _ h0_afterD, ?_, ?_, ?_⟩
  · intro p hp
    unfold collectTraceSubs
    exact foldl_fn_insert_mono sStepM hsM_mono _ _
      (foldl_fn_insert_mono sStepD hsD_mono _ _ (foldl_insertNatSorted_mem (fun (x : Nat × Nat × Nat) => x.2.2) _ _ p hp))
  · intro op hop
    cases op with
    | surfaceOp _ _ _ _ _ _ _ ssm _ =>
      intro _
      unfold collectTraceSubs
      exact foldl_fn_insert_mono sStepM hsM_mono _ _
        (foldl_fn_insert_mem_inv sStepD (fun ac => 0 ∈ ac) hsD_mono (fun ac o h => hsD_mono ac o 0 h) _ _ h0_init hop fun ac h0 =>
          addSubFromMask_mono' _ _ (firstSubBit_mem_addSubFromMask ac ssm h0))
    | readback _ _ ss _ =>
      unfold collectTraceSubs
      exact foldl_fn_insert_mono sStepM hsM_mono _ _
        (foldl_fn_insert_mem_inv sStepD (fun _ => True) hsD_mono (fun _ _ _ => trivial) _ _ trivial hop fun ac _ =>
          addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inl rfl)))
    | present _ _ _ _ _ ss _ =>
      unfold collectTraceSubs
      exact foldl_fn_insert_mono sStepM hsM_mono _ _
        (foldl_fn_insert_mem_inv sStepD (fun _ => True) hsD_mono (fun _ _ _ => trivial) _ _ trivial hop fun ac _ =>
          addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inl rfl)))
    | _ => trivial
  · intro op hop
    cases op with
    | computeBlit _ _ _ _ _ _ _ _ ssm _ =>
      intro _
      unfold collectTraceSubs
      exact foldl_fn_insert_mem_inv sStepM (fun ac => 0 ∈ ac) hsM_mono (fun ac o h => hsM_mono ac o 0 h) _ _ h0_afterD hop fun ac h0 =>
        addSubFromMask_mono' _ _ (firstSubBit_mem_addSubFromMask ac ssm h0)
    | readback _ _ ss _ =>
      unfold collectTraceSubs
      exact foldl_fn_insert_mem_inv sStepM (fun _ => True) hsM_mono (fun _ _ _ => trivial) _ _ trivial hop fun ac _ =>
        addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inl rfl))
    | present _ _ _ _ _ ss _ =>
      unfold collectTraceSubs
      exact foldl_fn_insert_mem_inv sStepM (fun _ => True) hsM_mono (fun _ _ _ => trivial) _ _ trivial hop fun ac _ =>
        addSubFromMask_mono' _ _ ((mem_insertNatSorted _ _ _).mpr (Or.inl rfl))
    | _ => trivial

private def obsBounded (n : Nat) (obs : List (ObsVal Nat)) : Prop :=
  ∀ o ∈ obs, match o with | .present _ _ v | .readback _ _ v => v < n | .query _ _ => True

private theorem obsBounded_mono {n m : Nat} (hle : n ≤ m) {obs : List (ObsVal Nat)}
    (h : obsBounded n obs) : obsBounded m obs := by
  intro o ho; have := h o ho; cases o <;> simp only at this ⊢ <;> omega

private theorem dagObs_ext {a b : Array DagNode} (hwf : dagWf a) (hext : dagExtends a b)
    (obs : List (ObsVal Nat)) (hLt : obsBounded a.size obs) :
    obs.map (mapObs (decodeDag b)) = obs.map (mapObs (decodeDag a)) := by
  induction obs with
  | nil => rfl
  | cons o os ih =>
    simp only [List.map_cons, List.cons.injEq]
    refine ⟨?_, ih (fun x hx => hLt x (List.mem_cons_of_mem _ hx))⟩
    have ho := hLt o (List.mem_cons_self ..)
    cases o with
    | present op t v => simp only [mapObs]; rw [decodeDag_ext hwf hext ho]
    | readback op t v => simp only [mapObs]; rw [decodeDag_ext hwf hext ho]
    | query op c => rfl

private theorem expandSubDeps_in_subs (subs : List Nat) (deps : List (Nat × Nat × Nat)) :
    ∀ q ∈ canonDeps3 (expandSubDeps subs deps), q.2.2 ∈ subs := by
  have hIns : ∀ (x : Nat × Nat × Nat) (xs : List (Nat × Nat × Nat)) q,
      q ∈ insertDep3 x xs → q = x ∨ q ∈ xs := by
    intro x xs q hq
    induction xs with
    | nil => simp [insertDep3] at hq; exact Or.inl hq
    | cons y ys ih =>
      unfold insertDep3 at hq
      split at hq
      · exact Or.inr hq
      · split at hq
        · cases List.mem_cons.mp hq with | inl h => exact Or.inl h | inr h => exact Or.inr h
        · cases List.mem_cons.mp hq with
          | inl h => exact Or.inr (h ▸ List.mem_cons_self ..)
          | inr h =>
            cases ih h with
            | inl h1 => exact Or.inl h1
            | inr h2 => exact Or.inr (List.mem_cons_of_mem _ h2)
  have hCan : ∀ (xs acc : List (Nat × Nat × Nat)),
      (∀ q ∈ acc, q.2.2 ∈ subs) → (∀ q ∈ xs, q.2.2 ∈ subs) →
      ∀ q ∈ xs.foldl (fun a (t, ap, s) => if t == 0 then a else insertDep3 (t, ap, s) a) acc,
        q.2.2 ∈ subs := by
    intro xs
    induction xs with
    | nil => intro acc hacc _; exact hacc
    | cons x xs ih =>
      rcases x with ⟨t, ap, s⟩
      intro acc hacc hxs
      simp only [List.foldl_cons]
      apply ih _ _ (fun q hq => hxs q (List.mem_cons_of_mem _ hq))
      cases ht0 : (t == 0) with
      | true => simp only [↓reduceIte]; exact hacc
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        intro q hq
        cases hIns (t, ap, s) acc q hq with
        | inl heq => subst heq; exact hxs (t, ap, s) (List.mem_cons_self ..)
        | inr hm => exact hacc q hm
  apply hCan
  · intro q hq; cases hq
  · intro q hq
    unfold expandSubDeps at hq
    rcases List.mem_flatMap.mp hq with ⟨⟨t, a, sm⟩, _, hqs⟩
    cases ht0 : (t == 0) with
    | true => simp only [ht0, ↓reduceIte] at hqs; cases hqs
    | false =>
      simp only [ht0, Bool.false_eq_true, ↓reduceIte, List.mem_filterMap] at hqs
      rcases hqs with ⟨s, hs, hEq⟩
      cases hsm : subMaskHas sm s with
      | false => simp only [hsm, Bool.false_eq_true, ↓reduceIte] at hEq; cases hEq
      | true => simp only [hsm, ↓reduceIte, Option.some.injEq] at hEq; subst hEq; exact hs

private theorem dagApplyPresent_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {nodes : Array DagNode} {dm : DagMem} {m : Mem SymMemVal}
    (hm : dagMemMatches initUndef subs nodes dm m)
    (uid srcTex autoDs srcSubMask : Nat) (dBb dDs : Bool)
    (huidLt : uid < nodes.size) (huidDec : decodeDag nodes uid = .undef) :
    dagMemMatches initUndef subs nodes (dagApplyPresent subs dm uid srcTex autoDs srcSubMask dBb dDs)
      (applyPresentMem symAlgebra srcTex autoDs srcSubMask dBb dDs m) := by
  unfold dagApplyPresent applyPresentMem
  have h1 : dagMemMatches initUndef subs nodes
      (if dBb && srcTex != 0 then dagMemUpdateSub subs dm srcTex 0 srcSubMask uid else dm)
      (if dBb && srcTex != 0 then memUpdateSub m srcTex 0 srcSubMask .undef else m) := by
    cases (dBb && srcTex != 0) with
    | false => exact hm
    | true => exact dagMemUpdateSub_spec hm srcTex 0 srcSubMask uid .undef huidLt huidDec
  cases (dDs && autoDs != 0) with
  | false => exact h1
  | true =>
    have h2 := dagMemUpdateSub_spec h1 autoDs 1 0 uid .undef huidLt huidDec
    exact dagMemUpdateSub_spec h2 autoDs 2 0 uid .undef huidLt huidDec

private theorem dagApplyD3d9ClearColors_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dm : DagMem} {m : Mem SymMemVal} {ds : DagStore}
    (hwf : dagWf ds.nodes) (hm : dagMemMatches initUndef subs ds.nodes dm m) (hsNd : subs.Nodup)
    (opId cTag : Nat) (fullCov : Bool) (rts rtSubs : List Nat) :
    dagWf (dagApplyD3d9ClearColors initUndef subs dm ds opId cTag fullCov rts rtSubs).2.nodes ∧
    dagExtends ds.nodes (dagApplyD3d9ClearColors initUndef subs dm ds opId cTag fullCov rts rtSubs).2.nodes ∧
    dagMemMatches initUndef subs
      (dagApplyD3d9ClearColors initUndef subs dm ds opId cTag fullCov rts rtSubs).2.nodes
      (dagApplyD3d9ClearColors initUndef subs dm ds opId cTag fullCov rts rtSubs).1
      (applyD3d9ClearColors symAlgebra opId cTag fullCov rts rtSubs (List.range 4) m) := by
  let stepFn : (DagMem × DagStore) → Nat → (DagMem × DagStore) := fun (c, s0) s =>
    let tex := getNatAt rts s 0
    if tex == 0 then (c, s0)
    else
      let sm := getNatAt rtSubs s 0
      if fullCov then
        let (cid, s1) := s0.intern (.clear opId cTag)
        (dagMemUpdateSub subs c tex 0 sm cid, s1)
      else dagMemMapSub initUndef subs c s0 tex 0 sm opId cTag
  have hAux : ∀ (slots : List Nat) (cur : DagMem) (sa : DagStore) (cm : Mem SymMemVal),
      dagWf sa.nodes → dagMemMatches initUndef subs sa.nodes cur cm →
      dagWf (slots.foldl stepFn (cur, sa)).2.nodes ∧
      dagExtends sa.nodes (slots.foldl stepFn (cur, sa)).2.nodes ∧
      dagMemMatches initUndef subs (slots.foldl stepFn (cur, sa)).2.nodes
        (slots.foldl stepFn (cur, sa)).1
        (applyD3d9ClearColors symAlgebra opId cTag fullCov rts rtSubs slots cm) := by
    intro slots
    induction slots with
    | nil => intro cur sa cm hwa hcm; exact ⟨hwa, dagExtends_refl _, hcm⟩
    | cons s ss ih =>
      intro cur sa cm hwa hcm
      simp only [List.foldl_cons, applyD3d9ClearColors]
      cases ht : (getNatAt rts s 0 == 0) with
      | true =>
        simp only [↓reduceIte]
        have hstepEq : stepFn (cur, sa) s = (cur, sa) := by dsimp only [stepFn]; simp [ht]
        rw [hstepEq]; exact ih cur sa cm hwa hcm
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        cases fullCov with
        | false =>
          simp only [Bool.false_eq_true, ↓reduceIte]
          have hstepEq : stepFn (cur, sa) s =
              dagMemMapSub initUndef subs cur sa (getNatAt rts s 0) 0 (getNatAt rtSubs s 0) opId cTag := by
            dsimp only [stepFn]; simp [ht]
          rw [hstepEq]
          have hM := dagMemMapSub_spec hwa hcm hsNd (getNatAt rts s 0) 0 (getNatAt rtSubs s 0) opId cTag
          have hR := ih _ _ _ hM.1 hM.2.2
          exact ⟨hR.1, dagExtends_trans hM.2.1 hR.2.1, hR.2.2⟩
        | true =>
          simp only [↓reduceIte]
          let cid := (sa.intern (.clear opId cTag)).1
          let s1 := (sa.intern (.clear opId cTag)).2
          have hstepEq : stepFn (cur, sa) s =
              (dagMemUpdateSub subs cur (getNatAt rts s 0) 0 (getNatAt rtSubs s 0) cid, s1) := by
            dsimp only [stepFn]; simp [ht, cid, s1]
          rw [hstepEq]
          have hIS := intern_spec sa (.clear opId cTag) hwa (by simp [DagNode.children])
          have hcm1 := dagMemMatches_ext hwa hIS.2.1 hcm
          have hUp := dagMemUpdateSub_spec hcm1 (getNatAt rts s 0) 0 (getNatAt rtSubs s 0)
            cid (symAlgebra.mkClear opId cTag) hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
          have hR := ih _ _ _ hIS.1 hUp
          exact ⟨hR.1, dagExtends_trans hIS.2.1 hR.2.1, hR.2.2⟩
  exact hAux (List.range 4) dm ds m hwf hm

private theorem dagApplyDrawColorSlots_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {nodes : Array DagNode} {dm : DagMem} {m : Mem SymMemVal}
    (hm : dagMemMatches initUndef subs nodes dm m)
    (slotTex slotSub : Nat → Nat) (mask val : Nat) (symVal : SymMemVal)
    (hsz : val < nodes.size) (hval : decodeDag nodes val = symVal) :
    dagMemMatches initUndef subs nodes (dagApplyDrawColorSlots subs slotTex slotSub mask val dm)
      (applyDrawColorSlots slotTex slotSub mask symVal (List.range 4) m) := by
  have hAux : ∀ (slots : List Nat) (cur : DagMem) (cm : Mem SymMemVal),
      dagMemMatches initUndef subs nodes cur cm →
      dagMemMatches initUndef subs nodes
        (slots.foldl (fun c s =>
          let t := slotTex s
          if t != 0 && hasBit mask s then dagMemUpdateSub subs c t 0 (slotSub s) val else c) cur)
        (applyDrawColorSlots slotTex slotSub mask symVal slots cm) := by
    intro slots
    induction slots with
    | nil => intro cur cm hcm; exact hcm
    | cons s ss ih =>
      intro cur cm hcm
      simp only [List.foldl_cons, applyDrawColorSlots]
      cases (slotTex s != 0 && hasBit mask s) with
      | false => exact ih cur cm hcm
      | true => exact ih _ _ (dagMemUpdateSub_spec hcm (slotTex s) 0 (slotSub s) val symVal hsz hval)
  exact hAux (List.range 4) dm m hm

private theorem stepD3d9Dag_refines {initUndef : List (Nat × Nat)} {subs : List Nat}
    (hsNd : subs.Nodup) {st : D3d9DagState} {ds : DagStore} {ss : D3d9State SymMemVal}
    {op : D3d9Op} (hwf : dagWf ds.nodes) (hm : dagMemMatches initUndef subs ds.nodes st.mem ss.mem)
    (hObs : st.obs.map (mapObs (decodeDag ds.nodes)) = ss.obs)
    (hObsB : obsBounded ds.nodes.size st.obs) (hDc : st.drawCount = ss.drawCount)
    (hSub : d3d9OpSubsOk subs op) :
    dagWf (stepD3d9Dag initUndef subs st ds op).2.nodes ∧
    dagExtends ds.nodes (stepD3d9Dag initUndef subs st ds op).2.nodes ∧
    dagMemMatches initUndef subs (stepD3d9Dag initUndef subs st ds op).2.nodes
      (stepD3d9Dag initUndef subs st ds op).1.mem (stepD3d9 symAlgebra subs ss op).mem ∧
    (stepD3d9Dag initUndef subs st ds op).1.obs.map
      (mapObs (decodeDag (stepD3d9Dag initUndef subs st ds op).2.nodes)) =
      (stepD3d9 symAlgebra subs ss op).obs ∧
    obsBounded (stepD3d9Dag initUndef subs st ds op).2.nodes.size
      (stepD3d9Dag initUndef subs st ds op).1.obs ∧
    (stepD3d9Dag initUndef subs st ds op).1.drawCount = (stepD3d9 symAlgebra subs ss op).drawCount := by
  cases op with
  | clear opId rts dsTex aspects fullCov cTag zTag sTag rtSubs dsSub =>
    unfold stepD3d9Dag stepD3d9; dsimp only
    let p1 : DagMem × DagStore :=
      if (aspects &&& 1) != 0 then
        dagApplyD3d9ClearColors initUndef subs st.mem ds opId cTag fullCov rts rtSubs
      else (st.mem, ds)
    let sm1 : Mem SymMemVal :=
      if (aspects &&& 1) != 0 then
        applyD3d9ClearColors symAlgebra opId cTag fullCov rts rtSubs (List.range 4) ss.mem
      else ss.mem
    have hc1 : dagWf p1.2.nodes ∧ dagExtends ds.nodes p1.2.nodes ∧
        dagMemMatches initUndef subs p1.2.nodes p1.1 sm1 := by
      dsimp only [p1, sm1]
      cases ((aspects &&& 1) != 0) with
      | false => exact ⟨hwf, dagExtends_refl _, hm⟩
      | true => exact dagApplyD3d9ClearColors_spec hwf hm hsNd opId cTag fullCov rts rtSubs
    let p2 : DagMem × DagStore :=
      if (aspects &&& 2) != 0 && dsTex != 0 then
        if fullCov then
          let (cid, s') := p1.2.intern (.clear opId zTag)
          (dagMemUpdateSub subs p1.1 dsTex 1 dsSub cid, s')
        else dagMemMapSub initUndef subs p1.1 p1.2 dsTex 1 dsSub opId zTag
      else p1
    let sm2 : Mem SymMemVal :=
      applyClearAspect symAlgebra opId zTag dsTex 1 dsSub ((aspects &&& 2) != 0 && dsTex != 0) fullCov sm1
    have hc2 : dagWf p2.2.nodes ∧ dagExtends p1.2.nodes p2.2.nodes ∧
        dagMemMatches initUndef subs p2.2.nodes p2.1 sm2 := by
      dsimp only [p2, sm2]; unfold applyClearAspect
      cases ((aspects &&& 2) != 0 && dsTex != 0) with
      | false => exact ⟨hc1.1, dagExtends_refl _, hc1.2.2⟩
      | true =>
        cases fullCov with
        | false => exact dagMemMapSub_spec hc1.1 hc1.2.2 hsNd dsTex 1 dsSub opId zTag
        | true =>
          have hIS := intern_spec p1.2 (.clear opId zTag) hc1.1 (by simp [DagNode.children])
          exact ⟨hIS.1, hIS.2.1, dagMemUpdateSub_spec (dagMemMatches_ext hc1.1 hIS.2.1 hc1.2.2)
            dsTex 1 dsSub _ (symAlgebra.mkClear opId zTag) hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)⟩
    let p3 : DagMem × DagStore :=
      if (aspects &&& 4) != 0 && dsTex != 0 then
        if fullCov then
          let (cid, s') := p2.2.intern (.clear opId sTag)
          (dagMemUpdateSub subs p2.1 dsTex 2 dsSub cid, s')
        else dagMemMapSub initUndef subs p2.1 p2.2 dsTex 2 dsSub opId sTag
      else p2
    let sm3 : Mem SymMemVal :=
      applyClearAspect symAlgebra opId sTag dsTex 2 dsSub ((aspects &&& 4) != 0 && dsTex != 0) fullCov sm2
    have hc3 : dagWf p3.2.nodes ∧ dagExtends p2.2.nodes p3.2.nodes ∧
        dagMemMatches initUndef subs p3.2.nodes p3.1 sm3 := by
      dsimp only [p3, sm3]; unfold applyClearAspect
      cases ((aspects &&& 4) != 0 && dsTex != 0) with
      | false => exact ⟨hc2.1, dagExtends_refl _, hc2.2.2⟩
      | true =>
        cases fullCov with
        | false => exact dagMemMapSub_spec hc2.1 hc2.2.2 hsNd dsTex 2 dsSub opId sTag
        | true =>
          have hIS := intern_spec p2.2 (.clear opId sTag) hc2.1 (by simp [DagNode.children])
          exact ⟨hIS.1, hIS.2.1, dagMemUpdateSub_spec (dagMemMatches_ext hc2.1 hIS.2.1 hc2.2.2)
            dsTex 2 dsSub _ (symAlgebra.mkClear opId sTag) hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)⟩
    have heAll := dagExtends_trans hc1.2.1 (dagExtends_trans hc2.2.1 hc3.2.1)
    exact ⟨hc3.1, heAll, hc3.2.2, by rw [dagObs_ext hwf heAll st.obs hObsB, hObs],
           obsBounded_mono heAll.1 hObsB, hDc⟩
  | draw opId rts dsTex cwm wD wS foC foD foS rD rS samp hq rtSubs dsSub _fw =>
    unfold stepD3d9Dag stepD3d9; dsimp only
    split
    · exact ⟨hwf, dagExtends_refl _, hm, hObs, hObsB, hDc⟩
    · let deps := canonDeps3 (expandSubDeps subs (samp ++
        ((List.range 4).filterMap fun s =>
          let t := getNatAt rts s 0
          if t != 0 && hasBit cwm s && !hasBit foC s then some (t, 0, getNatAt rtSubs s 0) else none) ++
        (if dsTex != 0 && (rD || (wD && !foD)) then [(dsTex, 1, dsSub)] else []) ++
        (if dsTex != 0 && (rS || (wS && !foS)) then [(dsTex, 2, dsSub)] else [])))
      have hCol := dagCollectDrawInputs_spec (initUndef := initUndef) (subs := subs)
        (fun _ _ _ => st.mem) ss.mem hwf (fun t a s hs => hm t a s hs)
        deps (expandSubDeps_in_subs subs _)
      let colPair := dagCollectDrawInputs initUndef (fun _ _ _ => st.mem) ds deps
      have hInt := intern_spec colPair.2 (.draw opId colPair.1) hCol.1
        (fun c hc => by
          rcases List.mem_map.mp hc with ⟨x, hx, rfl⟩
          exact hCol.2.2.1 x hx)
      let vid := (colPair.2.intern (.draw opId colPair.1)).1
      let ds2 := (colPair.2.intern (.draw opId colPair.1)).2
      let val := symAlgebra.mkDraw opId (deps.map fun (t, a, s) => (t, a, s, ss.mem t a s))
      have hValEq : decodeDag ds2.nodes vid = val := by
        rw [hInt.2.2.2.2]; dsimp only [symOfDagNode, val, symAlgebra]
        congr 1
        have hExtMap :
            colPair.1.map (fun (t, a, s, v) => (t, a, s, decodeDag ds2.nodes v)) =
            colPair.1.map (fun (t, a, s, v) => (t, a, s, decodeDag colPair.2.nodes v)) := by
          apply List.map_congr_left
          intro x hx
          rcases x with ⟨xt, xa, xs, xv⟩
          exact congrArg (fun z => (xt, xa, xs, z)) (decodeDag_ext hCol.1 hInt.2.1 (hCol.2.2.1 _ hx))
        exact hExtMap.trans hCol.2.2.2
      have he12 := dagExtends_trans hCol.2.1 hInt.2.1
      have hmc := dagApplyDrawColorSlots_spec (dagMemMatches_ext hwf he12 hm)
        (fun s => getNatAt rts s 0) (fun s => getNatAt rtSubs s 0) cwm vid val hInt.2.2.1 hValEq
      have hmd : dagMemMatches initUndef subs ds2.nodes
          (dagApplyDrawAspect subs (wD && dsTex != 0) dsTex 1 dsSub vid
            (dagApplyDrawColorSlots subs (fun s => getNatAt rts s 0) (fun s => getNatAt rtSubs s 0) cwm vid st.mem))
          (applyDrawAspect (wD && dsTex != 0) dsTex 1 dsSub val
            (applyDrawColorSlots (fun s => getNatAt rts s 0) (fun s => getNatAt rtSubs s 0) cwm val (List.range 4) ss.mem)) := by
        unfold dagApplyDrawAspect applyDrawAspect
        cases (wD && dsTex != 0) with
        | false => exact hmc
        | true => exact dagMemUpdateSub_spec hmc dsTex 1 dsSub vid val hInt.2.2.1 hValEq
      have hms : dagMemMatches initUndef subs ds2.nodes
          (dagApplyDrawAspect subs (wS && dsTex != 0) dsTex 2 dsSub vid
            (dagApplyDrawAspect subs (wD && dsTex != 0) dsTex 1 dsSub vid
              (dagApplyDrawColorSlots subs (fun s => getNatAt rts s 0) (fun s => getNatAt rtSubs s 0) cwm vid st.mem)))
          (applyDrawAspect (wS && dsTex != 0) dsTex 2 dsSub val
            (applyDrawAspect (wD && dsTex != 0) dsTex 1 dsSub val
              (applyDrawColorSlots (fun s => getNatAt rts s 0) (fun s => getNatAt rtSubs s 0) cwm val (List.range 4) ss.mem))) := by
        unfold dagApplyDrawAspect applyDrawAspect
        cases (wS && dsTex != 0) with
        | false => exact hmd
        | true => exact dagMemUpdateSub_spec hmd dsTex 2 dsSub vid val hInt.2.2.1 hValEq
      exact ⟨hInt.1, he12, hms, by rw [dagObs_ext hwf he12 st.obs hObsB, hObs],
             obsBounded_mono he12.1 hObsB, congrArg (· + 1) hDc⟩
  | surfaceOp opId srcTex srcAsp dstTex dstAsp fullOver valTag ssm dsm =>
    unfold stepD3d9Dag stepD3d9; dsimp only
    cases hd0 : (dstTex == 0) with
    | true => simp only [↓reduceIte]; exact ⟨hwf, dagExtends_refl _, hm, hObs, hObsB, hDc⟩
    | false =>
      simp only [Bool.false_eq_true, ↓reduceIte]
      have hC := dagMemCopySub_spec hwf hm hsNd opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag hSub
      exact ⟨hC.1, hC.2.1, hC.2.2, by rw [dagObs_ext hwf hC.2.1 st.obs hObsB, hObs],
             obsBounded_mono hC.2.1.1 hObsB, hDc⟩
  | query opId =>
    unfold stepD3d9Dag stepD3d9; dsimp only
    exact ⟨hwf, dagExtends_refl _, hm, by simp [List.map_append, hObs, mapObs, hDc],
           fun o ho => by
             rcases List.mem_append.mp ho with h1 | h2
             · exact hObsB o h1
             · simp at h2; subst h2; trivial,
           hDc⟩
  | readback opId srcTex srcSub _ssm =>
    unfold stepD3d9Dag stepD3d9; dsimp only
    have hG := dagMemGetId_spec hwf hm srcTex 0 srcSub hSub
    exact ⟨hG.1, hG.2.1, dagMemMatches_ext hwf hG.2.1 hm,
           by simp only [List.map_append, List.map_singleton, mapObs]
              rw [dagObs_ext hwf hG.2.1 st.obs hObsB, hObs, hG.2.2.2],
           fun o ho => by
             rcases List.mem_append.mp ho with h1 | h2
             · exact obsBounded_mono hG.2.1.1 hObsB o h1
             · simp at h2; subst h2; exact hG.2.2.1,
           hDc⟩
  | present opId srcTex autoDs dBb dDs srcSub ssm =>
    unfold stepD3d9Dag stepD3d9; dsimp only
    have hG := dagMemGetId_spec hwf hm srcTex 0 srcSub hSub
    let vid := (dagMemGetId initUndef st.mem ds srcTex 0 srcSub).1
    let s0 := (dagMemGetId initUndef st.mem ds srcTex 0 srcSub).2
    have hU := intern_spec s0 .undef hG.1 (by simp [DagNode.children])
    let uid := (s0.intern .undef).1
    let s1 := (s0.intern .undef).2
    have he12 := dagExtends_trans hG.2.1 hU.2.1
    have hm2 := dagMemMatches_ext hwf he12 hm
    exact ⟨hU.1, he12, dagApplyPresent_spec hm2 uid srcTex autoDs ssm dBb dDs hU.2.2.1 (by rw [hU.2.2.2.2]; rfl),
           by simp only [List.map_append, List.map_singleton, mapObs]
              rw [dagObs_ext hwf he12 st.obs hObsB, hObs, decodeDag_ext hG.1 hU.2.1 hG.2.2.1, hG.2.2.2],
           fun o ho => by
             rcases List.mem_append.mp ho with h1 | h2
             · exact obsBounded_mono he12.1 hObsB o h1
             · simp at h2; subst h2; exact Nat.lt_of_lt_of_le hG.2.2.1 hU.2.1.1,
           hDc⟩

private theorem runD3d9Dag_refines {initUndef : List (Nat × Nat)} {subs : List Nat}
    (hsNd : subs.Nodup) (ops : List D3d9Op)
    (st : D3d9DagState) (ds : DagStore) (ss : D3d9State SymMemVal)
    (hwf : dagWf ds.nodes) (hm : dagMemMatches initUndef subs ds.nodes st.mem ss.mem)
    (hObs : st.obs.map (mapObs (decodeDag ds.nodes)) = ss.obs)
    (hObsB : obsBounded ds.nodes.size st.obs) (hDc : st.drawCount = ss.drawCount)
    (hSubs : ∀ op ∈ ops, d3d9OpSubsOk subs op) :
    dagWf (runD3d9Dag initUndef subs ops st ds).2.nodes ∧
    dagExtends ds.nodes (runD3d9Dag initUndef subs ops st ds).2.nodes ∧
    dagMemMatches initUndef subs (runD3d9Dag initUndef subs ops st ds).2.nodes
      (runD3d9Dag initUndef subs ops st ds).1.mem
      (ops.foldl (stepD3d9 symAlgebra subs) ss).mem ∧
    (runD3d9Dag initUndef subs ops st ds).1.obs.map
      (mapObs (decodeDag (runD3d9Dag initUndef subs ops st ds).2.nodes)) =
      (ops.foldl (stepD3d9 symAlgebra subs) ss).obs ∧
    obsBounded (runD3d9Dag initUndef subs ops st ds).2.nodes.size
      (runD3d9Dag initUndef subs ops st ds).1.obs ∧
    (runD3d9Dag initUndef subs ops st ds).1.drawCount =
      (ops.foldl (stepD3d9 symAlgebra subs) ss).drawCount := by
  induction ops generalizing st ds ss with
  | nil => exact ⟨hwf, dagExtends_refl _, hm, hObs, hObsB, hDc⟩
  | cons op rest ih =>
    unfold runD3d9Dag at *
    simp only [List.foldl_cons]
    have h1 := stepD3d9Dag_refines hsNd hwf hm hObs hObsB hDc (hSubs op (List.mem_cons_self ..))
    have h2 := ih (stepD3d9Dag initUndef subs st ds op).1 (stepD3d9Dag initUndef subs st ds op).2
      (stepD3d9 symAlgebra subs ss op) h1.1 h1.2.2.1 h1.2.2.2.1 h1.2.2.2.2.1 h1.2.2.2.2.2
      (fun o ho => hSubs o (List.mem_cons_of_mem _ ho))
    exact ⟨h2.1, dagExtends_trans h1.2.1 h2.2.1, h2.2.2⟩

private def m4SameCtrl (d : Metal4DagState) (s : Metal4State SymMemVal) : Prop :=
  d.passOpen = s.passOpen ∧ d.physColors = s.physColors ∧ d.physDs = s.physDs ∧
  d.logToPhys = s.logToPhys ∧ d.tileReadPhys = s.tileReadPhys ∧
  d.memorylessIds = s.memorylessIds ∧ d.msaaResolveOnlyIds = s.msaaResolveOnlyIds ∧
  d.dirtyWrite = s.dirtyWrite ∧ d.dirtyRead = s.dirtyRead ∧
  d.tileWritten = s.tileWritten ∧ d.fences = s.fences ∧
  d.drawCount = s.drawCount ∧ d.fault = s.fault

private theorem dagApplyM4OpenColors_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dDm : DagMem} {sDm : Mem SymMemVal} {ds : DagStore}
    (hwf0 : dagWf ds.nodes) (hDm : dagMemMatches initUndef subs ds.nodes dDm sDm)
    (cs : List M4ColorAttach) (cur : DagMem) (sa : DagStore) (cm : Mem SymMemVal)
    (hwa : dagWf sa.nodes) (hextA : dagExtends ds.nodes sa.nodes)
    (hcm : dagMemMatches initUndef subs sa.nodes cur cm) :
    dagWf (dagApplyM4OpenColors initUndef subs cs dDm cur sa).2.nodes ∧
    dagExtends sa.nodes (dagApplyM4OpenColors initUndef subs cs dDm cur sa).2.nodes ∧
    dagMemMatches initUndef subs (dagApplyM4OpenColors initUndef subs cs dDm cur sa).2.nodes
      (dagApplyM4OpenColors initUndef subs cs dDm cur sa).1
      (applyM4OpenColors symAlgebra cs sDm cm) := by
  induction cs generalizing cur sa cm with
  | nil => exact ⟨hwa, dagExtends_refl _, hcm⟩
  | cons c cs ih =>
    unfold dagApplyM4OpenColors applyM4OpenColors
    simp only [List.foldl_cons]
    cases h0 : (c.loadAct == 0) with
    | true =>
      have hIS := intern_spec sa .undef hwa (by simp [DagNode.children])
      have hUp := dagMemUpdateSub_spec (dagMemMatches_ext hwa hIS.2.1 hcm)
        c.texId 0 c.subMask (sa.intern .undef).1 .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
      have hR := ih _ _ _ hIS.1 (dagExtends_trans hextA hIS.2.1) hUp
      exact ⟨hR.1, dagExtends_trans hIS.2.1 hR.2.1, hR.2.2⟩
    | false =>
      cases h2 : (c.loadAct == 2) with
      | true =>
        have hIS := intern_spec sa (.clear c.clearOpId c.clearTag) hwa (by simp [DagNode.children])
        have hUp := dagMemUpdateSub_spec (dagMemMatches_ext hwa hIS.2.1 hcm)
          c.texId 0 c.subMask (sa.intern (.clear c.clearOpId c.clearTag)).1
          (symAlgebra.mkClear c.clearOpId c.clearTag) hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
        have hR := ih _ _ _ hIS.1 (dagExtends_trans hextA hIS.2.1) hUp
        exact ⟨hR.1, dagExtends_trans hIS.2.1 hR.2.1, hR.2.2⟩
      | false =>
        have hCp := dagCopyFromMem_spec hwa (dagMemMatches_ext hwf0 hextA hDm) hcm c.texId 0 c.subMask
        have hR := ih _ _ _ hCp.1 (dagExtends_trans hextA hCp.2.1) hCp.2.2
        exact ⟨hR.1, dagExtends_trans hCp.2.1 hR.2.1, hR.2.2⟩

private theorem dagApplyM4OpenDsAspect_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dDm : DagMem} {sDm : Mem SymMemVal} {ds : DagStore}
    (hwf0 : dagWf ds.nodes) (hDm : dagMemMatches initUndef subs ds.nodes dDm sDm)
    (tex asp sm : Nat) (en : Bool) (la co ct : Nat) (cur : DagMem) (sa : DagStore) (cm : Mem SymMemVal)
    (hwa : dagWf sa.nodes) (hextA : dagExtends ds.nodes sa.nodes)
    (hcm : dagMemMatches initUndef subs sa.nodes cur cm) :
    dagWf (dagApplyM4OpenDsAspect initUndef subs tex asp sm en la co ct dDm cur sa).2.nodes ∧
    dagExtends sa.nodes (dagApplyM4OpenDsAspect initUndef subs tex asp sm en la co ct dDm cur sa).2.nodes ∧
    dagMemMatches initUndef subs
      (dagApplyM4OpenDsAspect initUndef subs tex asp sm en la co ct dDm cur sa).2.nodes
      (dagApplyM4OpenDsAspect initUndef subs tex asp sm en la co ct dDm cur sa).1
      (applyM4OpenDsAspect symAlgebra tex asp sm en la co ct sDm cm) := by
  unfold dagApplyM4OpenDsAspect applyM4OpenDsAspect
  cases en with
  | false => simp only [Bool.false_eq_true, ↓reduceIte]; exact ⟨hwa, dagExtends_refl _, hcm⟩
  | true =>
    simp only [↓reduceIte]
    cases h1 : (la == 0) with
    | true =>
      simp only [↓reduceIte]
      have hIS := intern_spec sa .undef hwa (by simp [DagNode.children])
      exact ⟨hIS.1, hIS.2.1, dagMemUpdateSub_spec (dagMemMatches_ext hwa hIS.2.1 hcm)
        tex asp sm (sa.intern .undef).1 .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)⟩
    | false =>
      simp only [Bool.false_eq_true, ↓reduceIte]
      cases h2 : (la == 2) with
      | true =>
        simp only [↓reduceIte]
        have hIS := intern_spec sa (.clear co ct) hwa (by simp [DagNode.children])
        exact ⟨hIS.1, hIS.2.1, dagMemUpdateSub_spec (dagMemMatches_ext hwa hIS.2.1 hcm)
          tex asp sm (sa.intern (.clear co ct)).1 (symAlgebra.mkClear co ct)
          hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)⟩
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        have h := dagCopyFromMem_spec hwa (dagMemMatches_ext hwf0 hextA hDm) hcm tex asp sm
        refine ⟨h.1, h.2.1, fun t a s hs => ?_⟩
        have ⟨hb, hd⟩ := h.2.2 t a s hs
        refine ⟨hb, hd.trans ?_⟩
        by_cases h1 : t = tex <;> by_cases h2 : a = asp <;> cases h3 : subMaskHas sm s <;> simp_all

private theorem dagApplyM4PartialColors_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    (hsNd : subs.Nodup) (opId cTag : Nat) (fullCov : Bool) (lp : List Nat) (cols : List M4ColorAttach)
    (slots : List Nat) (cur : DagMem) (sa : DagStore) (cm : Mem SymMemVal)
    (hwa : dagWf sa.nodes) (hcm : dagMemMatches initUndef subs sa.nodes cur cm) :
    dagWf (dagApplyM4PartialColors initUndef subs opId cTag fullCov lp cols slots cur sa).2.nodes ∧
    dagExtends sa.nodes (dagApplyM4PartialColors initUndef subs opId cTag fullCov lp cols slots cur sa).2.nodes ∧
    dagMemMatches initUndef subs
      (dagApplyM4PartialColors initUndef subs opId cTag fullCov lp cols slots cur sa).2.nodes
      (dagApplyM4PartialColors initUndef subs opId cTag fullCov lp cols slots cur sa).1
      (applyM4PartialColors symAlgebra opId cTag fullCov lp cols slots cm) := by
  induction slots generalizing cur sa cm with
  | nil => exact ⟨hwa, dagExtends_refl _, hcm⟩
  | cons s ss ih =>
    unfold dagApplyM4PartialColors applyM4PartialColors
    simp only [List.foldl_cons, partialColorStep]
    cases getColorAttachAt cols (getNatAt lp s 255) with
    | none => exact ih cur sa cm hwa hcm
    | some ca =>
      dsimp only
      cases (ca.texId != 0) with
      | false => simp only [Bool.false_eq_true, ↓reduceIte]; exact ih cur sa cm hwa hcm
      | true =>
        simp only [↓reduceIte]
        cases fullCov with
        | false =>
          have hM := dagMemMapSub_spec hwa hcm hsNd ca.texId 0 ca.subMask opId cTag
          have hR := ih _ _ _ hM.1 hM.2.2
          exact ⟨hR.1, dagExtends_trans hM.2.1 hR.2.1, hR.2.2⟩
        | true =>
          have hI := intern_spec sa (.clear opId cTag) hwa (by intro _ h; cases h)
          have hcm' := dagMemMatches_ext hwa hI.2.1 hcm
          have hU := dagMemUpdateSub_spec hcm' ca.texId 0 ca.subMask (sa.intern (.clear opId cTag)).1
                       (symAlgebra.mkClear opId cTag) hI.2.2.1 (by rw [hI.2.2.2.2]; rfl)
          have hR := ih _ _ _ hI.1 hU
          exact ⟨hR.1, dagExtends_trans hI.2.1 hR.2.1, hR.2.2⟩

private theorem dagApplyM4CloseColors_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dTm : DagMem} {sTm : Mem SymMemVal} {ds : DagStore}
    (hwf0 : dagWf ds.nodes) (hTm : dagMemMatches initUndef subs ds.nodes dTm sTm)
    (cs : List (M4ColorAttach × Nat)) (cur : DagMem) (sa : DagStore) (cm : Mem SymMemVal)
    (hwa : dagWf sa.nodes) (hextA : dagExtends ds.nodes sa.nodes)
    (hcm : dagMemMatches initUndef subs sa.nodes cur cm) :
    dagWf (dagApplyM4CloseColors initUndef subs cs dTm cur sa).2.nodes ∧
    dagExtends sa.nodes (dagApplyM4CloseColors initUndef subs cs dTm cur sa).2.nodes ∧
    dagMemMatches initUndef subs (dagApplyM4CloseColors initUndef subs cs dTm cur sa).2.nodes
      (dagApplyM4CloseColors initUndef subs cs dTm cur sa).1
      (applyM4CloseColors symAlgebra cs sTm cm) := by
  induction cs generalizing cur sa cm with
  | nil => exact ⟨hwa, dagExtends_refl _, hcm⟩
  | cons p ps ih =>
    rcases p with ⟨ca, fs⟩
    unfold dagApplyM4CloseColors applyM4CloseColors
    simp only [List.foldl_cons]
    cases hfs1 : (fs == 1) with
    | true =>
      have hCp := dagCopyFromMem_spec hwa (dagMemMatches_ext hwf0 hextA hTm) hcm ca.texId 0 ca.subMask
      have hR := ih _ _ _ hCp.1 (dagExtends_trans hextA hCp.2.1) hCp.2.2
      exact ⟨hR.1, dagExtends_trans hCp.2.1 hR.2.1, hR.2.2⟩
    | false =>
      cases hfs3 : (fs == 3) with
      | false =>
        cases hfs0 : (fs == 0) with
        | false => exact ih cur sa cm hwa hextA hcm
        | true =>
          have hIS := intern_spec sa .undef hwa (by simp [DagNode.children])
          have hUp := dagMemUpdateSub_spec (dagMemMatches_ext hwa hIS.2.1 hcm)
            ca.texId 0 ca.subMask (sa.intern .undef).1 .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
          have hR := ih _ _ _ hIS.1 (dagExtends_trans hextA hIS.2.1) hUp
          exact ⟨hR.1, dagExtends_trans hIS.2.1 hR.2.1, hR.2.2⟩
      | true =>
        let pM : DagMem × DagStore :=
          if ca.resolveTexId == 0 then (cur, sa)
          else dagCopyTexFromMem initUndef subs dTm cur sa ca.texId ca.resolveTexId 0 ca.subMask
        let cmM : Mem SymMemVal :=
          if ca.resolveTexId == 0 then cm
          else fun t a s =>
            if t == ca.resolveTexId && a == 0 && subMaskHas ca.subMask s then sTm ca.texId 0 s
            else cm t a s
        have hM1 : dagWf pM.2.nodes ∧ dagExtends sa.nodes pM.2.nodes ∧
            dagMemMatches initUndef subs pM.2.nodes pM.1 cmM := by
          dsimp only [pM, cmM]
          cases (ca.resolveTexId == 0) with
          | true => exact ⟨hwa, dagExtends_refl _, hcm⟩
          | false =>
            exact dagCopyTexFromMem_spec hwa (dagMemMatches_ext hwf0 hextA hTm) hcm
              ca.texId ca.resolveTexId 0 ca.subMask
        cases (ca.resolveTexId != ca.texId) with
        | false =>
          have hR := ih pM.1 pM.2 cmM hM1.1 (dagExtends_trans hextA hM1.2.1) hM1.2.2
          exact ⟨hR.1, dagExtends_trans hM1.2.1 hR.2.1, hR.2.2⟩
        | true =>
          have hIS := intern_spec pM.2 .undef hM1.1 (by simp [DagNode.children])
          have hUp := dagMemUpdateSub_spec (dagMemMatches_ext hM1.1 hIS.2.1 hM1.2.2)
            ca.texId 0 ca.subMask (pM.2.intern .undef).1 .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
          have hR := ih _ _ _ hIS.1 (dagExtends_trans hextA (dagExtends_trans hM1.2.1 hIS.2.1)) hUp
          exact ⟨hR.1, dagExtends_trans hM1.2.1 (dagExtends_trans hIS.2.1 hR.2.1), hR.2.2⟩

private theorem dagApplyM4CloseDsAspect_spec {initUndef : List (Nat × Nat)} {subs : List Nat}
    {dTm : DagMem} {sTm : Mem SymMemVal} {ds : DagStore}
    (hwf0 : dagWf ds.nodes) (hTm : dagMemMatches initUndef subs ds.nodes dTm sTm)
    (tex asp sm : Nat) (en : Bool) (fs : Nat) (cur : DagMem) (sa : DagStore) (cm : Mem SymMemVal)
    (hwa : dagWf sa.nodes) (hextA : dagExtends ds.nodes sa.nodes)
    (hcm : dagMemMatches initUndef subs sa.nodes cur cm) :
    dagWf (dagApplyM4CloseDsAspect initUndef subs tex asp sm en fs dTm cur sa).2.nodes ∧
    dagExtends sa.nodes (dagApplyM4CloseDsAspect initUndef subs tex asp sm en fs dTm cur sa).2.nodes ∧
    dagMemMatches initUndef subs
      (dagApplyM4CloseDsAspect initUndef subs tex asp sm en fs dTm cur sa).2.nodes
      (dagApplyM4CloseDsAspect initUndef subs tex asp sm en fs dTm cur sa).1
      (applyM4CloseDsAspect symAlgebra tex asp sm en fs sTm cm) := by
  unfold dagApplyM4CloseDsAspect applyM4CloseDsAspect
  cases en with
  | false => simp only [Bool.not_false, ↓reduceIte]; exact ⟨hwa, dagExtends_refl _, hcm⟩
  | true =>
    simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    cases hfs1 : (fs == 1) with
    | true =>
      simp only [↓reduceIte]
      have h := dagCopyFromMem_spec hwa (dagMemMatches_ext hwf0 hextA hTm) hcm tex asp sm
      refine ⟨h.1, h.2.1, fun t a s hs => ?_⟩
      have ⟨hb, hd⟩ := h.2.2 t a s hs
      refine ⟨hb, hd.trans ?_⟩
      by_cases h1 : t = tex <;> by_cases h2 : a = asp <;> cases h3 : subMaskHas sm s <;> simp_all
    | false =>
      simp only [Bool.false_eq_true, ↓reduceIte]
      cases hfs03 : (fs == 0 || fs == 3) with
      | false => simp only [Bool.false_eq_true, ↓reduceIte]; exact ⟨hwa, dagExtends_refl _, hcm⟩
      | true =>
        simp only [↓reduceIte]
        have hIS := intern_spec sa .undef hwa (by simp [DagNode.children])
        exact ⟨hIS.1, hIS.2.1, dagMemUpdateSub_spec (dagMemMatches_ext hwa hIS.2.1 hcm)
          tex asp sm (sa.intern .undef).1 .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)⟩

private theorem m4_guard_ref {initUndef : List (Nat × Nat)} {subs : List Nat}
    {ds : DagStore} {p : Prop} [Decidable p] {msg : String}
    {dSt : Metal4DagState} {sSt : Metal4State SymMemVal}
    {dElse : Metal4DagState × DagStore} {sElse : Metal4State SymMemVal}
    (hwf : dagWf ds.nodes)
    (hDm : dagMemMatches initUndef subs ds.nodes dSt.dramMem sSt.dramMem)
    (hTm : dagMemMatches initUndef subs ds.nodes dSt.tileMem sSt.tileMem)
    (hObs : dSt.obs.map (mapObs (decodeDag ds.nodes)) = sSt.obs)
    (hObsB : obsBounded ds.nodes.size dSt.obs)
    (hCtrl : m4SameCtrl dSt sSt)
    (hF : ¬ p →
      dagWf dElse.2.nodes ∧ dagExtends ds.nodes dElse.2.nodes ∧
      dagMemMatches initUndef subs dElse.2.nodes dElse.1.dramMem sElse.dramMem ∧
      dagMemMatches initUndef subs dElse.2.nodes dElse.1.tileMem sElse.tileMem ∧
      dElse.1.obs.map (mapObs (decodeDag dElse.2.nodes)) = sElse.obs ∧
      obsBounded dElse.2.nodes.size dElse.1.obs ∧ m4SameCtrl dElse.1 sElse) :
    dagWf (if p then (dagM4Fail dSt msg, ds) else dElse).2.nodes ∧
    dagExtends ds.nodes (if p then (dagM4Fail dSt msg, ds) else dElse).2.nodes ∧
    dagMemMatches initUndef subs (if p then (dagM4Fail dSt msg, ds) else dElse).2.nodes
      (if p then (dagM4Fail dSt msg, ds) else dElse).1.dramMem
      (if p then m4Fail sSt msg else sElse).dramMem ∧
    dagMemMatches initUndef subs (if p then (dagM4Fail dSt msg, ds) else dElse).2.nodes
      (if p then (dagM4Fail dSt msg, ds) else dElse).1.tileMem
      (if p then m4Fail sSt msg else sElse).tileMem ∧
    (if p then (dagM4Fail dSt msg, ds) else dElse).1.obs.map
      (mapObs (decodeDag (if p then (dagM4Fail dSt msg, ds) else dElse).2.nodes)) =
      (if p then m4Fail sSt msg else sElse).obs ∧
    obsBounded (if p then (dagM4Fail dSt msg, ds) else dElse).2.nodes.size
      (if p then (dagM4Fail dSt msg, ds) else dElse).1.obs ∧
    m4SameCtrl (if p then (dagM4Fail dSt msg, ds) else dElse).1
      (if p then m4Fail sSt msg else sElse) := by
  by_cases h : p
  · simp only [h, ↓reduceIte, dagM4Fail, m4Fail]
    exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB,
           ⟨hCtrl.1, hCtrl.2.1, hCtrl.2.2.1, hCtrl.2.2.2.1, hCtrl.2.2.2.2.1,
            hCtrl.2.2.2.2.2.1, hCtrl.2.2.2.2.2.2.1, hCtrl.2.2.2.2.2.2.2.1,
            hCtrl.2.2.2.2.2.2.2.2.1, hCtrl.2.2.2.2.2.2.2.2.2.1,
            hCtrl.2.2.2.2.2.2.2.2.2.2.1, hCtrl.2.2.2.2.2.2.2.2.2.2.2.1, rfl⟩⟩
  · simp only [h, ↓reduceIte]
    exact hF h

private theorem m4_noop_guard_ref {initUndef : List (Nat × Nat)} {subs : List Nat}
    {ds : DagStore} {p : Prop} [Decidable p]
    {dSt : Metal4DagState} {sSt : Metal4State SymMemVal}
    {dElse : Metal4DagState × DagStore} {sElse : Metal4State SymMemVal}
    (hwf : dagWf ds.nodes)
    (hDm : dagMemMatches initUndef subs ds.nodes dSt.dramMem sSt.dramMem)
    (hTm : dagMemMatches initUndef subs ds.nodes dSt.tileMem sSt.tileMem)
    (hObs : dSt.obs.map (mapObs (decodeDag ds.nodes)) = sSt.obs)
    (hObsB : obsBounded ds.nodes.size dSt.obs)
    (hCtrl : m4SameCtrl dSt sSt)
    (hF : ¬ p →
      dagWf dElse.2.nodes ∧ dagExtends ds.nodes dElse.2.nodes ∧
      dagMemMatches initUndef subs dElse.2.nodes dElse.1.dramMem sElse.dramMem ∧
      dagMemMatches initUndef subs dElse.2.nodes dElse.1.tileMem sElse.tileMem ∧
      dElse.1.obs.map (mapObs (decodeDag dElse.2.nodes)) = sElse.obs ∧
      obsBounded dElse.2.nodes.size dElse.1.obs ∧ m4SameCtrl dElse.1 sElse) :
    dagWf (if p then (dSt, ds) else dElse).2.nodes ∧
    dagExtends ds.nodes (if p then (dSt, ds) else dElse).2.nodes ∧
    dagMemMatches initUndef subs (if p then (dSt, ds) else dElse).2.nodes
      (if p then (dSt, ds) else dElse).1.dramMem (if p then sSt else sElse).dramMem ∧
    dagMemMatches initUndef subs (if p then (dSt, ds) else dElse).2.nodes
      (if p then (dSt, ds) else dElse).1.tileMem (if p then sSt else sElse).tileMem ∧
    (if p then (dSt, ds) else dElse).1.obs.map
      (mapObs (decodeDag (if p then (dSt, ds) else dElse).2.nodes)) =
      (if p then sSt else sElse).obs ∧
    obsBounded (if p then (dSt, ds) else dElse).2.nodes.size
      (if p then (dSt, ds) else dElse).1.obs ∧
    m4SameCtrl (if p then (dSt, ds) else dElse).1 (if p then sSt else sElse) := by
  by_cases h : p
  · simp only [h, ↓reduceIte]
    exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB, hCtrl⟩
  · simp only [h, ↓reduceIte]
    exact hF h

private theorem stepMetal4Dag_refines {initUndef : List (Nat × Nat)} {subs : List Nat}
    (hsNd : subs.Nodup) {st : Metal4DagState} {ds : DagStore} {ss : Metal4State SymMemVal}
    {op : Metal4Op} (hwf : dagWf ds.nodes)
    (hDm : dagMemMatches initUndef subs ds.nodes st.dramMem ss.dramMem)
    (hTm : dagMemMatches initUndef subs ds.nodes st.tileMem ss.tileMem)
    (hObs : st.obs.map (mapObs (decodeDag ds.nodes)) = ss.obs)
    (hObsB : obsBounded ds.nodes.size st.obs)
    (hCtrl : m4SameCtrl st ss)
    (hSub : metal4OpSubsOk subs op) :
    dagWf (stepMetal4Dag initUndef subs st ds op).2.nodes ∧
    dagExtends ds.nodes (stepMetal4Dag initUndef subs st ds op).2.nodes ∧
    dagMemMatches initUndef subs (stepMetal4Dag initUndef subs st ds op).2.nodes
      (stepMetal4Dag initUndef subs st ds op).1.dramMem (stepMetal4 symAlgebra subs ss op).dramMem ∧
    dagMemMatches initUndef subs (stepMetal4Dag initUndef subs st ds op).2.nodes
      (stepMetal4Dag initUndef subs st ds op).1.tileMem (stepMetal4 symAlgebra subs ss op).tileMem ∧
    (stepMetal4Dag initUndef subs st ds op).1.obs.map
      (mapObs (decodeDag (stepMetal4Dag initUndef subs st ds op).2.nodes)) =
      (stepMetal4 symAlgebra subs ss op).obs ∧
    obsBounded (stepMetal4Dag initUndef subs st ds op).2.nodes.size
      (stepMetal4Dag initUndef subs st ds op).1.obs ∧
    m4SameCtrl (stepMetal4Dag initUndef subs st ds op).1 (stepMetal4 symAlgebra subs ss op) := by
  have hRefl : dagWf ds.nodes ∧ dagExtends ds.nodes ds.nodes ∧
      dagMemMatches initUndef subs ds.nodes st.dramMem ss.dramMem ∧
      dagMemMatches initUndef subs ds.nodes st.tileMem ss.tileMem ∧
      st.obs.map (mapObs (decodeDag ds.nodes)) = ss.obs ∧
      obsBounded ds.nodes.size st.obs ∧ m4SameCtrl st ss :=
    ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB, hCtrl⟩
  cases st with | mk dDm dTm dPo dPc dPd dLp dTr dMl dMro dDw dDr dTw dFn dObs dDc dFlt =>
  cases ss with | mk sDm sTm sPo sPc sPd sLp sTr sMl sMro sDw sDr sTw sFn sObs sDc sFlt =>
  rcases hCtrl with ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩
  dsimp only at hDm hTm hObs hObsB
  cases dFlt with
  | some msg => simp only [stepMetal4Dag, stepMetal4, Option.isSome_some, ↓reduceIte]; exact hRefl
  | none =>
    simp only [stepMetal4Dag, stepMetal4, Option.isSome_none, Bool.false_eq_true, ↓reduceIte]
    have hCtrl0 : m4SameCtrl
        { dramMem := dDm, tileMem := dTm, passOpen := dPo, physColors := dPc, physDs := dPd,
          logToPhys := dLp, tileReadPhys := dTr, memorylessIds := dMl, msaaResolveOnlyIds := dMro,
          dirtyWrite := dDw, dirtyRead := dDr, tileWritten := dTw, fences := dFn, obs := dObs,
          drawCount := dDc, fault := none }
        { dramMem := sDm, tileMem := sTm, passOpen := dPo, physColors := dPc, physDs := dPd,
          logToPhys := dLp, tileReadPhys := dTr, memorylessIds := dMl, msaaResolveOnlyIds := dMro,
          dirtyWrite := dDw, dirtyRead := dDr, tileWritten := dTw, fences := dFn, obs := sObs,
          drawCount := dDc, fault := none } :=
      ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩
    cases op with
    | barrier pm cm dv =>
      dsimp only; cases dv <;> exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB,
        ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | fenceUpdate slot pm =>
      exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB,
        ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | fenceWait slot cm =>
      exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB,
        ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | promoteMemoryless tid =>
      dsimp only; cases ht0 : (tid == 0) with
      | true => simp only [↓reduceIte]; exact hRefl
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        have hIS := intern_spec ds .undef hwf (by simp [DagNode.children])
        let uid := (ds.intern .undef).1
        have hDm1 := dagMemMatches_ext hwf hIS.2.1 hDm
        have hTm1 := dagMemMatches_ext hwf hIS.2.1 hTm
        have h1 := dagMemUpdateSub_spec hDm1 tid 0 0 uid .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
        have h2 := dagMemUpdateSub_spec h1 tid 1 0 uid .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
        have h3 := dagMemUpdateSub_spec h2 tid 2 0 uid .undef hIS.2.2.1 (by rw [hIS.2.2.2.2]; rfl)
        exact ⟨hIS.1, hIS.2.1, h3, hTm1,
               by rw [dagObs_ext hwf hIS.2.1 dObs hObsB, hObs], obsBounded_mono hIS.2.1.1 hObsB,
               ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | openPass colors dsOpt initLp =>
      dsimp only
      repeat (apply m4_guard_ref hwf hDm hTm hObs hObsB hCtrl0; intro _)
      have h1 := dagApplyM4OpenColors_spec hwf hDm colors dTm ds sTm hwf (dagExtends_refl _) hTm
      let p1 := dagApplyM4OpenColors initUndef subs colors dDm dTm ds
      let sm1 := applyM4OpenColors symAlgebra colors sDm sTm
      cases dsOpt with
      | none =>
        dsimp only [applyM4OpenDs]
        exact ⟨h1.1, h1.2.1, dagMemMatches_ext hwf h1.2.1 hDm, h1.2.2,
               by rw [dagObs_ext hwf h1.2.1 dObs hObsB, hObs], obsBounded_mono h1.2.1.1 hObsB,
               ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
      | some d =>
        dsimp only [applyM4OpenDs]
        have hD := dagApplyM4OpenDsAspect_spec hwf hDm d.texId 1 d.subMask d.hasDepth d.dLoad d.dClearOp d.dClearTag p1.1 p1.2 sm1 h1.1 h1.2.1 h1.2.2
        have hS := dagApplyM4OpenDsAspect_spec hwf hDm d.texId 2 d.subMask d.hasStencil d.sLoad d.sClearOp d.sClearTag _ _ _
          hD.1 (dagExtends_trans h1.2.1 hD.2.1) hD.2.2
        have heAll := dagExtends_trans h1.2.1 (dagExtends_trans hD.2.1 hS.2.1)
        exact ⟨hS.1, heAll, dagMemMatches_ext hwf heAll hDm, hS.2.2,
               by rw [dagObs_ext hwf heAll dObs hObsB, hObs], obsBounded_mono heAll.1 hObsB,
               ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | setSubpassMap newLp newTp =>
      dsimp only
      repeat (first
        | exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB,
            ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
        | (split; · exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB,
            ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩))
    | draw opId cwm wD wS foC foD foS rD rS ext tileR hq sti =>
      dsimp only
      repeat (apply m4_guard_ref hwf hDm hTm hObs hObsB hCtrl0; intro _)
      apply m4_noop_guard_ref hwf hDm hTm hObs hObsB hCtrl0; intro _
      let slotTex := m4SlotTex dPc dLp
      let slotSub := m4SlotSub dPc dLp
      let dsTex := (dPd.map (·.texId)).getD 0
      let dsSub := (dPd.map (·.subMask)).getD 0
      let colorDeps := (List.range 4).filterMap fun s =>
        let t := slotTex s
        if t != 0 && hasBit cwm s && !hasBit foC s then some (t, 0, slotSub s) else none
      let depthDeps := if dsTex != 0 && (rD || (wD && !foD)) then [(dsTex, 1, dsSub)] else []
      let stencilDeps := if dsTex != 0 && (rS || (wS && !foS)) then [(dsTex, 2, dsSub)] else []
      let tileDeps :=
        match sti with
        | some sList =>
          sList.filterMap fun (p : Nat × Nat) =>
            match getColorAttachAt dPc (getNatAt dLp p.2 255) with
            | some c => some (c.texId, 0, c.subMask)
            | none => none
        | none =>
          let activeTileCols := dTr.filterMap (getColorAttachAt dPc)
          tileR.map fun t =>
            let sm := match activeTileCols.find? (fun (c : M4ColorAttach) => c.texId == t) with
              | some c => c.subMask | none => 0
            (t, 0, sm)
      let extSet := expandSubDeps subs ext
      let deps := canonDeps3 (expandSubDeps subs (ext ++ tileDeps ++ colorDeps ++ depthDeps ++ stencilDeps))
      let readFrom : Nat → Nat → Nat → DagMem := fun t a s =>
        if extSet.contains (t, a, s) then dDm
        else if a == 0 && isAttachedColorSub dPc t s then dTm
        else if isBoundDsSub dPd t a s then dTm
        else dDm
      let readMem : Nat → Nat → Nat → SymMemVal := fun t a s =>
        if extSet.contains (t, a, s) then sDm t a s
        else m4ReadVal dPc dPd sTm sDm t a s
      have hCol := dagCollectDrawInputs_spec (initUndef := initUndef) (subs := subs)
        readFrom readMem hwf
        (fun t a s hs => by
          dsimp only [readFrom, readMem]
          cases (extSet.contains (t, a, s)) with
          | true => simp only [↓reduceIte]; exact hDm t a s hs
          | false =>
            simp only [Bool.false_eq_true, ↓reduceIte]
            unfold m4ReadVal
            cases hca : (a == 0 && isAttachedColorSub dPc t s) with
            | true =>
              simp only [↓reduceIte]
              have ha0 : a = 0 := beq_iff_eq.mp (Bool.and_eq_true _ _ |>.mp hca).1
              subst ha0; exact hTm t 0 s hs
            | false =>
              simp only [Bool.false_eq_true, ↓reduceIte]
              cases (isBoundDsSub dPd t a s) with
              | true => simp only [↓reduceIte]; exact hTm t a s hs
              | false => simp only [Bool.false_eq_true, ↓reduceIte]; exact hDm t a s hs)
        deps (expandSubDeps_in_subs subs _)
      let colPair := dagCollectDrawInputs initUndef readFrom ds deps
      have hInt := intern_spec colPair.2 (.draw opId colPair.1) hCol.1
        (fun c hc => by
          rcases List.mem_map.mp hc with ⟨x, hx, rfl⟩
          exact hCol.2.2.1 x hx)
      let vid := (colPair.2.intern (.draw opId colPair.1)).1
      let ds2 := (colPair.2.intern (.draw opId colPair.1)).2
      let val := symAlgebra.mkDraw opId (deps.map fun (t, a, s) => (t, a, s, readMem t a s))
      have hValEq : decodeDag ds2.nodes vid = val := by
        rw [hInt.2.2.2.2]; dsimp only [symOfDagNode, val, symAlgebra]
        congr 1
        have hExtMap :
            colPair.1.map (fun (t, a, s, v) => (t, a, s, decodeDag ds2.nodes v)) =
            colPair.1.map (fun (t, a, s, v) => (t, a, s, decodeDag colPair.2.nodes v)) := by
          apply List.map_congr_left
          intro x hx
          rcases x with ⟨xt, xa, xs, xv⟩
          exact congrArg (fun z => (xt, xa, xs, z)) (decodeDag_ext hCol.1 hInt.2.1 (hCol.2.2.1 _ hx))
        exact hExtMap.trans hCol.2.2.2
      have he12 := dagExtends_trans hCol.2.1 hInt.2.1
      have hDm1 := dagMemMatches_ext hwf he12 hDm
      have hmc := dagApplyDrawColorSlots_spec (dagMemMatches_ext hwf he12 hTm)
        slotTex slotSub cwm vid val hInt.2.2.1 hValEq
      have hmd : dagMemMatches initUndef subs ds2.nodes
          (dagApplyDrawAspect subs (wD && dsTex != 0) dsTex 1 dsSub vid
            (dagApplyDrawColorSlots subs slotTex slotSub cwm vid dTm))
          (applyDrawAspect (wD && dsTex != 0) dsTex 1 dsSub val
            (applyDrawColorSlots slotTex slotSub cwm val (List.range 4) sTm)) := by
        unfold dagApplyDrawAspect applyDrawAspect
        cases (wD && dsTex != 0) with
        | false => exact hmc
        | true => exact dagMemUpdateSub_spec hmc dsTex 1 dsSub vid val hInt.2.2.1 hValEq
      have hms : dagMemMatches initUndef subs ds2.nodes
          (dagApplyDrawAspect subs (wS && dsTex != 0) dsTex 2 dsSub vid
            (dagApplyDrawAspect subs (wD && dsTex != 0) dsTex 1 dsSub vid
              (dagApplyDrawColorSlots subs slotTex slotSub cwm vid dTm)))
          (applyDrawAspect (wS && dsTex != 0) dsTex 2 dsSub val
            (applyDrawAspect (wD && dsTex != 0) dsTex 1 dsSub val
              (applyDrawColorSlots slotTex slotSub cwm val (List.range 4) sTm))) := by
        unfold dagApplyDrawAspect applyDrawAspect
        cases (wS && dsTex != 0) with
        | false => exact hmd
        | true => exact dagMemUpdateSub_spec hmd dsTex 2 dsSub vid val hInt.2.2.1 hValEq
      exact ⟨hInt.1, he12, hDm1, hms, by rw [dagObs_ext hwf he12 dObs hObsB, hObs],
             obsBounded_mono he12.1 hObsB,
             ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | partialClear opId aspects cTag zTag sTag fullCov =>
      dsimp only
      split
      · exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB,
          ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
      · let p1 : DagMem × DagStore :=
          if (aspects &&& 1) != 0 then
            dagApplyM4PartialColors initUndef subs opId cTag fullCov dLp dPc (List.range 4) dTm ds
          else (dTm, ds)
        let sm1 : Mem SymMemVal :=
          if (aspects &&& 1) != 0 then
            applyM4PartialColors symAlgebra opId cTag fullCov dLp dPc (List.range 4) sTm
          else sTm
        have h1 : dagWf p1.2.nodes ∧ dagExtends ds.nodes p1.2.nodes ∧
            dagMemMatches initUndef subs p1.2.nodes p1.1 sm1 := by
          dsimp only [p1, sm1]
          cases ((aspects &&& 1) != 0) with
          | false => exact ⟨hwf, dagExtends_refl _, hTm⟩
          | true => exact dagApplyM4PartialColors_spec hsNd opId cTag fullCov dLp dPc (List.range 4) dTm ds sTm hwf hTm
        cases dPd with
        | none =>
          dsimp only [applyM4PartialDs]
          exact ⟨h1.1, h1.2.1, dagMemMatches_ext hwf h1.2.1 hDm, h1.2.2,
                 by rw [dagObs_ext hwf h1.2.1 dObs hObsB, hObs], obsBounded_mono h1.2.1.1 hObsB,
                 ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
        | some d =>
          dsimp only [applyM4PartialDs]
          let pD : DagMem × DagStore :=
            if (aspects &&& 2) != 0 && d.hasDepth then
              if fullCov then
                let (cid, s') := p1.2.intern (.clear opId zTag)
                (dagMemUpdateSub subs p1.1 d.texId 1 d.subMask cid, s')
              else dagMemMapSub initUndef subs p1.1 p1.2 d.texId 1 d.subMask opId zTag else p1
          have hD : dagWf pD.2.nodes ∧ dagExtends p1.2.nodes pD.2.nodes ∧
              dagMemMatches initUndef subs pD.2.nodes pD.1
                (applyM4PartialDsAspect symAlgebra opId zTag d.texId 1 d.subMask
                  ((aspects &&& 2) != 0 && d.hasDepth) fullCov sm1) := by
            dsimp only [pD]; unfold applyM4PartialDsAspect
            cases ((aspects &&& 2) != 0 && d.hasDepth) with
            | false => exact ⟨h1.1, dagExtends_refl _, h1.2.2⟩
            | true =>
              cases fullCov with
              | false => exact dagMemMapSub_spec h1.1 h1.2.2 hsNd d.texId 1 d.subMask opId zTag
              | true =>
                have hI := intern_spec p1.2 (.clear opId zTag) h1.1 (by intro _ h; cases h)
                have hcm' := dagMemMatches_ext h1.1 hI.2.1 h1.2.2
                exact ⟨hI.1, hI.2.1,
                       dagMemUpdateSub_spec hcm' d.texId 1 d.subMask (p1.2.intern (.clear opId zTag)).1
                         (symAlgebra.mkClear opId zTag) hI.2.2.1 (by rw [hI.2.2.2.2]; rfl)⟩
          let pS : DagMem × DagStore :=
            if (aspects &&& 4) != 0 && d.hasStencil then
              if fullCov then
                let (cid, s') := pD.2.intern (.clear opId sTag)
                (dagMemUpdateSub subs pD.1 d.texId 2 d.subMask cid, s')
              else dagMemMapSub initUndef subs pD.1 pD.2 d.texId 2 d.subMask opId sTag else pD
          have hS : dagWf pS.2.nodes ∧ dagExtends pD.2.nodes pS.2.nodes ∧
              dagMemMatches initUndef subs pS.2.nodes pS.1
                (applyM4PartialDsAspect symAlgebra opId sTag d.texId 2 d.subMask
                  ((aspects &&& 4) != 0 && d.hasStencil) fullCov
                  (applyM4PartialDsAspect symAlgebra opId zTag d.texId 1 d.subMask
                    ((aspects &&& 2) != 0 && d.hasDepth) fullCov sm1)) := by
            dsimp only [pS]; unfold applyM4PartialDsAspect
            cases ((aspects &&& 4) != 0 && d.hasStencil) with
            | false => exact ⟨hD.1, dagExtends_refl _, hD.2.2⟩
            | true =>
              cases fullCov with
              | false => exact dagMemMapSub_spec hD.1 hD.2.2 hsNd d.texId 2 d.subMask opId sTag
              | true =>
                have hI := intern_spec pD.2 (.clear opId sTag) hD.1 (by intro _ h; cases h)
                have hcm' := dagMemMatches_ext hD.1 hI.2.1 hD.2.2
                exact ⟨hI.1, hI.2.1,
                       dagMemUpdateSub_spec hcm' d.texId 2 d.subMask (pD.2.intern (.clear opId sTag)).1
                         (symAlgebra.mkClear opId sTag) hI.2.2.1 (by rw [hI.2.2.2.2]; rfl)⟩
          have heAll := dagExtends_trans h1.2.1 (dagExtends_trans hD.2.1 hS.2.1)
          change dagWf pS.2.nodes ∧ dagExtends ds.nodes pS.2.nodes ∧
            dagMemMatches initUndef subs pS.2.nodes dDm sDm ∧
            dagMemMatches initUndef subs pS.2.nodes pS.1 _ ∧ _
          exact ⟨hS.1, heAll, dagMemMatches_ext hwf heAll hDm, hS.2.2,
                 by rw [dagObs_ext hwf heAll dObs hObsB, hObs], obsBounded_mono heAll.1 hObsB,
                 ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | closePass fCols fD fS =>
      dsimp only
      apply m4_guard_ref hwf hDm hTm hObs hObsB
        ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩; intro _
      apply m4_guard_ref hwf hDm hTm hObs hObsB
        ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩; intro _
      let resolvedColors := dPc.zipIdx.map fun (c, idx) => (c, if c.storeAct == 2 then getNatAt fCols idx 2 else c.storeAct)
      have h1 := dagApplyM4CloseColors_spec hwf hTm resolvedColors dDm ds sDm hwf (dagExtends_refl _) hDm
      let p1 := dagApplyM4CloseColors initUndef subs resolvedColors dTm dDm ds
      let sm1 := applyM4CloseColors symAlgebra resolvedColors sTm sDm
      let dsRes := dPd.map (fun d => (d, if d.hasDepth && d.dStore == 2 then fD else d.dStore,
                                         if d.hasStencil && d.sStore == 2 then fS else d.sStore))
      let p2 : DagMem × DagStore := match dsRes with
        | none => p1
        | some (d, fd, fst) =>
          let d1 := dagApplyM4CloseDsAspect initUndef subs d.texId 1 d.subMask d.hasDepth fd dTm p1.1 p1.2
          dagApplyM4CloseDsAspect initUndef subs d.texId 2 d.subMask d.hasStencil fst dTm d1.1 d1.2
      have h2 : dagWf p2.2.nodes ∧ dagExtends p1.2.nodes p2.2.nodes ∧
          dagMemMatches initUndef subs p2.2.nodes p2.1 (applyM4CloseDs symAlgebra dsRes sTm sm1) := by
        dsimp only [p2, dsRes]
        cases dPd with
        | none => exact ⟨h1.1, dagExtends_refl _, h1.2.2⟩
        | some d =>
          unfold applyM4CloseDs; dsimp only
          have hD := dagApplyM4CloseDsAspect_spec hwf hTm d.texId 1 d.subMask d.hasDepth
            (if d.hasDepth && d.dStore == 2 then fD else d.dStore) p1.1 p1.2 sm1 h1.1 h1.2.1 h1.2.2
          have hS := dagApplyM4CloseDsAspect_spec hwf hTm d.texId 2 d.subMask d.hasStencil
            (if d.hasStencil && d.sStore == 2 then fS else d.sStore) _ _ _
            hD.1 (dagExtends_trans h1.2.1 hD.2.1) hD.2.2
          exact ⟨hS.1, dagExtends_trans hD.2.1 hS.2.1, hS.2.2⟩
      have heAll := dagExtends_trans h1.2.1 h2.2.1
      exact ⟨h2.1, heAll, h2.2.2, dagMemMatches_ext hwf heAll hTm,
             by rw [dagObs_ext hwf heAll dObs hObsB, hObs], obsBounded_mono heAll.1 hObsB,
             ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | computeBlit opId srcTex srcAsp dstTex dstAsp fullOver valTag stageBit ssm dsm =>
      dsimp only
      apply m4_guard_ref hwf hDm hTm hObs hObsB hCtrl0; intro _
      cases hd0 : (dstTex == 0) with
      | true => simp only [↓reduceIte]; exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB, hCtrl0⟩
      | false =>
        simp only [Bool.false_eq_true, ↓reduceIte]
        repeat (apply m4_guard_ref hwf hDm hTm hObs hObsB hCtrl0; intro _)
        have hC := dagMemCopySub_spec hwf hDm hsNd opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag hSub
        exact ⟨hC.1, hC.2.1, hC.2.2, dagMemMatches_ext hwf hC.2.1 hTm,
               by rw [dagObs_ext hwf hC.2.1 dObs hObsB, hObs], obsBounded_mono hC.2.1.1 hObsB,
               ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | query opId =>
      dsimp only
      exact ⟨hwf, dagExtends_refl _, hDm, hTm, by simp [List.map_append, hObs, mapObs],
             fun o ho => by
               rcases List.mem_append.mp ho with h1 | h2
               · exact hObsB o h1
               · simp at h2; subst h2; trivial,
             ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | readback opId srcTex srcSub _ssm =>
      dsimp only
      repeat (apply m4_guard_ref hwf hDm hTm hObs hObsB hCtrl0; intro _)
      have hG := dagMemGetId_spec hwf hDm srcTex 0 srcSub hSub
      exact ⟨hG.1, hG.2.1, dagMemMatches_ext hwf hG.2.1 hDm, dagMemMatches_ext hwf hG.2.1 hTm,
             by simp only [List.map_append, List.map_singleton, mapObs]
                rw [dagObs_ext hwf hG.2.1 dObs hObsB, hObs, hG.2.2.2],
             fun o ho => by
               rcases List.mem_append.mp ho with h1 | h2
               · exact obsBounded_mono hG.2.1.1 hObsB o h1
               · simp at h2; subst h2; exact hG.2.2.1,
             ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩
    | present opId srcTex autoDs dBb dDs srcSub ssm =>
      dsimp only
      repeat (apply m4_guard_ref hwf hDm hTm hObs hObsB hCtrl0; intro _)
      have hG := dagMemGetId_spec hwf hDm srcTex 0 srcSub hSub
      let vid := (dagMemGetId initUndef dDm ds srcTex 0 srcSub).1
      let s0 := (dagMemGetId initUndef dDm ds srcTex 0 srcSub).2
      have hU := intern_spec s0 .undef hG.1 (by simp [DagNode.children])
      let uid := (s0.intern .undef).1
      have he12 := dagExtends_trans hG.2.1 hU.2.1
      have hDm2 := dagMemMatches_ext hwf he12 hDm
      exact ⟨hU.1, he12, dagApplyPresent_spec hDm2 uid srcTex autoDs ssm dBb dDs hU.2.2.1 (by rw [hU.2.2.2.2]; rfl),
             dagMemMatches_ext hwf he12 hTm,
             by simp only [List.map_append, List.map_singleton, mapObs]
                rw [dagObs_ext hwf he12 dObs hObsB, hObs, decodeDag_ext hG.1 hU.2.1 hG.2.2.1, hG.2.2.2],
             fun o ho => by
               rcases List.mem_append.mp ho with h1 | h2
               · exact obsBounded_mono he12.1 hObsB o h1
               · simp at h2; subst h2; exact Nat.lt_of_lt_of_le hG.2.2.1 hU.2.1.1,
             ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩⟩

private theorem runMetal4Dag_refines {initUndef : List (Nat × Nat)} {subs : List Nat}
    (hsNd : subs.Nodup) (ops : List Metal4Op)
    (st : Metal4DagState) (ds : DagStore) (ss : Metal4State SymMemVal)
    (hwf : dagWf ds.nodes)
    (hDm : dagMemMatches initUndef subs ds.nodes st.dramMem ss.dramMem)
    (hTm : dagMemMatches initUndef subs ds.nodes st.tileMem ss.tileMem)
    (hObs : st.obs.map (mapObs (decodeDag ds.nodes)) = ss.obs)
    (hObsB : obsBounded ds.nodes.size st.obs) (hCtrl : m4SameCtrl st ss)
    (hSubs : ∀ op ∈ ops, metal4OpSubsOk subs op) :
    dagWf (runMetal4Dag initUndef subs ops st ds).2.nodes ∧
    dagExtends ds.nodes (runMetal4Dag initUndef subs ops st ds).2.nodes ∧
    dagMemMatches initUndef subs (runMetal4Dag initUndef subs ops st ds).2.nodes
      (runMetal4Dag initUndef subs ops st ds).1.dramMem
      (ops.foldl (stepMetal4 symAlgebra subs) ss).dramMem ∧
    dagMemMatches initUndef subs (runMetal4Dag initUndef subs ops st ds).2.nodes
      (runMetal4Dag initUndef subs ops st ds).1.tileMem
      (ops.foldl (stepMetal4 symAlgebra subs) ss).tileMem ∧
    (runMetal4Dag initUndef subs ops st ds).1.obs.map
      (mapObs (decodeDag (runMetal4Dag initUndef subs ops st ds).2.nodes)) =
      (ops.foldl (stepMetal4 symAlgebra subs) ss).obs ∧
    obsBounded (runMetal4Dag initUndef subs ops st ds).2.nodes.size
      (runMetal4Dag initUndef subs ops st ds).1.obs ∧
    m4SameCtrl (runMetal4Dag initUndef subs ops st ds).1
      (ops.foldl (stepMetal4 symAlgebra subs) ss) := by
  induction ops generalizing st ds ss with
  | nil => exact ⟨hwf, dagExtends_refl _, hDm, hTm, hObs, hObsB, hCtrl⟩
  | cons op rest ih =>
    unfold runMetal4Dag at *
    simp only [List.foldl_cons]
    have h1 := stepMetal4Dag_refines hsNd hwf hDm hTm hObs hObsB hCtrl (hSubs op (List.mem_cons_self ..))
    have h2 := ih (stepMetal4Dag initUndef subs st ds op).1 (stepMetal4Dag initUndef subs st ds op).2
      (stepMetal4 symAlgebra subs ss op) h1.1 h1.2.2.1 h1.2.2.2.1 h1.2.2.2.2.1
      h1.2.2.2.2.2.1 h1.2.2.2.2.2.2 (fun o ho => hSubs o (List.mem_cons_of_mem _ ho))
    exact ⟨h2.1, dagExtends_trans h1.2.1 h2.2.1, h2.2.2⟩

private theorem checkLiveOutDag_sound {initUndef : List (Nat × Nat)} {subs : List Nat}
    {m4 : Metal4DagState} {d3d9 : D3d9DagState} {mM mD : Mem SymMemVal}
    (ds : DagStore) (xs : List (Nat × Nat × Nat))
    (hwf : dagWf ds.nodes)
    (hM : dagMemMatches initUndef subs ds.nodes m4.dramMem mM)
    (hD : dagMemMatches initUndef subs ds.nodes d3d9.mem mD)
    (hSubs : ∀ p ∈ xs, p.2.2 ∈ subs)
    (hOk : checkLiveOutDag initUndef m4 d3d9 ds xs = .ok ()) :
    ∀ p ∈ xs, mM p.1 p.2.1 p.2.2 = mD p.1 p.2.1 p.2.2 := by
  induction xs generalizing ds with
  | nil => intro p hp; cases hp
  | cons q qs ih =>
    rcases q with ⟨t, a, s⟩
    unfold checkLiveOutDag at hOk
    have hsIn : s ∈ subs := hSubs (t, a, s) (List.mem_cons_self ..)
    have hG1 := dagMemGetId_spec hwf hM t a s hsIn
    let id1 := (dagMemGetId initUndef m4.dramMem ds t a s).1
    let ds1 := (dagMemGetId initUndef m4.dramMem ds t a s).2
    have hG2 := dagMemGetId_spec hG1.1 (dagMemMatches_ext hwf hG1.2.1 hD) t a s hsIn
    let id2 := (dagMemGetId initUndef d3d9.mem ds1 t a s).1
    let ds2 := (dagMemGetId initUndef d3d9.mem ds1 t a s).2
    cases hne : (id1 != id2) with
    | true => simp [id1, ds1, id2, hne] at hOk
    | false =>
      have hRest : checkLiveOutDag initUndef m4 d3d9 ds2 qs = .ok () := by
        simpa [id1, ds1, id2, hne] using hOk
      intro p hp
      cases hp with
      | head =>
        have hEq : (dagMemGetId initUndef m4.dramMem ds t a s).1 =
            (dagMemGetId initUndef d3d9.mem ds1 t a s).1 := by
          match decEq id1 id2 with
          | isTrue h => exact h
          | isFalse h => simp [bne_iff_ne.mpr h] at hne
        change mM t a s = mD t a s
        rw [← hG2.2.2.2, ← hEq, decodeDag_ext hG1.1 hG2.2.1 hG1.2.2.1, hG1.2.2.2]
      | tail _ htl =>
        have he12 := dagExtends_trans hG1.2.1 hG2.2.1
        exact ih ds2 hG2.1 (dagMemMatches_ext hwf he12 hM) (dagMemMatches_ext hwf he12 hD)
          (fun r hr => hSubs r (List.mem_cons_of_mem _ hr)) hRest p htl

def validateTbdrLoweringWithReason (tr : LoweringTrace) : Except String Unit := do
  checkD3d9DrawWitnesses tr.d3d9Ops
  let subs := collectTraceSubs tr
  let (d3d9, ds1) := runD3d9Dag tr.initUndef subs tr.d3d9Ops {} {}
  let (m4, ds2) := runMetal4Dag tr.initUndef subs tr.metal4Ops
    { memorylessIds := tr.initMemoryless } ds1
  match m4.fault with
  | some msg => throw s!"lowering: Metal 4 fault: {msg}"
  | none => pure ()
  if m4.passOpen then
    throw "lowering: render pass still open at trace end"
  if m4.obs != d3d9.obs then
    throw s!"lowering: observation mismatch (d3d9={d3d9.obs.length}, m4={m4.obs.length})"
  checkLiveOutDag tr.initUndef m4 d3d9 ds2 tr.liveOut

/-- Pure kernel-reducible reference validator (linked to the `Std.HashMap` DAG
    validator by `validateTbdrLowering_sound_ref`). -/
def validateTbdrLoweringRef (tr : LoweringTrace) : Except String Unit := do
  checkD3d9DrawWitnesses tr.d3d9Ops
  let subs := collectTraceSubs tr
  let m0 := symInitMem tr.initUndef
  let d3d9 := evalD3d9With symAlgebra subs tr.d3d9Ops m0
  let m4 := evalMetal4With symAlgebra subs tr.metal4Ops m0 tr.initMemoryless
  match m4.fault with
  | some msg => throw s!"lowering: Metal 4 fault: {msg}"
  | none => pure ()
  if m4.passOpen then
    throw "lowering: render pass still open at trace end"
  if m4.obs != d3d9.obs then
    throw s!"lowering: observation mismatch (d3d9={d3d9.obs.length}, m4={m4.obs.length})"
  checkLiveOut m4 d3d9 tr.liveOut

-- ── Algebraic Homomorphism & Soundness Theorems ─────────────────────────────

private def memMap {α β : Type} (f : α → β) (m : Mem α) : Mem β :=
  fun t a s => f (m t a s)

private theorem memMap_updateSub {α β : Type} (f : α → β) (m : Mem α) (t a sm : Nat) (v : α) :
    memMap f (memUpdateSub m t a sm v) = memUpdateSub (memMap f m) t a sm (f v) := by
  funext x y s
  unfold memMap memUpdateSub
  cases (x == t && y == a && subMaskHas sm s) <;> simp

private theorem memMap_mapSub {α β : Type} (f : α → β) (m : Mem α) (t a sm : Nat)
    (g : α → α) (g' : β → β) (hfg : ∀ x, f (g x) = g' (f x)) :
    memMap f (memMapSub m t a sm g) = memMapSub (memMap f m) t a sm g' := by
  funext x y s
  unfold memMap memMapSub
  cases (x == t && y == a && subMaskHas sm s)
  · simp
  · simp [hfg]

private theorem evalSymInputs_map {α : Type} (alg : GpuAlgebra α)
    (deps : List (Nat × Nat × Nat)) (m : Mem SymMemVal) :
    evalSymInputs alg (deps.map fun (t, a, s) => (t, a, s, m t a s)) =
    deps.map fun (t, a, s) => (t, a, s, evalSymVal alg (m t a s)) := by
  induction deps with
  | nil => simp [evalSymInputs]
  | cons p rest ih =>
    cases p
    simp [evalSymInputs, ih]

private theorem evalSymInputs_map_fn {α : Type} (alg : GpuAlgebra α)
    (deps : List (Nat × Nat × Nat)) (f : Nat → Nat → Nat → SymMemVal) :
    evalSymInputs alg (deps.map fun x => (x.1, x.2.1, x.2.2, f x.1 x.2.1 x.2.2)) =
    deps.map fun x => (x.1, x.2.1, x.2.2, evalSymVal alg (f x.1 x.2.1 x.2.2)) := by
  induction deps with
  | nil => simp [evalSymInputs]
  | cons p rest ih =>
    cases p
    simp [evalSymInputs, ih]

private theorem evalSymVal_undef {α : Type} (alg : GpuAlgebra α) :
    evalSymVal alg symAlgebra.mkUndef = alg.mkUndef := by
  simp only [symAlgebra, evalSymVal]

private theorem evalSymVal_clear {α : Type} (alg : GpuAlgebra α) (opId tag : Nat) :
    evalSymVal alg (symAlgebra.mkClear opId tag) = alg.mkClear opId tag := by
  simp only [symAlgebra, evalSymVal]

private theorem evalSymVal_partialClear {α : Type} (alg : GpuAlgebra α) (opId tag : Nat)
    (v : SymMemVal) :
    evalSymVal alg (symAlgebra.mkPartialClear opId tag v) =
    alg.mkPartialClear opId tag (evalSymVal alg v) := by
  simp only [symAlgebra, evalSymVal]

private theorem evalSymVal_surfaceCopy {α : Type} (alg : GpuAlgebra α) (opId : Nat)
    (s : SymMemVal) (p : Option SymMemVal) :
    evalSymVal alg (symAlgebra.mkSurfaceCopy opId s p) =
    alg.mkSurfaceCopy opId (evalSymVal alg s) (p.map (evalSymVal alg)) := by
  simp only [symAlgebra, evalSymVal]

private theorem applyClearAspect_hom {α : Type} (alg : GpuAlgebra α) (opId tag tex asp sm : Nat)
    (enabled fullCov : Bool) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyClearAspect symAlgebra opId tag tex asp sm enabled fullCov m) =
    applyClearAspect alg opId tag tex asp sm enabled fullCov (memMap (evalSymVal alg) m) := by
  unfold applyClearAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte]
    cases fullCov
    · simp only [Bool.false_eq_true, ↓reduceIte]
      exact memMap_mapSub (evalSymVal alg) m tex asp sm _ _ (evalSymVal_partialClear alg opId tag)
    · simp only [↓reduceIte, memMap_updateSub, evalSymVal_clear]

private theorem applyD3d9ClearColors_hom {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (rts rtSubs slots : List Nat) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyD3d9ClearColors symAlgebra opId cTag fullCov rts rtSubs slots m) =
    applyD3d9ClearColors alg opId cTag fullCov rts rtSubs slots (memMap (evalSymVal alg) m) := by
  unfold applyD3d9ClearColors
  induction slots generalizing m with
  | nil => rfl
  | cons s ss ih =>
    simp only [List.foldl_cons]
    cases ht : (getNatAt rts s 0 == 0)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      rw [ih]
      cases fullCov
      · simp only [Bool.false_eq_true, ↓reduceIte]
        rw [memMap_mapSub (evalSymVal alg) m _ 0 _ _ _ (evalSymVal_partialClear alg opId cTag)]
      · simp only [↓reduceIte, memMap_updateSub, evalSymVal_clear]
    · simp only [↓reduceIte]
      exact ih m

private theorem applyDrawColorSlots_hom {α : Type} (alg : GpuAlgebra α)
    (slotTex slotSub : Nat → Nat) (mask : Nat) (val : SymMemVal) (slots : List Nat)
    (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyDrawColorSlots slotTex slotSub mask val slots m) =
    applyDrawColorSlots slotTex slotSub mask (evalSymVal alg val) slots (memMap (evalSymVal alg) m) := by
  unfold applyDrawColorSlots
  induction slots generalizing m with
  | nil => rfl
  | cons s ss ih =>
    simp only [List.foldl_cons]
    cases hc : (slotTex s != 0 && hasBit mask s)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      exact ih m
    · simp only [↓reduceIte]
      rw [ih, memMap_updateSub]

private theorem applyDrawAspect_hom {α : Type} (alg : GpuAlgebra α) (enabled : Bool)
    (tex asp sm : Nat) (val : SymMemVal) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyDrawAspect enabled tex asp sm val m) =
    applyDrawAspect enabled tex asp sm (evalSymVal alg val) (memMap (evalSymVal alg) m) := by
  unfold applyDrawAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte, memMap_updateSub]

private theorem applySurfaceCopySub_hom {α : Type} (alg : GpuAlgebra α)
    (opId srcTex srcAsp ssm dstTex dstAsp dsm : Nat) (fullOver : Bool) (valTag : Nat)
    (m : Mem SymMemVal) :
    memMap (evalSymVal alg)
      (applySurfaceCopySub symAlgebra opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag m) =
    applySurfaceCopySub alg opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag
      (memMap (evalSymVal alg) m) := by
  unfold applySurfaceCopySub
  cases (srcTex == 0)
  · simp only [Bool.false_eq_true, ↓reduceIte]
    funext t a s
    unfold memMap
    by_cases h : (t == dstTex && a == dstAsp && subMaskHas dsm s) = true
    · simp only [h, ↓reduceIte, evalSymVal_surfaceCopy]
      cases fullOver <;> simp
    · simp [h]
  · simp only [↓reduceIte, memMap_updateSub, evalSymVal_clear]

private theorem applyPresentMem_hom {α : Type} (alg : GpuAlgebra α) (srcTex autoDs ssm : Nat)
    (dBb dDs : Bool) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyPresentMem symAlgebra srcTex autoDs ssm dBb dDs m) =
    applyPresentMem alg srcTex autoDs ssm dBb dDs (memMap (evalSymVal alg) m) := by
  unfold applyPresentMem
  cases (dBb && srcTex != 0) <;> cases (dDs && autoDs != 0) <;>
  simp only [Bool.false_eq_true, ↓reduceIte, memMap_updateSub, evalSymVal_undef]

private def d3d9StateMap {α : Type} (alg : GpuAlgebra α) (st : D3d9State SymMemVal) :
    D3d9State α where
  mem := memMap (evalSymVal alg) st.mem
  obs := st.obs.map (mapObs (evalSymVal alg))
  drawCount := st.drawCount

private theorem stepD3d9_hom {α : Type} (alg : GpuAlgebra α) (subs : List Nat)
    (st : D3d9State SymMemVal) (op : D3d9Op) :
    d3d9StateMap alg (stepD3d9 symAlgebra subs st op) =
    stepD3d9 alg subs (d3d9StateMap alg st) op := by
  cases op with
  | clear opId rts ds aspects fullCov cTag zTag sTag rtSubs dsSub =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    congr 1
    rw [applyClearAspect_hom, applyClearAspect_hom]
    cases ((aspects &&& 1) != 0)
    · rfl
    · simp only [↓reduceIte, applyD3d9ClearColors_hom]
  | draw opId rts ds cwm wD wS foC foD foS rD rS samp hq rtSubs dsSub _fw =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    split
    · rfl
    · congr 1
      rw [applyDrawAspect_hom, applyDrawAspect_hom, applyDrawColorSlots_hom]
      have hVal :
          evalSymVal alg (symAlgebra.mkDraw opId
            ((canonDeps3 (expandSubDeps subs (samp ++
              ((List.range 4).filterMap fun s =>
                let t := getNatAt rts s 0
                if t != 0 && hasBit cwm s && !hasBit foC s then
                  some (t, 0, getNatAt rtSubs s 0)
                else none) ++
              (if ds != 0 && (rD || (wD && !foD)) then [(ds, 1, dsSub)] else []) ++
              (if ds != 0 && (rS || (wS && !foS)) then [(ds, 2, dsSub)] else [])))).map
              fun (t, a, s) => (t, a, s, st.mem t a s))) =
          alg.mkDraw opId
            ((canonDeps3 (expandSubDeps subs (samp ++
              ((List.range 4).filterMap fun s =>
                let t := getNatAt rts s 0
                if t != 0 && hasBit cwm s && !hasBit foC s then
                  some (t, 0, getNatAt rtSubs s 0)
                else none) ++
              (if ds != 0 && (rD || (wD && !foD)) then [(ds, 1, dsSub)] else []) ++
              (if ds != 0 && (rS || (wS && !foS)) then [(ds, 2, dsSub)] else [])))).map
              fun (t, a, s) => (t, a, s, (memMap (evalSymVal alg) st.mem) t a s)) := by
        simp only [symAlgebra, evalSymVal, evalSymInputs_map, memMap]
      rw [hVal]
  | surfaceOp opId srcTex srcAsp dstTex dstAsp fullOver valTag ssm dsm =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    split
    · rfl
    · congr 1
      exact applySurfaceCopySub_hom alg opId srcTex srcAsp ssm dstTex dstAsp dsm fullOver valTag st.mem
  | query opId =>
    simp [stepD3d9, d3d9StateMap, mapObs]
  | readback opId srcTex srcSub _ssm =>
    simp [stepD3d9, d3d9StateMap, mapObs, memMap]
  | present opId srcTex autoDs dBb dDs srcSub ssm =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    congr 1
    · exact applyPresentMem_hom alg srcTex autoDs ssm dBb dDs st.mem
    · simp [mapObs, memMap]

theorem evalD3d9_hom {α : Type} (alg : GpuAlgebra α) (subs : List Nat) (ops : List D3d9Op)
    (m0 : Mem SymMemVal) :
    d3d9StateMap alg (evalD3d9With symAlgebra subs ops m0) =
    evalD3d9With alg subs ops (memMap (evalSymVal alg) m0) := by
  unfold evalD3d9With
  suffices h : ∀ (l : List D3d9Op) (st : D3d9State SymMemVal),
      d3d9StateMap alg (l.foldl (stepD3d9 symAlgebra subs) st) =
      l.foldl (stepD3d9 alg subs) (d3d9StateMap alg st) from h ops { mem := m0 }
  intro l
  induction l with
  | nil => intro st; rfl
  | cons op rest ih =>
    intro st
    simp only [List.foldl_cons, ih, stepD3d9_hom]

private theorem applyM4OpenColors_hom {α : Type} (alg : GpuAlgebra α) (cols : List M4ColorAttach)
    (dm tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4OpenColors symAlgebra cols dm tm) =
    applyM4OpenColors alg cols (memMap (evalSymVal alg) dm) (memMap (evalSymVal alg) tm) := by
  unfold applyM4OpenColors
  induction cols generalizing tm with
  | nil => rfl
  | cons c cs ih =>
    simp only [List.foldl_cons]
    rw [ih]
    congr 1
    cases (c.loadAct == 0) <;> cases (c.loadAct == 2) <;>
    simp only [Bool.false_eq_true, ↓reduceIte, memMap_updateSub, evalSymVal_undef, evalSymVal_clear]
    · funext t a s
      unfold memMap
      by_cases h : (t == c.texId && a == 0 && subMaskHas c.subMask s) = true <;> simp [h]

private theorem applyM4OpenDsAspect_hom {α : Type} (alg : GpuAlgebra α) (tex asp sm : Nat)
    (enabled : Bool) (loadAct clearOp clearTag : Nat) (dm tm : Mem SymMemVal) :
    memMap (evalSymVal alg)
      (applyM4OpenDsAspect symAlgebra tex asp sm enabled loadAct clearOp clearTag dm tm) =
    applyM4OpenDsAspect alg tex asp sm enabled loadAct clearOp clearTag
      (memMap (evalSymVal alg) dm) (memMap (evalSymVal alg) tm) := by
  unfold applyM4OpenDsAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte]
    cases (loadAct == 0) <;> cases (loadAct == 2) <;>
    simp only [Bool.false_eq_true, ↓reduceIte, memMap_updateSub, evalSymVal_undef, evalSymVal_clear]
    · funext t a s
      unfold memMap
      by_cases h : (t == tex && a == asp && subMaskHas sm s) = true <;> simp [h]

private theorem applyM4OpenDs_hom {α : Type} (alg : GpuAlgebra α) (dsOpt : Option M4DsAttach)
    (dm tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4OpenDs symAlgebra dsOpt dm tm) =
    applyM4OpenDs alg dsOpt (memMap (evalSymVal alg) dm) (memMap (evalSymVal alg) tm) := by
  cases dsOpt with
  | none => rfl
  | some ds =>
    unfold applyM4OpenDs
    dsimp only
    rw [applyM4OpenDsAspect_hom, applyM4OpenDsAspect_hom]

private theorem partialColorStep_hom {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (lp : List Nat) (cols : List M4ColorAttach) (cur : Mem SymMemVal) (s : Nat) :
    memMap (evalSymVal alg) (partialColorStep symAlgebra opId cTag fullCov lp cols cur s) =
    partialColorStep alg opId cTag fullCov lp cols (memMap (evalSymVal alg) cur) s := by
  unfold partialColorStep
  dsimp only
  cases getColorAttachAt cols (getNatAt lp s 255) with
  | none => rfl
  | some c =>
    cases h : (c.texId != 0)
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
    · simp only [h, ↓reduceIte]
      cases fullCov
      · exact memMap_mapSub (evalSymVal alg) cur c.texId 0 c.subMask _ _
          (evalSymVal_partialClear alg opId cTag)
      · simp only [↓reduceIte, memMap_updateSub, evalSymVal_clear]

private theorem applyM4PartialColors_hom {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (lp : List Nat) (cols : List M4ColorAttach) (slots : List Nat) (tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4PartialColors symAlgebra opId cTag fullCov lp cols slots tm) =
    applyM4PartialColors alg opId cTag fullCov lp cols slots (memMap (evalSymVal alg) tm) := by
  unfold applyM4PartialColors
  induction slots generalizing tm with
  | nil => rfl
  | cons s ss ih =>
    simp only [List.foldl_cons]
    rw [ih, partialColorStep_hom]

private theorem applyM4PartialDsAspect_hom {α : Type} (alg : GpuAlgebra α)
    (opId tag tex asp sm : Nat) (enabled fullCov : Bool) (tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4PartialDsAspect symAlgebra opId tag tex asp sm enabled fullCov tm) =
    applyM4PartialDsAspect alg opId tag tex asp sm enabled fullCov (memMap (evalSymVal alg) tm) := by
  unfold applyM4PartialDsAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte]
    cases fullCov
    · exact memMap_mapSub (evalSymVal alg) tm tex asp sm _ _ (evalSymVal_partialClear alg opId tag)
    · simp only [↓reduceIte, memMap_updateSub, evalSymVal_clear]

private theorem applyM4PartialDs_hom {α : Type} (alg : GpuAlgebra α)
    (opId aspects zTag sTag : Nat) (fullCov : Bool) (dsOpt : Option M4DsAttach) (tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4PartialDs symAlgebra opId aspects zTag sTag fullCov dsOpt tm) =
    applyM4PartialDs alg opId aspects zTag sTag fullCov dsOpt (memMap (evalSymVal alg) tm) := by
  cases dsOpt with
  | none => rfl
  | some ds =>
    unfold applyM4PartialDs
    dsimp only
    rw [applyM4PartialDsAspect_hom, applyM4PartialDsAspect_hom]

private theorem applyM4CloseColors_hom {α : Type} (alg : GpuAlgebra α)
    (cols : List (M4ColorAttach × Nat)) (tm dm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4CloseColors symAlgebra cols tm dm) =
    applyM4CloseColors alg cols (memMap (evalSymVal alg) tm) (memMap (evalSymVal alg) dm) := by
  unfold applyM4CloseColors
  induction cols generalizing dm with
  | nil => rfl
  | cons p ps ih =>
    cases p with
    | mk c fs =>
      simp only [List.foldl_cons]
      cases (fs == 1)
      · simp only [Bool.false_eq_true, ↓reduceIte]
        cases (fs == 3)
        · simp only [Bool.false_eq_true, ↓reduceIte]
          cases (fs == 0)
          · exact ih dm
          · simp only [↓reduceIte]
            rw [ih, memMap_updateSub, evalSymVal_undef]
        · simp only [↓reduceIte]
          rw [ih]
          congr 1
          have hM1 :
              memMap (evalSymVal alg)
                (if c.resolveTexId == 0 then dm
                 else fun t a s =>
                   if t == c.resolveTexId && a == 0 && subMaskHas c.subMask s then tm c.texId 0 s
                   else dm t a s) =
              if c.resolveTexId == 0 then memMap (evalSymVal alg) dm
              else fun t a s =>
                if t == c.resolveTexId && a == 0 && subMaskHas c.subMask s then
                  memMap (evalSymVal alg) tm c.texId 0 s
                else memMap (evalSymVal alg) dm t a s := by
            cases (c.resolveTexId == 0)
            · simp only [Bool.false_eq_true, ↓reduceIte]
              funext t a s
              unfold memMap
              by_cases h : (t == c.resolveTexId && a == 0 && subMaskHas c.subMask s) = true <;>
                simp [h]
            · rfl
          cases (c.resolveTexId != c.texId)
          · simp only [Bool.false_eq_true, ↓reduceIte, hM1]
          · simp only [↓reduceIte, memMap_updateSub, evalSymVal_undef, hM1]
      · simp only [↓reduceIte]
        rw [ih]
        congr 1
        funext t a s
        unfold memMap
        by_cases h : (t == c.texId && a == 0 && subMaskHas c.subMask s) = true <;> simp [h]

private theorem applyM4CloseDsAspect_hom {α : Type} (alg : GpuAlgebra α) (tex asp sm : Nat)
    (enabled : Bool) (fs : Nat) (tm dm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4CloseDsAspect symAlgebra tex asp sm enabled fs tm dm) =
    applyM4CloseDsAspect alg tex asp sm enabled fs
      (memMap (evalSymVal alg) tm) (memMap (evalSymVal alg) dm) := by
  unfold applyM4CloseDsAspect
  cases enabled
  · rfl
  · simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    cases (fs == 1)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      cases (fs == 0 || fs == 3)
      · rfl
      · simp only [↓reduceIte, memMap_updateSub, evalSymVal_undef]
    · simp only [↓reduceIte]
      funext t a s
      unfold memMap
      by_cases h : (t == tex && a == asp && subMaskHas sm s) = true <;> simp [h]

private theorem applyM4CloseDs_hom {α : Type} (alg : GpuAlgebra α)
    (dsRes : Option (M4DsAttach × Nat × Nat)) (tm dm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4CloseDs symAlgebra dsRes tm dm) =
    applyM4CloseDs alg dsRes (memMap (evalSymVal alg) tm) (memMap (evalSymVal alg) dm) := by
  cases dsRes with
  | none => rfl
  | some triple =>
    cases triple with
    | mk ds pair =>
      cases pair with
      | mk fd fst =>
        unfold applyM4CloseDs
        dsimp only
        rw [applyM4CloseDsAspect_hom, applyM4CloseDsAspect_hom]

private def m4StateMap {α : Type} (alg : GpuAlgebra α) (st : Metal4State SymMemVal) :
    Metal4State α where
  dramMem := memMap (evalSymVal alg) st.dramMem
  tileMem := memMap (evalSymVal alg) st.tileMem
  passOpen := st.passOpen
  physColors := st.physColors
  physDs := st.physDs
  logToPhys := st.logToPhys
  tileReadPhys := st.tileReadPhys
  memorylessIds := st.memorylessIds
  msaaResolveOnlyIds := st.msaaResolveOnlyIds
  dirtyWrite := st.dirtyWrite
  dirtyRead := st.dirtyRead
  tileWritten := st.tileWritten
  fences := st.fences
  obs := st.obs.map (mapObs (evalSymVal alg))
  drawCount := st.drawCount
  fault := st.fault

private theorem m4_ite_hom {α : Type} (alg : GpuAlgebra α) (p : Prop) [Decidable p]
    (a1 b1 : Metal4State SymMemVal) (a2 b2 : Metal4State α)
    (ha : m4StateMap alg a1 = a2) (hb : m4StateMap alg b1 = b2) :
    m4StateMap alg (if p then a1 else b1) = if p then a2 else b2 := by
  by_cases h : p <;> simp [h, ha, hb]

private theorem stepMetal4_hom {α : Type} (alg : GpuAlgebra α) (subs : List Nat)
    (st : Metal4State SymMemVal) (op : Metal4Op) :
    m4StateMap alg (stepMetal4 symAlgebra subs st op) =
    stepMetal4 alg subs (m4StateMap alg st) op := by
  cases st with
  | mk dm tm po pc pd lp tr ml mro dw dr tw fn obs dc flt =>
    cases flt with
    | some msg => simp [stepMetal4, m4StateMap]
    | none =>
      let st0 : Metal4State SymMemVal := {
        dramMem := dm, tileMem := tm, passOpen := po, physColors := pc, physDs := pd,
        logToPhys := lp, tileReadPhys := tr, memorylessIds := ml,
        msaaResolveOnlyIds := mro, dirtyWrite := dw, dirtyRead := dr, tileWritten := tw,
        fences := fn, obs := obs, drawCount := dc, fault := none }
      have hf1 : st0.fault.isSome = false := rfl
      have hf2 : (m4StateMap alg st0).fault.isSome = false := rfl
      change m4StateMap alg (stepMetal4 symAlgebra subs st0 op) =
             stepMetal4 alg subs (m4StateMap alg st0) op
      unfold stepMetal4
      rw [hf1, hf2]
      simp only [Bool.false_eq_true, ↓reduceIte]
      cases op with
      | barrier pm cm dv =>
        dsimp only
        cases dv <;> rfl
      | fenceUpdate slot pm => rfl
      | fenceWait slot cm => rfl
      | promoteMemoryless tid =>
        dsimp only
        refine m4_ite_hom alg (tid == 0) _ _ _ _ rfl ?_
        dsimp only [m4StateMap]
        simp only [memMap_updateSub, evalSymVal_undef]
      | openPass colors dsOpt initLp =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap]
        rw [applyM4OpenDs_hom, applyM4OpenColors_hom]
        rfl
      | setSubpassMap newLp newTp =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
      | draw opId cwm wD wS foC foD foS rD rS ext tileR hq sti =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap, st0]
        rw [applyDrawAspect_hom, applyDrawAspect_hom, applyDrawColorSlots_hom]
        have hRead : ∀ t a s,
            evalSymVal alg (if (expandSubDeps subs ext).contains (t, a, s) then dm t a s
                            else m4ReadVal pc pd tm dm t a s) =
            if (expandSubDeps subs ext).contains (t, a, s) then (memMap (evalSymVal alg) dm) t a s
            else m4ReadVal pc pd (memMap (evalSymVal alg) tm) (memMap (evalSymVal alg) dm) t a s := by
          intro t a s
          split
          · rfl
          · unfold m4ReadVal
            split
            · rfl
            · split <;> rfl
        simp only [symAlgebra, evalSymVal]
        rw [evalSymInputs_map_fn alg _ (fun t a s =>
              if (expandSubDeps subs ext).contains (t, a, s) then dm t a s
              else m4ReadVal pc pd tm dm t a s)]
        simp only [hRead]
        rfl
      | partialClear opId aspects cTag zTag sTag fullCov =>
        dsimp only
        refine m4_ite_hom alg (!po) _ _ _ _ rfl ?_
        dsimp only [m4StateMap]
        rw [applyM4PartialDs_hom]
        cases ((aspects &&& 1) != 0)
        · rfl
        · simp only [↓reduceIte, applyM4PartialColors_hom]
      | closePass fCols fD fS =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap]
        rw [applyM4CloseDs_hom, applyM4CloseColors_hom]
      | computeBlit opId srcTex srcAsp dstTex dstAsp fullOver valTag stageBit ssm dsm =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap]
        rw [applySurfaceCopySub_hom]
      | query opId =>
        simp [m4StateMap, mapObs]
      | readback opId srcTex srcSub _ssm =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        simp [m4StateMap, mapObs, memMap]
      | present opId srcTex autoDs dBb dDs srcSub ssm =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap]
        rw [applyPresentMem_hom]
        simp [mapObs, memMap]

theorem evalMetal4_hom {α : Type} (alg : GpuAlgebra α) (subs : List Nat) (ops : List Metal4Op)
    (m0 : Mem SymMemVal) (initMl : List Nat) :
    m4StateMap alg (evalMetal4With symAlgebra subs ops m0 initMl) =
    evalMetal4With alg subs ops (memMap (evalSymVal alg) m0) initMl := by
  unfold evalMetal4With
  suffices h : ∀ (l : List Metal4Op) (st : Metal4State SymMemVal),
      m4StateMap alg (l.foldl (stepMetal4 symAlgebra subs) st) =
      l.foldl (stepMetal4 alg subs) (m4StateMap alg st) from
    h ops { dramMem := m0, tileMem := m0, memorylessIds := initMl }
  intro l
  induction l with
  | nil => intro st; rfl
  | cons op rest ih =>
    intro st
    simp only [List.foldl_cons, ih, stepMetal4_hom]

private theorem checkD3d9DrawWitnesses_sound (ops : List D3d9Op)
    (hOk : checkD3d9DrawWitnesses ops = .ok ()) :
    ∀ op ∈ ops,
      match op with
      | .draw _ rts ds _ _ _ foC foD foS _ _ _ _ _ _ fw =>
        (foC != 0 || foD || foS) →
        ∃ w, fw = some w ∧ validateFullscreenWitness w rts ds foC foD foS = true
      | _ => True := by
  induction ops with
  | nil => intro op hp; cases hp
  | cons hd tl ih =>
    intro op hp
    cases hd with
    | draw opId rts ds cwm wD wS foC foD foS rD rS samp hq rtSubs dsSub fw =>
      unfold checkD3d9DrawWitnesses at hOk
      cases hNeed : (foC != 0 || foD || foS)
      · simp only [hNeed, Bool.false_eq_true, ↓reduceIte] at hOk
        cases hp with
        | head => intro hTrue; simp [hNeed] at hTrue
        | tail _ htl => exact ih hOk op htl
      · simp only [hNeed, ↓reduceIte] at hOk
        cases fw with
        | none => simp at hOk
        | some w =>
          cases hVal : validateFullscreenWitness w rts ds foC foD foS
          · simp [hVal] at hOk
          · simp only [hVal, Bool.not_true, Bool.false_eq_true, ↓reduceIte] at hOk
            cases hp with
            | head => intro _; exact ⟨w, rfl, hVal⟩
            | tail _ htl => exact ih hOk op htl
    | clear _ _ _ _ _ _ _ _ _ _ =>
      unfold checkD3d9DrawWitnesses at hOk
      cases hp with
      | head => trivial
      | tail _ htl => exact ih hOk op htl
    | surfaceOp _ _ _ _ _ _ _ _ _ =>
      unfold checkD3d9DrawWitnesses at hOk
      cases hp with
      | head => trivial
      | tail _ htl => exact ih hOk op htl
    | query _ =>
      unfold checkD3d9DrawWitnesses at hOk
      cases hp with
      | head => trivial
      | tail _ htl => exact ih hOk op htl
    | readback _ _ _ _ =>
      unfold checkD3d9DrawWitnesses at hOk
      cases hp with
      | head => trivial
      | tail _ htl => exact ih hOk op htl
    | present _ _ _ _ _ _ _ =>
      unfold checkD3d9DrawWitnesses at hOk
      cases hp with
      | head => trivial
      | tail _ htl => exact ih hOk op htl

private theorem checkLiveOut_sound (m4 : Metal4State SymMemVal) (d3d9 : D3d9State SymMemVal)
    (xs : List (Nat × Nat × Nat)) (hOk : checkLiveOut m4 d3d9 xs = .ok ()) :
    ∀ p ∈ xs, m4.dramMem p.1 p.2.1 p.2.2 = d3d9.mem p.1 p.2.1 p.2.2 := by
  induction xs with
  | nil => intro p hp; cases hp
  | cons q qs ih =>
    cases q with
    | mk t pair =>
      cases pair with
      | mk a s =>
        unfold checkLiveOut at hOk
        cases hne : (m4.dramMem t a s != d3d9.mem t a s)
        · simp only [hne, Bool.false_eq_true, ↓reduceIte] at hOk
          intro p hp
          cases hp with
          | head =>
            dsimp only
            match decEq (m4.dramMem t a s) (d3d9.mem t a s) with
            | isTrue h => exact h
            | isFalse h =>
              have ht : (m4.dramMem t a s != d3d9.mem t a s) = true := bne_iff_ne.mpr h
              simp [ht] at hne
          | tail _ htl => exact ih hOk p htl
        · simp [hne] at hOk

private theorem validate_pass_all (tr : LoweringTrace)
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    let subs := collectTraceSubs tr
    let m0 := symInitMem tr.initUndef
    let d3d9 := evalD3d9With symAlgebra subs tr.d3d9Ops m0
    let m4 := evalMetal4With symAlgebra subs tr.metal4Ops m0 tr.initMemoryless
    checkD3d9DrawWitnesses tr.d3d9Ops = .ok () ∧
    m4.fault = none ∧ m4.passOpen = false ∧ m4.obs = d3d9.obs ∧
    (∀ p ∈ tr.liveOut, m4.dramMem p.1 p.2.1 p.2.2 = d3d9.mem p.1 p.2.1 p.2.2) := by
  have ⟨hsNd, _, hLiveSubs, hD3d9Subs, hM4Subs⟩ := collectTraceSubs_spec tr
  have hwfEmpty : dagWf (({} : DagStore).nodes) := by
    intro i nd hget; simp at hget
  have hM0 : dagMemMatches tr.initUndef (collectTraceSubs tr) (({} : DagStore).nodes) {}
      (symInitMem tr.initUndef) :=
    dagMemMatches_empty tr.initUndef (collectTraceSubs tr) _
  have hD3d9Ref := runD3d9Dag_refines hsNd tr.d3d9Ops {} {}
    { mem := symInitMem tr.initUndef } hwfEmpty hM0 rfl (by intro o ho; cases ho) rfl hD3d9Subs
  dsimp only at hD3d9Ref
  rcases hD3d9Ref with ⟨hwf1, he1, hMD, hObsD, hObsBD, _⟩
  let d3d9Pair := runD3d9Dag tr.initUndef (collectTraceSubs tr) tr.d3d9Ops {} {}
  have hM0_1 := dagMemMatches_ext hwfEmpty he1 hM0
  have hM4Ref := runMetal4Dag_refines hsNd tr.metal4Ops
    { memorylessIds := tr.initMemoryless } d3d9Pair.2
    { dramMem := symInitMem tr.initUndef, tileMem := symInitMem tr.initUndef, memorylessIds := tr.initMemoryless }
    hwf1 hM0_1 hM0_1 rfl (by intro o ho; cases ho)
    ⟨rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩ hM4Subs
  rcases hM4Ref with ⟨hwf2, he2, hMM, _, hObsM, _, hCtrl⟩
  let m4Pair := runMetal4Dag tr.initUndef (collectTraceSubs tr) tr.metal4Ops
    { memorylessIds := tr.initMemoryless } d3d9Pair.2
  unfold validateTbdrLoweringWithReason at hOk
  cases hW : checkD3d9DrawWitnesses tr.d3d9Ops with
  | error e => simp [hW, Bind.bind, Except.bind] at hOk
  | ok u =>
    cases u
    simp only [hW, Bind.bind, Except.bind] at hOk
    change (match m4Pair.1.fault with
      | some msg => throw s!"lowering: Metal 4 fault: {msg}"
      | none =>
        if m4Pair.1.passOpen = true then throw "lowering: render pass still open at trace end"
        else if (m4Pair.1.obs != d3d9Pair.1.obs) = true then
          throw s!"lowering: observation mismatch (d3d9={d3d9Pair.1.obs.length}, m4={m4Pair.1.obs.length})"
        else checkLiveOutDag tr.initUndef m4Pair.1 d3d9Pair.1 m4Pair.2 tr.liveOut) = .ok () at hOk
    cases hflt : m4Pair.1.fault with
    | some msg => simp [hflt, throw, throwThe, MonadExceptOf.throw] at hOk
    | none =>
      simp only [hflt] at hOk
      by_cases hOpen : m4Pair.1.passOpen = true
      · simp [hOpen, throw, throwThe, MonadExceptOf.throw] at hOk
      · simp only [hOpen] at hOk
        by_cases hObs : (m4Pair.1.obs != d3d9Pair.1.obs) = true
        · simp [hObs, throw, throwThe, MonadExceptOf.throw] at hOk
        · have hObsEq : m4Pair.1.obs = d3d9Pair.1.obs := by
            cases hne : (m4Pair.1.obs != d3d9Pair.1.obs) with
            | true => exact absurd hne hObs
            | false =>
              match decEq m4Pair.1.obs d3d9Pair.1.obs with
              | isTrue h => exact h
              | isFalse h => simp [bne_iff_ne.mpr h] at hne
          have hLiveOk : checkLiveOutDag tr.initUndef m4Pair.1 d3d9Pair.1 m4Pair.2 tr.liveOut = .ok () := by
            simpa [hObs] using hOk
          have hOpenF : m4Pair.1.passOpen = false := Bool.eq_false_iff.mpr hOpen
          refine ⟨rfl, hCtrl.2.2.2.2.2.2.2.2.2.2.2.2.symm.trans hflt,
                  hCtrl.1.symm.trans hOpenF, ?_, ?_⟩
          · rw [show (evalMetal4With symAlgebra (collectTraceSubs tr) tr.metal4Ops (symInitMem tr.initUndef) tr.initMemoryless).obs =
                    (List.foldl (stepMetal4 symAlgebra (collectTraceSubs tr))
                      { dramMem := symInitMem tr.initUndef, tileMem := symInitMem tr.initUndef, memorylessIds := tr.initMemoryless }
                      tr.metal4Ops).obs from rfl,
                show (evalD3d9With symAlgebra (collectTraceSubs tr) tr.d3d9Ops (symInitMem tr.initUndef)).obs =
                    (List.foldl (stepD3d9 symAlgebra (collectTraceSubs tr))
                      { mem := symInitMem tr.initUndef }
                      tr.d3d9Ops).obs from rfl,
                ← hObsM, hObsEq, dagObs_ext hwf1 he2 d3d9Pair.1.obs hObsBD, hObsD]
          · exact checkLiveOutDag_sound m4Pair.2 tr.liveOut hwf2 hMM
              (dagMemMatches_ext hwf1 he2 hMD) hLiveSubs hLiveOk

private theorem checkLiveOut_of_all (m4 : Metal4State SymMemVal) (d3d9 : D3d9State SymMemVal)
    (xs : List (Nat × Nat × Nat))
    (hAll : ∀ p ∈ xs, m4.dramMem p.1 p.2.1 p.2.2 = d3d9.mem p.1 p.2.1 p.2.2) :
    checkLiveOut m4 d3d9 xs = .ok () := by
  induction xs with
  | nil => rfl
  | cons q qs ih =>
    cases q with
    | mk t pair =>
      cases pair with
      | mk a s =>
        unfold checkLiveOut
        have hEq := hAll (t, a, s) (by simp)
        have hF : (m4.dramMem t a s != d3d9.mem t a s) = false := by simp [hEq]
        simp only [hF, Bool.false_eq_true, ↓reduceIte]
        exact ih (fun p hp => hAll p (List.mem_cons_of_mem _ hp))

theorem validateTbdrLowering_sound_ref (tr : LoweringTrace)
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    validateTbdrLoweringRef tr = .ok () := by
  have ⟨hW, hFlt, hOpen, hObs, hLive⟩ := validate_pass_all tr hOk
  unfold validateTbdrLoweringRef
  simp only [hW, Bind.bind, Except.bind, hFlt, hOpen, Bool.false_eq_true, ↓reduceIte,
             hObs, bne_self_eq_false]
  exact checkLiveOut_of_all _ _ _ hLive

theorem validateTbdrLowering_fullscreen_witnesses_valid
    (tr : LoweringTrace) (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    ∀ op ∈ tr.d3d9Ops,
      match op with
      | .draw _ rts ds _ _ _ foC foD foS _ _ _ _ _ _ fw =>
        (foC != 0 || foD || foS) →
        ∃ w, fw = some w ∧ validateFullscreenWitness w rts ds foC foD foS = true
      | _ => True :=
  checkD3d9DrawWitnesses_sound tr.d3d9Ops (validate_pass_all tr hOk).1

theorem validateTbdrLowering_zero_faults
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s))
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).fault = none := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext t a s; exact hInit t a s
  rw [hm, ← evalMetal4_hom]
  exact (validate_pass_all tr hOk).2.1

theorem validateTbdrLowering_pass_closed
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s))
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).passOpen = false := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext t a s; exact hInit t a s
  rw [hm, ← evalMetal4_hom]
  exact (validate_pass_all tr hOk).2.2.1

theorem validateTbdrLowering_obs_equiv
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s))
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).obs =
    (evalD3d9With alg (collectTraceSubs tr) tr.d3d9Ops m0).obs := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext t a s; exact hInit t a s
  rw [hm, ← evalMetal4_hom, ← evalD3d9_hom]
  dsimp only [m4StateMap, d3d9StateMap]
  rw [(validate_pass_all tr hOk).2.2.2.1]

theorem validateTbdrLowering_no_live_store_elision
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a s, m0 t a s = evalSymVal alg (symInitMem tr.initUndef t a s))
    (hOk : validateTbdrLoweringWithReason tr = .ok ())
    (t a s : Nat) (hLive : (t, a, s) ∈ tr.liveOut) :
    (evalMetal4With alg (collectTraceSubs tr) tr.metal4Ops m0 tr.initMemoryless).dramMem t a s =
    (evalD3d9With alg (collectTraceSubs tr) tr.d3d9Ops m0).mem t a s := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext x y z; exact hInit x y z
  rw [hm, ← evalMetal4_hom, ← evalD3d9_hom]
  dsimp only [m4StateMap, d3d9StateMap, memMap]
  rw [(validate_pass_all tr hOk).2.2.2.2 (t, a, s) hLive]

theorem memUpdateSub_disjoint_preserve {α : Type} (m : Mem α)
    (tex asp subMask s : Nat) (val : α) (hDisj : subMaskHas subMask s = false) :
    memUpdateSub m tex asp subMask val tex asp s = m tex asp s := by
  simp [memUpdateSub, hDisj]

theorem stageMapAnySub_disjoint_no_hazard (subs : List Nat)
    (consStage tex asp m1 m2 bits : Nat)
    (hDisj : ∀ s, subMaskHas m1 s = true → subMaskHas m2 s = false) :
    cStageMapAnySub subs (cStageMapOrSubAll subs cStageMapEmpty tex asp m1 bits) consStage tex asp m2 = false := by
  unfold cStageMapAnySub cStageMapOrSubAll cStageMapEmpty
  cases ht : (tex == 0)
  · simp only [Bool.false_eq_true, ↓reduceIte, Bool.and_eq_false_imp, List.any_eq_false,
               bne_iff_ne, ne_eq]
    intro _ht s _hs
    cases h2 : subMaskHas m2 s
    · simp
    · have h1 : subMaskHas m1 s = false := by
        cases hm : subMaskHas m1 s
        · rfl
        · have := hDisj s hm; simp [this] at h2
      simp [h1]
  · simp

end Dxmt9TbdrValidator
