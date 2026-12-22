import Dxmt9TbdrValidator.DagValidator
import Dxmt9TbdrValidator.ReorderValidator
import Dxmt9TbdrValidator.FusionValidator
import Dxmt9TbdrValidator.PsCoordValidator
import Dxmt9TbdrValidator.IslandComposeValidator
import Dxmt9TbdrValidator.EagerFallbackValidator
import Dxmt9TbdrValidator.GeomAlignValidator
import Dxmt9TbdrValidator.LoweringValidator
import Dxmt9TbdrValidator.Parser

/-!
# Certified TBDR Validator — Persistent Server (`dxmt9-tbdr-validator`)

Line-buffered stdin/stdout server:
- `PING` -> `PONG`
- `BEGIN_DAG_TRACE` ... `END_DAG_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_REORDER_TRACE` ... `END_REORDER_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_FUSION_TRACE` ... `END_FUSION_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_PS_COORD_TRACE` ... `END_PS_COORD_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_ISLAND_COMPOSE_TRACE` ... `END_ISLAND_COMPOSE_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_EAGER_FALLBACK_TRACE` ... `END_EAGER_FALLBACK_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_GEOM_ALIGN_TRACE` ... `END_GEOM_ALIGN_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_LOWERING_TRACE` ... `END_LOWERING_TRACE` -> `VALID` / `REJECT <reason>`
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
  let mut mode := 0  -- 0=idle, 1=dag..7=geom, 8=lowering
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
      else if (mode == 5 && trimmed == "END_ISLAND_COMPOSE_TRACE") then
        stdout.putStrLn (runCheck parseIslandComposeTraceV1 validateIslandComposeWithReason buf.toList)
        stdout.flush; mode := 0; buf := #[]
      else if (mode == 6 && trimmed == "END_EAGER_FALLBACK_TRACE") then
        stdout.putStrLn (runCheck parseEagerFallbackTraceV1 validateEagerFallbackWithReason buf.toList)
        stdout.flush; mode := 0; buf := #[]
      else if (mode == 7 && trimmed == "END_GEOM_ALIGN_TRACE") then
        stdout.putStrLn (runCheck parseGeomAlignTraceV1 validateGeomAlignWithReason buf.toList)
        stdout.flush; mode := 0; buf := #[]
      else if (mode == 8 && trimmed == "END_LOWERING_TRACE") then
        stdout.putStrLn (runCheck parseLoweringTraceV1 validateTbdrLoweringWithReason buf.toList)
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
      else if trimmed == "BEGIN_ISLAND_COMPOSE_TRACE" then
        mode := 5; buf := #[]
      else if trimmed == "BEGIN_EAGER_FALLBACK_TRACE" then
        mode := 6; buf := #[]
      else if trimmed == "BEGIN_GEOM_ALIGN_TRACE" then
        mode := 7; buf := #[]
      else if trimmed == "BEGIN_LOWERING_TRACE" then
        mode := 8; buf := #[]
      else
        stdout.putStrLn s!"REJECT unknown command: {sanitizeReason trimmed}"
        stdout.flush
