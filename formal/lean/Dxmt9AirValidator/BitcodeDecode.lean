/-!
# Certified Direct AIR — Pure Lean 4 MTLB Container, SHA-256 & LLVM 3.2 Bitcode Decoder

Decodes the binary `.metallib` bytes produced by `dxmt9::air::AirLlvmBuilder::emitBitcode`
and `dxmt9::air::buildMetallibContainer` (`src/dxmt9/shader/dxmt9_air_bitcode_writer.cpp`
and `dxmt9_shader_air_builder.cpp`) purely in `Init`/`Std` without external FFI.
-/

namespace Dxmt9AirValidator

-- ============================================================================
-- 1. Hex & Little-Endian Byte Decoding (Bounds-Checked, Zero Panics)
-- ============================================================================

private def hexDigitVal? (c : Char) : Option Nat :=
  if '0' ≤ c && c ≤ '9' then some (c.toNat - '0'.toNat)
  else if 'a' ≤ c && c ≤ 'f' then some (c.toNat - 'a'.toNat + 10)
  else if 'A' ≤ c && c ≤ 'F' then some (c.toNat - 'A'.toNat + 10)
  else none

def decodeHexBytes (hex : String) : Except String ByteArray :=
  let cs := hex.toList
  if cs.length % 2 != 0 then
    .error s!"MTLB_HEX odd length ({cs.length})"
  else
    let rec go : List Char → ByteArray → Except String ByteArray
      | [], acc => .ok acc
      | hi :: lo :: rest, acc =>
        match hexDigitVal? hi, hexDigitVal? lo with
        | some h, some l => go rest (acc.push (UInt8.ofNat (h * 16 + l)))
        | _, _ => .error "MTLB_HEX invalid hex digit"
      | [_], _ => .error "MTLB_HEX odd length"
    go cs (ByteArray.emptyWithCapacity (cs.length / 2))

private def byteAtD (bs : ByteArray) (off : Nat) : Nat :=
  (bs.data.getD off 0).toNat

def readU8 (bs : ByteArray) (off : Nat) : Except String Nat :=
  if off < bs.data.size then .ok (byteAtD bs off)
  else .error s!"bitcode readU8 OOB at {off} (size={bs.data.size})"

def readU16Le (bs : ByteArray) (off : Nat) : Except String Nat :=
  if off + 2 ≤ bs.size then
    let b0 := byteAtD bs off
    let b1 := byteAtD bs (off + 1)
    .ok (b0 ||| (b1 <<< 8))
  else .error s!"bitcode readU16Le OOB at {off} (size={bs.size})"

def readU32Le (bs : ByteArray) (off : Nat) : Except String Nat :=
  if off + 4 ≤ bs.size then
    let b0 := byteAtD bs off
    let b1 := byteAtD bs (off + 1)
    let b2 := byteAtD bs (off + 2)
    let b3 := byteAtD bs (off + 3)
    .ok (b0 ||| (b1 <<< 8) ||| (b2 <<< 16) ||| (b3 <<< 24))
  else .error s!"bitcode readU32Le OOB at {off} (size={bs.size})"

def readU64Le (bs : ByteArray) (off : Nat) : Except String Nat :=
  if off + 8 ≤ bs.size then do
    let lo ← readU32Le bs off
    let hi ← readU32Le bs (off + 4)
    .ok (lo ||| (hi <<< 32))
  else .error s!"bitcode readU64Le OOB at {off} (size={bs.size})"

def readAscii (bs : ByteArray) (off len : Nat) : Except String String :=
  if off + len ≤ bs.data.size then
    .ok (String.ofList ((List.range len).map fun i => Char.ofNat (byteAtD bs (off + i))))
  else .error s!"bitcode readAscii OOB at {off}+{len} (size={bs.data.size})"

def readCString (bs : ByteArray) (off limit : Nat) : Except String (String × Nat) :=
  if off ≥ limit || limit > bs.size then
    .error s!"bitcode readCString OOB at {off} (limit={limit})"
  else
    let rec go (i : Nat) (acc : List Char) : Except String (String × Nat) :=
      if i ≥ limit then .error "bitcode unterminated C string"
      else
        let b := byteAtD bs i
        if b == 0 then .ok (String.ofList acc.reverse, i + 1)
        else go (i + 1) (Char.ofNat b :: acc)
    termination_by limit - i
    go off []

private def allZeroBytes (bs : ByteArray) (off stop : Nat) : Bool :=
  let rec go (i : Nat) : Bool :=
    if i ≥ stop then true
    else if byteAtD bs i != 0 then false
    else go (i + 1)
  termination_by stop - i
  go off

-- ============================================================================
-- 2. Pure Lean 4 SHA-256 (FIPS 180-4, matching `dxmt9::air::sha256`)
-- ============================================================================

private def sha256K : Array UInt32 := #[
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
]

private def rotr32 (x : UInt32) (n : UInt32) : UInt32 :=
  (x >>> n) ||| (x <<< (32 - n))

private def padSha256 (data : ByteArray) : ByteArray :=
  let bitLen := data.size * 8
  let withOne := data.push 0x80
  let rem := withOne.size % 64
  let zeros := if rem ≤ 56 then 56 - rem else 120 - rem
  let withZeros := (List.range zeros).foldl (fun acc _ => acc.push 0) withOne
  let b7 := UInt8.ofNat ((bitLen >>> 56) &&& 0xff)
  let b6 := UInt8.ofNat ((bitLen >>> 48) &&& 0xff)
  let b5 := UInt8.ofNat ((bitLen >>> 40) &&& 0xff)
  let b4 := UInt8.ofNat ((bitLen >>> 32) &&& 0xff)
  let b3 := UInt8.ofNat ((bitLen >>> 24) &&& 0xff)
  let b2 := UInt8.ofNat ((bitLen >>> 16) &&& 0xff)
  let b1 := UInt8.ofNat ((bitLen >>> 8) &&& 0xff)
  let b0 := UInt8.ofNat (bitLen &&& 0xff)
  (((((((withZeros.push b7).push b6).push b5).push b4).push b3).push b2).push b1).push b0

private def sha256Words (padded : ByteArray) (offset : Nat) : Array UInt32 :=
  let init := (List.range 16).foldl (fun (acc : Array UInt32) i =>
    let idx := offset + i * 4
    let w := (UInt32.ofNat (byteAtD padded idx) <<< 24) |||
             (UInt32.ofNat (byteAtD padded (idx + 1)) <<< 16) |||
             (UInt32.ofNat (byteAtD padded (idx + 2)) <<< 8) |||
             UInt32.ofNat (byteAtD padded (idx + 3))
    acc.push w) (Array.emptyWithCapacity 64)
  (List.range 48).foldl (fun (w : Array UInt32) k =>
    let i := k + 16
    let wm15 := w.getD (i - 15) 0
    let wm2 := w.getD (i - 2) 0
    let s0 := rotr32 wm15 7 ^^^ rotr32 wm15 18 ^^^ (wm15 >>> 3)
    let s1 := rotr32 wm2 17 ^^^ rotr32 wm2 19 ^^^ (wm2 >>> 10)
    w.push (w.getD (i - 16) 0 + s0 + w.getD (i - 7) 0 + s1)) init

private def sha256Compress (h : Array UInt32) (w : Array UInt32) : Array UInt32 :=
  let init := (h.getD 0 0, h.getD 1 0, h.getD 2 0, h.getD 3 0,
               h.getD 4 0, h.getD 5 0, h.getD 6 0, h.getD 7 0)
  let (a, b, c, d, e, f, g, hh) := (List.range 64).foldl (fun (s : _ × _ × _ × _ × _ × _ × _ × _) i =>
    let (a, b, c, d, e, f, g, hh) := s
    let s1 := rotr32 e 6 ^^^ rotr32 e 11 ^^^ rotr32 e 25
    let ch := (e &&& f) ^^^ ((~~~e) &&& g)
    let temp1 := hh + s1 + ch + sha256K.getD i 0 + w.getD i 0
    let s0 := rotr32 a 2 ^^^ rotr32 a 13 ^^^ rotr32 a 22
    let maj := (a &&& b) ^^^ (a &&& c) ^^^ (b &&& c)
    let temp2 := s0 + maj
    (temp1 + temp2, a, b, c, d + temp1, e, f, g)) init
  #[h.getD 0 0 + a, h.getD 1 0 + b, h.getD 2 0 + c, h.getD 3 0 + d,
    h.getD 4 0 + e, h.getD 5 0 + f, h.getD 6 0 + g, h.getD 7 0 + hh]

def sha256 (data : ByteArray) : ByteArray :=
  let padded := padSha256 data
  let nBlocks := padded.size / 64
  let h0 : Array UInt32 := #[
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
  ]
  let hFinal := (List.range nBlocks).foldl (fun h bi =>
    sha256Compress h (sha256Words padded (bi * 64))) h0
  hFinal.foldl (fun out word =>
    let v := word.toNat
    let o1 := out.push (UInt8.ofNat ((v >>> 24) &&& 0xff))
    let o2 := o1.push (UInt8.ofNat ((v >>> 16) &&& 0xff))
    let o3 := o2.push (UInt8.ofNat ((v >>> 8) &&& 0xff))
    o3.push (UInt8.ofNat (v &&& 0xff))) (ByteArray.emptyWithCapacity 32)

-- ============================================================================
-- 3. MTLB Container Decoder (Full Metadata: OFFT/VERS/VATT/VATY/CNST/Private)
-- ============================================================================

structure DecodedMetallibAttr where
  name : String
  location : Nat
  active : Bool
  typeCode : Nat
  deriving DecidableEq, Repr

structure DecodedMetallibFuncConst where
  name : String
  dataType : Nat
  index : Nat
  active : Nat
  deriving DecidableEq, Repr

structure DecodedMetallibFn where
  name : String
  stage : Nat -- 0=Vertex, 1=Fragment
  hash : ByteArray
  mdSize : Nat
  pubMetaOff : Nat := 0
  privMetaOff : Nat := 0
  bcMetaOff : Nat := 0
  airMajor : Nat := 2
  airMinor : Nat := 6
  metalMajor : Nat := 3
  metalMinor : Nat := 1
  vertexAttrs : List DecodedMetallibAttr := []
  funcConsts : List DecodedMetallibFuncConst := []
  deriving DecidableEq

structure DecodedMetallib where
  functions : List DecodedMetallibFn
  paddedBitcode : ByteArray
  rawBitcode : ByteArray
  deriving DecidableEq

private def parseOneFnEntry (bs : ByteArray) (startOff limit : Nat) :
    Except String (DecodedMetallibFn × Nat) := do
  let mut off := startOff
  let mut name : Option String := none
  let mut stage : Option Nat := none
  let mut hash : Option ByteArray := none
  let mut mdSize : Option Nat := none
  let mut offts : Option (Nat × Nat × Nat) := none
  let mut vers : Option (Nat × Nat × Nat × Nat) := none
  let mut done := false
  let mut fuel := limit - startOff + 1
  while !done do
    match fuel with
    | 0 => throw "MTLB function entry loop fuel exhausted"
    | f + 1 =>
      fuel := f
      if off + 4 > limit then
        throw "MTLB function entry tag exceeds funcList end"
      let tag ← readAscii bs off 4
      off := off + 4
      if tag == "ENDT" then
        done := true
      else
        if off + 2 > limit then
          throw s!"MTLB tag '{tag}' length field exceeds funcList end"
        let len ← readU16Le bs off
        off := off + 2
        if off + len > limit then
          throw s!"MTLB tag '{tag}' exceeds funcList end"
        if tag == "NAME" then
          if name.isSome then throw "MTLB duplicate NAME tag"
          let (nm, cstrEnd) ← readCString bs off (off + len)
          if cstrEnd != off + len then throw "MTLB NAME has trailing bytes"
          name := some nm
        else if tag == "TYPE" then
          if stage.isSome then throw "MTLB duplicate TYPE tag"
          if len != 1 then throw "MTLB TYPE len != 1"
          stage := some (← readU8 bs off)
        else if tag == "HASH" then
          if hash.isSome then throw "MTLB duplicate HASH tag"
          if len != 32 then throw "MTLB HASH len != 32"
          hash := some (bs.extract off (off + 32))
        else if tag == "MDSZ" then
          if mdSize.isSome then throw "MTLB duplicate MDSZ tag"
          if len != 8 then throw "MTLB MDSZ len != 8"
          mdSize := some (← readU64Le bs off)
        else if tag == "OFFT" then
          if offts.isSome then throw "MTLB duplicate OFFT tag"
          if len != 24 then throw "MTLB OFFT len != 24"
          let pOff ← readU64Le bs off
          let rOff ← readU64Le bs (off + 8)
          let bOff ← readU64Le bs (off + 16)
          offts := some (pOff, rOff, bOff)
        else if tag == "VERS" then
          if vers.isSome then throw "MTLB duplicate VERS tag"
          if len != 8 then throw "MTLB VERS len != 8"
          let aMaj ← readU16Le bs off
          let aMin ← readU16Le bs (off + 2)
          let mMaj ← readU16Le bs (off + 4)
          let mMin ← readU16Le bs (off + 6)
          vers := some (aMaj, aMin, mMaj, mMin)
        else
          throw s!"MTLB unknown function entry tag '{tag}'"
        off := off + len
  match name, stage, hash, mdSize, offts, vers with
  | some nm, some st, some h, some sz, some (pOff, rOff, bOff), some (aMaj, aMin, mMaj, mMin) =>
    return ({
      name := nm, stage := st, hash := h, mdSize := sz,
      pubMetaOff := pOff, privMetaOff := rOff, bcMetaOff := bOff,
      airMajor := aMaj, airMinor := aMin, metalMajor := mMaj, metalMinor := mMin
    }, off)
  | _, _, _, _, _, _ =>
    throw "MTLB function entry missing required NAME/TYPE/HASH/MDSZ/OFFT/VERS tag"

private def parseFnPublicMeta (bs : ByteArray) (secOff secLimit : Nat) :
    Except String (List DecodedMetallibAttr × List DecodedMetallibFuncConst × Nat) := do
  if secOff + 8 > secLimit || secLimit > bs.size then
    throw "MTLB public metadata section truncated"
  let secSize ← readU32Le bs secOff
  if secSize < 8 || secOff + secSize > secLimit then
    throw s!"MTLB public metadata section size invalid ({secSize})"
  let secEnd := secOff + secSize
  let mut off := secOff + 4
  let mut vatt : Option (List (String × Nat × Bool)) := none
  let mut vaty : Option (List Nat) := none
  let mut cnst : Option (List DecodedMetallibFuncConst) := none
  let mut done := false
  let mut fuel := secEnd - off + 1
  while !done do
    match fuel with
    | 0 => throw "MTLB publicMeta loop fuel exhausted"
    | f + 1 =>
      fuel := f
      if off + 4 > secEnd then throw "MTLB publicMeta tag exceeds section end"
      let tag ← readAscii bs off 4
      off := off + 4
      if tag == "ENDT" then
        done := true
      else
        if off + 2 > secEnd then throw s!"MTLB publicMeta tag '{tag}' len exceeds end"
        let payloadLen ← readU16Le bs off
        off := off + 2
        let tagEnd := off + payloadLen
        if tagEnd > secEnd then throw s!"MTLB publicMeta tag '{tag}' exceeds end"
        if tag == "VATT" then
          if vatt.isSome then throw "MTLB duplicate VATT tag"
          if payloadLen < 2 then throw "MTLB VATT len < 2"
          let count ← readU16Le bs off
          let mut cur := off + 2
          let mut entries : List (String × Nat × Bool) := []
          for _ in List.range count do
            let (nm, nextCur) ← readCString bs cur tagEnd
            if nextCur + 2 > tagEnd then throw "MTLB VATT entry exceeds tag end"
            let packed ← readU16Le bs nextCur
            let loc := packed &&& 0x7fff
            let active := (packed &&& 0x8000) != 0
            entries := entries ++ [(nm, loc, active)]
            cur := nextCur + 2
          if cur != tagEnd then throw "MTLB VATT has trailing bytes"
          vatt := some entries
        else if tag == "VATY" then
          if vaty.isSome then throw "MTLB duplicate VATY tag"
          if payloadLen < 2 then throw "MTLB VATY len < 2"
          let count ← readU16Le bs off
          if payloadLen != 2 + count then throw "MTLB VATY length mismatch"
          let mut cur := off + 2
          let mut codes : List Nat := []
          for _ in List.range count do
            codes := codes ++ [← readU8 bs cur]
            cur := cur + 1
          if cur != tagEnd then throw "MTLB VATY trailing bytes"
          vaty := some codes
        else if tag == "CNST" then
          if cnst.isSome then throw "MTLB duplicate CNST tag"
          if payloadLen < 2 then throw "MTLB CNST len < 2"
          let count ← readU16Le bs off
          let mut cur := off + 2
          let mut entries : List DecodedMetallibFuncConst := []
          for _ in List.range count do
            let (nm, nextCur) ← readCString bs cur tagEnd
            if nextCur + 4 > tagEnd then throw "MTLB CNST entry exceeds tag end"
            let dataType ← readU8 bs nextCur
            let index ← readU16Le bs (nextCur + 1)
            let active ← readU8 bs (nextCur + 3)
            entries := entries ++ [{ name := nm, dataType, index, active }]
            cur := nextCur + 4
          if cur != tagEnd then throw "MTLB CNST has trailing bytes"
          cnst := some entries
        else
          throw s!"MTLB unknown publicMeta tag '{tag}'"
        off := tagEnd
  if off != secEnd then throw "MTLB publicMeta trailing bytes after ENDT"
  let attrs ← match vatt, vaty with
    | none, none => pure []
    | some vattList, some vatyList =>
      if vattList.length != vatyList.length then
        throw s!"MTLB VATT/VATY count mismatch ({vattList.length} != {vatyList.length})"
      else
        pure ((vattList.zip vatyList).map fun ((nm, loc, act), tc) =>
          { name := nm, location := loc, active := act, typeCode := tc })
    | _, _ => throw "MTLB mismatched presence of VATT and VATY tags"
  return (attrs, cnst.getD [], off)

private def parseFnPrivateMeta (bs : ByteArray) (secOff secLimit : Nat) : Except String Nat := do
  if secOff + 8 > secLimit || secLimit > bs.size then
    throw "MTLB private metadata section truncated"
  let secSize ← readU32Le bs secOff
  if secSize != 8 then throw s!"MTLB private metadata unexpected size {secSize}"
  let tag ← readAscii bs (secOff + 4) 4
  if tag != "ENDT" then throw s!"MTLB private metadata missing ENDT (got '{tag}')"
  return secOff + 8

private def parseMetallibContainerBody (bs : ByteArray) : Except String DecodedMetallib := do
  let platform ← readU16Le bs 4
  let verMaj ← readU16Le bs 6
  let verMin ← readU16Le bs 8
  let fileType ← readU8 bs 10
  let os ← readU8 bs 11
  let osMaj ← readU16Le bs 12
  let osMin ← readU16Le bs 14
  if platform != 0x8001 || verMaj != 2 || verMin != 7 || fileType != 0 ||
     os != 0x81 || osMaj != 14 || osMin != 4 then
    throw "MTLB header version/platform mismatch"
  let fileSize ← readU64Le bs 16
  let funcListOff ← readU64Le bs 24
  let funcListSize ← readU64Le bs 32
  let pubMetaOff ← readU64Le bs 40
  let pubMetaSize ← readU64Le bs 48
  let privMetaOff ← readU64Le bs 56
  let privMetaSize ← readU64Le bs 64
  let bitcodeOff ← readU64Le bs 72
  let bitcodeSize ← readU64Le bs 80
  if fileSize != bs.size then throw s!"MTLB fileSize mismatch ({fileSize} != {bs.size})"
  if funcListOff != 88 then throw s!"MTLB unexpected funcListOff {funcListOff}"
  if funcListOff + 4 + funcListSize + 4 > bs.size then
    throw "MTLB funcList out of bounds"
  let flEnd := funcListOff + 4 + funcListSize
  if pubMetaOff != flEnd + 4 then throw "MTLB pubMetaOff not contiguous after funcList ENDT"
  if pubMetaOff + pubMetaSize > bs.size then throw "MTLB pubMeta out of bounds"
  if privMetaOff != pubMetaOff + pubMetaSize then throw "MTLB privMetaOff not contiguous"
  if privMetaOff + privMetaSize > bs.size then throw "MTLB privMeta out of bounds"
  let rawBcOff := privMetaOff + privMetaSize
  let bcPad := (16 - (rawBcOff % 16)) % 16
  if bitcodeOff != rawBcOff + bcPad then throw "MTLB bitcodeOff alignment gap mismatch"
  if !allZeroBytes bs rawBcOff bitcodeOff then throw "MTLB nonzero padding before bitcode"
  if bitcodeOff + bitcodeSize != bs.size || bitcodeOff % 16 != 0 || bitcodeSize % 16 != 0 then
    throw "MTLB bitcode section bounds or alignment invalid"
  let paddedBitcode := bs.extract bitcodeOff (bitcodeOff + bitcodeSize)
  let actualHash := sha256 paddedBitcode
  let fnCount ← readU32Le bs funcListOff
  if fnCount != 1 then throw s!"MTLB expected exactly 1 function entry, got {fnCount}"
  let declaredFlSize ← readU32Le bs (funcListOff + 4)
  if declaredFlSize != funcListSize then throw "MTLB funcListSize mismatch"
  let (fn0, nextOff) ← parseOneFnEntry bs (funcListOff + 8) flEnd
  if nextOff != flEnd then throw "MTLB trailing unparsed bytes inside funcList"
  let trailEnd ← readAscii bs flEnd 4
  if trailEnd != "ENDT" then throw "MTLB missing trailing ENDT"
  if fn0.mdSize != bitcodeSize then throw s!"MTLB MDSZ mismatch ({fn0.mdSize} != {bitcodeSize})"
  if fn0.hash != actualHash then throw s!"MTLB SHA-256 hash mismatch for '{fn0.name}'"
  if fn0.pubMetaOff != 0 || fn0.privMetaOff != 0 || fn0.bcMetaOff != 0 then
    throw s!"MTLB OFFT non-zero for single-entry library"
  if fn0.airMajor != 2 || fn0.airMinor != 6 || fn0.metalMajor != 3 || fn0.metalMinor != 1 then
    throw s!"MTLB VERS mismatch ({fn0.airMajor}.{fn0.airMinor}/{fn0.metalMajor}.{fn0.metalMinor})"
  let (attrs, fcs, pubEnd) ← parseFnPublicMeta bs pubMetaOff (pubMetaOff + pubMetaSize)
  if pubEnd != pubMetaOff + pubMetaSize then throw "MTLB publicMeta trailing bytes"
  let privEnd ← parseFnPrivateMeta bs privMetaOff (privMetaOff + privMetaSize)
  if privEnd != privMetaOff + privMetaSize then throw "MTLB privateMeta trailing bytes"
  let fn := { fn0 with vertexAttrs := attrs, funcConsts := fcs }
  -- Validate 20-byte LLVM bitcode wrapper inside paddedBitcode.
  if paddedBitcode.size < 24 then throw "MTLB bitcode wrapper truncated"
  let wrapMagic ← readU32Le paddedBitcode 0
  let wrapVer ← readU32Le paddedBitcode 4
  let wrapOff ← readU32Le paddedBitcode 8
  let rawBcSize ← readU32Le paddedBitcode 12
  let wrapCpu ← readU32Le paddedBitcode 16
  if wrapMagic != 0x0b17c0de || wrapVer != 0 || wrapOff != 20 || wrapCpu != 0xffffffff then
    throw "MTLB invalid LLVM bitcode wrapper header"
  if rawBcSize == 0 || 20 + rawBcSize > paddedBitcode.size then
    throw "MTLB raw bitcode size invalid"
  if paddedBitcode.size - (20 + rawBcSize) ≥ 16 then
    throw "MTLB excessive padding after raw bitcode"
  if !allZeroBytes paddedBitcode (20 + rawBcSize) paddedBitcode.size then
    throw "MTLB nonzero trailing bytes after raw bitcode"
  let rawBitcode := paddedBitcode.extract 20 (20 + rawBcSize)
  return { functions := [fn], paddedBitcode, rawBitcode }

def parseMetallibContainer (bs : ByteArray) : Except String DecodedMetallib :=
  if bs.data.size < 88 then .error s!"MTLB too small ({bs.data.size} < 88)"
  else match readAscii bs 0 4 with
    | .error e => .error e
    | .ok magic =>
      if magic != "MTLB" then .error s!"MTLB bad magic '{magic}'"
      else parseMetallibContainerBody bs

-- ============================================================================
-- 4. ZigZag & Relative Value ID Codec + Core-Only Round-Trip Theorems
-- ============================================================================

def encodeZigZag (z : Int) : Nat :=
  if z ≥ 0 then z.toNat <<< 1
  else ((-z).toNat <<< 1) ||| 1

def decodeZigZag (u : Nat) : Int :=
  if u % 2 == 0 then Int.ofNat (u / 2)
  else -Int.ofNat (u / 2)

def intToU32 (z : Int) : UInt32 :=
  if z ≥ 0 then UInt32.ofNat z.toNat
  else 0 - UInt32.ofNat (-z).toNat

theorem zigzag_roundtrip (z : Int) : decodeZigZag (encodeZigZag z) = z := by
  unfold decodeZigZag encodeZigZag
  by_cases h : z ≥ 0
  · simp only [h, ↓reduceIte, Nat.shiftLeft_eq, Nat.pow_one]
    have hm : (z.toNat * 2) % 2 = 0 := by omega
    simp only [hm, beq_self_eq_true, ↓reduceIte, Nat.mul_div_cancel _ (by decide : 0 < 2)]
    exact Int.toNat_of_nonneg h
  · simp only [h, ↓reduceIte, Nat.shiftLeft_eq, Nat.pow_one]
    have hOr : ((-z).toNat * 2 ||| 1) = (-z).toNat * 2 + 1 := by
      apply Nat.eq_of_testBit_eq
      intro k
      rw [Nat.testBit_or, Nat.mul_comm (-z).toNat 2]
      cases k with
      | zero => simp [Nat.testBit_zero]
      | succ k' =>
        simp [Nat.testBit_succ, Nat.mul_add_div (by decide : 0 < 2)]
    rw [hOr]
    have hm : ((-z).toNat * 2 + 1) % 2 = 1 := by omega
    have hne : (((-z).toNat * 2 + 1) % 2 == 0) = false := by simp [hm]
    simp only [hne, Bool.false_eq_true, ↓reduceIte]
    have hEq : (((-z).toNat * 2 + 1) : Nat) / 2 = (-z).toNat := by omega
    rw [hEq]
    have hPos : -z ≥ 0 := by omega
    have hToNat : Int.ofNat (-z).toNat = -z := Int.toNat_of_nonneg hPos
    rw [hToNat, Int.neg_neg]

theorem relValId_roundtrip (nextVal absVal : Nat) (h : absVal ≤ nextVal) :
    nextVal - (nextVal - absVal) = absVal := by
  omega

-- ============================================================================
-- 5. LLVM 3.2 Bitstream Reader & Module Decoder
-- ============================================================================

private structure BitCursor where
  bytes : ByteArray
  bitPos : Nat := 0

private def BitCursor.totalBits (c : BitCursor) : Nat := c.bytes.size * 8

private def BitCursor.readFixed (c : BitCursor) (width : Nat) : Except String (Nat × BitCursor) :=
  if width == 0 then .ok (0, c)
  else if c.bitPos + width > c.totalBits then
    .error s!"bitstream EOF at bit {c.bitPos}+{width} (total={c.totalBits})"
  else
    let rec go (k : Nat) (pos : Nat) (acc : Nat) : Nat :=
      if k < width then
        let byteIdx := pos / 8
        let bitIdx := pos % 8
        let bit := ((byteAtD c.bytes byteIdx) >>> bitIdx) &&& 1
        go (k + 1) (pos + 1) (acc ||| (bit <<< k))
      else acc
    .ok (go 0 c.bitPos 0, { c with bitPos := c.bitPos + width })

private def BitCursor.readVbr (c : BitCursor) (width : Nat) : Except String (Nat × BitCursor) :=
  if width < 2 then .error s!"invalid VBR width {width}"
  else
    let payloadBits := width - 1
    let payloadMask := (1 <<< payloadBits) - 1
    let contBit := 1 <<< payloadBits
    let rec go (cur : BitCursor) (shift : Nat) (acc : Nat) (fuel : Nat) :
        Except String (Nat × BitCursor) :=
      match fuel with
      | 0 => .error "VBR overflow"
      | f + 1 => do
        if shift ≥ 64 then throw "VBR shift exceeds 64 bits"
        let (chunk, next) ← cur.readFixed width
        let acc' := acc ||| ((chunk &&& payloadMask) <<< shift)
        if acc' ≥ (1 <<< 64) then throw "VBR value exceeds 64 bits"
        if (chunk &&& contBit) == 0 then .ok (acc', next)
        else go next (shift + payloadBits) acc' f
    go c 0 0 16

private def BitCursor.alignTo32 (c : BitCursor) : BitCursor :=
  let rem := c.bitPos % 32
  if rem == 0 then c else { c with bitPos := c.bitPos + (32 - rem) }

private inductive BcAbbrevOp where
  | lit (val : Nat)
  | fixed (width : Nat)
  | vbr (width : Nat)
  | array
  | char6
  | blob
  deriving DecidableEq, Repr

private def readAbbrevDef (c : BitCursor) : Except String (List BcAbbrevOp × BitCursor) := do
  let (numOps, c1) ← c.readVbr 5
  let mut cur := c1
  let mut ops : List BcAbbrevOp := []
  for _ in List.range numOps do
    let (isLit, c2) ← cur.readFixed 1
    cur := c2
    if isLit == 1 then
      let (litVal, c3) ← cur.readVbr 8
      cur := c3
      ops := ops ++ [.lit litVal]
    else
      let (enc, c3) ← cur.readFixed 3
      cur := c3
      match enc with
      | 1 =>
        let (w, c4) ← cur.readVbr 5
        cur := c4
        ops := ops ++ [.fixed w]
      | 2 =>
        let (w, c4) ← cur.readVbr 5
        cur := c4
        ops := ops ++ [.vbr w]
      | 3 => ops := ops ++ [.array]
      | 4 => ops := ops ++ [.char6]
      | 5 => ops := ops ++ [.blob]
      | other => throw s!"unsupported abbrev encoding {other}"
  return (ops, cur)

private def readUnabbrevRec (c : BitCursor) : Except String (Nat × List Nat × BitCursor) := do
  let (code, c1) ← c.readVbr 6
  let (nOps, c2) ← c1.readVbr 6
  let mut cur := c2
  let mut ops : List Nat := []
  for _ in List.range nOps do
    let (v, c3) ← cur.readVbr 6
    cur := c3
    ops := ops ++ [v]
  return (code, ops, cur)

private def opsToString (ops : List Nat) : String :=
  String.ofList (ops.map Char.ofNat)

private def kExpectedDataLayout : String :=
  "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"

structure DecodedBcType where
  code : Nat
  ops : List Nat
  structName : Option String := none
  deriving DecidableEq, Repr

structure DecodedBcGlobal where
  strOff : Nat
  strLen : Nat
  name : String := ""
  valueTypeId : Nat
  flags : Nat
  initValId : Nat
  linkage : Nat := 0
  alignEnc : Nat := 0
  sectionIdx : Nat := 0
  unnamedAddr : Nat := 0
  externallyInitialized : Bool := false
  preemption : Nat := 0
  deriving DecidableEq, Repr

structure DecodedBcFn where
  strOff : Nat
  strLen : Nat
  name : String := ""
  fnTypeId : Nat
  isProto : Bool
  callingConv : Nat := 0
  linkage : Nat := 0
  paramAttrIdx : Nat := 0
  deriving DecidableEq, Repr, Inhabited

inductive DecodedBcConst where
  | cNull (typeId : Nat)
  | cUndef (typeId : Nat)
  | cInt (typeId : Nat) (val : Int)
  | cFloat (typeId : Nat) (bits : UInt32)
  | cAgg (typeId : Nat) (elemAbsIds : List Nat)
  deriving DecidableEq, Repr

instance : Inhabited DecodedBcConst := ⟨.cNull 0⟩

inductive DecodedBcInst where
  | standard (producesVal : Bool) (resultId : Option Nat) (code : Nat) (ops : List Nat)
  | phi (resultId : Nat) (phiTypeId : Nat) (edges : List (Nat × Nat)) -- (absValId, bbIdx)
  deriving DecidableEq, Repr

inductive DecodedBcMd where
  | str (s : String)
  | val (typeId : Nat) (absValId : Nat)
  | node (ops : List Nat)
  deriving DecidableEq, Repr

structure DecodedBcModule where
  ident : String
  identEpoch : Option Nat := none
  version : Nat
  triple : String
  dataLayout : String := ""
  sections : Array String := #[]
  types : Array DecodedBcType
  globals : Array DecodedBcGlobal
  functions : Array DecodedBcFn
  constants : Array DecodedBcConst
  blocks : Array (List DecodedBcInst)
  metadata : Array DecodedBcMd
  namedMetadata : List (String × List Nat)
  strtab : ByteArray
  deriving DecidableEq

private structure BcState where
  ident : String := ""
  identEpoch : Option Nat := none
  version : Nat := 0
  triple : String := ""
  dataLayout : String := ""
  sections : Array String := #[]
  declaredTypes : Option Nat := none
  pendingStructName : Option String := none
  types : Array DecodedBcType := #[]
  globals : Array DecodedBcGlobal := #[]
  functions : Array DecodedBcFn := #[]
  curConstType : Nat := 0
  constants : Array DecodedBcConst := #[]
  funcBlockCount : Nat := 0
  declaredBlocks : Nat := 0
  curInsts : List DecodedBcInst := []
  blocks : Array (List DecodedBcInst) := #[]
  nextValId : Nat := 0
  valIdInitialized : Bool := false
  metadata : Array DecodedBcMd := #[]
  pendingMdName : Option String := none
  namedMetadata : List (String × List Nat) := []
  strtab : ByteArray := ByteArray.empty

private def decodeBcTypeRetVoid (types : Array DecodedBcType) (fnTypeId : Nat) :
    Except String Bool :=
  match types[fnTypeId]? with
  | some td =>
    if td.code != 21 then .error s!"function typeId {fnTypeId} is not kTypeFunction ({td.code})"
    else match td.ops with
      | _vararg :: retTy :: _ =>
        match types[retTy]? with
        | some rtd => .ok (rtd.code == 2) -- kTypeVoid
        | none => .error s!"return typeId {retTy} OOB"
      | _ => .error s!"malformed kTypeFunction ops for typeId {fnTypeId}"
  | none => .error s!"function typeId {fnTypeId} OOB"

private def resolveRelVal (nextValId rel : Nat) : Except String Nat :=
  if rel ≤ nextValId then .ok (nextValId - rel)
  else .error s!"bitcode relative value ID underflow ({rel} > {nextValId})"

private def decodeFuncInst (st : BcState) (code : Nat) (ops : List Nat) :
    Except String (DecodedBcInst × Nat × Bool) := do
  let nv := st.nextValId
  match code with
  | 1 => -- kFuncDeclareBlocks (handled outside)
    throw "unexpected kFuncDeclareBlocks"
  | 2 => -- kFuncInstBinop: [lhsRel, rhsRel, opCode, (fmf?)]
    match ops with
    | [lR, rR, op] =>
      let l ← resolveRelVal nv lR
      let r ← resolveRelVal nv rR
      .ok (.standard true (some nv) 2 [l, r, op], nv + 1, false)
    | [lR, rR, op, fmf] =>
      let l ← resolveRelVal nv lR
      let r ← resolveRelVal nv rR
      .ok (.standard true (some nv) 2 [l, r, op, fmf], nv + 1, false)
    | _ => .error s!"malformed BINOP ops len={ops.length}"
  | 3 => -- kFuncInstCast: [srcRel, dstTy, castOp]
    match ops with
    | [sR, dstTy, cop] =>
      let s ← resolveRelVal nv sR
      .ok (.standard true (some nv) 3 [s, dstTy, cop], nv + 1, false)
    | _ => .error s!"malformed CAST ops len={ops.length}"
  | 6 => -- kFuncInstExtractElt: [vecRel, idxRel]
    match ops with
    | [vR, iR] =>
      let v ← resolveRelVal nv vR
      let i ← resolveRelVal nv iR
      .ok (.standard true (some nv) 6 [v, i], nv + 1, false)
    | _ => .error "malformed EXTRACTELT"
  | 7 => -- kFuncInstInsertElt: [vecRel, elemRel, idxRel]
    match ops with
    | [vR, eR, iR] =>
      let v ← resolveRelVal nv vR
      let e ← resolveRelVal nv eR
      let i ← resolveRelVal nv iR
      .ok (.standard true (some nv) 7 [v, e, i], nv + 1, false)
    | _ => .error "malformed INSERTELT"
  | 8 => -- kFuncInstShuffleVec: [v1Rel, v2Rel, maskRel]
    match ops with
    | [aR, bR, mR] =>
      let a ← resolveRelVal nv aR
      let b ← resolveRelVal nv bR
      let m ← resolveRelVal nv mR
      .ok (.standard true (some nv) 8 [a, b, m], nv + 1, false)
    | _ => .error "malformed SHUFFLEVEC"
  | 10 => -- kFuncInstRet: [aggRel]
    match ops with
    | [aR] =>
      let a ← resolveRelVal nv aR
      .ok (.standard false none 10 [a], nv, true)
    | _ => .error "malformed RET"
  | 11 => -- kFuncInstBr: [bb] or [thenBb, elseBb, condRel]
    match ops with
    | [tBb] => .ok (.standard false none 11 [tBb], nv, true)
    | [tBb, eBb, cR] =>
      let c ← resolveRelVal nv cR
      .ok (.standard false none 11 [tBb, eBb, c], nv, true)
    | _ => .error "malformed BR"
  | 16 => -- kFuncInstPhi: [phiTy, (zz, bbIdx)...]
    match ops with
    | phiTy :: rest =>
      if rest.length % 2 != 0 then .error "malformed PHI odd edge tokens"
      else
        let rec parseEdges : List Nat → Except String (List (Nat × Nat))
          | [] => .ok []
          | zz :: bb :: tl => do
            let rel := decodeZigZag zz
            let absI : Int := Int.ofNat nv - rel
            if absI < 0 then throw s!"PHI edge relative underflow (nv={nv}, rel={rel})"
            let restE ← parseEdges tl
            .ok ((absI.toNat, bb) :: restE)
          | [_] => .error "truncated PHI edge"
        let edges ← parseEdges rest
        .ok (.phi nv phiTy edges, nv + 1, false)
    | [] => .error "empty PHI"
  | 19 => -- kFuncInstAlloca: exact [arrTy, i32Ty, constOne, align]
    match ops with
    | [arrTy, i32Ty, constOne, align] =>
      .ok (.standard true (some nv) 19 [arrTy, i32Ty, constOne, align], nv + 1, false)
    | _ => .error s!"malformed ALLOCA ops len={ops.length}"
  | 20 => -- kFuncInstLoad: exact [ptrRel, ty, align, vol]
    match ops with
    | [pR, ty, align, vol] =>
      let p ← resolveRelVal nv pR
      .ok (.standard true (some nv) 20 [p, ty, align, vol], nv + 1, false)
    | _ => .error s!"malformed LOAD ops len={ops.length}"
  | 26 => -- kFuncInstExtractVal: [aggRel, fieldIdx]
    match ops with
    | [aR, fi] =>
      let a ← resolveRelVal nv aR
      .ok (.standard true (some nv) 26 [a, fi], nv + 1, false)
    | _ => .error "malformed EXTRACTVAL"
  | 27 => -- kFuncInstInsertVal: [aggRel, elemRel, fieldIdx]
    match ops with
    | [aR, eR, fi] =>
      let a ← resolveRelVal nv aR
      let e ← resolveRelVal nv eR
      .ok (.standard true (some nv) 27 [a, e, fi], nv + 1, false)
    | _ => .error "malformed INSERTVAL"
  | 28 => -- kFuncInstCmp2: [lhsRel, rhsRel, pred]
    match ops with
    | [lR, rR, pred] =>
      let l ← resolveRelVal nv lR
      let r ← resolveRelVal nv rR
      .ok (.standard true (some nv) 28 [l, r, pred], nv + 1, false)
    | _ => .error "malformed CMP2"
  | 29 => -- kFuncInstVSelect: [trueRel, falseRel, condRel]
    match ops with
    | [tR, fR, cR] =>
      let t ← resolveRelVal nv tR
      let f ← resolveRelVal nv fR
      let c ← resolveRelVal nv cR
      .ok (.standard true (some nv) 29 [t, f, c], nv + 1, false)
    | _ => .error "malformed VSELECT"
  | 34 => -- kFuncInstCall: [0, 1<<15, fnTypeId, fnValRel, argRels...]
    match ops with
    | c0 :: c1 :: fnTy :: fnRel :: argRels =>
      let fnVal ← resolveRelVal nv fnRel
      let mut args : List Nat := []
      for ar in argRels do
        args := args ++ [← resolveRelVal nv ar]
      let isVoid ← decodeBcTypeRetVoid st.types fnTy
      let prod := !isVoid
      let resId := if prod then some nv else none
      let nv' := if prod then nv + 1 else nv
      .ok (.standard prod resId 34 (c0 :: c1 :: fnTy :: fnVal :: args), nv', false)
    | _ => .error "malformed CALL"
  | 43 => -- kFuncInstGep: [inbounds, ty, baseRel, idx0Rel, (idx1Rel?)]
    match ops with
    | [ib, ty, bR, i0R] =>
      let b ← resolveRelVal nv bR
      let i0 ← resolveRelVal nv i0R
      .ok (.standard true (some nv) 43 [ib, ty, b, i0], nv + 1, false)
    | [ib, ty, bR, i0R, i1R] =>
      let b ← resolveRelVal nv bR
      let i0 ← resolveRelVal nv i0R
      let i1 ← resolveRelVal nv i1R
      .ok (.standard true (some nv) 43 [ib, ty, b, i0, i1], nv + 1, false)
    | _ => .error s!"malformed GEP ops len={ops.length}"
  | 44 => -- kFuncInstStore: exact [ptrRel, valRel, align, vol]
    match ops with
    | [pR, vR, align, vol] =>
      let p ← resolveRelVal nv pR
      let v ← resolveRelVal nv vR
      .ok (.standard false none 44 [p, v, align, vol], nv, false)
    | _ => .error s!"malformed STORE ops len={ops.length}"
  | other => .error s!"unsupported LLVM function opcode {other}"

private def handleBlockRecord (blockId code : Nat) (ops : List Nat) (st : BcState) :
    Except String BcState := do
  match blockId with
  | 13 => -- IDENTIFICATION_BLOCK
    if code == 1 then return { st with ident := opsToString ops }
    else if code == 2 then
      match ops with
      | [ep] => return { st with identEpoch := some ep }
      | _ => throw "malformed IDENT epoch"
    else throw s!"unexpected IDENT record {code}"
  | 8 => -- MODULE_BLOCK
    match code with
    | 1 =>
      match ops with
      | [v] => return { st with version := v }
      | _ => throw "malformed MODULE_VERSION"
    | 2 => return { st with triple := opsToString ops }
    | 3 => return { st with dataLayout := opsToString ops }
    | 5 => return { st with sections := st.sections.push (opsToString ops) }
    | 7 => -- GLOBALVAR (exact 16 operands)
      match ops with
      | [sOff, sLen, vTy, flags, initP1, link, alignEnc, secIdx,
         vis, tl, uAddr, extInit, dll, comdat, attrs, preempt] =>
        if initP1 == 0 then throw "GLOBALVAR initValId == 0"
        if vis != 0 || tl != 0 || dll != 0 || comdat != 0 || attrs != 0 then
          throw "GLOBALVAR unexpected nonzero linkage/visibility/attr field"
        if extInit > 1 then throw "GLOBALVAR invalid externallyInitialized flag"
        return { st with globals := st.globals.push {
          strOff := sOff, strLen := sLen, valueTypeId := vTy, flags,
          initValId := initP1 - 1, linkage := link, alignEnc, sectionIdx := secIdx,
          unnamedAddr := uAddr, externallyInitialized := extInit != 0, preemption := preempt } }
      | _ => throw s!"malformed GLOBALVAR ops len={ops.length}"
    | 8 => -- FUNCTION (exact 18 operands)
      match ops with
      | [sOff, sLen, fnTy, cc, isProto, link, pAttr,
         align, sec, vis, gc, uAddr, prolog, dll, comdat, prefixData, pers, preempt] =>
        if isProto > 1 then throw "FUNCTION invalid isProto flag"
        if align != 0 || sec != 0 || vis != 0 || gc != 0 || uAddr != 0 || prolog != 0 ||
           dll != 0 || comdat != 0 || prefixData != 0 || pers != 0 || preempt != 0 then
          throw "FUNCTION unexpected nonzero trailing field"
        return { st with functions := st.functions.push {
          strOff := sOff, strLen := sLen, fnTypeId := fnTy, isProto := isProto != 0,
          callingConv := cc, linkage := link, paramAttrIdx := pAttr } }
      | _ => throw s!"malformed FUNCTION ops len={ops.length}"
    | other => throw s!"unexpected MODULE record {other}"
  | 17 => -- TYPE_BLOCK_ID_NEW
    if code == 1 then
      match ops with
      | [n] =>
        if st.declaredTypes.isSome then throw "duplicate TYPE NUMENTRY"
        return { st with declaredTypes := some n }
      | _ => throw "malformed TYPE NUMENTRY"
    else if code == 19 then
      return { st with pendingStructName := some (opsToString ops) }
    else
      let td : DecodedBcType := { code, ops, structName := st.pendingStructName }
      return { st with types := st.types.push td, pendingStructName := none }
  | 11 => -- CONSTANTS_BLOCK
    match code with
    | 1 =>
      match ops with
      | [ty] => return { st with curConstType := ty }
      | _ => throw "malformed CST_SETTYPE"
    | 2 => return { st with constants := st.constants.push (.cNull st.curConstType) }
    | 3 => return { st with constants := st.constants.push (.cUndef st.curConstType) }
    | 4 =>
      match ops with
      | [zz] => return { st with constants := st.constants.push (.cInt st.curConstType (decodeZigZag zz)) }
      | _ => throw "malformed CST_INTEGER"
    | 6 =>
      match ops with
      | [bits] => return { st with constants := st.constants.push (.cFloat st.curConstType (UInt32.ofNat bits)) }
      | _ => throw "malformed CST_FLOAT"
    | 7 => return { st with constants := st.constants.push (.cAgg st.curConstType ops) }
    | other => throw s!"unexpected CONSTANTS record {other}"
  | 12 => -- FUNCTION_BLOCK
    if code == 1 then
      match ops with
      | [n] => return { st with declaredBlocks := n }
      | _ => throw "malformed FUNC_DECLAREBLOCKS"
    else
      let st0 ←
        if st.valIdInitialized then pure st
        else
          match st.functions.toList.find? (fun f => !f.isProto) with
          | none => throw "bitcode has no non-proto entry function"
          | some entry =>
            match st.types[entry.fnTypeId]? with
            | some td =>
              if td.code != 21 || td.ops.length < 2 then throw "invalid entry function type"
              else
                let entryParams := td.ops.length - 2
                let base := st.globals.size + st.functions.size + st.constants.size + entryParams
                pure { st with nextValId := base, valIdInitialized := true }
            | none => throw "entry function type OOB"
      let (inst, nv', isTerm) ← decodeFuncInst st0 code ops
      let insts' := st0.curInsts ++ [inst]
      if isTerm then
        return { st0 with curInsts := [], blocks := st0.blocks.push insts', nextValId := nv' }
      else
        return { st0 with curInsts := insts', nextValId := nv' }
  | 15 => -- METADATA_BLOCK
    match code with
    | 1 => return { st with metadata := st.metadata.push (.str (opsToString ops)) }
    | 2 =>
      match ops with
      | [ty, absV] => return { st with metadata := st.metadata.push (.val ty absV) }
      | _ => throw "malformed MD_VALUE"
    | 3 => return { st with metadata := st.metadata.push (.node ops) }
    | 4 => return { st with pendingMdName := some (opsToString ops) }
    | 10 =>
      match st.pendingMdName with
      | some nm =>
        return { st with pendingMdName := none, namedMetadata := st.namedMetadata ++ [(nm, ops)] }
      | none => throw "MD_NAMED_NODE without preceding MD_NAME"
    | other => throw s!"unexpected METADATA record {other}"
  | other => throw s!"unexpected record {code} in block {other}"

private structure BlockFrame where
  blockId : Nat
  abbrevLen : Nat
  expectedEndBit : Nat
  abbrevs : Array (List BcAbbrevOp) := #[]

private def resolveStrtabNames (st : BcState) : Except String BcState := do
  let mut gvs : Array DecodedBcGlobal := #[]
  for g in st.globals do
    let nm ← readAscii st.strtab g.strOff g.strLen
    gvs := gvs.push { g with name := nm }
  let mut fns : Array DecodedBcFn := #[]
  for f in st.functions do
    let nm ← readAscii st.strtab f.strOff f.strLen
    fns := fns.push { f with name := nm }
  return { st with globals := gvs, functions := fns }

private def decodeLlvmBitcodeBody (bs : ByteArray) : Except String DecodedBcModule := do
  let mut cur : BitCursor := { bytes := bs, bitPos := 32 }
  let mut stack : List BlockFrame := [{ blockId := 0, abbrevLen := 2, expectedEndBit := bs.size * 8 }]
  let mut st : BcState := {}
  let mut fuel := bs.size * 8 + 16
  while cur.bitPos < cur.totalBits do
    match fuel with
    | 0 => throw "bitstream decode fuel exhausted"
    | f + 1 =>
      fuel := f
      match stack with
      | [] => throw "unexpected data after top-level blocks"
      | top :: rest =>
        if cur.bitPos + top.abbrevLen > top.expectedEndBit then
          if top.blockId == 0 then
            break
          else
            throw s!"bitcode block {top.blockId} overrun"
        let (abbrevId, c1) ← cur.readFixed top.abbrevLen
        cur := c1
        match abbrevId with
        | 0 => -- END_BLOCK
          let c2 := cur.alignTo32
          if c2.bitPos != top.expectedEndBit then
            throw s!"bitcode block {top.blockId} length mismatch (got {c2.bitPos}, expected {top.expectedEndBit})"
          if top.blockId == 17 then
            if st.declaredTypes != some st.types.size then
              throw s!"TYPE_BLOCK NUMENTRY mismatch (declared={st.declaredTypes}, decoded={st.types.size})"
            if st.pendingStructName.isSome then
              throw "TYPE_BLOCK ended with dangling struct name"
          if top.blockId == 12 then
            if !st.curInsts.isEmpty then
              throw "FUNCTION_BLOCK ended with unterminated basic block"
            if st.declaredBlocks == 0 || st.blocks.size != st.declaredBlocks then
              throw s!"FUNCTION_BLOCK count mismatch (declared={st.declaredBlocks}, decoded={st.blocks.size})"
          cur := c2
          stack := rest
        | 1 => -- ENTER_SUBBLOCK
          let (bid, c2) ← cur.readVbr 8
          let (newLen, c3) ← c2.readVbr 4
          if newLen == 0 || newLen > 32 then throw s!"invalid subblock abbrevLen {newLen}"
          let c4 := c3.alignTo32
          let (wordLen, c5) ← c4.readFixed 32
          let endBit := c5.bitPos + wordLen * 32
          if endBit > top.expectedEndBit then
            throw s!"subblock {bid} exceeds parent block {top.blockId}"
          if bid == 12 then
            if st.funcBlockCount ≥ 1 then throw "duplicate FUNCTION_BLOCK"
            st := { st with funcBlockCount := st.funcBlockCount + 1 }
          cur := c5
          stack := { blockId := bid, abbrevLen := newLen, expectedEndBit := endBit } :: top :: rest
        | 2 => -- DEFINE_ABBREV
          let (ops, c2) ← readAbbrevDef cur
          cur := c2
          stack := { top with abbrevs := top.abbrevs.push ops } :: rest
        | 3 => -- UNABBREV_RECORD
          let (code, ops, c2) ← readUnabbrevRec cur
          cur := c2
          st ← handleBlockRecord top.blockId code ops st
        | aid => -- Defined abbrev (4+)
          let idx := aid - 4
          match top.abbrevs[idx]? with
          | none => throw s!"unknown abbrev ID {aid} in block {top.blockId}"
          | some abbrevOps =>
            -- Only STRTAB blob abbrev (`[lit(1), blob]`) is emitted by `AirLlvmBuilder`.
            match abbrevOps with
            | [.lit code, .blob] =>
              let (blobLen, c2) ← cur.readVbr 6
              let c3 := c2.alignTo32
              if c3.bitPos % 8 != 0 then throw "blob not byte aligned"
              let byteOff := c3.bitPos / 8
              if byteOff + blobLen > bs.size then throw "blob exceeds bitcode size"
              let blob := bs.extract byteOff (byteOff + blobLen)
              let paddedBytes := ((blobLen + 3) / 4) * 4
              cur := { c3 with bitPos := c3.bitPos + paddedBytes * 8 }
              if top.blockId == 23 && code == 1 then
                st := { st with strtab := blob }
              else
                throw s!"unexpected blob record (block={top.blockId}, code={code})"
            | _ => throw s!"unsupported abbrev shape in block {top.blockId}"
  if stack.length != 1 then throw "unclosed LLVM bitcode subblock"
  if st.funcBlockCount != 1 then throw s!"expected exactly 1 FUNCTION_BLOCK, got {st.funcBlockCount}"
  if st.pendingMdName.isSome then throw "METADATA_BLOCK ended with dangling MD_NAME"
  if st.ident != "dxmt9-air-cleanroom" then throw s!"unexpected IDENT string '{st.ident}'"
  if st.identEpoch != some 0 then throw s!"unexpected IDENT epoch {st.identEpoch}"
  if st.version != 2 then throw s!"unsupported MODULE_VERSION {st.version}"
  if st.triple != "air64-apple-macosx14.0.0" then throw s!"unexpected module triple '{st.triple}'"
  if st.dataLayout != kExpectedDataLayout then throw "unexpected module DATALAYOUT"
  let st' ← resolveStrtabNames st
  return {
    ident := st'.ident
    identEpoch := st'.identEpoch
    version := st'.version
    triple := st'.triple
    dataLayout := st'.dataLayout
    sections := st'.sections
    types := st'.types
    globals := st'.globals
    functions := st'.functions
    constants := st'.constants
    blocks := st'.blocks
    metadata := st'.metadata
    namedMetadata := st'.namedMetadata
    strtab := st'.strtab
  }

def decodeLlvmBitcode (bs : ByteArray) : Except String DecodedBcModule :=
  if bs.data.size < 4 then .error "LLVM bitcode too short"
  else if byteAtD bs 0 != 0x42 || byteAtD bs 1 != 0x43 ||
          byteAtD bs 2 != 0xc0 || byteAtD bs 3 != 0xde then
    .error "invalid LLVM bitcode magic"
  else decodeLlvmBitcodeBody bs

end Dxmt9AirValidator
