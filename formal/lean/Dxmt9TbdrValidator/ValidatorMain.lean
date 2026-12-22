import Dxmt9TbdrValidator.DagValidator
import Dxmt9TbdrValidator.ReorderValidator
import Dxmt9TbdrValidator.FusionValidator
import Dxmt9TbdrValidator.PsCoordValidator
import Dxmt9TbdrValidator.Parser

/-!
# Certified TBDR Validator — Persistent Server (`dxmt9-tbdr-validator`)

Line-buffered stdin/stdout server:
- `PING` -> `PONG`
- `BEGIN_DAG_TRACE` ... `END_DAG_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_REORDER_TRACE` ... `END_REORDER_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_FUSION_TRACE` ... `END_FUSION_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_PS_COORD_TRACE` ... `END_PS_COORD_TRACE` -> `VALID` / `REJECT <reason>`
- `QUIT` / EOF -> exit 0
-/

open Dxmt9TbdrValidator

private def sanitizeReason (msg : String) : String :=
  (msg.replace "\n" " ").replace "\r" " "

private def runCheck {α : Type} (parse : List String → Except String α)
    (check : α → Except String Unit) (lines : List String) : String :=
  match parse lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok tr =>
    match check tr with
    | .ok () => "VALID"
    | .error e => s!"REJECT {sanitizeReason e}"

partial def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut mode := 0  -- 0=idle, 1=dag, 2=reorder, 3=fusion, 4=ps_coord
  let mut buf : Array String := #[]
  while true do
    let line ← stdin.getLine
    if line.isEmpty then
      break
    let trimmed := line.trimAscii.toString
    if mode != 0 then
      if (mode == 1 && trimmed == "END_DAG_TRACE") then
        stdout.putStrLn (runCheck parseDagTraceV1 validateDagHintsWithReason buf.toList)
        stdout.flush; mode := 0; buf := #[]
      else if (mode == 2 && trimmed == "END_REORDER_TRACE") then
        stdout.putStrLn (runCheck parseReorderTraceV1 validateReorderWithReason buf.toList)
        stdout.flush; mode := 0; buf := #[]
      else if (mode == 3 && trimmed == "END_FUSION_TRACE") then
        stdout.putStrLn (runCheck parseFusionTraceV1 validateFusionWithReason buf.toList)
        stdout.flush; mode := 0; buf := #[]
      else if (mode == 4 && trimmed == "END_PS_COORD_TRACE") then
        stdout.putStrLn (runCheck parsePsCoordTraceV1 validatePsCoordWithReason buf.toList)
        stdout.flush; mode := 0; buf := #[]
      else
        buf := buf.push trimmed
    else
      if trimmed.isEmpty then continue
      else if trimmed == "PING" then
        stdout.putStrLn "PONG"; stdout.flush
      else if trimmed == "QUIT" then
        break
      else if trimmed == "BEGIN_DAG_TRACE" then
        mode := 1; buf := #[]
      else if trimmed == "BEGIN_REORDER_TRACE" then
        mode := 2; buf := #[]
      else if trimmed == "BEGIN_FUSION_TRACE" then
        mode := 3; buf := #[]
      else if trimmed == "BEGIN_PS_COORD_TRACE" then
        mode := 4; buf := #[]
      else
        stdout.putStrLn s!"REJECT unknown command: {sanitizeReason trimmed}"
        stdout.flush
