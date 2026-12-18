import Lake
open Lake DSL

package dxmt9_rings where
  moreLeanArgs := #["-DwarningAsError=true"]

@[default_target]
lean_lib Dxmt9Rings where

lean_exe «dxmt9-ring-lean-oracle» where
  root := `Dxmt9Rings.OracleMain
