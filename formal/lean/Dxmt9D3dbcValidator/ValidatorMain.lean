import Dxmt9D3dbcValidator.Parser

/-!
# Certified D3DBC Front-End Validator — Persistent Server (`dxmt9-shader-d3dbc-validator`)

Line-buffered stdin/stdout server:
- `PING` -> `PONG`
- `BEGIN_LOWER_TRACE` ... `END_LOWER_TRACE` -> `VALID` / `REJECT <reason>`
- `QUIT` / EOF -> exit 0
-/

open Dxmt9D3dbcValidator

private def sanitizeReason (msg : String) : String :=
  (msg.replace "\n" " ").replace "\r" " "

private def handleLower (lines : List String) : String :=
  match parseLowerTraceV1 lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok tr =>
    match validateD3dbcToIrWithReason tr with
    | .ok () => "VALID"
    | .error e => s!"REJECT {sanitizeReason e}"

partial def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut reading := false
  let mut buf : Array String := #[]
  while true do
    let line ← stdin.getLine
    if line.isEmpty then
      break
    let trimmed := line.trimAscii.toString
    if reading then
      if trimmed == "END_LOWER_TRACE" then
        stdout.putStrLn (handleLower buf.toList)
        stdout.flush
        reading := false; buf := #[]
      else
        buf := buf.push trimmed
    else
      if trimmed.isEmpty then continue
      else if trimmed == "PING" then
        stdout.putStrLn "PONG"; stdout.flush
      else if trimmed == "QUIT" then
        break
      else if trimmed == "BEGIN_LOWER_TRACE" then
        reading := true; buf := #[]
      else
        stdout.putStrLn s!"REJECT unknown command: {sanitizeReason trimmed}"
        stdout.flush
