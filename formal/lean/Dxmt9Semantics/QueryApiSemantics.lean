/-!
  # F-QUERY-1.1..1.3: D3D9 Query Public API FSM, `GetDataSize` Table & `GetData` Semantics

  Pure `Init`/`Std` Lean 4 formalization of the public D3D9 `IDirect3DQuery9`
  API contract (`R-CORE-8.1`–`8.3`, `F-QUERY-1.1`–`1.3`):

  1. Closed query public lifecycle FSM (`Signaled`, `Building`, `Issued`) and
     per-type `D3DISSUE_BEGIN` / `D3DISSUE_END` acceptance table.
  2. Total reflected `queryDataSize(rawType)` ABI byte-size table matching all
     six supported `D3DQUERYTYPE` values (`VCACHE=16`, `EVENT=4`, `OCCLUSION=4`,
     `TIMESTAMP=8`, `TIMESTAMPDISJOINT=4`, `TIMESTAMPFREQ=8`, unsupported=`0`).
  3. Exact `GetData(pData, size, flags)` return-code and bounded-copy
     classification (`S_OK`, `S_FALSE`, `D3DERR_INVALIDCALL`), respecting the
     Wine conformance contract (`pData == NULL && size == 0` probe allowed,
     `pData == NULL && size > 0` rejected, partial `0 < size < requiredSize`
     copies at most `min(size, requiredSize)` bytes and never overflows `size`).
-/

namespace Dxmt9Semantics.QueryApi

-- Raw D3DQUERYTYPE constants (frozen Windows D3D9 ABI).
def kQueryVCache           : Nat := 4
def kQueryEvent            : Nat := 8
def kQueryOcclusion        : Nat := 9
def kQueryTimestamp        : Nat := 10
def kQueryTimestampDisjoint : Nat := 11
def kQueryTimestampFreq    : Nat := 12

-- Raw D3DISSUE_* / D3DGETDATA_* bitmasks.
def kIssueEnd      : Nat := 1
def kIssueBegin    : Nat := 2
def kGetDataFlush  : Nat := 1

/-- Public D3D9 query lifecycle phase. -/
inductive QueryApiPhase where
  | Signaled
  | Building
  | Issued
  deriving DecidableEq, Repr

def QueryApiPhase.toNat : QueryApiPhase → Nat
  | .Signaled => 0
  | .Building => 1
  | .Issued   => 2

def QueryApiPhase.ofNat? : Nat → Option QueryApiPhase
  | 0 => some .Signaled
  | 1 => some .Building
  | 2 => some .Issued
  | _ => none

/-- Closed HRESULT classification for public `IDirect3DQuery9` methods. -/
inductive QueryApiOutcome where
  | Ok
  | FalsePending
  | InvalidCall
  | NotAvailable
  deriving DecidableEq, Repr

def QueryApiOutcome.toNat : QueryApiOutcome → Nat
  | .Ok           => 0
  | .FalsePending => 1
  | .InvalidCall  => 2
  | .NotAvailable => 3

/-- Exact public ABI byte size for `IDirect3DQuery9::GetDataSize()` (`F-QUERY-1.2`).
    Returns `0` iff `rawType` is unsupported. -/
def queryDataSize (rawType : Nat) : Nat :=
  match rawType with
  | 4  => 16  -- D3DQUERYTYPE_VCACHE: sizeof(D3DDEVINFO_VCACHE)
  | 8  => 4   -- D3DQUERYTYPE_EVENT: sizeof(BOOL)
  | 9  => 4   -- D3DQUERYTYPE_OCCLUSION: sizeof(DWORD)
  | 10 => 8   -- D3DQUERYTYPE_TIMESTAMP: sizeof(UINT64)
  | 11 => 4   -- D3DQUERYTYPE_TIMESTAMPDISJOINT: sizeof(BOOL)
  | 12 => 8   -- D3DQUERYTYPE_TIMESTAMPFREQ: sizeof(UINT64)
  | _  => 0

/-- Whether `rawType` is supported by `CreateQuery`. -/
def queryTypeSupported (rawType : Nat) : Bool :=
  queryDataSize rawType > 0

/-- Whether `rawType` accepts `D3DISSUE_BEGIN` (scoped interval queries only). -/
def querySupportsBegin (rawType : Nat) : Bool :=
  rawType == kQueryOcclusion || rawType == kQueryTimestampDisjoint

/-- Closed total transition operator for `IDirect3DQuery9::Issue(rawFlags)` (`F-QUERY-1.1`). -/
def stepQueryApi (rawType : Nat) (phase : QueryApiPhase) (rawFlags : Nat) :
    QueryApiOutcome × QueryApiPhase :=
  if !queryTypeSupported rawType then
    (.NotAvailable, phase)
  else if rawFlags == kIssueBegin then
    if querySupportsBegin rawType then
      (.Ok, .Building)
    else
      (.InvalidCall, phase)
  else if rawFlags == kIssueEnd then
    (.Ok, .Issued)
  else
    (.InvalidCall, phase)

/-- Pre-fix buggy `Issue` that ignored per-type `D3DISSUE_BEGIN` restrictions (negative control). -/
def buggyStepQueryApiAllowsAnyBegin (rawType : Nat) (phase : QueryApiPhase) (rawFlags : Nat) :
    QueryApiOutcome × QueryApiPhase :=
  if !queryTypeSupported rawType then
    (.NotAvailable, phase)
  else if rawFlags == kIssueBegin then
    (.Ok, .Building)
  else if rawFlags == kIssueEnd then
    (.Ok, .Issued)
  else
    (.InvalidCall, phase)

/-- `GetData(pData, size, rawFlags)` decision (`F-QUERY-1.3`).
    Returns `(outcome, bytesToCopy)` where `bytesToCopy` is strictly bounded
    by `min(size, requiredSize)` and `0` whenever `pDataNull` or `outcome ≠ Ok`. -/
def classifyQueryGetData (phase : QueryApiPhase) (pDataNull : Bool) (size : Nat)
    (requiredSize : Nat) (rawFlags : Nat) (gpuReady : Bool) : QueryApiOutcome × Nat :=
  if rawFlags > kGetDataFlush then
    (.InvalidCall, 0)
  else if pDataNull && size > 0 then
    (.InvalidCall, 0)
  else
    match phase with
    | .Signaled =>
      (.Ok, if pDataNull then 0 else Nat.min size requiredSize)
    | .Building =>
      (.FalsePending, 0)
    | .Issued =>
      if gpuReady then
        (.Ok, if pDataNull then 0 else Nat.min size requiredSize)
      else
        (.FalsePending, 0)

/-- Pre-fix buggy `GetData` accepting `pData == NULL` with `size > 0` (negative control). -/
def buggyClassifyQueryGetDataAllowsNullNonZero (phase : QueryApiPhase) (size : Nat)
    (requiredSize : Nat) (gpuReady : Bool) : QueryApiOutcome :=
  match phase with
  | .Signaled => .Ok
  | .Building => .FalsePending
  | .Issued   => if gpuReady && size <= requiredSize then .Ok else .FalsePending

/-! ### Core-Only Theorems (`F-QUERY-1.1`–`1.3`) -/

/-- **Theorem 1 (`F-QUERY-1.2`)**: Exact ABI byte sizes for all six supported
    `D3DQUERYTYPE` values and `0` for unsupported values. -/
theorem query_data_size_exact_abi_table :
    queryDataSize kQueryVCache = 16 ∧
    queryDataSize kQueryEvent = 4 ∧
    queryDataSize kQueryOcclusion = 4 ∧
    queryDataSize kQueryTimestamp = 8 ∧
    queryDataSize kQueryTimestampDisjoint = 4 ∧
    queryDataSize kQueryTimestampFreq = 8 ∧
    queryDataSize 0 = 0 ∧
    queryDataSize 5 = 0 ∧
    queryDataSize 13 = 0 := by
  decide

/-- **Theorem 2 (`F-QUERY-1.1`)**: `D3DISSUE_BEGIN` is accepted ONLY for
    `OCCLUSION` and `TIMESTAMPDISJOINT` (transitioning to `Building`) and
    rejected with `InvalidCall` (preserving `phase`) for `EVENT`, `TIMESTAMP`,
    `TIMESTAMPFREQ`, and `VCACHE`. -/
theorem query_issue_begin_restricted_to_scoped_types (phase : QueryApiPhase) :
    stepQueryApi kQueryOcclusion phase kIssueBegin = (.Ok, .Building) ∧
    stepQueryApi kQueryTimestampDisjoint phase kIssueBegin = (.Ok, .Building) ∧
    stepQueryApi kQueryEvent phase kIssueBegin = (.InvalidCall, phase) ∧
    stepQueryApi kQueryTimestamp phase kIssueBegin = (.InvalidCall, phase) ∧
    stepQueryApi kQueryTimestampFreq phase kIssueBegin = (.InvalidCall, phase) ∧
    stepQueryApi kQueryVCache phase kIssueBegin = (.InvalidCall, phase) := by
  cases phase <;> decide

/-- **Theorem 3 (`F-QUERY-1.1` negative control)**: Accepting `D3DISSUE_BEGIN`
    on `D3DQUERYTYPE_EVENT` diverges from `stepQueryApi`. -/
theorem buggy_issue_allowing_event_begin_refuted :
    buggyStepQueryApiAllowsAnyBegin kQueryEvent .Signaled kIssueBegin ≠
      stepQueryApi kQueryEvent .Signaled kIssueBegin := by
  decide

/-- **Theorem 4 (`F-QUERY-1.1`)**: Raw flag `0`, combined `BEGIN | END` (`3`),
    and any unknown bit (`rawFlags ≥ 4`) ALWAYS fail with `InvalidCall` and
    preserve `phase` on every supported query type. -/
theorem query_issue_rejects_zero_combined_and_unknown_flags
    (rawType : Nat) (phase : QueryApiPhase) (rawFlags : Nat)
    (hSup : queryTypeSupported rawType = true)
    (hBad : rawFlags ≠ kIssueBegin ∧ rawFlags ≠ kIssueEnd) :
    stepQueryApi rawType phase rawFlags = (.InvalidCall, phase) := by
  unfold stepQueryApi
  have h1 : (rawFlags == kIssueBegin) = false := beq_false_of_ne hBad.1
  have h2 : (rawFlags == kIssueEnd) = false := beq_false_of_ne hBad.2
  simp [hSup, h1, h2]

/-- **Theorem 5 (`F-QUERY-1.1`)**: Every supported query type accepts
    `D3DISSUE_END` from any phase and transitions to `Issued`. -/
theorem query_issue_end_transitions_to_issued
    (rawType : Nat) (phase : QueryApiPhase)
    (hSup : queryTypeSupported rawType = true) :
    stepQueryApi rawType phase kIssueEnd = (.Ok, .Issued) := by
  unfold stepQueryApi
  simp [hSup, kIssueEnd, kIssueBegin]

/-- **Theorem 6 (`F-QUERY-1.3`)**: `GetData` rejects `pData == NULL && size > 0`
    and unknown flags (`rawFlags > 1`) with `InvalidCall` and `0` bytes copied,
    while allowing the `pData == NULL && size == 0` probe. -/
theorem query_get_data_rejects_null_with_nonzero_size_and_bad_flags
    (phase : QueryApiPhase) (size requiredSize rawFlags : Nat) (gpuReady : Bool) :
    (rawFlags > kGetDataFlush →
      classifyQueryGetData phase false size requiredSize rawFlags gpuReady = (.InvalidCall, 0)) ∧
    (size > 0 →
      classifyQueryGetData phase true size requiredSize 0 gpuReady = (.InvalidCall, 0)) ∧
    (classifyQueryGetData .Signaled true 0 requiredSize kGetDataFlush false = (.Ok, 0)) := by
  refine ⟨?_, ?_, ?_⟩
  · intro hFlag
    unfold classifyQueryGetData
    simp [hFlag]
  · intro hPos
    unfold classifyQueryGetData
    simp [kGetDataFlush, hPos]
  · simp [classifyQueryGetData, kGetDataFlush]

/-- **Theorem 7 (`F-QUERY-1.3`)**: For valid arguments, `Signaled` resolves
    immediately, `Building` is always pending (`FalsePending`), `Issued`
    resolves iff `gpuReady = true`, and copied bytes NEVER exceed either
    caller `size` or `requiredSize`. -/
theorem query_get_data_phase_semantics_and_copy_bounds
    (phase : QueryApiPhase) (pDataNull : Bool) (size requiredSize rawFlags : Nat)
    (gpuReady : Bool) :
    let res := classifyQueryGetData phase pDataNull size requiredSize rawFlags gpuReady
    res.2 ≤ size ∧ res.2 ≤ requiredSize ∧
    (rawFlags ≤ kGetDataFlush → !(pDataNull && size > 0) →
      (phase = .Signaled → res.1 = .Ok) ∧
      (phase = .Building → res.1 = .FalsePending) ∧
      (phase = .Issued → (res.1 = .Ok ↔ gpuReady = true))) := by
  unfold classifyQueryGetData
  by_cases hFlag : rawFlags > kGetDataFlush
  · simp only [hFlag, ↓reduceIte, Nat.zero_le, true_and]
    intro hLe
    omega
  · simp only [hFlag, ↓reduceIte]
    by_cases hNull : (pDataNull && decide (size > 0)) = true
    · simp only [hNull, ↓reduceIte, Nat.zero_le, true_and]
      intro _ hNotNull
      simp at hNotNull
    · have hNullF : (pDataNull && decide (size > 0)) = false := by
        cases h : (pDataNull && decide (size > 0))
        · rfl
        · exact absurd h hNull
      simp only [hNullF, Bool.false_eq_true, ↓reduceIte]
      cases phase with
      | Signaled =>
        cases pDataNull <;> simp [Nat.min_le_left, Nat.min_le_right]
      | Building =>
        simp
      | Issued =>
        cases gpuReady <;> cases pDataNull <;> simp [Nat.min_le_left, Nat.min_le_right]

/-- **Theorem 8 (`F-QUERY-1.3` negative control)**: Accepting `pData == NULL`
    with `size = 4` diverges from `classifyQueryGetData`. -/
theorem buggy_get_data_null_nonzero_size_returning_ok_refuted :
    buggyClassifyQueryGetDataAllowsNullNonZero .Signaled 4 4 true ≠
      (classifyQueryGetData .Signaled true 4 4 0 true).1 := by
  decide

/-! ### Opt-In Immediate Event/Flush Completion (`R-CORE-8.4`, `F-QUERY-1.4`) -/

/-- Exact gating predicate for opt-in `d3d9.queryEventImmediate` and
    `d3d9.queryFlushImmediate`. Strictly confined to `D3DQUERYTYPE_EVENT` in
    `Issued` phase with valid `GetData` flags (`0` or `D3DGETDATA_FLUSH`). -/
def queryAllowsImmediateCompletion (rawType : Nat) (phase : QueryApiPhase) (rawFlags : Nat)
    (eventImmediate flushImmediate : Bool) : Bool :=
  rawType == kQueryEvent &&
  phase == .Issued &&
  rawFlags ≤ kGetDataFlush &&
  (eventImmediate || (flushImmediate && rawFlags == kGetDataFlush))

/-- Negative control: buggy immediate policy that allows early completion on
    `D3DQUERYTYPE_OCCLUSION`, corrupting visibility results. -/
def buggyQueryImmediateAllowsOcclusion (rawType : Nat) (phase : QueryApiPhase)
    (eventImmediate : Bool) : Bool :=
  (rawType == kQueryEvent || rawType == kQueryOcclusion) &&
  phase == .Issued &&
  eventImmediate

/-- **Theorem 9 (`F-QUERY-1.4`)**: When both opt-in knobs are disabled, immediate
    completion is unconditionally forbidden (strict `NoEarlyResult` preserved). -/
theorem query_immediate_disabled_preserves_no_early_result
    (rawType : Nat) (phase : QueryApiPhase) (rawFlags : Nat) :
    queryAllowsImmediateCompletion rawType phase rawFlags false false = false := by
  simp [queryAllowsImmediateCompletion]

/-- **Theorem 10 (`F-QUERY-1.4`)**: Immediate completion never fires outside
    `Issued` `EVENT` queries with valid flags (`<= D3DGETDATA_FLUSH`). -/
theorem query_immediate_restricted_to_issued_event_valid_flags
    (rawType : Nat) (phase : QueryApiPhase) (rawFlags : Nat)
    (eventImmediate flushImmediate : Bool) :
    queryAllowsImmediateCompletion rawType phase rawFlags eventImmediate flushImmediate = true →
      rawType = kQueryEvent ∧ phase = .Issued ∧ rawFlags ≤ kGetDataFlush := by
  unfold queryAllowsImmediateCompletion
  intro h
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at h
  exact ⟨h.1.1.1, h.1.1.2, h.1.2⟩

/-- **Theorem 11 (`F-QUERY-1.4` negative control)**: Early `OCCLUSION` completion
    diverges from `queryAllowsImmediateCompletion`. -/
theorem buggy_query_immediate_occlusion_refuted :
    buggyQueryImmediateAllowsOcclusion kQueryOcclusion .Issued true = true ∧
    queryAllowsImmediateCompletion kQueryOcclusion .Issued 0 true true = false := by
  decide

end Dxmt9Semantics.QueryApi
