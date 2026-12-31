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
  let lutBlock : String :=
    joinLines <|
      [ ""
      , "inline constexpr std::array<std::uint32_t, 24> kQueryDataSizeTable = {" ] ++
      sizeRows ++
      [ "};"
      , ""
      , "inline constexpr std::array<bool, 24> kQuerySupportsBeginTable = {" ] ++
      beginRows ++
      [ "};" ]
  dxmt9_cpp_header%
    namespace "dxmt9::d3d9::generated"
    source "Dxmt9Semantics.QueryApiSemantics"
    includes ("<array>")
    {
      heading "F-QUERY-1.1..1.3: D3D9 Query Public API FSM, GetDataSize & GetData Semantics"
      export_enum Dxmt9Semantics.QueryApi.QueryApiPhase as "QueryApiPhase"
      export_enum Dxmt9Semantics.QueryApi.QueryApiOutcome as "QueryApiOutcome"
      verbatim "struct QueryApiStepResult {\n  QueryApiOutcome outcome = QueryApiOutcome::Ok;\n  QueryApiPhase nextPhase = QueryApiPhase::Signaled;\n};"
      verbatim "struct QueryGetDataDecision {\n  QueryApiOutcome outcome = QueryApiOutcome::Ok;\n  std::uint32_t copyBytes = 0u;\n};"
      raw_expr lutBlock

      export_fn Dxmt9Semantics.QueryApi.queryDataSize
        as "queryDataSize" (rawType : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.QueryApi.queryTypeSupported
        as "queryTypeSupported" (rawType : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.QueryApi.querySupportsBegin
        as "querySupportsBegin" (rawType : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.QueryApi.stepQueryApi
        as "stepQueryApi"
        (rawType : "std::uint32_t", phase : "QueryApiPhase",
         rawFlags : "std::uint32_t") -> "QueryApiStepResult"
        structs (Prod.mk => "QueryApiStepResult" ["QueryApiOutcome", "QueryApiPhase"])
      export_fn Dxmt9Semantics.QueryApi.classifyQueryGetData
        as "classifyQueryGetData"
        (phase : "QueryApiPhase", pDataNull : "bool", size : "std::uint32_t",
         requiredSize : "std::uint32_t", rawFlags : "std::uint32_t",
         gpuReady : "bool") -> "QueryGetDataDecision"
        structs (Prod.mk => "QueryGetDataDecision" ["QueryApiOutcome", "std::uint32_t"])
        default "QueryGetDataDecision{QueryApiOutcome::InvalidCall, 0u}"
      export_fn Dxmt9Semantics.QueryApi.queryAllowsImmediateCompletion
        as "queryAllowsImmediateCompletion"
        (rawType : "std::uint32_t", phase : "QueryApiPhase", rawFlags : "std::uint32_t",
         eventImmediate : "bool", flushImmediate : "bool") -> "bool"

      heading "R-VERIF-14: PE Query Stall / Occlusion Hint Budget"
      export_struct Dxmt9Query.PeQueryStallStepResult as "PeQueryStallStepResult" wide64
      export_fn Dxmt9Query.peQueryStallOnEndDecision
        as "peQueryStallOnEndDecision"
        (policyOrd : "std::uint8_t", stallMask : "std::uint64_t",
         latched : "bool", epochChanged : "bool",
         popcountMask0 : "std::uint32_t") -> "PeQueryStallStepResult" wide64
      export_fn Dxmt9Query.peQueryStallNotePendingMask
        as "peQueryStallNotePendingMask"
        (policyOrd : "std::uint8_t", stallMask : "std::uint64_t",
         flush : "bool", currentEnd : "bool") -> "std::uint64_t" wide64

      export_enum Dxmt9Query.PeOcclusionBudgetPhase as "PeOcclusionBudgetPhase"
        renames (Dxmt9Query.PeOcclusionBudgetPhase.open_ => "Open")
      export_struct Dxmt9Query.PeOcclusionBudgetStepResult as "PeOcclusionBudgetStepResult"
      export_fn Dxmt9Query.peOcclusionBudgetGroupPendingPhase
        as "peOcclusionBudgetGroupPendingPhase"
        (phase : "PeOcclusionBudgetPhase") -> "bool"
      export_fn Dxmt9Query.peOcclusionBudgetReadyForDrawPhase
        as "peOcclusionBudgetReadyForDrawPhase"
        (phase : "PeOcclusionBudgetPhase") -> "bool"
      export_fn Dxmt9Query.peOcclusionBudgetOnQualifiedEndStep
        as "peOcclusionBudgetOnQualifiedEndStep"
        (phase : "PeOcclusionBudgetPhase", curEpoch : "std::uint32_t",
         ownsEnd : "bool", epoch : "std::uint32_t") -> "PeOcclusionBudgetStepResult"
      export_fn Dxmt9Query.peOcclusionBudgetOnBoundaryPhase
        as "peOcclusionBudgetOnBoundaryPhase"
        (phase : "PeOcclusionBudgetPhase", isBegin : "bool") -> "PeOcclusionBudgetPhase"
        default "PeOcclusionBudgetPhase::Open"
      export_fn Dxmt9Query.peOcclusionBudgetBeforeDrawStep
        as "peOcclusionBudgetBeforeDrawStep"
        (phase : "PeOcclusionBudgetPhase", curEpoch : "std::uint32_t",
         live : "bool", epoch : "std::uint32_t") -> "PeOcclusionBudgetStepResult"
      export_fn Dxmt9Query.peOcclusionBudgetOnWriterClosedPhase
        as "peOcclusionBudgetOnWriterClosedPhase"
        (phase : "PeOcclusionBudgetPhase", publishedPresent : "bool") -> "PeOcclusionBudgetPhase"
        default "PeOcclusionBudgetPhase::Open"

      export_const Dxmt9Query.kQueryPrePublishMinRecords as "kQueryPrePublishMinRecords" : "std::uint32_t"
      export_fn Dxmt9Query.peQueryShouldPrePublishPendingChunk
        as "peQueryShouldPrePublishPendingChunk"
        (isFlushPoll : "bool", queryRefInPending : "bool",
         pendingHasQueryIssue : "bool", pendingHasPresentOrReadback : "bool",
         occlusionGroupPending : "bool", sharedRingActive : "bool",
         ringHasFreeSlot : "bool", ringFailStop : "bool",
         pendingRecordCount : "std::uint32_t") -> "bool"
      export_fn Dxmt9Query.peQueryFlushTargetSeq
        as "peQueryFlushTargetSeq"
        (lastQueryPublishedSeq : "std::uint64_t",
         currentProducerSeq : "std::uint64_t") -> "std::uint64_t" wide64
      export_fn Dxmt9Query.peQueryUpdateLastPublishedSeq
        as "peQueryUpdateLastPublishedSeq"
        (prevLastQuerySeq : "std::uint64_t",
         hasQueryIssue : "bool",
         usedSharedRing : "bool",
         nextProducerSeq : "std::uint64_t") -> "std::uint64_t" wide64
    }

end Dxmt9Semantics.Codegen
