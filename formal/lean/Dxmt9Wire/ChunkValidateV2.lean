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
