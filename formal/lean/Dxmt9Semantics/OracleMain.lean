import Dxmt9Semantics.Oracle.CorePart
import Dxmt9Semantics.Oracle.ShaderAndStatePart
import Dxmt9Semantics.Oracle.RuntimePart

/-!
# Executable Lean 4 Differential Oracle Router (`dxmt9-semantics-lean-oracle`)

Dispatches line-oriented oracle queries to domain-split handlers under
`Dxmt9Semantics/Oracle/`.
-/

open Dxmt9Semantics.Oracle

private def handleLine (line : String) : String :=
  let toks := line.trimAscii.toString.splitOn " " |>.filter (· != "") |>.toArray
  if toks.isEmpty then ""
  else
    match handleCorePart? toks with
    | some r => r
    | none =>
      match handleShaderAndStatePart? toks with
      | some r => r
      | none =>
        match handleRuntimePart? toks with
        | some r => r
        | none => "ERR"

def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let content ← stdin.readToEnd
  for line in content.splitOn "\n" do
    let resp := handleLine line
    if !resp.isEmpty then
      stdout.putStrLn resp
  stdout.flush
