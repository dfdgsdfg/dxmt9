import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 14: `src/dxmt9/tracing/generated/dxmt9_tracing_policy_tables.generated.hpp`
-- ============================================================================

def emitTracingPolicyTablesHeader : String :=
  joinLines <|
    banner "Dxmt9Semantics.TracingHresultSemantics (F-TRACE-1.2..1.3, F-TRACE-2.1)" ++
    [ ""
    , "#include <cstdint>"
    , ""
    , "namespace dxmt9::tracing::generated {"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.checkCausalBracket
        as "checkCausalBracket"
        (tsA : "std::int64_t", tsB : "std::int64_t",
         bracketUncertainty : "std::int64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.canEvictTraceArtifact
        as "canEvictTraceArtifact"
        (refCount : "std::uint32_t", liveOwner : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerRefreshBudgetNs
        as "triggerRefreshBudgetNs"
        (refreshHz : "std::uint32_t") -> "std::uint64_t"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerCompareValue
        as "triggerCompareValue"
        (observed : "std::uint64_t", threshold : "std::uint64_t",
         modeCode : "std::uint8_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerCanFireNow
        as "triggerCanFireNow"
        (fires : "std::uint32_t", maxFires : "std::uint32_t",
         nowNs : "std::uint64_t", lastFireNs : "std::uint64_t",
         cooldownMs : "std::uint32_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerNextStreak
        as "triggerNextStreak"
        (matched : "bool", prevStreak : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerShouldFireOnStreak
        as "triggerShouldFireOnStreak"
        (nextStreak : "std::uint32_t", consecutiveFrames : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerCompareRefreshBudgetRatio
        as "triggerCompareRefreshBudgetRatio"
        (cbGpuPeakNs : "std::uint64_t", budgetNs : "std::uint64_t",
         thresholdPermille : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.triggerNextHitchStreak
        as "triggerNextHitchStreak"
        (hasLastOrdinal : "bool", lastOrdinal : "std::uint64_t",
         curOrdinal : "std::uint64_t", prevStreak : "std::uint32_t") -> "std::uint32_t"
        wide64
    , ""
    , "}  // namespace dxmt9::tracing::generated"
    ]

end Dxmt9Semantics.Codegen
