import Dxmt9TbdrValidator.LoweringLang

/-!
# Certified End-to-End TBDR Translation Validator (`Dxmt9TbdrValidator.LoweringValidator`)

Verifies that an emitted `Metal4Op` trace (including pass merging, store elision,
`DontCare` loads, shadow-pass reordering, multi-subpass fusion, Memoryless promotion,
Rule H color stripping, Gate 1 unwritten stencil, Gate 3 dead draw skip, Rules F/I
dead clear culling, and barrier/fence synchronization):
1. Triggers zero Metal 4 hard-constraint faults (`fault = none`).
2. Leaves no render pass open and no `StoreActionUnknown` unresolved.
3. Matches the serial `D3d9Op` observation sequence (`present`, `readback`, `query`)
   under EVERY `GpuAlgebra α` and every conforming initial memory state.
4. Preserves exact memory equality on every live output `(texId, aspect) ∈ liveOut`.
-/

namespace Dxmt9TbdrValidator

abbrev Mem (α : Type) := Nat → Nat → α

def memUpdate {α : Type} (m : Mem α) (tex asp : Nat) (val : α) : Mem α :=
  fun t a => if t == tex && a == asp then val else m t a

def symInitMem (initUndef : List (Nat × Nat)) : Mem SymMemVal :=
  fun t a => if initUndef.contains (t, a) then .undef else .init t a

private def depLt (a b : Nat × Nat) : Bool :=
  a.1 < b.1 || (a.1 == b.1 && a.2 < b.2)

private def insertDep (x : Nat × Nat) : List (Nat × Nat) → List (Nat × Nat)
  | [] => [x]
  | y :: ys =>
    if x == y then y :: ys
    else if depLt x y then x :: y :: ys
    else y :: insertDep x ys

def canonDeps (deps : List (Nat × Nat)) : List (Nat × Nat) :=
  deps.foldl (fun acc (t, a) => if t == 0 then acc else insertDep (t, a) acc) []

structure D3d9State (α : Type) where
  mem : Mem α
  obs : List (ObsVal α) := []
  drawCount : Nat := 0

-- ── Factored Memory-Update Helpers (Shared by Semantics & Hom Proofs) ────────

private def applyClearAspect {α : Type} (alg : GpuAlgebra α) (opId tag tex asp : Nat)
    (enabled fullCov : Bool) (m : Mem α) : Mem α :=
  if enabled then
    memUpdate m tex asp (if fullCov then alg.mkClear opId tag else alg.mkPartialClear opId tag (m tex asp))
  else m

private def applyD3d9ClearColors {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (rts : List Nat) (m : Mem α) : Mem α :=
  rts.foldl (fun cur tex =>
    if tex == 0 then cur
    else memUpdate cur tex 0
      (if fullCov then alg.mkClear opId cTag else alg.mkPartialClear opId cTag (cur tex 0))) m

private def applyDrawColorSlots {α : Type} (slotTex : Nat → Nat) (mask : Nat) (val : α)
    (slots : List Nat) (m : Mem α) : Mem α :=
  slots.foldl (fun cur s =>
    let t := slotTex s
    if t != 0 && hasBit mask s then memUpdate cur t 0 val else cur) m

private def applyDrawAspect {α : Type} (enabled : Bool) (tex asp : Nat) (val : α) (m : Mem α) :
    Mem α :=
  if enabled then memUpdate m tex asp val else m

private def applySurfaceCopyVal {α : Type} (alg : GpuAlgebra α)
    (opId srcTex srcAsp dstTex dstAsp : Nat) (fullOver : Bool) (valTag : Nat) (m : Mem α) : α :=
  if srcTex == 0 then alg.mkClear opId valTag
  else
    let prevOpt := if fullOver then none else some (m dstTex dstAsp)
    alg.mkSurfaceCopy opId (m srcTex srcAsp) prevOpt

private def applyPresentMem {α : Type} (alg : GpuAlgebra α) (srcTex autoDs : Nat)
    (discardBb discardDs : Bool) (m : Mem α) : Mem α :=
  let m1 := if discardBb && srcTex != 0 then memUpdate m srcTex 0 alg.mkUndef else m
  if discardDs && autoDs != 0 then
    memUpdate (memUpdate m1 autoDs 1 alg.mkUndef) autoDs 2 alg.mkUndef
  else m1

def stepD3d9 {α : Type} (alg : GpuAlgebra α) (st : D3d9State α) (op : D3d9Op) : D3d9State α :=
  match op with
  | .clear opId rts ds aspects fullCov cTag zTag sTag =>
    let m1 := if (aspects &&& 1) != 0 then applyD3d9ClearColors alg opId cTag fullCov (rts.take 4) st.mem else st.mem
    let m2 := applyClearAspect alg opId zTag ds 1 ((aspects &&& 2) != 0 && ds != 0) fullCov m1
    let m3 := applyClearAspect alg opId sTag ds 2 ((aspects &&& 4) != 0 && ds != 0) fullCov m2
    { st with mem := m3 }
  | .draw opId rts ds colorWriteMask writesDepth writesStencil
          fullOverColorMask fullOverDepth fullOverStencil readsDepth readsStencil
          sampled hasActiveQuery =>
    let activeColor := (List.range 4).any (fun s => hasBit colorWriteMask s && getNatAt rts s 0 != 0)
    let activeDepth := writesDepth && ds != 0
    let activeStencil := writesStencil && ds != 0
    if !activeColor && !activeDepth && !activeStencil && !hasActiveQuery then
      st
    else
      let colorDeps := (List.range 4).filterMap fun s =>
        let t := getNatAt rts s 0
        if t != 0 && hasBit colorWriteMask s && !hasBit fullOverColorMask s then some (t, 0) else none
      let depthDeps :=
        if ds != 0 && (readsDepth || (writesDepth && !fullOverDepth)) then [(ds, 1)] else []
      let stencilDeps :=
        if ds != 0 && (readsStencil || (writesStencil && !fullOverStencil)) then [(ds, 2)] else []
      let deps := canonDeps (sampled ++ colorDeps ++ depthDeps ++ stencilDeps)
      let val := alg.mkDraw opId (deps.map fun (t, a) => (t, a, st.mem t a))
      let m1 := applyDrawColorSlots (fun s => getNatAt rts s 0) colorWriteMask val (List.range 4) st.mem
      let m2 := applyDrawAspect activeDepth ds 1 val m1
      let m3 := applyDrawAspect activeStencil ds 2 val m2
      { st with mem := m3, drawCount := st.drawCount + 1 }
  | .surfaceOp opId srcTex srcAsp dstTex dstAsp fullOver valTag =>
    if dstTex == 0 then st
    else
      let val := applySurfaceCopyVal alg opId srcTex srcAsp dstTex dstAsp fullOver valTag st.mem
      { st with mem := memUpdate st.mem dstTex dstAsp val }
  | .query opId =>
    { st with obs := st.obs ++ [.query opId st.drawCount] }
  | .readback opId srcTex =>
    { st with obs := st.obs ++ [.readback opId srcTex (st.mem srcTex 0)] }
  | .present opId srcTex autoDs discardBb discardDs =>
    let obs' := st.obs ++ [.present opId srcTex (st.mem srcTex 0)]
    { st with mem := applyPresentMem alg srcTex autoDs discardBb discardDs st.mem, obs := obs' }

def evalD3d9With {α : Type} (alg : GpuAlgebra α) (ops : List D3d9Op) (m0 : Mem α) :
    D3d9State α :=
  ops.foldl (stepD3d9 alg) { mem := m0 }

abbrev StageMap := Nat → Nat → Nat

def stageMapEmpty : StageMap := fun _ _ => 0

def stageMapOr (m : StageMap) (t a bits : Nat) : StageMap :=
  if t == 0 then m else fun x y => if x == t && y == a then m x y ||| bits else m x y

def stageMapClearBits (m : StageMap) (bits : Nat) : StageMap :=
  let inv := 0xff ^^^ (bits &&& 0xff)
  fun x y => m x y &&& inv

def stageMapClearSub (m snap : StageMap) : StageMap :=
  fun x y => m x y &&& (0xff ^^^ (snap x y &&& 0xff))

def stageMapMask (m : StageMap) (mask : Nat) : StageMap :=
  fun x y => m x y &&& (mask &&& 0xff)

def stageMapGet (m : StageMap) (t a : Nat) : Nat :=
  if t == 0 then 0 else m t a

structure FenceSnap where
  writes : StageMap := stageMapEmpty
  reads : StageMap := stageMapEmpty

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
  dirtyWrite : StageMap := stageMapEmpty
  dirtyRead : StageMap := stageMapEmpty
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

private def logToPhysValid (nPhys : Nat) (lp : List Nat) : Bool :=
  let valid := lp.filter (· != 255)
  valid.all (· < nPhys) && valid.Nodup

private def tileReadPhysValid (nPhys : Nat) (tp : List Nat) : Bool :=
  tp.all (· < nPhys) && tp.Nodup

private def isAttachedColorTex (cols : List M4ColorAttach) (texId : Nat) : Bool :=
  texId != 0 && cols.any (fun c => c.texId == texId)

private def isTileReadableTex (cols : List M4ColorAttach) (tp : List Nat) (texId : Nat) : Bool :=
  texId != 0 && tp.any (fun p =>
    match getColorAttachAt cols p with
    | some c => c.texId == texId
    | none => false)

private def isBoundDsTex (dsOpt : Option M4DsAttach) (texId asp : Nat) : Bool :=
  match dsOpt with
  | none => false
  | some ds =>
    texId != 0 && ds.texId == texId &&
    ((asp == 1 && ds.hasDepth) || (asp == 2 && ds.hasStencil))

private def applyM4OpenColors {α : Type} (alg : GpuAlgebra α) (cols : List M4ColorAttach)
    (dm tm : Mem α) : Mem α :=
  cols.foldl (fun cur c =>
    let v :=
      if c.loadAct == 0 then alg.mkUndef
      else if c.loadAct == 2 then alg.mkClear c.clearOpId c.clearTag
      else dm c.texId 0
    memUpdate cur c.texId 0 v) tm

private def applyM4OpenDsAspect {α : Type} (alg : GpuAlgebra α) (tex asp : Nat)
    (enabled : Bool) (loadAct clearOp clearTag : Nat) (dm tm : Mem α) : Mem α :=
  if enabled then
    let v :=
      if loadAct == 0 then alg.mkUndef
      else if loadAct == 2 then alg.mkClear clearOp clearTag
      else dm tex asp
    memUpdate tm tex asp v
  else tm

private def applyM4OpenDs {α : Type} (alg : GpuAlgebra α) (dsOpt : Option M4DsAttach)
    (dm tm : Mem α) : Mem α :=
  match dsOpt with
  | none => tm
  | some ds =>
    let tD := applyM4OpenDsAspect alg ds.texId 1 ds.hasDepth ds.dLoad ds.dClearOp ds.dClearTag dm tm
    applyM4OpenDsAspect alg ds.texId 2 ds.hasStencil ds.sLoad ds.sClearOp ds.sClearTag dm tD

private def applyM4PartialColors {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (lp : List Nat) (cols : List M4ColorAttach) (slots : List Nat) (tm : Mem α) : Mem α :=
  slots.foldl (fun cur s =>
    let p := getNatAt lp s 255
    match getColorAttachAt cols p with
    | some c =>
      if c.texId != 0 then
        memUpdate cur c.texId 0 (alg.mkPartialClear opId cTag (cur c.texId 0))
      else cur
    | none => cur) tm

private def applyM4PartialDsAspect {α : Type} (alg : GpuAlgebra α) (opId tag tex asp : Nat)
    (enabled : Bool) (tm : Mem α) : Mem α :=
  if enabled then memUpdate tm tex asp (alg.mkPartialClear opId tag (tm tex asp)) else tm

private def applyM4PartialDs {α : Type} (alg : GpuAlgebra α) (opId aspects zTag sTag : Nat)
    (dsOpt : Option M4DsAttach) (tm : Mem α) : Mem α :=
  match dsOpt with
  | none => tm
  | some ds =>
    let tD := applyM4PartialDsAspect alg opId zTag ds.texId 1 ((aspects &&& 2) != 0 && ds.hasDepth) tm
    applyM4PartialDsAspect alg opId sTag ds.texId 2 ((aspects &&& 4) != 0 && ds.hasStencil) tD

private def applyM4CloseColors {α : Type} (alg : GpuAlgebra α)
    (cols : List (M4ColorAttach × Nat)) (tm dm : Mem α) : Mem α :=
  cols.foldl (fun cur (c, fs) =>
    if fs == 1 || fs == 3 then memUpdate cur c.texId 0 (tm c.texId 0)
    else if fs == 0 then memUpdate cur c.texId 0 alg.mkUndef
    else cur) dm

private def applyM4CloseDsAspect {α : Type} (alg : GpuAlgebra α) (tex asp : Nat)
    (enabled : Bool) (fs : Nat) (tm dm : Mem α) : Mem α :=
  if !enabled then dm
  else if fs == 1 then memUpdate dm tex asp (tm tex asp)
  else if fs == 0 || fs == 3 then memUpdate dm tex asp alg.mkUndef
  else dm

private def applyM4CloseDs {α : Type} (alg : GpuAlgebra α)
    (dsRes : Option (M4DsAttach × Nat × Nat)) (tm dm : Mem α) : Mem α :=
  match dsRes with
  | none => dm
  | some (ds, fd, fst) =>
    let d1 := applyM4CloseDsAspect alg ds.texId 1 ds.hasDepth fd tm dm
    applyM4CloseDsAspect alg ds.texId 2 ds.hasStencil fst tm d1

private def m4SlotTex (cols : List M4ColorAttach) (lp : List Nat) (s : Nat) : Nat :=
  let p := getNatAt lp s 255
  if p == 255 then 0
  else match getColorAttachAt cols p with
    | some c => c.texId
    | none => 0

private def m4ReadVal {α : Type} (cols : List M4ColorAttach) (dsOpt : Option M4DsAttach)
    (tm dm : Mem α) (t a : Nat) : α :=
  if isAttachedColorTex cols t && a == 0 then tm t 0
  else if isBoundDsTex dsOpt t a then tm t a
  else dm t a

def stepMetal4 {α : Type} (alg : GpuAlgebra α) (st : Metal4State α) (op : Metal4Op) :
    Metal4State α :=
  if st.fault.isSome then st
  else match op with
  | .barrier prodMask _consMask deviceVis =>
    let dr' := stageMapClearBits st.dirtyRead prodMask
    let dw' := if deviceVis then stageMapClearBits st.dirtyWrite prodMask else st.dirtyWrite
    { st with dirtyWrite := dw', dirtyRead := dr' }
  | .fenceUpdate slot prodMask =>
    let snap : FenceSnap := {
      writes := stageMapMask st.dirtyWrite prodMask
      reads := stageMapMask st.dirtyRead prodMask
    }
    let fences' := fun s => if s == slot then snap else st.fences s
    { st with fences := fences' }
  | .fenceWait slot _consMask =>
    let snap := st.fences slot
    { st with
      dirtyWrite := stageMapClearSub st.dirtyWrite snap.writes
      dirtyRead := stageMapClearSub st.dirtyRead snap.reads }
  | .promoteMemoryless texId =>
    if texId == 0 then st
    else
      { st with
        memorylessIds := listRemoveAll st.memorylessIds texId
        dramMem :=
          memUpdate (memUpdate (memUpdate st.dramMem texId 0 alg.mkUndef) texId 1 alg.mkUndef)
            texId 2 alg.mkUndef }
  | .openPass colors dsOpt initialLp =>
    if st.passOpen then m4Fail st "openPass while pass already open"
    else
      let colIds := colors.map (·.texId)
      if colors.length > 8 then m4Fail st "openPass > 8 color attachments"
      else if colIds.any (· == 0) || !colIds.Nodup then
        m4Fail st "openPass null or duplicate physical color attachment"
      else if !colors.all (fun c => isValidLoadAct c.loadAct && isValidStoreAct c.storeAct) then
        m4Fail st "openPass invalid color load/store action"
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
        -- Hard constraint: Memoryless never loads/stores DRAM directly.
        -- Color Memoryless MSAA may use storeAct == 3 (MsaaResolveOnly) to populate its resolve texture.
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
          (c.loadAct == 1 && stageMapGet st.dirtyWrite c.texId 0 != 0) ||
          (c.storeAct != 0 && (stageMapGet st.dirtyWrite c.texId 0 != 0 ||
                               stageMapGet st.dirtyRead c.texId 0 != 0)))
        let dsHzBad :=
          match dsOpt with
          | none => false
          | some ds =>
            if ds.texId == 0 then true
            else
              (ds.hasDepth && (!isValidLoadAct ds.dLoad || !isValidStoreAct ds.dStore ||
                (ds.dLoad == 1 && stageMapGet st.dirtyWrite ds.texId 1 != 0) ||
                (ds.dStore != 0 && (stageMapGet st.dirtyWrite ds.texId 1 != 0 ||
                                    stageMapGet st.dirtyRead ds.texId 1 != 0)))) ||
              (ds.hasStencil && (!isValidLoadAct ds.sLoad || !isValidStoreAct ds.sStore ||
                (ds.sLoad == 1 && stageMapGet st.dirtyWrite ds.texId 2 != 0) ||
                (ds.sStore != 0 && (stageMapGet st.dirtyWrite ds.texId 2 != 0 ||
                                    stageMapGet st.dirtyRead ds.texId 2 != 0))))
        if colMlBad || dsMlBad then m4Fail st "openPass Memoryless Load/Store forbidden"
        else if resolveLoadBad then m4Fail st "openPass Load after MSAA resolve-only discard"
        else if colHzBad then m4Fail st "openPass unsynced color attachment hazard"
        else if dsHzBad then m4Fail st "openPass unsynced DS attachment hazard"
        else
          let tm1 := applyM4OpenColors alg colors st.dramMem st.tileMem
          let tm2 := applyM4OpenDs alg dsOpt st.dramMem tm1
          let dr1 := colors.foldl (fun dr c =>
            if c.loadAct == 1 then stageMapOr dr c.texId 0 4 else dr) st.dirtyRead
          let dr2 :=
            match dsOpt with
            | none => dr1
            | some ds =>
              let d1 := if ds.hasDepth && ds.dLoad == 1 then stageMapOr dr1 ds.texId 1 4 else dr1
              if ds.hasStencil && ds.sLoad == 1 then stageMapOr d1 ds.texId 2 4 else d1
          { st with
            tileMem := tm2
            passOpen := true
            physColors := colors
            physDs := dsOpt
            logToPhys := initialLp
            tileReadPhys := []
            memorylessIds := mlIds1
            dirtyRead := dr2 }
  | .setSubpassMap lp tp =>
    if !st.passOpen then m4Fail st "setSubpassMap outside render pass"
    else if !logToPhysValid st.physColors.length lp then
      m4Fail st "setSubpassMap invalid logToPhys"
    else if !tileReadPhysValid st.physColors.length tp then
      m4Fail st "setSubpassMap invalid tileReadPhys"
    else
      { st with logToPhys := lp, tileReadPhys := tp }
  | .draw opId colorWriteMask writesDepth writesStencil
          fullOverColorMask fullOverDepth fullOverStencil readsDepth readsStencil
          extSampled tileReads hasActiveQuery =>
    if !st.passOpen then m4Fail st "draw outside render pass"
    else
      let slotTex := m4SlotTex st.physColors st.logToPhys
      let dsTex := (st.physDs.map (·.texId)).getD 0
      let missingColor := (List.range 4).any (fun s => hasBit colorWriteMask s && slotTex s == 0)
      let missingDepth := (writesDepth || readsDepth) &&
        !(st.physDs.map (·.hasDepth)).getD false
      let missingStencil := (writesStencil || readsStencil) &&
        !(st.physDs.map (·.hasStencil)).getD false
      let badTile := tileReads.any (fun tid => !isTileReadableTex st.physColors st.tileReadPhys tid)
      let badExt := extSampled.any (fun (tid, asp) =>
        tid != 0 &&
        ((st.memorylessIds.contains tid && !st.msaaResolveOnlyIds.contains tid) ||
         (asp == 0 && isAttachedColorTex st.physColors tid) ||
         isBoundDsTex st.physDs tid asp ||
         stageMapGet st.dirtyWrite tid asp != 0))
      if missingColor then m4Fail st "draw writes unmapped color slot"
      else if missingDepth then m4Fail st "draw accesses omitted depth attachment"
      else if missingStencil then m4Fail st "draw accesses omitted stencil attachment"
      else if badTile then m4Fail st "draw tileRead not in active tileReadPhys"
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
              some (t, 0)
            else none
          let depthDeps :=
            if dsTex != 0 && (readsDepth || (writesDepth && !fullOverDepth)) then
              [(dsTex, 1)]
            else []
          let stencilDeps :=
            if dsTex != 0 && (readsStencil || (writesStencil && !fullOverStencil)) then
              [(dsTex, 2)]
            else []
          let tileDeps := tileReads.map (fun t => (t, 0))
          let deps := canonDeps (extSampled ++ tileDeps ++ colorDeps ++ depthDeps ++ stencilDeps)
          let rv := m4ReadVal st.physColors st.physDs st.tileMem st.dramMem
          let val := alg.mkDraw opId (deps.map fun (t, a) => (t, a, rv t a))
          let tm1 := applyDrawColorSlots slotTex colorWriteMask val (List.range 4) st.tileMem
          let tm2 := applyDrawAspect activeDepth dsTex 1 val tm1
          let tm3 := applyDrawAspect activeStencil dsTex 2 val tm2
          let dr' := extSampled.foldl (fun dr (t, a) => stageMapOr dr t a 4) st.dirtyRead
          { st with tileMem := tm3, dirtyRead := dr', drawCount := st.drawCount + 1 }
  | .partialClear opId aspects cTag zTag sTag =>
    if !st.passOpen then m4Fail st "partialClear outside render pass"
    else
      let tm1 :=
        if (aspects &&& 1) != 0 then
          applyM4PartialColors alg opId cTag st.logToPhys st.physColors (List.range 4) st.tileMem
        else st.tileMem
      let tm2 := applyM4PartialDs alg opId aspects zTag sTag st.physDs tm1
      { st with tileMem := tm2 }
  | .closePass finalColorStores finalDepthStore finalStencilStore =>
    if !st.passOpen then m4Fail st "closePass while no pass open"
    else
      let resolvedColors := st.physColors.zipIdx.map fun (c, idx) =>
        let fs := if c.storeAct == 2 then getNatAt finalColorStores idx 2 else c.storeAct
        (c, fs)
      let badCol := resolvedColors.any (fun (c, fs) =>
        !isValidStoreAct fs || fs == 2 ||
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
          if fs == 1 || fs == 3 then stageMapOr dw c.texId 0 4 else dw) st.dirtyWrite
        let dw2 :=
          match dsRes with
          | none => dw1
          | some (ds, fd, fst) =>
            let d1 := if ds.hasDepth && (fd == 1 || fd == 3) then stageMapOr dw1 ds.texId 1 4 else dw1
            if ds.hasStencil && (fst == 1 || fst == 3) then stageMapOr d1 ds.texId 2 4 else d1
        let msaaRO' := resolvedColors.foldl (fun acc (c, fs) =>
          if fs == 3 && !acc.contains c.texId then c.texId :: acc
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
          dirtyWrite := dw2 }
  | .computeBlit opId srcTex srcAsp dstTex dstAsp fullOver valTag stageBit =>
    if st.passOpen then m4Fail st "computeBlit inside open render pass"
    else if dstTex == 0 then st
    else if st.memorylessIds.contains dstTex ||
            (srcTex != 0 && st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex) then
      m4Fail st "computeBlit references Memoryless texture"
    else if srcTex != 0 && stageMapGet st.dirtyWrite srcTex srcAsp != 0 then
      m4Fail st "computeBlit unsynced RAW hazard on src"
    else if stageMapGet st.dirtyWrite dstTex dstAsp != 0 ||
            stageMapGet st.dirtyRead dstTex dstAsp != 0 then
      m4Fail st "computeBlit unsynced WAW/WAR hazard on dst"
    else
      let sb := if stageBit == 0 then 1 else stageBit
      let val := applySurfaceCopyVal alg opId srcTex srcAsp dstTex dstAsp fullOver valTag st.dramMem
      let dr' := if srcTex != 0 then stageMapOr st.dirtyRead srcTex srcAsp sb else st.dirtyRead
      let dw' := stageMapOr st.dirtyWrite dstTex dstAsp sb
      { st with
        dramMem := memUpdate st.dramMem dstTex dstAsp val
        dirtyRead := dr'
        dirtyWrite := dw'
        msaaResolveOnlyIds := listRemoveAll st.msaaResolveOnlyIds dstTex }
  | .query opId =>
    { st with obs := st.obs ++ [.query opId st.drawCount] }
  | .readback opId srcTex =>
    if st.passOpen then m4Fail st "readback inside open render pass"
    else if st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex then
      m4Fail st "readback on Memoryless texture"
    else if srcTex != 0 && stageMapGet st.dirtyWrite srcTex 0 != 0 then
      m4Fail st "readback unsynced RAW hazard"
    else
      { st with obs := st.obs ++ [.readback opId srcTex (st.dramMem srcTex 0)] }
  | .present opId srcTex autoDs discardBb discardDs =>
    if st.passOpen then m4Fail st "present inside open render pass"
    else if st.memorylessIds.contains srcTex && !st.msaaResolveOnlyIds.contains srcTex then
      m4Fail st "present on Memoryless texture"
    else if srcTex != 0 && stageMapGet st.dirtyWrite srcTex 0 != 0 then
      m4Fail st "present unsynced RAW hazard"
    else
      let obs' := st.obs ++ [.present opId srcTex (st.dramMem srcTex 0)]
      { st with dramMem := applyPresentMem alg srcTex autoDs discardBb discardDs st.dramMem, obs := obs' }

def evalMetal4With {α : Type} (alg : GpuAlgebra α) (ops : List Metal4Op) (m0 : Mem α)
    (initMl : List Nat) : Metal4State α :=
  ops.foldl (stepMetal4 alg) { dramMem := m0, tileMem := m0, memorylessIds := initMl }

def checkLiveOut (m4 : Metal4State SymMemVal) (d3d9 : D3d9State SymMemVal) :
    List (Nat × Nat) → Except String Unit
  | [] => .ok ()
  | (t, a) :: rest =>
    if m4.dramMem t a != d3d9.mem t a then
      .error s!"lowering: liveOut mismatch at tex={t} aspect={a}"
    else
      checkLiveOut m4 d3d9 rest

def validateTbdrLoweringWithReason (tr : LoweringTrace) : Except String Unit := do
  let m0 := symInitMem tr.initUndef
  let d3d9 := evalD3d9With symAlgebra tr.d3d9Ops m0
  let m4 := evalMetal4With symAlgebra tr.metal4Ops m0 tr.initMemoryless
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
  fun t a => f (m t a)

private theorem memMap_update {α β : Type} (f : α → β) (m : Mem α) (t a : Nat) (v : α) :
    memMap f (memUpdate m t a v) = memUpdate (memMap f m) t a (f v) := by
  funext x y
  unfold memMap memUpdate
  cases (x == t && y == a) <;> simp

private theorem evalSymInputs_map {α : Type} (alg : GpuAlgebra α) (deps : List (Nat × Nat))
    (m : Mem SymMemVal) :
    evalSymInputs alg (deps.map fun (t, a) => (t, a, m t a)) =
    deps.map fun (t, a) => (t, a, evalSymVal alg (m t a)) := by
  induction deps with
  | nil => simp [evalSymInputs]
  | cons p rest ih =>
    cases p
    simp [evalSymInputs, ih]

private theorem evalSymInputs_map_fn {α : Type} (alg : GpuAlgebra α) (deps : List (Nat × Nat))
    (f : Nat → Nat → SymMemVal) :
    evalSymInputs alg (deps.map fun (t, a) => (t, a, f t a)) =
    deps.map fun (t, a) => (t, a, evalSymVal alg (f t a)) := by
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

private theorem applyClearAspect_hom {α : Type} (alg : GpuAlgebra α) (opId tag tex asp : Nat)
    (enabled fullCov : Bool) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyClearAspect symAlgebra opId tag tex asp enabled fullCov m) =
    applyClearAspect alg opId tag tex asp enabled fullCov (memMap (evalSymVal alg) m) := by
  unfold applyClearAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte, memMap_update]
    cases fullCov
    · simp only [Bool.false_eq_true, ↓reduceIte, evalSymVal_partialClear, memMap]
    · simp only [↓reduceIte, evalSymVal_clear]

private theorem applyD3d9ClearColors_hom {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (fullCov : Bool) (rts : List Nat) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyD3d9ClearColors symAlgebra opId cTag fullCov rts m) =
    applyD3d9ClearColors alg opId cTag fullCov rts (memMap (evalSymVal alg) m) := by
  unfold applyD3d9ClearColors
  induction rts generalizing m with
  | nil => rfl
  | cons t ts ih =>
    simp only [List.foldl_cons]
    cases ht : (t == 0)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      rw [ih, memMap_update]
      cases fullCov
      · simp only [Bool.false_eq_true, ↓reduceIte, evalSymVal_partialClear, memMap]
      · simp only [↓reduceIte, evalSymVal_clear]
    · simp only [↓reduceIte]
      exact ih m

private theorem applyDrawColorSlots_hom {α : Type} (alg : GpuAlgebra α) (slotTex : Nat → Nat)
    (mask : Nat) (val : SymMemVal) (slots : List Nat) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyDrawColorSlots slotTex mask val slots m) =
    applyDrawColorSlots slotTex mask (evalSymVal alg val) slots (memMap (evalSymVal alg) m) := by
  unfold applyDrawColorSlots
  induction slots generalizing m with
  | nil => rfl
  | cons s ss ih =>
    simp only [List.foldl_cons]
    cases hc : (slotTex s != 0 && hasBit mask s)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      exact ih m
    · simp only [↓reduceIte]
      rw [ih, memMap_update]

private theorem applyDrawAspect_hom {α : Type} (alg : GpuAlgebra α) (enabled : Bool)
    (tex asp : Nat) (val : SymMemVal) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyDrawAspect enabled tex asp val m) =
    applyDrawAspect enabled tex asp (evalSymVal alg val) (memMap (evalSymVal alg) m) := by
  unfold applyDrawAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte, memMap_update]

private theorem applySurfaceCopyVal_hom {α : Type} (alg : GpuAlgebra α)
    (opId srcTex srcAsp dstTex dstAsp : Nat) (fullOver : Bool) (valTag : Nat)
    (m : Mem SymMemVal) :
    evalSymVal alg (applySurfaceCopyVal symAlgebra opId srcTex srcAsp dstTex dstAsp fullOver valTag m) =
    applySurfaceCopyVal alg opId srcTex srcAsp dstTex dstAsp fullOver valTag (memMap (evalSymVal alg) m) := by
  unfold applySurfaceCopyVal
  cases (srcTex == 0)
  · simp only [Bool.false_eq_true, ↓reduceIte, evalSymVal_surfaceCopy]
    cases fullOver <;> simp [memMap]
  · simp only [↓reduceIte, evalSymVal_clear]

private theorem applyPresentMem_hom {α : Type} (alg : GpuAlgebra α) (srcTex autoDs : Nat)
    (dBb dDs : Bool) (m : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyPresentMem symAlgebra srcTex autoDs dBb dDs m) =
    applyPresentMem alg srcTex autoDs dBb dDs (memMap (evalSymVal alg) m) := by
  unfold applyPresentMem
  cases (dBb && srcTex != 0) <;> cases (dDs && autoDs != 0) <;>
  simp only [Bool.false_eq_true, ↓reduceIte, memMap_update, evalSymVal_undef]

private def d3d9StateMap {α : Type} (alg : GpuAlgebra α) (st : D3d9State SymMemVal) :
    D3d9State α where
  mem := memMap (evalSymVal alg) st.mem
  obs := st.obs.map (mapObs (evalSymVal alg))
  drawCount := st.drawCount

private theorem stepD3d9_hom {α : Type} (alg : GpuAlgebra α) (st : D3d9State SymMemVal)
    (op : D3d9Op) :
    d3d9StateMap alg (stepD3d9 symAlgebra st op) = stepD3d9 alg (d3d9StateMap alg st) op := by
  cases op with
  | clear opId rts ds aspects fullCov cTag zTag sTag =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    congr 1
    rw [applyClearAspect_hom, applyClearAspect_hom]
    cases ((aspects &&& 1) != 0)
    · rfl
    · simp only [↓reduceIte, applyD3d9ClearColors_hom]
  | draw opId rts ds cwm wD wS foC foD foS rD rS samp hq =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    split
    · rfl
    · congr 1
      rw [applyDrawAspect_hom, applyDrawAspect_hom, applyDrawColorSlots_hom]
      have hVal :
          evalSymVal alg (symAlgebra.mkDraw opId
            ((canonDeps (samp ++
              ((List.range 4).filterMap fun s =>
                let t := getNatAt rts s 0
                if t != 0 && hasBit cwm s && !hasBit foC s then some (t, 0) else none) ++
              (if ds != 0 && (rD || (wD && !foD)) then [(ds, 1)] else []) ++
              (if ds != 0 && (rS || (wS && !foS)) then [(ds, 2)] else []))).map
              fun (t, a) => (t, a, st.mem t a))) =
          alg.mkDraw opId
            ((canonDeps (samp ++
              ((List.range 4).filterMap fun s =>
                let t := getNatAt rts s 0
                if t != 0 && hasBit cwm s && !hasBit foC s then some (t, 0) else none) ++
              (if ds != 0 && (rD || (wD && !foD)) then [(ds, 1)] else []) ++
              (if ds != 0 && (rS || (wS && !foS)) then [(ds, 2)] else []))).map
              fun (t, a) => (t, a, (memMap (evalSymVal alg) st.mem) t a)) := by
        simp only [symAlgebra, evalSymVal, evalSymInputs_map, memMap]
      rw [hVal]
  | surfaceOp opId srcTex srcAsp dstTex dstAsp fullOver valTag =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    split
    · rfl
    · congr 1
      rw [memMap_update, applySurfaceCopyVal_hom]
  | query opId =>
    simp [stepD3d9, d3d9StateMap, mapObs]
  | readback opId srcTex =>
    simp [stepD3d9, d3d9StateMap, mapObs, memMap]
  | present opId srcTex autoDs dBb dDs =>
    unfold stepD3d9 d3d9StateMap
    dsimp only
    congr 1
    · exact applyPresentMem_hom alg srcTex autoDs dBb dDs st.mem
    · simp [mapObs, memMap]

theorem evalD3d9_hom {α : Type} (alg : GpuAlgebra α) (ops : List D3d9Op) (m0 : Mem SymMemVal) :
    d3d9StateMap alg (evalD3d9With symAlgebra ops m0) =
    evalD3d9With alg ops (memMap (evalSymVal alg) m0) := by
  unfold evalD3d9With
  suffices h : ∀ (l : List D3d9Op) (st : D3d9State SymMemVal),
      d3d9StateMap alg (l.foldl (stepD3d9 symAlgebra) st) =
      l.foldl (stepD3d9 alg) (d3d9StateMap alg st) from h ops { mem := m0 }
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
    rw [ih, memMap_update]
    cases (c.loadAct == 0) <;> cases (c.loadAct == 2) <;>
    simp only [Bool.false_eq_true, ↓reduceIte, evalSymVal_undef, evalSymVal_clear, memMap]

private theorem applyM4OpenDsAspect_hom {α : Type} (alg : GpuAlgebra α) (tex asp : Nat)
    (enabled : Bool) (loadAct clearOp clearTag : Nat) (dm tm : Mem SymMemVal) :
    memMap (evalSymVal alg)
      (applyM4OpenDsAspect symAlgebra tex asp enabled loadAct clearOp clearTag dm tm) =
    applyM4OpenDsAspect alg tex asp enabled loadAct clearOp clearTag
      (memMap (evalSymVal alg) dm) (memMap (evalSymVal alg) tm) := by
  unfold applyM4OpenDsAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte, memMap_update]
    cases (loadAct == 0) <;> cases (loadAct == 2) <;>
    simp only [Bool.false_eq_true, ↓reduceIte, evalSymVal_undef, evalSymVal_clear, memMap]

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

private def partialColorStep {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (lp : List Nat) (cols : List M4ColorAttach) (cur : Mem α) (s : Nat) : Mem α :=
  let p := getNatAt lp s 255
  match getColorAttachAt cols p with
  | some c =>
    if c.texId != 0 then
      memUpdate cur c.texId 0 (alg.mkPartialClear opId cTag (cur c.texId 0))
    else cur
  | none => cur

private theorem partialColorStep_hom {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (lp : List Nat) (cols : List M4ColorAttach) (cur : Mem SymMemVal) (s : Nat) :
    memMap (evalSymVal alg) (partialColorStep symAlgebra opId cTag lp cols cur s) =
    partialColorStep alg opId cTag lp cols (memMap (evalSymVal alg) cur) s := by
  unfold partialColorStep
  dsimp only
  cases getColorAttachAt cols (getNatAt lp s 255) with
  | none => rfl
  | some c =>
    cases h : (c.texId != 0)
    · simp only [h, Bool.false_eq_true, ↓reduceIte]
    · simp only [h, ↓reduceIte, memMap_update, evalSymVal_partialClear]
      rfl

private theorem applyM4PartialColors_hom {α : Type} (alg : GpuAlgebra α) (opId cTag : Nat)
    (lp : List Nat) (cols : List M4ColorAttach) (slots : List Nat) (tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4PartialColors symAlgebra opId cTag lp cols slots tm) =
    applyM4PartialColors alg opId cTag lp cols slots (memMap (evalSymVal alg) tm) := by
  have heq : ∀ {β : Type} (a : GpuAlgebra β) (l : List Nat) (m : Mem β),
      applyM4PartialColors a opId cTag lp cols l m =
      l.foldl (partialColorStep a opId cTag lp cols) m := by
    intro β a l m; rfl
  rw [heq, heq]
  induction slots generalizing tm with
  | nil => rfl
  | cons s ss ih =>
    simp only [List.foldl_cons]
    rw [ih, partialColorStep_hom]

private theorem applyM4PartialDsAspect_hom {α : Type} (alg : GpuAlgebra α)
    (opId tag tex asp : Nat) (enabled : Bool) (tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4PartialDsAspect symAlgebra opId tag tex asp enabled tm) =
    applyM4PartialDsAspect alg opId tag tex asp enabled (memMap (evalSymVal alg) tm) := by
  unfold applyM4PartialDsAspect
  cases enabled
  · rfl
  · simp only [↓reduceIte, memMap_update, evalSymVal_partialClear]
    rfl

private theorem applyM4PartialDs_hom {α : Type} (alg : GpuAlgebra α)
    (opId aspects zTag sTag : Nat) (dsOpt : Option M4DsAttach) (tm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4PartialDs symAlgebra opId aspects zTag sTag dsOpt tm) =
    applyM4PartialDs alg opId aspects zTag sTag dsOpt (memMap (evalSymVal alg) tm) := by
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
      cases (fs == 1 || fs == 3)
      · simp only [Bool.false_eq_true, ↓reduceIte]
        cases (fs == 0)
        · exact ih dm
        · simp only [↓reduceIte]
          rw [ih, memMap_update, evalSymVal_undef]
      · simp only [↓reduceIte]
        rw [ih, memMap_update]
        rfl

private theorem applyM4CloseDsAspect_hom {α : Type} (alg : GpuAlgebra α) (tex asp : Nat)
    (enabled : Bool) (fs : Nat) (tm dm : Mem SymMemVal) :
    memMap (evalSymVal alg) (applyM4CloseDsAspect symAlgebra tex asp enabled fs tm dm) =
    applyM4CloseDsAspect alg tex asp enabled fs
      (memMap (evalSymVal alg) tm) (memMap (evalSymVal alg) dm) := by
  unfold applyM4CloseDsAspect
  cases enabled
  · rfl
  · simp only [Bool.not_true, Bool.false_eq_true, ↓reduceIte]
    cases (fs == 1)
    · simp only [Bool.false_eq_true, ↓reduceIte]
      cases (fs == 0 || fs == 3)
      · rfl
      · simp only [↓reduceIte, memMap_update, evalSymVal_undef]
    · simp only [↓reduceIte, memMap_update]
      rfl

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
  fences := st.fences
  obs := st.obs.map (mapObs (evalSymVal alg))
  drawCount := st.drawCount
  fault := st.fault

private theorem m4_ite_hom {α : Type} (alg : GpuAlgebra α) (p : Prop) [Decidable p]
    (a1 b1 : Metal4State SymMemVal) (a2 b2 : Metal4State α)
    (ha : m4StateMap alg a1 = a2) (hb : m4StateMap alg b1 = b2) :
    m4StateMap alg (if p then a1 else b1) = if p then a2 else b2 := by
  by_cases h : p <;> simp [h, ha, hb]

private theorem stepMetal4_hom {α : Type} (alg : GpuAlgebra α) (st : Metal4State SymMemVal)
    (op : Metal4Op) :
    m4StateMap alg (stepMetal4 symAlgebra st op) = stepMetal4 alg (m4StateMap alg st) op := by
  cases st with
  | mk dm tm po pc pd lp tr ml mro dw dr fn obs dc flt =>
    cases flt with
    | some msg => rfl
    | none =>
      let st0 : Metal4State SymMemVal := {
        dramMem := dm, tileMem := tm, passOpen := po, physColors := pc, physDs := pd,
        logToPhys := lp, tileReadPhys := tr, memorylessIds := ml,
        msaaResolveOnlyIds := mro, dirtyWrite := dw, dirtyRead := dr,
        fences := fn, obs := obs, drawCount := dc, fault := none }
      have hf1 : st0.fault.isSome = false := rfl
      have hf2 : (m4StateMap alg st0).fault.isSome = false := rfl
      change m4StateMap alg (stepMetal4 symAlgebra st0 op) = stepMetal4 alg (m4StateMap alg st0) op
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
        simp only [memMap_update, evalSymVal_undef]
      | openPass colors dsOpt initLp =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap]
        rw [applyM4OpenDs_hom, applyM4OpenColors_hom]
        rfl
      | setSubpassMap newLp newTp =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
      | draw opId cwm wD wS foC foD foS rD rS ext tileR hq =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap, st0]
        rw [applyDrawAspect_hom, applyDrawAspect_hom, applyDrawColorSlots_hom]
        have hRead : ∀ t a,
            evalSymVal alg (m4ReadVal pc pd tm dm t a) =
            m4ReadVal pc pd (memMap (evalSymVal alg) tm) (memMap (evalSymVal alg) dm) t a := by
          intro t a
          unfold m4ReadVal
          split
          · rfl
          · split <;> rfl
        have hVal :
            evalSymVal alg (symAlgebra.mkDraw opId
              ((canonDeps (ext ++ tileR.map (fun t => (t, 0)) ++
                ((List.range 4).filterMap fun s =>
                  let t := m4SlotTex pc lp s
                  if t != 0 && hasBit cwm s && !hasBit foC s then some (t, 0) else none) ++
                (if (pd.map (·.texId)).getD 0 != 0 && (rD || (wD && !foD))
                 then [((pd.map (·.texId)).getD 0, 1)] else []) ++
                (if (pd.map (·.texId)).getD 0 != 0 && (rS || (wS && !foS))
                 then [((pd.map (·.texId)).getD 0, 2)] else []))).map
                fun (t, a) => (t, a, m4ReadVal pc pd tm dm t a))) =
            alg.mkDraw opId
              ((canonDeps (ext ++ tileR.map (fun t => (t, 0)) ++
                ((List.range 4).filterMap fun s =>
                  let t := m4SlotTex pc lp s
                  if t != 0 && hasBit cwm s && !hasBit foC s then some (t, 0) else none) ++
                (if (pd.map (·.texId)).getD 0 != 0 && (rD || (wD && !foD))
                 then [((pd.map (·.texId)).getD 0, 1)] else []) ++
                (if (pd.map (·.texId)).getD 0 != 0 && (rS || (wS && !foS))
                 then [((pd.map (·.texId)).getD 0, 2)] else []))).map
                fun (t, a) =>
                  (t, a, m4ReadVal pc pd (memMap (evalSymVal alg) tm)
                           (memMap (evalSymVal alg) dm) t a)) := by
          simp only [symAlgebra, evalSymVal, evalSymInputs_map_fn, hRead]
        rw [hVal]
        rfl
      | partialClear opId aspects cTag zTag sTag =>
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
      | computeBlit opId srcTex srcAsp dstTex dstAsp fullOver valTag stageBit =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap]
        rw [memMap_update, applySurfaceCopyVal_hom]
      | query opId =>
        simp [m4StateMap, mapObs]
      | readback opId srcTex =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        simp [m4StateMap, mapObs, memMap]
      | present opId srcTex autoDs dBb dDs =>
        dsimp only
        repeat (first | exact rfl | (refine m4_ite_hom alg _ _ _ _ _ rfl ?_))
        dsimp only [m4StateMap]
        rw [applyPresentMem_hom]
        simp [mapObs, memMap]

theorem evalMetal4_hom {α : Type} (alg : GpuAlgebra α) (ops : List Metal4Op) (m0 : Mem SymMemVal)
    (initMl : List Nat) :
    m4StateMap alg (evalMetal4With symAlgebra ops m0 initMl) =
    evalMetal4With alg ops (memMap (evalSymVal alg) m0) initMl := by
  unfold evalMetal4With
  suffices h : ∀ (l : List Metal4Op) (st : Metal4State SymMemVal),
      m4StateMap alg (l.foldl (stepMetal4 symAlgebra) st) =
      l.foldl (stepMetal4 alg) (m4StateMap alg st) from
    h ops { dramMem := m0, tileMem := m0, memorylessIds := initMl }
  intro l
  induction l with
  | nil => intro st; rfl
  | cons op rest ih =>
    intro st
    simp only [List.foldl_cons, ih, stepMetal4_hom]

private theorem checkLiveOut_sound (m4 : Metal4State SymMemVal) (d3d9 : D3d9State SymMemVal)
    (xs : List (Nat × Nat)) (hOk : checkLiveOut m4 d3d9 xs = .ok ()) :
    ∀ p ∈ xs, m4.dramMem p.1 p.2 = d3d9.mem p.1 p.2 := by
  induction xs with
  | nil => intro p hp; cases hp
  | cons q qs ih =>
    cases q with
    | mk t a =>
      unfold checkLiveOut at hOk
      cases hne : (m4.dramMem t a != d3d9.mem t a)
      · simp only [hne, Bool.false_eq_true, ↓reduceIte] at hOk
        intro p hp
        cases hp with
        | head =>
          dsimp only
          match decEq (m4.dramMem t a) (d3d9.mem t a) with
          | isTrue h => exact h
          | isFalse h =>
            have ht : (m4.dramMem t a != d3d9.mem t a) = true := bne_iff_ne.mpr h
            simp [ht] at hne
        | tail _ htl => exact ih hOk p htl
      · simp [hne] at hOk

private theorem validate_pass_all (tr : LoweringTrace)
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    let m0 := symInitMem tr.initUndef
    let d3d9 := evalD3d9With symAlgebra tr.d3d9Ops m0
    let m4 := evalMetal4With symAlgebra tr.metal4Ops m0 tr.initMemoryless
    m4.fault = none ∧ m4.passOpen = false ∧ m4.obs = d3d9.obs ∧
    (∀ p ∈ tr.liveOut, m4.dramMem p.1 p.2 = d3d9.mem p.1 p.2) := by
  unfold validateTbdrLoweringWithReason at hOk
  dsimp only at hOk
  cases hflt : (evalMetal4With symAlgebra tr.metal4Ops (symInitMem tr.initUndef)
                  tr.initMemoryless).fault with
  | some msg => simp [hflt, Bind.bind, Except.bind] at hOk
  | none =>
    simp only [hflt, Bind.bind, Except.bind] at hOk
    by_cases hOpen : (evalMetal4With symAlgebra tr.metal4Ops (symInitMem tr.initUndef)
                        tr.initMemoryless).passOpen = true
    · simp [hOpen] at hOk
    · simp only [Bool.not_eq_true] at hOpen
      by_cases hObs : (evalMetal4With symAlgebra tr.metal4Ops (symInitMem tr.initUndef)
                         tr.initMemoryless).obs !=
                      (evalD3d9With symAlgebra tr.d3d9Ops (symInitMem tr.initUndef)).obs
      · simp [hOpen, hObs] at hOk
      · simp only [bne_iff_ne, ne_eq, Decidable.not_not] at hObs
        rw [hOpen, hObs] at hOk
        simp only [Bool.false_eq_true, bne_self_eq_false, ↓reduceIte] at hOk
        exact ⟨hflt, hOpen, hObs, checkLiveOut_sound _ _ tr.liveOut hOk⟩

theorem validateTbdrLowering_zero_faults
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a, m0 t a = evalSymVal alg (symInitMem tr.initUndef t a))
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    (evalMetal4With alg tr.metal4Ops m0 tr.initMemoryless).fault = none := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext t a; exact hInit t a
  rw [hm, ← evalMetal4_hom]
  exact (validate_pass_all tr hOk).1

theorem validateTbdrLowering_pass_closed
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a, m0 t a = evalSymVal alg (symInitMem tr.initUndef t a))
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    (evalMetal4With alg tr.metal4Ops m0 tr.initMemoryless).passOpen = false := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext t a; exact hInit t a
  rw [hm, ← evalMetal4_hom]
  exact (validate_pass_all tr hOk).2.1

theorem validateTbdrLowering_obs_equiv
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a, m0 t a = evalSymVal alg (symInitMem tr.initUndef t a))
    (hOk : validateTbdrLoweringWithReason tr = .ok ()) :
    (evalMetal4With alg tr.metal4Ops m0 tr.initMemoryless).obs =
    (evalD3d9With alg tr.d3d9Ops m0).obs := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext t a; exact hInit t a
  rw [hm, ← evalMetal4_hom, ← evalD3d9_hom]
  dsimp only [m4StateMap, d3d9StateMap]
  rw [(validate_pass_all tr hOk).2.2.1]

theorem validateTbdrLowering_no_live_store_elision
    {α : Type} (alg : GpuAlgebra α) (tr : LoweringTrace)
    (m0 : Mem α) (hInit : ∀ t a, m0 t a = evalSymVal alg (symInitMem tr.initUndef t a))
    (hOk : validateTbdrLoweringWithReason tr = .ok ())
    (t a : Nat) (hLive : (t, a) ∈ tr.liveOut) :
    (evalMetal4With alg tr.metal4Ops m0 tr.initMemoryless).dramMem t a =
    (evalD3d9With alg tr.d3d9Ops m0).mem t a := by
  have hm : m0 = memMap (evalSymVal alg) (symInitMem tr.initUndef) := by
    funext x y; exact hInit x y
  rw [hm, ← evalMetal4_hom, ← evalD3d9_hom]
  dsimp only [m4StateMap, d3d9StateMap, memMap]
  rw [(validate_pass_all tr hOk).2.2.2 (t, a) hLive]

end Dxmt9TbdrValidator
