import Dxmt9Semantics
import Dxmt9Query.ReplayReceipt
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

open Dxmt9Semantics.QueryApi

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 11: `src/d3d9/wire/generated/d3d9_query_api_tables.generated.hpp`
-- ============================================================================

def emitQueryApiTablesHeader : String :=
  let sizeRows := (List.range 24).map fun t => s!"  {queryDataSize t}u,"
  let beginRows := (List.range 24).map fun t => s!"  {if querySupportsBegin t then "true" else "false"},"
  joinLines <|
    banner "Dxmt9Semantics.QueryApiSemantics" ++
    [ "#pragma once"
    , ""
    , "#include <array>"
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "// ============================================================================"
    , "// F-QUERY-1.1..1.3: D3D9 Query Public API FSM, GetDataSize & GetData Semantics"
    , "// ============================================================================"
    , ""
    , "enum class QueryApiPhase : std::uint8_t {"
    , "  Signaled = 0u,"
    , "  Building = 1u,"
    , "  Issued = 2u,"
    , "};"
    , ""
    , "enum class QueryApiOutcome : std::uint8_t {"
    , "  Ok = 0u,"
    , "  FalsePending = 1u,"
    , "  InvalidCall = 2u,"
    , "  NotAvailable = 3u,"
    , "};"
    , ""
    , "struct QueryApiStepResult {"
    , "  QueryApiOutcome outcome = QueryApiOutcome::Ok;"
    , "  QueryApiPhase nextPhase = QueryApiPhase::Signaled;"
    , "};"
    , ""
    , "struct QueryGetDataDecision {"
    , "  QueryApiOutcome outcome = QueryApiOutcome::Ok;"
    , "  std::uint32_t copyBytes = 0u;"
    , "};"
    , ""
    , "inline constexpr std::array<std::uint32_t, 24> kQueryDataSizeTable = {"
    ] ++ sizeRows ++
    [ "};"
    , ""
    , "inline constexpr std::array<bool, 24> kQuerySupportsBeginTable = {"
    ] ++ beginRows ++
    [ "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.queryDataSize
        as "queryDataSize" (rawType : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.queryTypeSupported
        as "queryTypeSupported" (rawType : "std::uint32_t") -> "bool"
        using (Dxmt9Semantics.QueryApi.queryDataSize => "queryDataSize")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.querySupportsBegin
        as "querySupportsBegin" (rawType : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.stepQueryApi
        as "stepQueryApi"
        (rawType : "std::uint32_t", phase : "QueryApiPhase",
         rawFlags : "std::uint32_t") -> "QueryApiStepResult"
        using (Dxmt9Semantics.QueryApi.queryTypeSupported => "queryTypeSupported",
               Dxmt9Semantics.QueryApi.querySupportsBegin => "querySupportsBegin")
        ctors (Dxmt9Semantics.QueryApi.QueryApiPhase.Signaled => "QueryApiPhase::Signaled",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Building => "QueryApiPhase::Building",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Issued => "QueryApiPhase::Issued",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok => "QueryApiOutcome::Ok",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.FalsePending => "QueryApiOutcome::FalsePending",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall => "QueryApiOutcome::InvalidCall",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.NotAvailable => "QueryApiOutcome::NotAvailable")
        structs (Prod.mk => "QueryApiStepResult" ["QueryApiOutcome", "QueryApiPhase"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.classifyQueryGetData
        as "classifyQueryGetData"
        (phase : "QueryApiPhase", pDataNull : "bool", size : "std::uint32_t",
         requiredSize : "std::uint32_t", rawFlags : "std::uint32_t",
         gpuReady : "bool") -> "QueryGetDataDecision"
        ctors (Dxmt9Semantics.QueryApi.QueryApiPhase.Signaled => "QueryApiPhase::Signaled",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Building => "QueryApiPhase::Building",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Issued => "QueryApiPhase::Issued",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok => "QueryApiOutcome::Ok",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.FalsePending => "QueryApiOutcome::FalsePending",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall => "QueryApiOutcome::InvalidCall",
               Dxmt9Semantics.QueryApi.QueryApiOutcome.NotAvailable => "QueryApiOutcome::NotAvailable")
        structs (Prod.mk => "QueryGetDataDecision" ["QueryApiOutcome", "std::uint32_t"])
        default "QueryGetDataDecision{QueryApiOutcome::InvalidCall, 0u}"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.QueryApi.queryAllowsImmediateCompletion
        as "queryAllowsImmediateCompletion"
        (rawType : "std::uint32_t", phase : "QueryApiPhase", rawFlags : "std::uint32_t",
         eventImmediate : "bool", flushImmediate : "bool") -> "bool"
        ctors (Dxmt9Semantics.QueryApi.QueryApiPhase.Signaled => "QueryApiPhase::Signaled",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Building => "QueryApiPhase::Building",
               Dxmt9Semantics.QueryApi.QueryApiPhase.Issued => "QueryApiPhase::Issued")
    , ""
    , "// ============================================================================"
    , "// R-VERIF-14: PE Query Stall / Occlusion Hint Budget"
    , "// ============================================================================"
    , ""
    , "struct PeQueryStallStepResult {"
    , "  std::uint64_t nextMask = 0u;"
    , "  bool nextLatched = false;"
    , "  bool hint = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryStallOnEndDecision
        as "peQueryStallOnEndDecision"
        (policyOrd : "std::uint8_t", stallMask : "std::uint64_t",
         latched : "bool", epochChanged : "bool",
         popcountMask0 : "std::uint32_t") -> "PeQueryStallStepResult"
        structs (Dxmt9Query.PeQueryStallStepResult.mk => "PeQueryStallStepResult"
                   ["std::uint64_t", "bool", "bool"])
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryStallNotePendingMask
        as "peQueryStallNotePendingMask"
        (policyOrd : "std::uint8_t", stallMask : "std::uint64_t",
         flush : "bool", currentEnd : "bool") -> "std::uint64_t"
        wide64
    , ""
    , "enum class PeOcclusionBudgetPhase : std::uint8_t {"
    , "  Open = 0u,"
    , "  AfterEnd = 1u,"
    , "  AfterBegin = 2u,"
    , "  Spent = 3u,"
    , "};"
    , ""
    , "struct PeOcclusionBudgetStepResult {"
    , "  PeOcclusionBudgetPhase nextPhase = PeOcclusionBudgetPhase::Open;"
    , "  std::uint32_t nextEpoch = 0u;"
    , "  bool result = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetGroupPendingPhase
        as "peOcclusionBudgetGroupPendingPhase"
        (phase : "PeOcclusionBudgetPhase") -> "bool"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetReadyForDrawPhase
        as "peOcclusionBudgetReadyForDrawPhase"
        (phase : "PeOcclusionBudgetPhase") -> "bool"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetOnQualifiedEndStep
        as "peOcclusionBudgetOnQualifiedEndStep"
        (phase : "PeOcclusionBudgetPhase", curEpoch : "std::uint32_t",
         ownsEnd : "bool", epoch : "std::uint32_t") -> "PeOcclusionBudgetStepResult"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        structs (Dxmt9Query.PeOcclusionBudgetStepResult.mk => "PeOcclusionBudgetStepResult"
                   ["PeOcclusionBudgetPhase", "std::uint32_t", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetOnBoundaryPhase
        as "peOcclusionBudgetOnBoundaryPhase"
        (phase : "PeOcclusionBudgetPhase", isBegin : "bool") -> "PeOcclusionBudgetPhase"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        default "PeOcclusionBudgetPhase::Open"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetBeforeDrawStep
        as "peOcclusionBudgetBeforeDrawStep"
        (phase : "PeOcclusionBudgetPhase", curEpoch : "std::uint32_t",
         live : "bool", epoch : "std::uint32_t") -> "PeOcclusionBudgetStepResult"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        structs (Dxmt9Query.PeOcclusionBudgetStepResult.mk => "PeOcclusionBudgetStepResult"
                   ["PeOcclusionBudgetPhase", "std::uint32_t", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peOcclusionBudgetOnWriterClosedPhase
        as "peOcclusionBudgetOnWriterClosedPhase"
        (phase : "PeOcclusionBudgetPhase", publishedPresent : "bool") -> "PeOcclusionBudgetPhase"
        ctors (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "PeOcclusionBudgetPhase::Open",
               Dxmt9Query.PeOcclusionBudgetPhase.afterEnd => "PeOcclusionBudgetPhase::AfterEnd",
               Dxmt9Query.PeOcclusionBudgetPhase.afterBegin => "PeOcclusionBudgetPhase::AfterBegin",
               Dxmt9Query.PeOcclusionBudgetPhase.spent => "PeOcclusionBudgetPhase::Spent")
        default "PeOcclusionBudgetPhase::Open"
    , ""
    , "inline constexpr std::uint32_t kQueryPrePublishMinRecords = 128u;"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryShouldPrePublishPendingChunk
        as "peQueryShouldPrePublishPendingChunk"
        (isFlushPoll : "bool", queryRefInPending : "bool",
         pendingHasQueryIssue : "bool", pendingHasPresentOrReadback : "bool",
         occlusionGroupPending : "bool", sharedRingActive : "bool",
         ringHasFreeSlot : "bool", ringFailStop : "bool",
         pendingRecordCount : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryFlushTargetSeq
        as "peQueryFlushTargetSeq"
        (lastQueryPublishedSeq : "std::uint64_t",
         currentProducerSeq : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Query.peQueryUpdateLastPublishedSeq
        as "peQueryUpdateLastPublishedSeq"
        (prevLastQuerySeq : "std::uint64_t",
         hasQueryIssue : "bool",
         usedSharedRing : "bool",
         nextProducerSeq : "std::uint64_t") -> "std::uint64_t"
        wide64
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

end Dxmt9Semantics.Codegen
