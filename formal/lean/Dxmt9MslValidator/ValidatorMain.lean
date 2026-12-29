import Dxmt9MslValidator.Parser

/-!
# Certified MSL & SSA Front-End Validator — Persistent Server (`dxmt9-shader-msl-validator`)

Line-buffered stdin/stdout server serving all three protocols:
- `PING` -> `PONG`
- `BEGIN_OPT_TRACE` ... `END_OPT_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_ABI_TRACE` ... `END_ABI_TRACE` -> `VALID` / `REJECT <reason>`
- `BEGIN_MSL_TRACE` ... `END_MSL_TRACE` -> `VALID` / `REJECT <reason>`
- `QUIT` / EOF -> exit 0
-/

open Dxmt9MslValidator

private def sanitizeReason (msg : String) : String :=
  (msg.replace "\n" " ").replace "\r" " "

private def handleOpt (lines : List String) : String :=
  match parseOptTraceV1 lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok tr =>
    match validateIrOptWithReason tr.mode tr.preIr tr.postIr tr.witness with
    | .ok () => "VALID"
    | .error e => s!"REJECT {sanitizeReason e}"

private def handleAbi (lines : List String) : String :=
  match parseAbiTraceV1 lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok tr =>
    match validateRuntimeAbiWithReason tr.mode tr.cfg tr.preIr tr.midIr tr.postIr
            tr.abi tr.abiWitness tr.optWitness with
    | .ok () => "VALID"
    | .error e => s!"REJECT {sanitizeReason e}"

private def handleMsl (lines : List String) : String :=
  match parseMslTraceV1 lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok tr =>
    match validateIrToMslWithReason tr.mode tr.ir tr.prog with
    | .ok () => "VALID"
    | .error e => s!"REJECT {sanitizeReason e}"

private def handlePp (lines : List String) : String :=
  match parsePpTraceV1 lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok tr =>
    match validatePpNarrowWithReason tr.mode tr.preIr tr.postIr tr.witness with
    | .ok () => "VALID"
    | .error e => s!"REJECT {sanitizeReason e}"

private inductive ReadMode where
  | idle
  | opt
  | abi
  | msl
  | pp
  deriving BEq

partial def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut mode := ReadMode.idle
  let mut buf : Array String := #[]
  while true do
    let line ← stdin.getLine
    if line.isEmpty then
      break
    let trimmed := line.trimAscii.toString
    match mode with
    | .opt =>
      if trimmed == "END_OPT_TRACE" then
        stdout.putStrLn (handleOpt buf.toList)
        stdout.flush
        mode := .idle; buf := #[]
      else buf := buf.push trimmed
    | .abi =>
      if trimmed == "END_ABI_TRACE" then
        stdout.putStrLn (handleAbi buf.toList)
        stdout.flush
        mode := .idle; buf := #[]
      else buf := buf.push trimmed
    | .msl =>
      if trimmed == "END_MSL_TRACE" then
        stdout.putStrLn (handleMsl buf.toList)
        stdout.flush
        mode := .idle; buf := #[]
      else buf := buf.push trimmed
    | .pp =>
      if trimmed == "END_PP_TRACE" then
        stdout.putStrLn (handlePp buf.toList)
        stdout.flush
        mode := .idle; buf := #[]
      else buf := buf.push trimmed
    | .idle =>
      if trimmed.isEmpty then continue
      else if trimmed == "PING" then
        stdout.putStrLn "PONG"; stdout.flush
      else if trimmed == "QUIT" then
        break
      else if trimmed == "BEGIN_OPT_TRACE" then
        mode := .opt; buf := #[]
      else if trimmed == "BEGIN_ABI_TRACE" then
        mode := .abi; buf := #[]
      else if trimmed == "BEGIN_MSL_TRACE" then
        mode := .msl; buf := #[]
      else if trimmed == "BEGIN_PP_TRACE" then
        mode := .pp; buf := #[]
      else
        stdout.putStrLn s!"REJECT unknown command: {sanitizeReason trimmed}"
        stdout.flush
