import Dxmt9CrossValidator.ShaderUsageFacts
import Dxmt9D3dbcValidator.Parser
import Dxmt9TbdrValidator.Parser

/-!
# Certified Cross-Domain Parser (`Dxmt9CrossValidator.Parser`)

Parses `CROSS_TRACE_V1` bundles wrapping any subset of existing certified
wire formats (`BEGIN_D3DBC`..`END_D3DBC`, `BEGIN_SERIAL_IR`..`END_SERIAL_IR`,
`BEGIN_ABI`..`END_ABI`, `BEGIN_AIR_TRACE`..`END_AIR_TRACE`, `BEGIN_MSL`..`END_MSL`,
`BEGIN_LOWERING`..`END_LOWERING`, `BEGIN_PS_COORD`..`END_PS_COORD`,
`BEGIN_FUSION`..`END_FUSION`).
-/

namespace Dxmt9CrossValidator

open Dxmt9AirValidator
open Dxmt9MslValidator
open Dxmt9D3dbcValidator
open Dxmt9TbdrValidator

private def splitToks (s : String) : List String :=
  (s.splitOn " ").filter (fun t => !t.isEmpty)

private def parseIntTok (tok : String) : Except String Int :=
  match tok.toInt? with
  | some v => .ok v
  | none => .error s!"expected int, got '{tok}'"

private def collectUntil (endTag : String) (lines : List String) :
    Except String (List String × List String) :=
  let rec go (acc : Array String) : List String → Except String (List String × List String)
    | [] => .error s!"missing {endTag}"
    | ln :: rest =>
      if ln == endTag then .ok (acc.toList, rest)
      else go (acc.push ln) rest
  go #[] lines

private def isValidCrossSectionName (s : String) : Bool :=
  s == "SERIAL_IR" || s == "D3DBC" || s == "OPT_TRACE" || s == "ABI" ||
  s == "AIR_TRACE" || s == "MSL" || s == "LOWERING" || s == "PS_COORD" ||
  s == "FUSION"

def parseCrossTraceV1 (rawLines : List String) : Except String CrossBundle := do
  let lines := rawLines.filter (fun s => !s.trimAscii.toString.isEmpty)
  match lines with
  | "CROSS_TRACE_V1" :: rest0 =>
    let mut b : CrossBundle := {}
    let mut sawRequire := false
    let mut sawUsage := false
    let mut sawTbdrCtx := false
    let mut sawDrawRef := false
    let mut rem := rest0
    while !rem.isEmpty do
      match rem with
      | [] => break
      | ln :: tl =>
        rem := tl
        match splitToks ln with
        | "REQUIRE" :: reqToks =>
          if sawRequire then throw "duplicate REQUIRE line in CROSS_TRACE_V1"
          if reqToks.isEmpty then throw "REQUIRE line must list at least one section"
          for tok in reqToks do
            if !isValidCrossSectionName tok then
              throw s!"unknown section name in REQUIRE: '{tok}'"
          sawRequire := true
          b := { b with requiredSections := reqToks }
        | ["USAGE", isVsTok, sampTok, discTok, wdTok, cwmTok, vsPassTok, fragDepthTok,
           t0, t1, t2, t3, t4, t5, t6, t7, pairCntTok] =>
          if sawUsage then throw "duplicate USAGE line in CROSS_TRACE_V1"
          sawUsage := true
          let isVs ← parseBoolTok isVsTok
          let samplerMask ← parseNatTok sampTok
          let psUsesDiscard ← parseBoolTok discTok
          let psWritesDepth ← parseBoolTok wdTok
          let psWrittenColorMask ← parseNatTok cwmTok
          let vsIsDirectNdcPassThrough ← parseBoolTok vsPassTok
          let fragmentlessDepthOnly ← parseBoolTok fragDepthTok
          let tc : List Int := [
            ← parseIntTok t0, ← parseIntTok t1, ← parseIntTok t2, ← parseIntTok t3,
            ← parseIntTok t4, ← parseIntTok t5, ← parseIntTok t6, ← parseIntTok t7
          ]
          let pc ← parseNatTok pairCntTok
          if pc != 0 then throw "USAGE inline pair count must match trailing tokens"
          b := { b with usageClaim := {
            isVs, samplerMask, psUsesDiscard, psWritesDepth, psWrittenColorMask,
            vsIsDirectNdcPassThrough, vsPassthroughTexcoord := tc,
            fusedTilePairs := [], fragmentlessDepthOnly } }
        | "USAGE" :: isVsTok :: sampTok :: discTok :: wdTok :: cwmTok :: vsPassTok :: fragDepthTok ::
          t0 :: t1 :: t2 :: t3 :: t4 :: t5 :: t6 :: t7 :: pairCntTok :: pToks =>
          if sawUsage then throw "duplicate USAGE line in CROSS_TRACE_V1"
          sawUsage := true
          let isVs ← parseBoolTok isVsTok
          let samplerMask ← parseNatTok sampTok
          let psUsesDiscard ← parseBoolTok discTok
          let psWritesDepth ← parseBoolTok wdTok
          let psWrittenColorMask ← parseNatTok cwmTok
          let vsIsDirectNdcPassThrough ← parseBoolTok vsPassTok
          let fragmentlessDepthOnly ← parseBoolTok fragDepthTok
          let tc : List Int := [
            ← parseIntTok t0, ← parseIntTok t1, ← parseIntTok t2, ← parseIntTok t3,
            ← parseIntTok t4, ← parseIntTok t5, ← parseIntTok t6, ← parseIntTok t7
          ]
          let pc ← parseNatTok pairCntTok
          let fusedTilePairs ← parsePairs pc pToks
          b := { b with usageClaim := {
            isVs, samplerMask, psUsesDiscard, psWritesDepth, psWrittenColorMask,
            vsIsDirectNdcPassThrough, vsPassthroughTexcoord := tc,
            fusedTilePairs, fragmentlessDepthOnly } }
        | "TBDR_CTX" :: cwmTok :: foCTok :: foDTok :: nPhysTok ::
          lp0 :: lp1 :: lp2 :: lp3 :: lp4 :: lp5 :: lp6 :: lp7 ::
          boundMaskTok :: extMaskTok :: hasDsTok :: tpCntTok :: tpToks =>
          if sawTbdrCtx then throw "duplicate TBDR_CTX line in CROSS_TRACE_V1"
          sawTbdrCtx := true
          let colorWriteMask ← parseNatTok cwmTok
          let fullOverColorMask ← parseNatTok foCTok
          let fullOverDepth ← parseBoolTok foDTok
          let physColorCount ← parseNatTok nPhysTok
          let logToPhys : List Nat := [
            ← parseNatTok lp0, ← parseNatTok lp1, ← parseNatTok lp2, ← parseNatTok lp3,
            ← parseNatTok lp4, ← parseNatTok lp5, ← parseNatTok lp6, ← parseNatTok lp7
          ]
          let boundSampledTexMask ← parseNatTok boundMaskTok
          let extSampledMask ← parseNatTok extMaskTok
          let hasDepthOrStencil ← parseBoolTok hasDsTok
          let tpCnt ← parseNatTok tpCntTok
          if tpToks.length != tpCnt then throw "TBDR_CTX tileReadPhys length mismatch"
          let tileReadPhys := (← parseNatArray tpToks).toList
          b := { b with tbdrCtx := {
            colorWriteMask, fullOverColorMask, fullOverDepth, physColorCount,
            logToPhys, tileReadPhys, boundSampledTexMask, extSampledMask, hasDepthOrStencil } }
        | ["DRAW_REF", oidTok, spTok] =>
          if sawDrawRef then throw "duplicate DRAW_REF line in CROSS_TRACE_V1"
          sawDrawRef := true
          b := { b with drawOpId := ← parseOptNatTok oidTok, subpassIdx := ← parseOptNatTok spTok }
        | ["VS_POS_XFORM", kindTok, r0Tok, r1Tok, r2Tok, r3Tok] =>
          let kind ← parseNatTok kindTok
          let r0 ← parseNatTok r0Tok
          let r1 ← parseNatTok r1Tok
          let r2 ← parseNatTok r2Tok
          let r3 ← parseNatTok r3Tok
          b := { b with usageClaim := {
            b.usageClaim with
            vsPosTransformKind := kind
            vsPosConstRegs := [r0, r1, r2, r3] } }
        | ["BEGIN_SERIAL_IR"] =>
          if b.serialIr.isSome then throw "duplicate BEGIN_SERIAL_IR section"
          let (sub, rest') ← collectUntil "END_SERIAL_IR" rem
          let (sIr, tail) ← parseIrModuleLines sub
          if !tail.isEmpty then throw s!"unexpected trailing lines in SERIAL_IR: {tail.length}"
          b := { b with serialIr := some sIr }
          rem := rest'
        | ["BEGIN_D3DBC"] =>
          if b.d3dbcTrace.isSome then throw "duplicate BEGIN_D3DBC section"
          let (sub, rest') ← collectUntil "END_D3DBC" rem
          let dt ← parseLowerTraceV1 sub
          b := { b with d3dbcTrace := some dt }
          rem := rest'
        | ["BEGIN_OPT_TRACE"] =>
          if b.optTrace.isSome then throw "duplicate BEGIN_OPT_TRACE section"
          let (sub, rest') ← collectUntil "END_OPT_TRACE" rem
          let ot ← parseOptTraceV1 sub
          b := { b with optTrace := some ot }
          rem := rest'
        | ["BEGIN_ABI"] =>
          if b.abiTrace.isSome then throw "duplicate BEGIN_ABI section"
          let (sub, rest') ← collectUntil "END_ABI" rem
          let abt ← parseAbiTraceV1 sub
          b := { b with abiTrace := some abt }
          rem := rest'
        | ["BEGIN_AIR_TRACE"] =>
          if b.airTrace.isSome then throw "duplicate BEGIN_AIR_TRACE section"
          let (sub, rest') ← collectUntil "END_AIR_TRACE" rem
          let at' ← parseTraceV1 sub
          b := { b with airTrace := some at' }
          rem := rest'
        | ["BEGIN_MSL"] =>
          if b.mslTrace.isSome then throw "duplicate BEGIN_MSL section"
          let (sub, rest') ← collectUntil "END_MSL" rem
          let mt ← parseMslTraceV1 sub
          b := { b with mslTrace := some mt }
          rem := rest'
        | ["BEGIN_LOWERING"] =>
          if b.loweringTrace.isSome then throw "duplicate BEGIN_LOWERING section"
          let (sub, rest') ← collectUntil "END_LOWERING" rem
          let lt ← parseLoweringTraceV1 sub
          b := { b with loweringTrace := some lt }
          rem := rest'
        | ["BEGIN_PS_COORD"] =>
          if b.psCoordTrace.isSome then throw "duplicate BEGIN_PS_COORD section"
          let (sub, rest') ← collectUntil "END_PS_COORD" rem
          let pct ← parsePsCoordTraceV1 sub
          b := { b with psCoordTrace := some pct }
          rem := rest'
        | ["BEGIN_FUSION"] =>
          if b.fusionTrace.isSome then throw "duplicate BEGIN_FUSION section"
          let (sub, rest') ← collectUntil "END_FUSION" rem
          let ft ← parseFusionTraceV1 sub
          b := { b with fusionTrace := some ft }
          rem := rest'
        | other => throw s!"invalid CROSS_TRACE_V1 line: {other}"
    if !sawRequire then throw "missing REQUIRE header line in CROSS_TRACE_V1"
    if !sawUsage then throw "missing USAGE header line in CROSS_TRACE_V1"
    if !sawTbdrCtx then throw "missing TBDR_CTX header line in CROSS_TRACE_V1"
    let hasShader :=
      b.serialIr.isSome || b.d3dbcTrace.isSome || b.optTrace.isSome ||
      b.abiTrace.isSome || b.airTrace.isSome || b.mslTrace.isSome
    if !hasShader then throw "CROSS_TRACE_V1 requires at least one shader section"
    if b.drawOpId.isSome && b.loweringTrace.isNone then
      throw "DRAW_REF requires BEGIN_LOWERING section"
    return b
  | _ => throw "expected CROSS_TRACE_V1 header"

end Dxmt9CrossValidator