/-!
# D3D8 Shader Handle Table & StateBlock Shadow Semantics (`F-D3D8-1.2`)

Pure `Init`/`Std` formalization tracing to `R-D3D8-3.1`–`3.9` and `R-D3D8-5.1`–`5.7`.
-/

namespace Dxmt9D3d8.HandleStateBlock

/-- `D3DFVF_RESERVED0` (`0x0001`) discriminates VS handles from FVF codes. -/
def kD3dFvfReserved0 : Nat := 1

def isVertexShaderHandle (handle : Nat) : Bool :=
  (handle &&& kD3dFvfReserved0) != 0

/-- Negative-control broken discriminator matching `handle < 16`. -/
def buggyIsFvfByThreshold (handle : Nat) : Bool :=
  handle < 16

def allocVsHandle (slot : Nat) : Nat :=
  slot * 2 + 1

structure ShadowState where
  activeVs : Nat := 0
  activePs : Nat := 0
  baseVertexIndex : Int := 0
  zbias : Nat := 0
  swvp : Bool := false
  patchSegments : Nat := 0
  deriving DecidableEq, Repr

structure StateBlockEntry where
  token : Nat
  hasVs : Bool := false
  hasPs : Bool := false
  hasBaseVtx : Bool := false
  hasZbias : Bool := false
  hasSwvp : Bool := false
  hasPatchSegs : Bool := false
  snapshot : ShadowState := {}
  deriving DecidableEq, Repr

structure DeviceTable where
  liveVs : List Nat := []
  livePs : List Nat := []
  shadow : ShadowState := {}
  stateBlocks : List StateBlockEntry := []
  deriving DecidableEq, Repr

def deleteVsHandle (st : DeviceTable) (handle : Nat) : Option DeviceTable :=
  if !isVertexShaderHandle handle || !st.liveVs.contains handle then
    none
  else
    let nextLive := st.liveVs.filter (· != handle)
    let nextActive := if st.shadow.activeVs == handle then 0 else st.shadow.activeVs
    some { st with liveVs := nextLive, shadow := { st.shadow with activeVs := nextActive } }

def applyStateBlock (st : DeviceTable) (entry : StateBlockEntry) : ShadowState :=
  let s := st.shadow
  { activeVs := if entry.hasVs then entry.snapshot.activeVs else s.activeVs
  , activePs := if entry.hasPs then entry.snapshot.activePs else s.activePs
  , baseVertexIndex := if entry.hasBaseVtx then entry.snapshot.baseVertexIndex else s.baseVertexIndex
  , zbias := if entry.hasZbias then entry.snapshot.zbias else s.zbias
  , swvp := if entry.hasSwvp then entry.snapshot.swvp else s.swvp
  , patchSegments := if entry.hasPatchSegs then entry.snapshot.patchSegments else s.patchSegments
  }

def makeAllStateBlock (token : Nat) (snapshot : ShadowState) : StateBlockEntry :=
  { token := token
  , hasVs := true
  , hasPs := true
  , hasBaseVtx := true
  , hasZbias := true
  , hasSwvp := true
  , hasPatchSegs := true
  , snapshot := snapshot
  }

def captureStateBlock (entry : StateBlockEntry) (cur : ShadowState) : StateBlockEntry :=
  { entry with
    snapshot :=
      { activeVs := if entry.hasVs then cur.activeVs else entry.snapshot.activeVs
      , activePs := if entry.hasPs then cur.activePs else entry.snapshot.activePs
      , baseVertexIndex := if entry.hasBaseVtx then cur.baseVertexIndex else entry.snapshot.baseVertexIndex
      , zbias := if entry.hasZbias then cur.zbias else entry.snapshot.zbias
      , swvp := if entry.hasSwvp then cur.swvp else entry.snapshot.swvp
      , patchSegments := if entry.hasPatchSegs then cur.patchSegments else entry.snapshot.patchSegments
      }
  }

-- ============================================================================
-- Theorems (`F-D3D8-1.2`)
-- ============================================================================

theorem allocVsHandle_nonzero (slot : Nat) : allocVsHandle slot ≠ 0 := by
  unfold allocVsHandle
  omega

theorem allocVsHandle_bit0_set (slot : Nat) : isVertexShaderHandle (allocVsHandle slot) = true := by
  unfold isVertexShaderHandle allocVsHandle kD3dFvfReserved0
  rw [Nat.and_one_is_mod]
  have hm : (slot * 2 + 1) % 2 = 1 := by omega
  simp [hm]

theorem allocVsHandle_injective (a b : Nat) (h : allocVsHandle a = allocVsHandle b) : a = b := by
  unfold allocVsHandle at h
  omega

theorem allocVsHandle_disjoint_from_fvf (slot fvf : Nat) (hfvf : (fvf &&& kD3dFvfReserved0) = 0) :
    allocVsHandle slot ≠ fvf := by
  intro heq
  have h1 := allocVsHandle_bit0_set slot
  unfold isVertexShaderHandle at h1
  rw [heq, hfvf] at h1
  simp at h1

theorem buggy_threshold_fvf_refuted :
    buggyIsFvfByThreshold (allocVsHandle 0) = true ∧
    isVertexShaderHandle (allocVsHandle 0) = true ∧
    buggyIsFvfByThreshold 0x10 = false ∧
    isVertexShaderHandle 0x10 = false := by
  decide

theorem delete_active_vs_clears_binding (st : DeviceTable) (h : Nat)
    (hvalid : isVertexShaderHandle h = true)
    (hlive : st.liveVs.contains h = true)
    (hactive : st.shadow.activeVs = h) :
    ∃ st', deleteVsHandle st h = some st' ∧ st'.shadow.activeVs = 0 ∧ st'.liveVs.contains h = false := by
  unfold deleteVsHandle
  simp [hvalid, hactive]
  exact ⟨_, ⟨by simpa using hlive, rfl⟩, rfl, by simp⟩

theorem delete_fvf_rejected (st : DeviceTable) (fvf : Nat) (hfvf : isVertexShaderHandle fvf = false) :
    deleteVsHandle st fvf = none := by
  unfold deleteVsHandle
  simp [hfvf]

theorem applyStateBlock_all_restores_exact (st : DeviceTable) (tok : Nat) (snap : ShadowState) :
    applyStateBlock st (makeAllStateBlock tok snap) = snap := by
  cases snap
  simp [applyStateBlock, makeAllStateBlock]

theorem capture_then_apply_roundtrip (st : DeviceTable) (entry : StateBlockEntry) :
    let captured := captureStateBlock entry st.shadow
    applyStateBlock st captured = st.shadow := by
  cases st with
  | mk liveVs livePs shadow stateBlocks =>
    cases shadow
    cases entry
    simp [captureStateBlock, applyStateBlock]
    refine ⟨?_, ?_, ?_, ?_, ?_, ?_⟩ <;> intro h1 h2 <;> simp [h1] at h2

end Dxmt9D3d8.HandleStateBlock
