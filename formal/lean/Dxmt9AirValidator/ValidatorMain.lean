import Dxmt9AirValidator.Parser
import Dxmt9AirValidator.BitcodeVerify

/-!
# Certified AIR Validator — Persistent `TRACE_V1` Server (`dxmt9-shader-air-validator`)

Line-buffered stdin/stdout server:
- `PING` -> `PONG`
- `BEGIN_TRACE` ... `END_TRACE` -> `VALID` or `REJECT <single-line-reason>`
- `QUIT` / EOF -> exit 0
Flushes stdout after every response.
-/

open Dxmt9AirValidator

private def sanitizeReason (msg : String) : String :=
  (msg.replace "\n" " ").replace "\r" " "

private def handleTrace (lines : List String) : String :=
  match parseTraceV1 lines with
  | .error e => s!"REJECT parse: {sanitizeReason e}"
  | .ok tr =>
    match validateIrToAirWithReason tr.mode tr.preIr tr.expIr tr.air tr.witness with
    | .error e => s!"REJECT {sanitizeReason e}"
    | .ok () =>
      match tr.mtlbHex with
      | none => "REJECT mtlb: missing MTLB_HEX binary payload"
      | some hex =>
        match decodeHexBytes hex >>= fun bytes =>
            verifyMetallibMatchesTrace bytes tr.mode tr.expIr tr.air with
        | .ok () => "VALID"
        | .error e => s!"REJECT mtlb: {sanitizeReason e}"

partial def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut inTrace := false
  let mut buf : Array String := #[]
  while true do
    let line ← stdin.getLine
    if line.isEmpty then
      break
    let trimmed := line.trimAscii.toString
    if inTrace then
      if trimmed == "END_TRACE" then
        let reply := handleTrace buf.toList
        stdout.putStrLn reply
        stdout.flush
        inTrace := false
        buf := #[]
      else
        buf := buf.push trimmed
    else
      if trimmed.isEmpty then
        continue
      else if trimmed == "PING" then
        stdout.putStrLn "PONG"
        stdout.flush
      else if trimmed == "QUIT" then
        break
      else if trimmed == "BEGIN_TRACE" then
        inTrace := true
        buf := #[]
      else
        stdout.putStrLn s!"REJECT unknown command: {sanitizeReason trimmed}"
        stdout.flush
