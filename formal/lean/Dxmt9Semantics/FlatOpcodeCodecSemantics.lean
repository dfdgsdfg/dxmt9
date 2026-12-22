/-!
# Shared-Ring Flat Opcode Codec Round-Trip, `OP_WRAP` & WoW64 Framing (`F-BACK-5.1`)

Formal-First models and proofs for:
- `F-BACK-5.1`: PE flat-opcode packet encoder ↔ Unix DirectWire decoder over
  pointer-width-independent 32-bit little-endian words (matching 32-bit WoW64 PE
  and 64-bit Unix ABI), proving:
  1. Exact 8-byte alignment of every encoded frame (`alignUp8`) so 64-bit handles
     never straddle alignment boundaries on ARM64.
  2. Lossless bijective round-trip `decodePacket (encodePacket p ++ rest) = some (p, rest)`
     and multi-packet stream round-trip `decodeAllPackets (encodeAllPackets ps) = some ps`.
  3. `OP_WRAP` ring-tail padding preserves packet boundaries without truncation or
     cross-packet aliasing.
  4. Truncated, misaligned, zero-opcode, or out-of-range-opcode frames fail closed
     pre-effect (`none`).
  5. Exact producer-identity importability predicate matching `device_c_chunk_schema.hpp`.
-/

namespace Dxmt9Semantics.FlatOpcodeCodec

def kMinOpcode : Nat := 1
def kMaxOpcode : Nat := 23
def kOpWrap : Nat := 0xFFFF
def kHeaderWords : Nat := 3

def alignUp8 (n : Nat) : Nat :=
  ((n + 7) / 8) * 8

def isValidOpcode (op : Nat) : Bool :=
  kMinOpcode ≤ op && op ≤ kMaxOpcode

structure FlatPacket where
  opcode : Nat
  flags : Nat
  payload : List Nat
  deriving DecidableEq, Repr

def FlatPacket.isValid (p : FlatPacket) : Prop :=
  kMinOpcode ≤ p.opcode ∧ p.opcode ≤ kMaxOpcode

/-- Padding word count (0 or 1 u32 word) so `(3 + payload.length + pad) * 4` is a
    multiple of 8 bytes (i.e., total words is even). -/
def padWordsForPayload (payloadWords : Nat) : Nat :=
  if (kHeaderWords + payloadWords) % 2 == 0 then 0 else 1

def totalFrameWords (payloadWords : Nat) : Nat :=
  kHeaderWords + payloadWords + padWordsForPayload payloadWords

def totalFrameBytes (payloadBytes : Nat) : Nat :=
  alignUp8 (kHeaderWords * 4 + payloadBytes)

/-- Pointer-width-independent flat encoder: `[opcode, flags, payloadBytes] ++ payload ++ pad`. -/
def encodePacket (p : FlatPacket) : List Nat :=
  let payloadBytes := p.payload.length * 4
  let pad := if padWordsForPayload p.payload.length == 0 then [] else [0]
  [p.opcode, p.flags, payloadBytes] ++ p.payload ++ pad

/-- Negative control: unaligned encoder omitting the 8-byte alignment pad word. -/
def buggyUnalignedEncodePacket (p : FlatPacket) : List Nat :=
  [p.opcode, p.flags, p.payload.length * 4] ++ p.payload

/-- Pre-effect validating decoder for a single flat packet. -/
def decodePacket (stream : List Nat) : Option (FlatPacket × List Nat) :=
  match stream with
  | op :: fl :: payloadBytes :: rest =>
    if !isValidOpcode op || payloadBytes % 4 != 0 then
      none
    else
      let payloadWords := payloadBytes / 4
      let pad := padWordsForPayload payloadWords
      if rest.length < payloadWords + pad then
        none
      else
        let payload := rest.take payloadWords
        let tail := rest.drop (payloadWords + pad)
        some ({ opcode := op, flags := fl, payload := payload }, tail)
  | _ => none

def encodeAllPackets (ps : List FlatPacket) : List Nat :=
  ps.foldr (fun p acc => encodePacket p ++ acc) []

def decodeAllPacketsAux : Nat → List Nat → Option (List FlatPacket)
  | _, [] => some []
  | 0, _ :: _ => none
  | fuel + 1, stream =>
    match decodePacket stream with
    | none => none
    | some (p, rest) =>
      match decodeAllPacketsAux fuel rest with
      | none => none
      | some ps => some (p :: ps)

def decodeAllPackets (stream : List Nat) : Option (List FlatPacket) :=
  decodeAllPacketsAux stream.length stream

/-- Ring-tail wraparound check: returns `true` when `frameWords` does not fit in the
    remaining tail `[cursor, ringCapWords)` so producer emits `OP_WRAP` padding. -/
def ringTailNeedsWrap (cursor frameWords ringCapWords : Nat) : Bool :=
  cursor + frameWords > ringCapWords

/-- Encode a single `OP_WRAP` padding record of `tailWords ≥ 1` words (`[kOpWrap, tailWords - 1, ...zeros]`). -/
def encodeWrapPadding (tailWords : Nat) : List Nat :=
  match tailWords with
  | 0 => []
  | 1 => [kOpWrap]
  | n + 1 => kOpWrap :: List.replicate n 0

/-- Decode a ring segment where a leading `OP_WRAP` padding of `tailWords` words precedes
    the wrapped packet at ring offset 0. -/
def decodeAfterWrap (tailWords : Nat) (wrappedStream : List Nat) : Option (FlatPacket × List Nat) :=
  match wrappedStream with
  | op :: rest =>
    if op == kOpWrap && tailWords ≥ 1 && rest.length ≥ tailWords - 1 then
      decodePacket (rest.drop (tailWords - 1))
    else
      none
  | [] => none

/-- Exact Lean 4 model of `commandChunkProducerIdentityImportable` in
    `src/d3d9/wire/device_c_chunk_schema.hpp`. -/
def producerIdentityImportable (firstEv lastEv firstSrc lastSrc : Nat) : Bool :=
  let absent := firstEv == 0 && lastEv == 0 && firstSrc == 0 && lastSrc == 0
  let valid := firstEv != 0 && lastEv ≥ firstEv && firstSrc != 0 && lastSrc ≥ firstSrc
  absent || valid

-- ============================================================================
-- Core-Only Theorems (`F-BACK-5.1`)
-- ============================================================================

/-- Theorem 1 (`F-BACK-5.1`): `alignUp8` is always a multiple of 8, bounded in `[n, n+7]`,
    and idempotent. -/
theorem align_up_8_multiple_bounded_idempotent (n : Nat) :
    alignUp8 n % 8 = 0 ∧
    n ≤ alignUp8 n ∧
    alignUp8 n < n + 8 ∧
    alignUp8 (alignUp8 n) = alignUp8 n := by
  unfold alignUp8
  refine ⟨?_, ?_, ?_, ?_⟩ <;> omega

/-- Theorem 2 (`F-BACK-5.1`): Every encoded flat packet has an even word count, hence
    exact 8-byte alignment independent of 32-bit WoW64 vs 64-bit Unix pointer width. -/
theorem encode_packet_eight_byte_aligned (p : FlatPacket) :
    (encodePacket p).length = totalFrameWords p.payload.length ∧
    ((encodePacket p).length * 4) % 8 = 0 := by
  by_cases hm : (3 + p.payload.length) % 2 = 0
  · simp [encodePacket, totalFrameWords, padWordsForPayload, kHeaderWords, hm]
    omega
  · simp [encodePacket, totalFrameWords, padWordsForPayload, kHeaderWords, hm]
    omega

/-- Theorem 3 (`F-BACK-5.1`): Lossless bijective round-trip for every valid `FlatPacket`
    followed by arbitrary trailing words `rest`. -/
theorem flat_opcode_encode_decode_roundtrip (p : FlatPacket) (rest : List Nat)
    (hValid : p.isValid) :
    decodePacket (encodePacket p ++ rest) = some (p, rest) := by
  rcases hValid with ⟨hlo, hhi⟩
  have hOp : isValidOpcode p.opcode = true := by
    unfold isValidOpcode
    simp only [Bool.and_eq_true, decide_eq_true_eq]
    exact ⟨hlo, hhi⟩
  unfold encodePacket
  simp only [List.cons_append, List.nil_append, List.append_assoc]
  unfold decodePacket
  dsimp only
  rw [hOp]
  have hMod : (p.payload.length * 4) % 4 = 0 := by omega
  have hDiv : (p.payload.length * 4) / 4 = p.payload.length := by omega
  simp only [Bool.not_true, hMod, bne_self_eq_false, Bool.or_self, Bool.false_eq_true,
    ↓reduceIte, hDiv]
  cases hPad : padWordsForPayload p.payload.length with
  | zero =>
    simp only [beq_self_eq_true, ↓reduceIte, List.nil_append, Nat.add_zero]
    simp
  | succ k =>
    have hk : k = 0 := by
      unfold padWordsForPayload at hPad
      split at hPad <;> omega
    subst hk
    have hPadNe : (1 == 0) = false := by decide
    simp only [hPadNe, Bool.false_eq_true, ↓reduceIte, List.cons_append, List.nil_append]
    have hTake : (p.payload ++ 0 :: rest).take p.payload.length = p.payload := by
      simp
    have hDrop : (p.payload ++ 0 :: rest).drop (p.payload.length + 1) = rest := by
      rw [List.drop_append]
      simp
    simp [hTake, hDrop]

/-- Theorem 4 (`F-BACK-5.1`): Multi-packet stream round-trip by induction over any list
    of valid packets `ps`. -/
private theorem decodeAllPacketsAux_encodeAll (ps : List FlatPacket) (fuel : Nat)
    (hAll : ∀ p ∈ ps, p.isValid) (hFuel : (encodeAllPackets ps).length ≤ fuel) :
    decodeAllPacketsAux fuel (encodeAllPackets ps) = some ps := by
  induction ps generalizing fuel with
  | nil =>
    cases fuel <;> rfl
  | cons p ps ih =>
    have hp : p.isValid := hAll p (by simp)
    have hps : ∀ q ∈ ps, q.isValid := fun q hq => hAll q (by simp [hq])
    have hEncPos : 1 ≤ (encodePacket p).length := by
      have := (encode_packet_eight_byte_aligned p).1
      unfold totalFrameWords kHeaderWords at this
      omega
    have hAllLen : (encodeAllPackets (p :: ps)).length =
        (encodePacket p).length + (encodeAllPackets ps).length := by
      simp [encodeAllPackets, List.length_append]
    cases fuel with
    | zero => omega
    | succ f =>
      have hStream : encodeAllPackets (p :: ps) = encodePacket p ++ encodeAllPackets ps := rfl
      have hConsNonEmpty : encodeAllPackets (p :: ps) ≠ [] := by
        intro hEmpty
        have hZero : (encodeAllPackets (p :: ps)).length = 0 := by simp [hEmpty]
        omega
      cases hList : encodeAllPackets (p :: ps) with
      | nil => exact absurd hList hConsNonEmpty
      | cons w ws =>
        unfold decodeAllPacketsAux
        have hDec : decodePacket (w :: ws) = some (p, encodeAllPackets ps) := by
          rw [← hList, hStream]
          exact flat_opcode_encode_decode_roundtrip p (encodeAllPackets ps) hp
        rw [hDec]
        dsimp only
        have hf : (encodeAllPackets ps).length ≤ f := by omega
        rw [ih f hps hf]

theorem flat_opcode_stream_roundtrip (ps : List FlatPacket)
    (hAll : ∀ p ∈ ps, p.isValid) :
    decodeAllPackets (encodeAllPackets ps) = some ps :=
  decodeAllPacketsAux_encodeAll ps (encodeAllPackets ps).length hAll (Nat.le_refl _)

/-- Theorem 5 (`F-BACK-5.1`): `OP_WRAP` ring-tail padding preserves exact packet
    boundaries across wraparound without truncation or aliasing. -/
theorem op_wrap_preserves_packet_boundaries (tailWords : Nat) (p : FlatPacket) (rest : List Nat)
    (hTail : tailWords ≥ 1) (hValid : p.isValid) :
    decodeAfterWrap tailWords (encodeWrapPadding tailWords ++ encodePacket p ++ rest) =
      some (p, rest) := by
  cases tailWords with
  | zero => omega
  | succ k =>
    cases k with
    | zero =>
      simp only [encodeWrapPadding, List.cons_append, List.nil_append,
        decodeAfterWrap, beq_self_eq_true, Nat.le_refl, decide_true, Bool.and_true,
        Nat.sub_self, Nat.zero_le, ↓reduceIte, List.drop_zero]
      exact flat_opcode_encode_decode_roundtrip p rest hValid
    | succ m =>
      simp only [encodeWrapPadding, List.cons_append, List.append_assoc, decodeAfterWrap,
        beq_self_eq_true, Bool.true_and]
      have hGe : m + 1 + 1 ≥ 1 := by omega
      have hSub : m + 1 + 1 - 1 = m + 1 := by omega
      have hLen : (List.replicate (m + 1) 0 ++ (encodePacket p ++ rest)).length ≥ m + 1 := by
        simp [List.length_append]
      simp only [hGe, decide_true, hSub, hLen, Bool.and_self, ↓reduceIte]
      have hDrop : (List.replicate (m + 1) 0 ++ (encodePacket p ++ rest)).drop (m + 1) =
          encodePacket p ++ rest := by
        rw [List.drop_append_of_le_length (by simp)]
        simp
      rw [hDrop]
      exact flat_opcode_encode_decode_roundtrip p rest hValid

/-- Theorem 6 (`F-BACK-5.1`): Truncated headers, misaligned `payloadBytes`, unknown
    opcodes (`0` or `> 23`), and truncated payloads all fail closed pre-effect (`none`). -/
theorem decode_rejects_malformed_frames_pre_effect (fl : Nat) :
    decodePacket [] = none ∧
    decodePacket [1, fl] = none ∧
    decodePacket [0, fl, 0, 0] = none ∧
    decodePacket [24, fl, 0, 0] = none ∧
    decodePacket [1, fl, 2, 0] = none ∧
    decodePacket [1, fl, 8, 42] = none := by
  refine ⟨rfl, rfl, ?_, ?_, ?_, ?_⟩ <;> simp [decodePacket, isValidOpcode, kMinOpcode, kMaxOpcode, padWordsForPayload, kHeaderWords]

/-- Theorem 7 (`F-BACK-5.1` negative control): Omitting the 8-byte alignment pad word
    for an even-word payload (`payload = [10, 20]`) produces a 20-byte frame (`20 % 8 = 4`),
    breaking 64-bit alignment for the following record. -/
theorem buggy_unaligned_4byte_encode_breaks_u64_alignment_refuted :
    let pkt : FlatPacket := ⟨1, 0, [10, 20]⟩
    ((encodePacket pkt).length * 4) % 8 = 0 ∧
    ((buggyUnalignedEncodePacket pkt).length * 4) % 8 = 4 := by
  decide

/-- Theorem 8 (`F-BACK-5.1`): `producerIdentityImportable` accepts iff all four fields
    are zero (absent) OR both ranges are non-zero and monotonic (`last ≥ first`). -/
theorem producer_identity_importable_exact (fe le fs ls : Nat) :
    producerIdentityImportable fe le fs ls = true ↔
      ((fe = 0 ∧ le = 0 ∧ fs = 0 ∧ ls = 0) ∨
       (fe ≠ 0 ∧ le ≥ fe ∧ fs ≠ 0 ∧ ls ≥ fs)) := by
  unfold producerIdentityImportable
  simp only [Bool.or_eq_true, Bool.and_eq_true, beq_iff_eq, bne_iff_ne, decide_eq_true_eq]
  grind

def validateFlatRecordHeader (opcode payloadBytes remainingBytes : Nat) : Bool :=
  opcode >= kMinOpcode && opcode <= kMaxOpcode &&
  (payloadBytes &&& 3) == 0 &&
  totalFrameBytes payloadBytes <= remainingBytes

def upPostDrawClearsStream0 (upKindOrd : Nat) (admitted : Bool) : Bool :=
  admitted && (upKindOrd == 0 || upKindOrd == 1)

def upPostDrawClearsIndexBuffer (upKindOrd : Nat) (admitted : Bool) : Bool :=
  admitted && upKindOrd == 1

theorem validateFlatRecordHeader_sound (op pay rem : Nat) :
    validateFlatRecordHeader op pay rem = true →
      kMinOpcode ≤ op ∧ op ≤ kMaxOpcode ∧ pay % 4 = 0 ∧ totalFrameBytes pay ≤ rem := by
  unfold validateFlatRecordHeader
  simp only [Bool.and_eq_true, beq_iff_eq, decide_eq_true_eq]
  intro h
  refine ⟨h.1.1.1, h.1.1.2, ?_, h.2⟩
  have hmod : pay &&& 3 = pay % 4 := by
    change pay &&& (2 ^ 2 - 1) = pay % 2 ^ 2
    exact Nat.and_two_pow_sub_one_eq_mod pay 2
  rw [← hmod]; exact h.1.2

theorem upPostDrawClears_internal_noop (adm : Bool) :
    upPostDrawClearsStream0 2 adm = false ∧ upPostDrawClearsIndexBuffer 2 adm = false := by
  cases adm <;> decide

end Dxmt9Semantics.FlatOpcodeCodec
