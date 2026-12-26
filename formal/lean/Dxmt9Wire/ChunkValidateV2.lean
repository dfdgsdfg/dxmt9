namespace Dxmt9Wire

/-!
# Tier 2c: PE↔Unix V2 Chunk Validator Geometry & Bounds Soundness (R-VERIF-15.1)

Pure Lean 4 formalization of the V2 command-chunk region geometry, record
payload slicing, handle-table slicing, and draw-section table validation rules
from `src/d3d9/wire/device_c_chunk_schema.hpp` and
`src/d3d9/provider/device_c_chunk_validate.hpp`.
-/

def kChunkVersion : Nat := 2
def kHeaderBytes : Nat := 48
def kRecordStride : Nat := 32
def kHandleStride : Nat := 16
def kDrawHeaderBytes : Nat := 56
def kSectionDescBytes : Nat := 16
def kMaxSections : Nat := 16

structure ChunkHeader where
  version : Nat
  headerBytes : Nat
  recordStride : Nat
  handleStride : Nat
  recordTableOffset : Nat
  recordCount : Nat
  handleTableOffset : Nat
  handleCount : Nat
  payloadArenaOffset : Nat
  payloadArenaBytes : Nat
  deriving Repr, DecidableEq, BEq

structure RecordSlice where
  payloadOffset : Nat
  payloadSize : Nat
  firstHandle : Nat
  handleCount : Nat
  deriving Repr, DecidableEq, BEq

structure SectionDesc where
  elementSize : Nat
  count : Nat
  payloadOffset : Nat
  byteSize : Nat
  deriving Repr, DecidableEq, BEq

def validateChunkGeometry (blobSize : Nat) (h : ChunkHeader) : Bool :=
  h.version == kChunkVersion &&
  h.headerBytes == kHeaderBytes &&
  h.recordStride == kRecordStride &&
  h.handleStride == kHandleStride &&
  h.recordTableOffset == kHeaderBytes &&
  h.recordTableOffset % 8 == 0 &&
  h.handleTableOffset == h.recordTableOffset + h.recordCount * kRecordStride &&
  h.handleTableOffset % 8 == 0 &&
  h.payloadArenaOffset == h.handleTableOffset + h.handleCount * kHandleStride &&
  h.payloadArenaOffset % 8 == 0 &&
  h.payloadArenaOffset + h.payloadArenaBytes ≤ blobSize

def validateRecordSlice (h : ChunkHeader) (r : RecordSlice) : Bool :=
  r.payloadOffset % 4 == 0 &&
  r.payloadOffset + r.payloadSize ≤ h.payloadArenaBytes &&
  r.firstHandle + r.handleCount ≤ h.handleCount

def validateSectionSlice (recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset : Nat)
    (sec : SectionDesc) : Bool :=
  sectionCount ≤ kMaxSections &&
  sectionTableOffset ≥ kDrawHeaderBytes &&
  sectionTableOffset % 4 == 0 &&
  sectionTableOffset + sectionCount * kSectionDescBytes ≤ sectionPayloadOffset &&
  sectionPayloadOffset % 4 == 0 &&
  sectionPayloadOffset ≤ recordPayloadSize &&
  sec.elementSize > 0 &&
  sec.count > 0 &&
  sec.byteSize == sec.count * sec.elementSize &&
  sec.payloadOffset ≥ sectionPayloadOffset &&
  sec.payloadOffset + sec.byteSize ≤ recordPayloadSize

/-- Whenever `validateChunkGeometry` succeeds, header, record table, handle table, and payload
arena are pairwise disjoint, 8-byte aligned, and strictly within `[0, blobSize]`. -/
theorem validateChunkGeometry_sound {blobSize : Nat} {h : ChunkHeader}
    (hv : validateChunkGeometry blobSize h = true) :
    kHeaderBytes ≤ h.recordTableOffset ∧
    h.recordTableOffset + h.recordCount * kRecordStride ≤ h.handleTableOffset ∧
    h.handleTableOffset + h.handleCount * kHandleStride ≤ h.payloadArenaOffset ∧
    h.payloadArenaOffset + h.payloadArenaBytes ≤ blobSize ∧
    ∀ i, i < h.recordCount →
      h.recordTableOffset + (i + 1) * kRecordStride ≤ h.handleTableOffset ∧
      h.recordTableOffset + (i + 1) * kRecordStride ≤ blobSize := by
  unfold validateChunkGeometry at hv
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hv
  rcases hv with ⟨⟨⟨⟨⟨⟨⟨⟨⟨⟨_, _⟩, _⟩, _⟩, hrt⟩, _⟩, hht⟩, _⟩, hpa⟩, _⟩, hblob⟩
  refine ⟨by omega, by omega, by omega, hblob, fun i hi => ?_⟩
  have hmul : (i + 1) * kRecordStride ≤ h.recordCount * kRecordStride :=
    Nat.mul_le_mul_right kRecordStride hi
  omega

/-- Whenever chunk geometry and a record slice both validate, the record's absolute payload range
and handle range lie strictly within `[0, blobSize]` and `[0, h.handleCount]`. -/
theorem validateRecordSlice_in_bounds {blobSize : Nat} {h : ChunkHeader} {r : RecordSlice}
    (hChunk : validateChunkGeometry blobSize h = true)
    (hRec : validateRecordSlice h r = true) :
    h.payloadArenaOffset + r.payloadOffset + r.payloadSize ≤ blobSize ∧
    ∀ k, k < r.handleCount →
      h.handleTableOffset + (r.firstHandle + k + 1) * kHandleStride ≤ h.payloadArenaOffset ∧
      h.handleTableOffset + (r.firstHandle + k + 1) * kHandleStride ≤ blobSize := by
  have hGeom := validateChunkGeometry_sound hChunk
  unfold validateRecordSlice at hRec
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hRec
  refine ⟨by omega, fun k hk => ?_⟩
  have hmul : (r.firstHandle + k + 1) * kHandleStride ≤ h.handleCount * kHandleStride :=
    Nat.mul_le_mul_right kHandleStride (by omega)
  omega

/-- Whenever chunk geometry, record slice, and section descriptor validate, the section's
absolute byte range in the blob is strictly within `[0, blobSize]` and disjoint from the
draw header and section table. -/
theorem validateSectionSlice_in_bounds {blobSize : Nat} {h : ChunkHeader} {r : RecordSlice}
    {secTableOff secCount secPayOff : Nat} {sec : SectionDesc}
    (hChunk : validateChunkGeometry blobSize h = true)
    (hRec : validateRecordSlice h r = true)
    (hSec : validateSectionSlice r.payloadSize secTableOff secCount secPayOff sec = true) :
    secTableOff + secCount * kSectionDescBytes ≤ sec.payloadOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤ blobSize := by
  have hRecBnd := validateRecordSlice_in_bounds hChunk hRec
  unfold validateSectionSlice at hSec
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hSec
  omega

-- ============================================================================
-- W1.3: Production Payload-First Layout & Exact Contiguous Geometry (SSOT)
-- ============================================================================

def kPayloadFirstOffset : Nat := 64

inductive ChunkWireLayout where
  | contiguous
  | payloadFirst
  deriving Repr, DecidableEq, BEq

def alignUp8 (n : Nat) : Nat :=
  ((n + 7) / 8) * 8

def alignUp4 (n : Nat) : Nat :=
  ((n + 3) / 4) * 4

def validateContiguousExactGeometry (blobSize : Nat) (h : ChunkHeader) : Bool :=
  h.version == kChunkVersion &&
  h.headerBytes == kHeaderBytes &&
  h.recordStride == kRecordStride &&
  h.handleStride == kHandleStride &&
  h.recordTableOffset == kHeaderBytes &&
  h.handleTableOffset == alignUp8 (h.recordTableOffset + h.recordCount * kRecordStride) &&
  h.payloadArenaOffset == alignUp4 (h.handleTableOffset + h.handleCount * kHandleStride) &&
  h.payloadArenaOffset + h.payloadArenaBytes == blobSize

def validatePayloadFirstGeometry (blobSize : Nat) (h : ChunkHeader) : Bool :=
  h.version == kChunkVersion &&
  h.headerBytes == kHeaderBytes &&
  h.recordStride == kRecordStride &&
  h.handleStride == kHandleStride &&
  h.payloadArenaOffset == kPayloadFirstOffset &&
  h.recordTableOffset == alignUp8 (kPayloadFirstOffset + h.payloadArenaBytes) &&
  h.handleTableOffset == h.recordTableOffset + h.recordCount * kRecordStride &&
  h.handleTableOffset + h.handleCount * kHandleStride == blobSize

def validateChunkGeometryForLayout (layout : ChunkWireLayout) (blobSize : Nat)
    (h : ChunkHeader) : Bool :=
  match layout with
  | .contiguous => validateContiguousExactGeometry blobSize h
  | .payloadFirst => validatePayloadFirstGeometry blobSize h

private theorem alignUp8_ge (n : Nat) : n ≤ alignUp8 n := by
  unfold alignUp8; omega

private theorem alignUp8_dvd (n : Nat) : alignUp8 n % 8 = 0 := by
  unfold alignUp8; omega

private theorem alignUp4_ge (n : Nat) : n ≤ alignUp4 n := by
  unfold alignUp4; omega

theorem validatePayloadFirstGeometry_sound {blobSize : Nat} {h : ChunkHeader}
    (hv : validatePayloadFirstGeometry blobSize h = true) :
    kHeaderBytes ≤ h.payloadArenaOffset ∧
    h.payloadArenaOffset % 8 = 0 ∧
    h.payloadArenaOffset + h.payloadArenaBytes ≤ h.recordTableOffset ∧
    h.recordTableOffset % 8 = 0 ∧
    h.recordTableOffset + h.recordCount * kRecordStride ≤ h.handleTableOffset ∧
    h.handleTableOffset % 8 = 0 ∧
    h.handleTableOffset + h.handleCount * kHandleStride = blobSize := by
  unfold validatePayloadFirstGeometry at hv
  simp only [Bool.and_eq_true, beq_iff_eq] at hv
  rcases hv with ⟨⟨⟨⟨⟨⟨⟨_, _⟩, _⟩, _⟩, hpa⟩, hrt⟩, hht⟩, hblob⟩
  have hge := alignUp8_ge (kPayloadFirstOffset + h.payloadArenaBytes)
  have hdvd := alignUp8_dvd (kPayloadFirstOffset + h.payloadArenaBytes)
  unfold kHeaderBytes kPayloadFirstOffset kRecordStride kHandleStride at *
  refine ⟨by omega, by omega, by omega, by omega, by omega, by omega, hblob⟩

theorem validateRecordSlice_in_bounds_payloadFirst {blobSize : Nat} {h : ChunkHeader}
    {r : RecordSlice}
    (hChunk : validatePayloadFirstGeometry blobSize h = true)
    (hRec : validateRecordSlice h r = true) :
    h.payloadArenaOffset + r.payloadOffset + r.payloadSize ≤ h.recordTableOffset ∧
    h.payloadArenaOffset + r.payloadOffset + r.payloadSize ≤ blobSize ∧
    ∀ k, k < r.handleCount →
      h.handleTableOffset + (r.firstHandle + k + 1) * kHandleStride ≤ blobSize := by
  have hGeom := validatePayloadFirstGeometry_sound hChunk
  unfold validateRecordSlice at hRec
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hRec
  refine ⟨by omega, by omega, fun k hk => ?_⟩
  have hmul : (r.firstHandle + k + 1) * kHandleStride ≤ h.handleCount * kHandleStride :=
    Nat.mul_le_mul_right kHandleStride (by omega)
  omega

-- Overflow-safe UInt64 kernel-extractable geometry predicates for C++23 wire validation.
def kMaxWireSectionKinds : Nat := 27

def validateSectionSliceWithHeader
    (recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset extraHeaderBytes : Nat)
    (sec : SectionDesc) : Bool :=
  sectionCount ≤ kMaxWireSectionKinds &&
  sectionTableOffset ≥ kDrawHeaderBytes &&
  sectionTableOffset % 4 == 0 &&
  sectionTableOffset + sectionCount * kSectionDescBytes ≤ sectionPayloadOffset &&
  sectionPayloadOffset % 4 == 0 &&
  sectionPayloadOffset ≤ recordPayloadSize &&
  sec.elementSize > 0 &&
  sec.count > 0 &&
  sec.byteSize == sec.count * sec.elementSize + extraHeaderBytes &&
  sec.payloadOffset ≥ sectionPayloadOffset &&
  sec.payloadOffset + sec.byteSize ≤ recordPayloadSize

theorem validateSectionSliceWithHeader_zero_eq
    {recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset : Nat}
    {sec : SectionDesc} (hcnt : sectionCount ≤ kMaxSections) :
    validateSectionSliceWithHeader recordPayloadSize sectionTableOffset sectionCount
      sectionPayloadOffset 0 sec =
    validateSectionSlice recordPayloadSize sectionTableOffset sectionCount
      sectionPayloadOffset sec := by
  unfold validateSectionSliceWithHeader validateSectionSlice kMaxWireSectionKinds kMaxSections at *
  have h1 : decide (sectionCount ≤ 27) = true := by simp; omega
  have h2 : decide (sectionCount ≤ 16) = true := by simp; omega
  simp [h1, h2]

theorem validateSectionSliceWithHeader_in_bounds {blobSize : Nat} {h : ChunkHeader} {r : RecordSlice}
    {secTableOff secCount secPayOff extraHdr : Nat} {sec : SectionDesc}
    (hChunk : validateChunkGeometry blobSize h = true)
    (hRec : validateRecordSlice h r = true)
    (hSec : validateSectionSliceWithHeader r.payloadSize secTableOff secCount secPayOff
      extraHdr sec = true) :
    secTableOff + secCount * kSectionDescBytes ≤ sec.payloadOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤ blobSize := by
  have hRecBnd := validateRecordSlice_in_bounds hChunk hRec
  unfold validateSectionSliceWithHeader at hSec
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hSec
  omega

theorem validateSectionSliceWithHeader_in_bounds_payloadFirst {blobSize : Nat} {h : ChunkHeader}
    {r : RecordSlice} {secTableOff secCount secPayOff extraHdr : Nat} {sec : SectionDesc}
    (hChunk : validatePayloadFirstGeometry blobSize h = true)
    (hRec : validateRecordSlice h r = true)
    (hSec : validateSectionSliceWithHeader r.payloadSize secTableOff secCount secPayOff
      extraHdr sec = true) :
    secTableOff + secCount * kSectionDescBytes ≤ sec.payloadOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤
      h.recordTableOffset ∧
    h.payloadArenaOffset + r.payloadOffset + sec.payloadOffset + sec.byteSize ≤ blobSize := by
  have hRecBnd := validateRecordSlice_in_bounds_payloadFirst hChunk hRec
  unfold validateSectionSliceWithHeader at hSec
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq] at hSec
  omega

def validateRecordSliceU64
    (payloadArenaBytes handleCount payloadOffset payloadSize firstHandle handleCountRec : UInt64) :
    Bool :=
  payloadOffset % 4 == 0 &&
  payloadOffset ≤ payloadArenaBytes &&
  payloadSize ≤ payloadArenaBytes - payloadOffset &&
  firstHandle ≤ handleCount &&
  handleCountRec ≤ handleCount - firstHandle

def validateSectionSliceU64
    (recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset
     elementSize count payloadOffset byteSize extraHeaderBytes : UInt64) : Bool :=
  if sectionCount > 27 || elementSize == 0 || count == 0 ||
     elementSize > (0xFFFFFFFF : UInt64) || count > (0xFFFFFFFF : UInt64) ||
     extraHeaderBytes > (0xFFFFFFFF : UInt64) then false
  else
    let tableBytes := sectionCount * 16
    let elemBytes := count * elementSize
    if sectionTableOffset < 56 || sectionTableOffset % 4 != 0 then false
    else if tableBytes > (0xFFFFFFFFFFFFFFFF : UInt64) - sectionTableOffset then false
    else if sectionTableOffset + tableBytes > sectionPayloadOffset then false
    else if sectionPayloadOffset % 4 != 0 || sectionPayloadOffset > recordPayloadSize then false
    else if extraHeaderBytes > (0xFFFFFFFFFFFFFFFF : UInt64) - elemBytes then false
    else if byteSize != elemBytes + extraHeaderBytes then false
    else if payloadOffset < sectionPayloadOffset || payloadOffset > recordPayloadSize then false
    else byteSize ≤ recordPayloadSize - payloadOffset

private theorem u64_eq_of_toNat_eq {a b : UInt64} (h : a.toNat = b.toNat) : a = b :=
  calc a = UInt64.ofNat a.toNat := (UInt64.ofNat_toNat (x := a)).symm
    _ = UInt64.ofNat b.toNat := by rw [h]
    _ = b := UInt64.ofNat_toNat (x := b)

private theorem u64_gt_iff {a b : UInt64} : (a > b) ↔ (b.toNat < a.toNat) :=
  UInt64.lt_iff_toNat_lt

private theorem u64_lt_iff {a b : UInt64} : (a < b) ↔ (a.toNat < b.toNat) :=
  UInt64.lt_iff_toNat_lt

theorem validateRecordSliceU64_eq
    (payloadArenaBytes handleCount payloadOffset payloadSize firstHandle handleCountRec : UInt64) :
    validateRecordSliceU64 payloadArenaBytes handleCount payloadOffset payloadSize
      firstHandle handleCountRec =
    validateRecordSlice
      { version := kChunkVersion, headerBytes := kHeaderBytes,
        recordStride := kRecordStride, handleStride := kHandleStride,
        recordTableOffset := 0, recordCount := 0,
        handleTableOffset := 0, handleCount := handleCount.toNat,
        payloadArenaOffset := 0, payloadArenaBytes := payloadArenaBytes.toNat }
      { payloadOffset := payloadOffset.toNat, payloadSize := payloadSize.toNat,
        firstHandle := firstHandle.toNat, handleCount := handleCountRec.toNat } := by
  unfold validateRecordSliceU64 validateRecordSlice
  apply Bool.eq_iff_iff.mpr
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq]
  constructor
  · rintro ⟨⟨⟨⟨hmod, hpo⟩, hps⟩, hfh⟩, hhc⟩
    have hmodN : payloadOffset.toNat % 4 = 0 := by
      have := congrArg UInt64.toNat hmod
      simpa [UInt64.toNat_mod] using this
    have hpoN : payloadOffset.toNat ≤ payloadArenaBytes.toNat := UInt64.le_iff_toNat_le.mp hpo
    have hpsN : payloadSize.toNat ≤ payloadArenaBytes.toNat - payloadOffset.toNat := by
      have := UInt64.le_iff_toNat_le.mp hps
      rwa [UInt64.toNat_sub_of_le _ _ hpo] at this
    have hfhN : firstHandle.toNat ≤ handleCount.toNat := UInt64.le_iff_toNat_le.mp hfh
    have hhcN : handleCountRec.toNat ≤ handleCount.toNat - firstHandle.toNat := by
      have := UInt64.le_iff_toNat_le.mp hhc
      rwa [UInt64.toNat_sub_of_le _ _ hfh] at this
    omega
  · rintro ⟨⟨hmodN, hpayN⟩, hhdlN⟩
    have hmod : payloadOffset % 4 = 0 := u64_eq_of_toNat_eq (by
      simpa [UInt64.toNat_mod] using hmodN)
    have hpo : payloadOffset ≤ payloadArenaBytes := UInt64.le_iff_toNat_le.mpr (by omega)
    have hps : payloadSize ≤ payloadArenaBytes - payloadOffset :=
      UInt64.le_iff_toNat_le.mpr (by rw [UInt64.toNat_sub_of_le _ _ hpo]; omega)
    have hfh : firstHandle ≤ handleCount := UInt64.le_iff_toNat_le.mpr (by omega)
    have hhc : handleCountRec ≤ handleCount - firstHandle :=
      UInt64.le_iff_toNat_le.mpr (by rw [UInt64.toNat_sub_of_le _ _ hfh]; omega)
    exact ⟨⟨⟨⟨hmod, hpo⟩, hps⟩, hfh⟩, hhc⟩

theorem validateSectionSliceU64_eq
    (recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset
     elementSize count payloadOffset byteSize extraHeaderBytes : UInt64)
    (helem32 : elementSize.toNat ≤ 0xFFFFFFFF)
    (hcnt32 : count.toNat ≤ 0xFFFFFFFF)
    (hextra32 : extraHeaderBytes.toNat ≤ 0xFFFFFFFF) :
    validateSectionSliceU64 recordPayloadSize sectionTableOffset sectionCount sectionPayloadOffset
      elementSize count payloadOffset byteSize extraHeaderBytes =
    validateSectionSliceWithHeader recordPayloadSize.toNat sectionTableOffset.toNat
      sectionCount.toNat sectionPayloadOffset.toNat extraHeaderBytes.toNat
      { elementSize := elementSize.toNat, count := count.toNat,
        payloadOffset := payloadOffset.toNat, byteSize := byteSize.toNat } := by
  have helem32U : ¬(elementSize > (0xFFFFFFFF : UInt64)) := by
    rw [u64_gt_iff]; change ¬(0xFFFFFFFF < elementSize.toNat); omega
  have hcnt32U : ¬(count > (0xFFFFFFFF : UInt64)) := by
    rw [u64_gt_iff]; change ¬(0xFFFFFFFF < count.toNat); omega
  have hextra32U : ¬(extraHeaderBytes > (0xFFFFFFFF : UInt64)) := by
    rw [u64_gt_iff]; change ¬(0xFFFFFFFF < extraHeaderBytes.toNat); omega
  have hmaxNat : (0xFFFFFFFFFFFFFFFF : UInt64).toNat = 18446744073709551615 := by decide
  have h16Nat : (16 : UInt64).toNat = 16 := by decide
  have h27Nat : (27 : UInt64).toNat = 27 := by decide
  have h56Nat : (56 : UInt64).toNat = 56 := by decide
  have h4Nat : (4 : UInt64).toNat = 4 := by decide
  have hrpsBnd : recordPayloadSize.toNat ≤ 18446744073709551615 := by
    have := recordPayloadSize.toNat_lt; omega
  have hstoBnd : sectionTableOffset.toNat ≤ 18446744073709551615 := by
    have := sectionTableOffset.toNat_lt; omega
  have hspoBnd : sectionPayloadOffset.toNat ≤ 18446744073709551615 := by
    have := sectionPayloadOffset.toNat_lt; omega
  have hpoBnd : payloadOffset.toNat ≤ 18446744073709551615 := by
    have := payloadOffset.toNat_lt; omega
  have hbyteBnd : byteSize.toNat ≤ 18446744073709551615 := by
    have := byteSize.toNat_lt; omega
  have hElemMul : (count * elementSize).toNat = count.toNat * elementSize.toNat := by
    rw [UInt64.toNat_mul]
    have hprod : count.toNat * elementSize.toNat ≤ 0xFFFFFFFF * 0xFFFFFFFF :=
      Nat.mul_le_mul hcnt32 helem32
    exact Nat.mod_eq_of_lt (by omega)
  have hElemBnd : count.toNat * elementSize.toNat ≤ 0xFFFFFFFF * 0xFFFFFFFF :=
    Nat.mul_le_mul hcnt32 helem32
  unfold validateSectionSliceU64 validateSectionSliceWithHeader kMaxWireSectionKinds
    kDrawHeaderBytes kSectionDescBytes
  by_cases hpre : (sectionCount > 27 || elementSize == 0 || count == 0 ||
      elementSize > (0xFFFFFFFF : UInt64) || count > (0xFFFFFFFF : UInt64) ||
      extraHeaderBytes > (0xFFFFFFFF : UInt64)) = true
  · simp only [hpre, ↓reduceIte]
    symm
    simp only [Bool.and_eq_false_iff, decide_eq_false_iff_not, beq_eq_false_iff_ne]
    simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq, helem32U, hcnt32U, hextra32U,
      or_false] at hpre
    rcases hpre with (hsc | he0) | hc0
    · have : 27 < sectionCount.toNat := by rw [u64_gt_iff, h27Nat] at hsc; exact hsc
      simp [show ¬(sectionCount.toNat ≤ 27) by omega]
    · have : elementSize.toNat = 0 := by simpa using congrArg UInt64.toNat he0
      simp [this]
    · have : count.toNat = 0 := by simpa using congrArg UInt64.toNat hc0
      simp [this]
  · simp only [hpre]
    simp only [Bool.or_eq_true, beq_iff_eq, decide_eq_true_eq, helem32U, hcnt32U, hextra32U,
      or_false, not_or] at hpre
    rcases hpre with ⟨⟨hsc, he0⟩, hc0⟩
    have hscN : sectionCount.toNat ≤ 27 := by
      rw [u64_gt_iff, h27Nat] at hsc; omega
    have he0N : 0 < elementSize.toNat := by
      have : elementSize.toNat ≠ 0 := fun h => he0 (u64_eq_of_toNat_eq (by simpa using h))
      omega
    have hc0N : 0 < count.toNat := by
      have : count.toNat ≠ 0 := fun h => hc0 (u64_eq_of_toNat_eq (by simpa using h))
      omega
    have hTabMul : (sectionCount * 16).toNat = sectionCount.toNat * 16 := by
      rw [UInt64.toNat_mul, h16Nat]; exact Nat.mod_eq_of_lt (by omega)
    by_cases hsto : (sectionTableOffset < 56 || sectionTableOffset % 4 != 0) = true
    · simp only [hsto]
      symm
      simp only [Bool.or_eq_true, bne_iff_ne, decide_eq_true_eq] at hsto
      rcases hsto with hlt | hmod
      · have : sectionTableOffset.toNat < 56 := by rw [u64_lt_iff, h56Nat] at hlt; exact hlt
        simp [show ¬(56 ≤ sectionTableOffset.toNat) by omega]
      · have : sectionTableOffset.toNat % 4 ≠ 0 := fun h =>
          hmod (u64_eq_of_toNat_eq (by rw [UInt64.toNat_mod, h4Nat]; exact h))
        simp [this]
    · simp only [hsto]
      simp only [Bool.or_eq_true, bne_iff_ne, decide_eq_true_eq, not_or, Decidable.not_not] at hsto
      have hstoGe : 56 ≤ sectionTableOffset.toNat := by
        rw [u64_lt_iff, h56Nat] at hsto; omega
      have hstoMod : sectionTableOffset.toNat % 4 = 0 := by
        have := congrArg UInt64.toNat hsto.2
        rwa [UInt64.toNat_mod, h4Nat] at this
      have hTabOvSub : ((0xFFFFFFFFFFFFFFFF : UInt64) - sectionTableOffset).toNat =
          18446744073709551615 - sectionTableOffset.toNat := by
        rw [UInt64.toNat_sub_of_le _ _ (UInt64.le_iff_toNat_le.mpr (by omega)), hmaxNat]
      by_cases htabOv : sectionCount * 16 > (0xFFFFFFFFFFFFFFFF : UInt64) - sectionTableOffset
      · simp only [htabOv]
        have : 18446744073709551615 - sectionTableOffset.toNat < sectionCount.toNat * 16 := by
          rw [u64_gt_iff, hTabOvSub, hTabMul] at htabOv; exact htabOv
        symm
        simp [show ¬(sectionTableOffset.toNat + sectionCount.toNat * 16 ≤
          sectionPayloadOffset.toNat) by omega]
      · simp only [htabOv]
        have htabFit : sectionTableOffset.toNat + sectionCount.toNat * 16 ≤
            18446744073709551615 := by
          rw [u64_gt_iff, hTabOvSub, hTabMul] at htabOv; omega
        have hTabAdd : (sectionTableOffset + sectionCount * 16).toNat =
            sectionTableOffset.toNat + sectionCount.toNat * 16 := by
          rw [UInt64.toNat_add, hTabMul]; exact Nat.mod_eq_of_lt (by omega)
        by_cases htabGt : sectionTableOffset + sectionCount * 16 > sectionPayloadOffset
        · simp only [htabGt]
          have : sectionPayloadOffset.toNat < sectionTableOffset.toNat + sectionCount.toNat * 16 := by
            rw [u64_gt_iff, hTabAdd] at htabGt; exact htabGt
          symm
          simp [show ¬(sectionTableOffset.toNat + sectionCount.toNat * 16 ≤
            sectionPayloadOffset.toNat) by omega]
        · simp only [htabGt]
          have htabLe : sectionTableOffset.toNat + sectionCount.toNat * 16 ≤
              sectionPayloadOffset.toNat := by
            rw [u64_gt_iff, hTabAdd] at htabGt; omega
          by_cases hspo : (sectionPayloadOffset % 4 != 0 || sectionPayloadOffset > recordPayloadSize) = true
          · simp only [hspo]
            symm
            simp only [Bool.or_eq_true, bne_iff_ne, decide_eq_true_eq] at hspo
            rcases hspo with hmod | hgt
            · have : sectionPayloadOffset.toNat % 4 ≠ 0 := fun h =>
                hmod (u64_eq_of_toNat_eq (by rw [UInt64.toNat_mod, h4Nat]; exact h))
              simp [this]
            · have : recordPayloadSize.toNat < sectionPayloadOffset.toNat :=
                u64_gt_iff.mp hgt
              simp [show ¬(sectionPayloadOffset.toNat ≤ recordPayloadSize.toNat) by omega]
          · simp only [hspo]
            simp only [Bool.or_eq_true, bne_iff_ne, decide_eq_true_eq, not_or,
              Decidable.not_not] at hspo
            have hspoMod : sectionPayloadOffset.toNat % 4 = 0 := by
              have := congrArg UInt64.toNat hspo.1
              rwa [UInt64.toNat_mod, h4Nat] at this
            have hspoLe : sectionPayloadOffset.toNat ≤ recordPayloadSize.toNat := by
              rw [u64_gt_iff] at hspo; omega
            have hExOvSub : ((0xFFFFFFFFFFFFFFFF : UInt64) - count * elementSize).toNat =
                18446744073709551615 - count.toNat * elementSize.toNat := by
              rw [UInt64.toNat_sub_of_le _ _ (UInt64.le_iff_toNat_le.mpr (by rw [hmaxNat, hElemMul]; omega)),
                  hmaxNat, hElemMul]
            have hnotExOv : ¬(extraHeaderBytes > (0xFFFFFFFFFFFFFFFF : UInt64) - count * elementSize) := by
              rw [u64_gt_iff, hExOvSub]; omega
            simp only [hnotExOv]
            have hExAdd : (count * elementSize + extraHeaderBytes).toNat =
                count.toNat * elementSize.toNat + extraHeaderBytes.toNat := by
              rw [UInt64.toNat_add, hElemMul]; exact Nat.mod_eq_of_lt (by omega)
            by_cases hbyteNe : (byteSize != count * elementSize + extraHeaderBytes) = true
            · simp only [hbyteNe]
              have : byteSize.toNat ≠ count.toNat * elementSize.toNat + extraHeaderBytes.toNat := by
                intro heq
                have : byteSize = count * elementSize + extraHeaderBytes :=
                  u64_eq_of_toNat_eq (by rw [hExAdd]; exact heq)
                simp [this] at hbyteNe
              symm; simp [this]
            · simp only [hbyteNe]
              have hbyteEq : byteSize.toNat =
                  count.toNat * elementSize.toNat + extraHeaderBytes.toNat := by
                simp only [bne_iff_ne, Decidable.not_not] at hbyteNe
                simpa [hExAdd] using congrArg UInt64.toNat hbyteNe
              by_cases hpoBad : (payloadOffset < sectionPayloadOffset || payloadOffset > recordPayloadSize) = true
              · simp only [hpoBad]
                symm
                simp only [Bool.or_eq_true, decide_eq_true_eq] at hpoBad
                rcases hpoBad with hlt | hgt
                · have : payloadOffset.toNat < sectionPayloadOffset.toNat :=
                    u64_lt_iff.mp hlt
                  simp [show ¬(sectionPayloadOffset.toNat ≤ payloadOffset.toNat) by omega]
                · have : recordPayloadSize.toNat < payloadOffset.toNat :=
                    u64_gt_iff.mp hgt
                  simp [show ¬(payloadOffset.toNat + byteSize.toNat ≤ recordPayloadSize.toNat) by omega]
              · simp only [hpoBad]
                simp only [Bool.or_eq_true, decide_eq_true_eq, not_or] at hpoBad
                have hpoGe : sectionPayloadOffset.toNat ≤ payloadOffset.toNat := by
                  rw [u64_lt_iff] at hpoBad; omega
                have hpoLeU : payloadOffset ≤ recordPayloadSize :=
                  UInt64.le_iff_toNat_le.mpr (by rw [u64_gt_iff] at hpoBad; omega)
                have hpoLeN : payloadOffset.toNat ≤ recordPayloadSize.toNat :=
                  UInt64.le_iff_toNat_le.mp hpoLeU
                apply Bool.eq_iff_iff.mpr
                simp only [decide_eq_true_eq, Bool.and_eq_true, beq_iff_eq, UInt64.le_iff_toNat_le]
                rw [UInt64.toNat_sub_of_le _ _ hpoLeU]
                simp [hscN, hstoGe, hstoMod, htabLe, hspoMod, hspoLe, he0N, hc0N, hpoGe, hbyteEq]
                omega

-- Overflow-safe UInt64 kernel-extractable geometry predicates for C++23 wire validation.
def validateContiguousGeomU64 (blobSize recOff hdlOff payOff recCount hdlCount paySize : UInt64) :
    Bool :=
  if recCount > (0xFFFFFFFF : UInt64) || hdlCount > (0xFFFFFFFF : UInt64) ||
     paySize > (0xFFFFFFFF : UInt64) then false
  else
    let recBytes := recCount * 32
    let hdlBytes := hdlCount * 16
    if recOff != 48 then false
    else if recBytes > (0xFFFFFFFFFFFFFFFF : UInt64) - recOff then false
    else
      let recEnd := recOff + recBytes
      if recEnd > (0xFFFFFFFFFFFFFFFF : UInt64) - 7 then false
      else
        let expHdl := ((recEnd + 7) / 8) * 8
        if hdlOff != expHdl then false
        else if hdlBytes > (0xFFFFFFFFFFFFFFFF : UInt64) - hdlOff then false
        else
          let hdlEnd := hdlOff + hdlBytes
          if hdlEnd > (0xFFFFFFFFFFFFFFFF : UInt64) - 3 then false
          else
            let expPay := ((hdlEnd + 3) / 4) * 4
            if payOff != expPay then false
            else if paySize > (0xFFFFFFFFFFFFFFFF : UInt64) - payOff then false
            else payOff + paySize == blobSize

def validatePayloadFirstGeomU64 (blobSize recOff hdlOff payOff recCount hdlCount paySize : UInt64) :
    Bool :=
  if recCount > (0xFFFFFFFF : UInt64) || hdlCount > (0xFFFFFFFF : UInt64) ||
     paySize > (0xFFFFFFFF : UInt64) then false
  else
    let recBytes := recCount * 32
    let hdlBytes := hdlCount * 16
    if payOff != 64 then false
    else if paySize > (0xFFFFFFFFFFFFFFFF : UInt64) - payOff then false
    else
      let payEnd := payOff + paySize
      if payEnd > (0xFFFFFFFFFFFFFFFF : UInt64) - 7 then false
      else
        let expRec := ((payEnd + 7) / 8) * 8
        if recOff != expRec then false
        else if recBytes > (0xFFFFFFFFFFFFFFFF : UInt64) - recOff then false
        else
          let recEnd := recOff + recBytes
          if hdlOff != recEnd then false
          else if hdlBytes > (0xFFFFFFFFFFFFFFFF : UInt64) - hdlOff then false
          else hdlOff + hdlBytes == blobSize

end Dxmt9Wire
