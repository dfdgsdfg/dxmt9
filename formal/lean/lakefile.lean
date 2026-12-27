import Lake
open Lake DSL

package dxmt9_rings where
  moreLeanArgs := #["-DwarningAsError=true"]

@[default_target]
lean_lib Dxmt9Rings where

@[default_target]
lean_lib Dxmt9State where

@[default_target]
lean_lib Dxmt9Pass where
  roots := #[`Dxmt9Pass.PassAndBarrier]

@[default_target]
lean_lib Dxmt9Lifetime where
  roots := #[`Dxmt9Lifetime.Lifetime]

@[default_target]
lean_lib Dxmt9Query where
  roots := #[`Dxmt9Query.ReplayReceipt]

@[default_target]
lean_lib Dxmt9Wire where
  roots := #[`Dxmt9Wire.ChunkValidateV2]

@[default_target]
lean_lib Dxmt9ShaderPolicy where
  roots := #[`Dxmt9ShaderPolicy.ShaderPolicy]

@[default_target]
lean_lib Dxmt9Reduction where
  roots := #[`Dxmt9Reduction.TraceReduction, `Dxmt9Reduction.PassReduction, `Dxmt9Reduction.Shrinker, `Dxmt9Reduction.FiniteBounds]

@[default_target]
lean_lib Dxmt9Formal where

@[default_target]
lean_lib Dxmt9Semantics where

@[default_target]
lean_lib Dxmt9AirValidator where

@[default_target]
lean_lib Dxmt9MslValidator where

@[default_target]
lean_lib Dxmt9D3dbcValidator where

@[default_target]
lean_lib Dxmt9TbdrValidator where

@[default_target]
lean_lib Dxmt9CrossValidator where

@[default_target]
lean_lib Dxmt9D3d8 where

lean_exe «dxmt9-ring-lean-oracle» where
  root := `Dxmt9Rings.OracleMain

lean_exe «dxmt9-state-lean-oracle» where
  root := `Dxmt9State.OracleMain

lean_exe «dxmt9-formal-lean-oracle» where
  root := `Dxmt9Formal.OracleMain

lean_exe «dxmt9-semantics-lean-oracle» where
  root := `Dxmt9Semantics.OracleMain

lean_exe «dxmt9-semantics-codegen» where
  root := `Dxmt9Semantics.CodegenMain

lean_exe «dxmt9-shader-air-validator» where
  root := `Dxmt9AirValidator.ValidatorMain

lean_exe «dxmt9-shader-msl-validator» where
  root := `Dxmt9MslValidator.ValidatorMain

lean_exe «dxmt9-shader-d3dbc-validator» where
  root := `Dxmt9D3dbcValidator.ValidatorMain

lean_exe «dxmt9-tbdr-validator» where
  root := `Dxmt9TbdrValidator.ValidatorMain

lean_exe «dxmt9-cross-validator» where
  root := `Dxmt9CrossValidator.ValidatorMain

lean_exe «dxmt9-d3d8-lean-oracle» where
  root := `Dxmt9D3d8.OracleMain
