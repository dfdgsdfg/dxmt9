import Dxmt9Semantics.Codegen.Wire
import Dxmt9Semantics.Codegen.Metal
import Dxmt9Semantics.Codegen.Shader
import Dxmt9Semantics.Codegen.Config

/-!
# Lean-First Verified C++23 `constexpr` Reflection Codegen Router (`R-VERIF-22`)

Routes CLI keys to domain-cohesive codegen modules under `Dxmt9Semantics/Codegen/`.
-/

open Dxmt9Semantics.Codegen

def main (args : List String) : IO UInt32 := do
  let stdout ← IO.getStdout
  let stderr ← IO.getStderr
  match args with
  | ["lock_flags"] =>
    stdout.putStr emitLockFlagsHeader
    return 0
  | ["policy_tables"] =>
    stdout.putStr emitPolicyTablesHeader
    return 0
  | ["state_tables"] =>
    stdout.putStr emitStateTablesHeader
    return 0
  | ["tbdr_pass_tables"] =>
    stdout.putStr emitTbdrPassTablesHeader
    return 0
  | ["pipeline_policy_tables"] =>
    stdout.putStr emitPipelinePolicyTablesHeader
    return 0
  | ["tracing_policy_tables"] =>
    stdout.putStr emitTracingPolicyTablesHeader
    return 0
  | ["sm3_varying"] =>
    stdout.putStr emitSm3VaryingHeader
    return 0
  | ["resource_copy"] =>
    stdout.putStr emitResourceCopyHeader
    return 0
  | ["shader_semantics"] =>
    stdout.putStr emitShaderSemanticsHeader
    return 0
  | ["opt_tables"] =>
    stdout.putStr emitOptTablesHeader
    return 0
  | ["pp_narrow_tables"] =>
    stdout.putStr emitPpNarrowTablesHeader
    return 0
  | ["stateblock_tables"] =>
    stdout.putStr emitStateBlockTablesHeader
    return 0
  | ["fvf_topology"] =>
    stdout.putStr emitFvfTopologyTablesHeader
    return 0
  | ["format_layout"] =>
    stdout.putStr emitFormatLayoutTablesHeader
    return 0
  | ["present_params"] =>
    stdout.putStr emitPresentParamsTablesHeader
    return 0
  | ["query_api"] =>
    stdout.putStr emitQueryApiTablesHeader
    return 0
  | ["shader_validate"] =>
    stdout.putStr emitShaderValidateTablesHeader
    return 0
  | ["config_policy"] =>
    stdout.putStr emitConfigPolicyTablesHeader
    return 0
  | ["chunk_layout"] =>
    stdout.putStr emitChunkLayoutTablesHeader
    return 0
  | _ =>
    stderr.putStrLn "usage: dxmt9-semantics-codegen <lock_flags|policy_tables|state_tables|tbdr_pass_tables|pipeline_policy_tables|tracing_policy_tables|sm3_varying|resource_copy|shader_semantics|opt_tables|pp_narrow_tables|stateblock_tables|fvf_topology|format_layout|present_params|query_api|shader_validate|config_policy|chunk_layout>"
    return 2
