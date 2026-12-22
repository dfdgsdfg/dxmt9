import Dxmt9CrossValidator.Parser

/-!
# Certified Shader ↔ TBDR Cross-Validator — Persistent Server (`dxmt9-cross-validator`)

Line-buffered stdin/stdout server:
- `PING` -> `PONG`
- `BEGIN_CROSS_TRACE` ... `END_CROSS_TRACE` -> `VALID` / `REJECT <reason>`
- `QUIT` / EOF -> exit 0
-/

open Dxmt9CrossValidator

private def sanitizeReason (msg : String) : String :=
  (msg.replace "\n" " ").replace "\r" " "

private def handleCross (lines : List String) : String :=
  match parseCrossTraceV1 lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok bundle =>
    match validateCrossBundleWithReason bundle with
    | .ok () => "VALID"
    | .error e => s!"REJECT {sanitizeReason e}"

partial def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut inCross := false
  let mut buf : Array String := #[]
  while true do
    let line ← stdin.getLine
    if line.isEmpty then
      break
    let trimmed := line.trimAscii.toString
    if inCross then
      if trimmed == "END_CROSS_TRACE" then
        stdout.putStrLn (handleCross buf.toList)
        stdout.flush
        inCross := false
        buf := #[]
      else
        buf := buf.push trimmed
    else
      if trimmed.isEmpty then continue
      else if trimmed == "PING" then
        stdout.putStrLn "PONG"; stdout.flush
      else if trimmed == "QUIT" then
        break
      else if trimmed == "BEGIN_CROSS_TRACE" then
        inCross := true; buf := #[]
      else
        stdout.putStrLn s!"REJECT unknown command: {sanitizeReason trimmed}"
        stdout.flush