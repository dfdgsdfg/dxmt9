import Dxmt9Wire.ChunkValidateV2
import Dxmt9Rings.CommandRing
import Dxmt9Rings.UploadRing
import Dxmt9Rings.UmaConstRing
import Dxmt9Rings.RenameRing
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- W1.3 / W1.4: Chunk Geometry & Monotonic Ring Cursor Kernels (SSOT)
-- ============================================================================

def emitChunkLayoutTablesHeader : String :=
  joinLines <|
    banner "formal/lean/Dxmt9Wire/ChunkValidateV2.lean & Dxmt9Rings/UploadRing.lean" ++
    [ ""
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "inline constexpr std::uint64_t kPayloadFirstArenaOffset = 64ull;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validateContiguousGeomU64
        as "validateContiguousChunkGeometry"
        (blobSize : "std::uint64_t", recOff : "std::uint64_t",
         hdlOff : "std::uint64_t", payOff : "std::uint64_t",
         recCount : "std::uint64_t", hdlCount : "std::uint64_t",
         paySize : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validatePayloadFirstGeomU64
        as "validatePayloadFirstChunkGeometry"
        (blobSize : "std::uint64_t", recOff : "std::uint64_t",
         hdlOff : "std::uint64_t", payOff : "std::uint64_t",
         recCount : "std::uint64_t", hdlCount : "std::uint64_t",
         paySize : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validateRecordSliceU64
        as "validateRecordSlice"
        (payloadArenaBytes : "std::uint64_t", handleCount : "std::uint64_t",
         payloadOffset : "std::uint64_t", payloadSize : "std::uint64_t",
         firstHandle : "std::uint64_t", handleCountRec : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Wire.validateSectionSliceU64
        as "validateSectionSlice"
        (recordPayloadSize : "std::uint64_t", sectionTableOffset : "std::uint64_t",
         sectionCount : "std::uint64_t", sectionPayloadOffset : "std::uint64_t",
         elementSize : "std::uint64_t", count : "std::uint64_t",
         payloadOffset : "std::uint64_t", byteSize : "std::uint64_t",
         extraHeaderBytes : "std::uint64_t") -> "bool"
        wide64
    , ""
    , "struct RingReserveResult {"
    , "  bool ok = false;"
    , "  std::uint64_t cursor = 0u;"
    , "  std::uint32_t physOffset = 0u;"
    , "  std::uint64_t nextCursor = 0u;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UploadRing.tryReserveMonotonicChecked
        as "tryReserveMonotonicRing"
        (writeCursor : "std::uint64_t", completedCursor : "std::uint64_t",
         capacity : "std::uint64_t", allocSize : "std::uint64_t") -> "RingReserveResult"
        structs (Dxmt9Rings.UploadRing.RingReserveResult.mk => "RingReserveResult" ["bool", "std::uint64_t", "std::uint32_t", "std::uint64_t"])
        wide64
    , ""
    , "// ============================================================================"
    , "// R-VERIF-10: CommandRing, UmaConstRing & Direct-Ring Retirement Kernels"
    , "// ============================================================================"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.canPublishSharedCommandSlot
        as "canPublishSharedCommandSlot"
        (failStop : "std::uint32_t", slotCount : "std::uint32_t",
         slotState : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.stepPrefixGpuIdleStreak
        as "stepPrefixGpuIdleStreak"
        (streak : "std::uint32_t", prevSubmittedPresent : "std::uint64_t",
         completedPresent : "std::uint64_t") -> "std::uint32_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.CommandRing.shouldPublishCommandPrefix
        as "shouldPublishCommandPrefix"
        (firstWriter : "bool", records : "std::uint32_t",
         grouped : "bool", sleeping : "bool", failed : "bool",
         producer : "std::uint64_t", consumer : "std::uint64_t",
         submittedPresent : "std::uint64_t", completedPresent : "std::uint64_t",
         cpuIdleStreak : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.capacityValid
        as "umaConstRingCapacityValid"
        (cap : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankCount
        as "umaBankCount"
        (stage : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankStartReg
        as "umaBankStartReg"
        (stage : "std::uint32_t", bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankRegCount
        as "umaBankRegCount"
        (stage : "std::uint32_t", bank : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankForReg
        as "umaBankForReg"
        (stage : "std::uint32_t", reg : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.bankValid
        as "umaBankValid"
        (stage : "std::uint32_t", bank : "std::uint32_t",
         regCount : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.shouldPromoteStaticUmaBank
        as "shouldPromoteStaticUmaBank"
        (highWaterCursor : "std::uint64_t", bankCursor : "std::uint64_t",
         capacity : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.umaUpFitsFlat
        as "umaUpFits"
        (span : "std::uint32_t", cursor : "std::uint64_t",
         cap : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.UmaConstRing.umaUpLiveFlat
        as "umaUpLive"
        (span : "std::uint32_t", cursor : "std::uint64_t",
         cap : "std::uint32_t", completed : "std::uint64_t",
         published : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Rings.RenameRing.isDirectRingRetiredSlab
        as "isDirectRingRetiredSlab"
        (activeIdx : "std::uint32_t", slotIdx : "std::uint32_t",
         direct : "bool", lastUse : "std::uint64_t",
         completed : "std::uint64_t") -> "bool"
        wide64
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

end Dxmt9Semantics.Codegen
