import Dxmt9Rings

/-!
# Executable Lean 4 Differential Oracle (`dxmt9-ring-lean-oracle`)

Line-oriented stdin/stdout protocol used by C++ (`dxmt9-ring-lean-differential-spec`)
and Ephyra (`ring_proof_pbt`) to cross-check production C++ ring implementations
against the formally proven Lean 4 specifications.

Protocol (one whitespace-separated command per line, one response line per command):
- `ping` -> `pong`
- `quit` -> terminates cleanly
- Command Ring (stateful session):
  - `cmd_init <slotCount>` -> `ok <prod> <cons> <comp> <reqFlush> <ackFlush> <failStop>`
  - `cmd_pub` -> `ok|err <prod> <cons> <comp> <reqFlush> <ackFlush> <failStop>`
  - `cmd_adopt` -> `ok|err ...`
  - `cmd_finish` -> `ok|err ...`
  - `cmd_flush` -> `ok ...`
  - `cmd_flush_to <target>` -> `ok ...`
  - `cmd_resolve_flush <reqFlush> <lastAdmittedChunk> <mapSize> <n> [p0 c0 ...]` -> `<resolvedChunkSeq>`
  - `cmd_ack` -> `ok ...`
  - `cmd_fail` -> `ok ...`
- Upload Ring (stateless):
  - `upl_alloc <write> <cached> <cap> <allocSize> <consumer>` -> `<ok> <cursor> <phys> <nextWrite> <nextCached>`
  - `upl_alloc_cached <write> <cached> <cap> <allocSize> <liveConsumer>` -> `<ok> <cursor> <phys> <nextWrite> <nextCached>`
  - `trk_note <maxNoted> <pending> <maxDone> <pub> <cursor>` -> `<maxNoted> <pending> <maxDone> <pub>`
  - `trk_nondef <maxNoted> <pending> <maxDone> <pub> <cursor>` -> `<maxNoted> <pending> <maxDone> <pub>`
  - `trk_def <maxNoted> <pending> <maxDone> <pub> <cursor>` -> `<maxNoted> <pending> <maxDone> <pub>`
- UMA Const & UP Ring (stateless):
  - `uma_alloc <write> <cap> <alignedBytes> <gpuCompleted>` -> `<ok> <cursor> <phys> <nextWrite>`
  - `uma_up <vertexBytes> <indexBytes> <cursor> <cap> <completed> <published>` -> `<indexOffset> <span_> <fits> <live>`
  - `uma_bank <stage> <reg>` -> `<bank> <startReg> <regCount> <valid>`
  - `uma_promote <highWater> <bankCursor> <cap>` -> `<0|1>`
- Bump Ring Policy (stateless):
  - `bump_align <value> <align>` -> `some <val>` | `none`
  - `bump_find <start> <cap> <align> <payload> <tail> <n> [lo hi ...]` -> `some <off>` | `none`
  - `bump_nextcap <cur> <init> <maxCap> <tail>` -> `<cap>`
  - `bump_pool <segCap> <activeCap> <initCap> <maxCap> <curPool> <maxPool>` -> `<0|1>`
  - `bump_expired <completed> <retired> <ttl>` -> `<0|1>`
  - `bump_note <cap> <off> <bytes> <n> [lo hi ...]` -> `<m> [lo hi ...]`
- Buffer Rename & Packed Direct Ring (stateless):
  - `ren_select <activeIdx> <completedSeq> <n> [lastUsed replay ...]` -> `<sel> <idx>`
  - `ren_coalesce <pObj> <pGen> <pDst> <pSrc> <pSz> <pFlags> <nObj> <nGen> <nDst> <nSrc> <nFlags>` -> `<0|1>`
  - `ren_seal <isDiscard> <refInPending>` -> `<0|1>`
  - `ren_packed <descSize> <reqSlabs>` -> `<packed> <subStride> <totalBytes>`
  - `ren_plan <size> <available>` -> `<slabs> <vaBytes> <packed> <subStride> <totalBytes>`
  - `ren_trim <activeIdx> <directSlabs> <completedSeq> <minKeep> <ttlSeqs> <n> [lastUsed replay ...]` -> `<trimCount>`
  - `ren_patch <bufSize> <lockSize> <activeBusy>` -> `<0|1>`
-/

open Dxmt9Rings

private def parseNat? (s : String) : Option Nat := s.toNat?

private def boolTo01 (b : Bool) : String := if b then "1" else "0"

private def formatCmdState (tag : String) (st : CommandRing.State) : String :=
  s!"{tag} {st.producerSeq} {st.consumerSeq} {st.completedSeq} {st.requestedFlushSeq} {st.ackFlushSeq} {boolTo01 st.failStop}"

private def parseSpans (toks : Array String) (startIdx count : Nat) :
    Option (List BumpRingPolicy.BumpRingSpan) := Id.run do
  if startIdx + count * 2 > toks.size then
    return none
  let mut acc : Array BumpRingPolicy.BumpRingSpan := #[]
  for i in [:count] do
    let some lo := parseNat? toks[startIdx + i * 2]! | return none
    let some hi := parseNat? toks[startIdx + i * 2 + 1]! | return none
    acc := acc.push { lo := lo, hi := hi }
  return some acc.toList

private def parseRenameSlots (toks : Array String) (startIdx count : Nat) :
    Option (Array RenameRing.RenameSlotMeta) := Id.run do
  if startIdx + count * 2 > toks.size then
    return none
  let mut acc : Array RenameRing.RenameSlotMeta := #[]
  for i in [:count] do
    let some seq := parseNat? toks[startIdx + i * 2]! | return none
    let some rep := parseNat? toks[startIdx + i * 2 + 1]! | return none
    acc := acc.push { lastUsedSeqId := seq, replayResident := rep != 0 }
  return some acc

private def parseSlotSeqPairs (toks : Array String) (startIdx count : Nat) :
    Option (Array (Nat × Nat)) := Id.run do
  if startIdx + count * 2 > toks.size then
    return none
  let mut acc : Array (Nat × Nat) := #[]
  for i in [:count] do
    let some p := parseNat? toks[startIdx + i * 2]! | return none
    let some c := parseNat? toks[startIdx + i * 2 + 1]! | return none
    acc := acc.push (p, c)
  return some acc

private def handleLine (cmdState : CommandRing.State) (line : String) :
    CommandRing.State × Option String :=
  let toks := (line.trimAscii.toString.splitOn " ").filter (· ≠ "") |>.toArray
  if toks.isEmpty then
    (cmdState, some "")
  else
    match toks[0]! with
    | "quit" => (cmdState, none)
    | "ping" => (cmdState, some "pong")
    | "cmd_init" =>
      match toks[1]? >>= parseNat? with
      | some n =>
        let st := CommandRing.init n
        (st, some (formatCmdState "ok" st))
      | none => (cmdState, some "error bad_args")
    | "cmd_pub" =>
      match CommandRing.pePublish cmdState with
      | some st' => (st', some (formatCmdState "ok" st'))
      | none => (cmdState, some (formatCmdState "err" cmdState))
    | "cmd_adopt" =>
      match CommandRing.unixAdopt cmdState with
      | some st' => (st', some (formatCmdState "ok" st'))
      | none => (cmdState, some (formatCmdState "err" cmdState))
    | "cmd_finish" =>
      match CommandRing.workerFinishDecode cmdState with
      | some st' => (st', some (formatCmdState "ok" st'))
      | none => (cmdState, some (formatCmdState "err" cmdState))
    | "cmd_flush" =>
      let st' := CommandRing.peRequestFlush cmdState
      (st', some (formatCmdState "ok" st'))
    | "cmd_flush_to" =>
      match toks[1]? >>= parseNat? with
      | some target =>
        let st' := CommandRing.peRequestFlushTo cmdState target
        (st', some (formatCmdState "ok" st'))
      | none => (cmdState, some "error bad_args")
    | "cmd_resolve_flush" =>
      if toks.size ≥ 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some reqFlush, some lastAdmitted, some mapSize, some n =>
          if toks.size == 5 + n * 2 then
            match parseSlotSeqPairs toks 5 n with
            | some entries =>
              let resolved := CommandRing.resolveSharedFlushChunkSeq mapSize entries reqFlush lastAdmitted
              (cmdState, some s!"{resolved}")
            | none => (cmdState, some "error bad_args")
          else (cmdState, some "error bad_args")
        | _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "cmd_ack" =>
      let st' := CommandRing.workerAckFlush cmdState
      (st', some (formatCmdState "ok" st'))
    | "cmd_fail" =>
      let st' := CommandRing.enterFailStop cmdState
      (st', some (formatCmdState "ok" st'))
    | "upl_alloc" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some w, some c, some cap, some sz, some cons =>
          let (a', r) := UploadRing.tryAllocate { writeCursor := w, cachedConsumer := c, capacity := cap } sz cons
          (cmdState, some s!"{boolTo01 r.ok} {r.cursor} {r.physOffset} {a'.writeCursor} {a'.cachedConsumer}")
        | _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "upl_alloc_cached" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some w, some c, some cap, some sz, some live =>
          let (a', r) := UploadRing.tryAllocateCached { writeCursor := w, cachedConsumer := c, capacity := cap } sz live
          (cmdState, some s!"{boolTo01 r.ok} {r.cursor} {r.physOffset} {a'.writeCursor} {a'.cachedConsumer}")
        | _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "trk_note" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some mn, some p, some md, some pub, some cur =>
          let st : UploadRing.TrackerState :=
            { maxNotedDeferred := mn, pendingNonDeferred := p,
              maxCompletedDeferred := md, publishedCursor := pub }
          let t' := UploadRing.noteDeferred st cur
          (cmdState, some s!"{t'.maxNotedDeferred} {t'.pendingNonDeferred} {t'.maxCompletedDeferred} {t'.publishedCursor}")
        | _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "trk_nondef" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some mn, some p, some md, some pub, some cur =>
          let st : UploadRing.TrackerState :=
            { maxNotedDeferred := mn, pendingNonDeferred := p,
              maxCompletedDeferred := md, publishedCursor := pub }
          let t' := UploadRing.completeNonDeferred st cur
          (cmdState, some s!"{t'.maxNotedDeferred} {t'.pendingNonDeferred} {t'.maxCompletedDeferred} {t'.publishedCursor}")
        | _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "trk_def" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some mn, some p, some md, some pub, some cur =>
          let st : UploadRing.TrackerState :=
            { maxNotedDeferred := mn, pendingNonDeferred := p,
              maxCompletedDeferred := md, publishedCursor := pub }
          let t' := UploadRing.completeDeferred st cur
          (cmdState, some s!"{t'.maxNotedDeferred} {t'.pendingNonDeferred} {t'.maxCompletedDeferred} {t'.publishedCursor}")
        | _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "uma_alloc" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some w, some cap, some sz, some comp =>
          let (a', r) := UmaConstRing.tryAllocate { writeCursor := w, cachedCompleted := 0, capacity := cap } sz comp
          (cmdState, some s!"{boolTo01 r.ok} {r.cursor} {r.physOffset} {a'.writeCursor}")
        | _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "uma_up" =>
      if toks.size == 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]! with
        | some vb, some ib, some cur, some cap, some comp, some pub =>
          let l := UmaConstRing.umaUpLayout vb ib
          let fits := UmaConstRing.umaUpFits l cur cap
          let live := UmaConstRing.umaUpLive l cur cap comp pub
          (cmdState, some s!"{l.indexOffset} {l.span} {boolTo01 fits} {boolTo01 live}")
        | _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "uma_bank" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some stg, some reg =>
          let b := UmaConstRing.bankForReg stg reg
          let startReg := UmaConstRing.bankStartReg stg b
          let cnt := UmaConstRing.bankRegCount stg b
          let v := UmaConstRing.bankValid stg b cnt
          (cmdState, some s!"{b} {startReg} {cnt} {boolTo01 v}")
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "uma_promote" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some hw, some bc, some cap =>
          (cmdState, some (boolTo01 (UmaConstRing.shouldPromoteStaticUmaBank hw bc cap)))
        | _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "bump_align" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some v, some a =>
          match BumpRingPolicy.alignUpPow2Checked v a with
          | some r => (cmdState, some s!"some {r}")
          | none => (cmdState, some "none")
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "bump_find" =>
      if toks.size ≥ 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]! with
        | some start, some cap, some align, some pay, some tail, some n =>
          match parseSpans toks 7 n with
          | some spans =>
            match BumpRingPolicy.findFreeAlignedOffset start cap align pay tail spans with
            | some off => (cmdState, some s!"some {off}")
            | none => (cmdState, some "none")
          | none => (cmdState, some "error bad_args")
        | _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "bump_nextcap" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some cur, some init, some maxC, some tail =>
          (cmdState, some s!"{BumpRingPolicy.computeNextRingSegmentCapacity cur init maxC tail}")
        | _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "bump_pool" =>
      if toks.size == 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]! with
        | some seg, some act, some init, some maxC, some curP, some maxP =>
          (cmdState, some (boolTo01 (BumpRingPolicy.shouldPoolCompletedRingSegment seg act init maxC curP maxP)))
        | _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "bump_expired" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some comp, some ret, some ttl =>
          (cmdState, some (boolTo01 (BumpRingPolicy.isPooledSegmentExpired comp ret ttl)))
        | _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "bump_note" =>
      if toks.size ≥ 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some cap, some off, some bytes, some n =>
          match parseSpans toks 5 n with
          | some spans =>
            let out := BumpRingPolicy.noteReusedSlice spans cap off bytes
            let parts := out.map (fun sp => s!"{sp.lo} {sp.hi}")
            let tail := if parts.isEmpty then "" else " " ++ String.intercalate " " parts
            (cmdState, some s!"{out.length}{tail}")
          | none => (cmdState, some "error bad_args")
        | _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_select" =>
      if toks.size ≥ 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some act, some comp, some n =>
          match parseRenameSlots toks 4 n with
          | some slots =>
            let ch := RenameRing.selectDiscardRenameSlot slots act comp
            (cmdState, some s!"{ch.selection.toNat} {ch.slotIndex}")
          | none => (cmdState, some "error bad_args")
        | _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_coalesce" =>
      if toks.size == 12 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]!,
              parseNat? toks[9]!, parseNat? toks[10]!, parseNat? toks[11]! with
        | some pObj, some pGen, some pDst, some pSrc, some pSz, some pFl,
          some nObj, some nGen, some nDst, some nSrc, some nFl =>
          let ok := RenameRing.canCoalesceStagedRange
            (UInt64.ofNat pObj) (UInt32.ofNat pGen) (UInt32.ofNat pDst) (UInt32.ofNat pSrc)
            (UInt32.ofNat pSz) (UInt32.ofNat pFl)
            (UInt64.ofNat nObj) (UInt32.ofNat nGen) (UInt32.ofNat nDst) (UInt32.ofNat nSrc)
            (UInt32.ofNat nFl)
          (cmdState, some (boolTo01 ok))
        | _, _, _, _, _, _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_seal" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some disc, some ref =>
          (cmdState, some (boolTo01 (RenameRing.requiresChunkSealBeforeStagedLock (disc != 0) (ref != 0))))
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_packed" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some descSz, some reqSlabs =>
          let l := RenameRing.computePackedDirectRingLayout descSz reqSlabs
          (cmdState, some s!"{boolTo01 l.packed} {l.subStride} {l.totalBackingBytes}")
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_pref_slabs" =>
      if toks.size == 2 then
        match parseNat? toks[1]! with
        | some sz =>
          (cmdState, some s!"{RenameRing.preferredDirectRingSlabs sz}")
        | none => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_plan" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some sz, some avail =>
          let p := RenameRing.planDirectRing sz avail
          (cmdState, some s!"{p.slabs} {p.vaBytes} {boolTo01 p.packed.packed} {p.packed.subStride} {p.packed.totalBackingBytes}")
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_plan_budget" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some sz, some used, some budget =>
          let p := RenameRing.planDirectRingWithBudget sz used budget
          (cmdState, some s!"{p.slabs} {p.vaBytes} {boolTo01 p.packed.packed} {p.packed.subStride} {p.packed.totalBackingBytes}")
        | _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_plan_bytes" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some sz, some cnt =>
          (cmdState, some s!"{RenameRing.directRingPlanBytes sz cnt}")
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_budget_cap" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some sz, some used, some budget =>
          (cmdState, some s!"{RenameRing.directRingBudgetSlabCapForSize sz used budget}")
        | _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_trim" =>
      if toks.size ≥ 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]! with
        | some act, some dirSlabs, some comp, some minK, some ttl, some n =>
          match parseRenameSlots toks 7 n with
          | some slots =>
            let k := RenameRing.computeRenameRingTrimCount slots act dirSlabs comp minK ttl
            (cmdState, some s!"{k}")
          | none => (cmdState, some "error bad_args")
        | _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_patch" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some bSz, some lSz, some busy =>
          (cmdState, some (boolTo01 (RenameRing.shouldUseManagedPartialGpuPatch bSz lSz (busy != 0))))
        | _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_managed_uma_plan" =>
      if toks.size == 8 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]!,
              parseNat? toks[7]! with
        | some bSz, some lSz, some ro, some busy, some pCnt, some pBytes, some ov =>
          (cmdState, some s!"{(RenameRing.planManagedUmaLockAction bSz lSz (ro != 0) (busy != 0) pCnt pBytes (ov != 0)).toNat}")
        | _, _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_defer_managed_ingest" =>
      if toks.size == 9 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]!,
              parseNat? toks[7]!, parseNat? toks[8]! with
        | some adm, some mgr, some ns, some ncs, some ro, some ndtu, some bSz, some lSz =>
          (cmdState, some (boolTo01 (RenameRing.canDeferManagedLockRingIngest
            (adm != 0) (mgr != 0) (ns != 0) (ncs != 0) (ro != 0) (ndtu != 0) bSz lSz)))
        | _, _, _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "ren_flush_ordered_patch" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some afterSeq, some nextSeq =>
          (cmdState, some (boolTo01 (RenameRing.shouldFlushOrderedManagedPatchBeforeSlot afterSeq nextSeq)))
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "cmd_prefix_streak" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some streak, some prevSub, some comp =>
          (cmdState, some s!"{CommandRing.stepPrefixGpuIdleStreak streak prevSub comp}")
        | _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "cmd_prefix_pub" =>
      if toks.size == 11 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]!,
              parseNat? toks[7]!, parseNat? toks[8]!, parseNat? toks[9]!,
              parseNat? toks[10]! with
        | some first, some recs, some grouped, some sleeping, some failed,
          some prod, some cons, some subPres, some compPres, some streak =>
          (cmdState, some (boolTo01 (CommandRing.shouldPublishCommandPrefix
            (first != 0) recs (grouped != 0) (sleeping != 0) (failed != 0)
            prod cons subPres compPres streak)))
        | _, _, _, _, _, _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "cmd_def_timeout" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some hasDef, some openPass =>
          (cmdState, some s!"{CommandRing.deferredCbWaitTimeoutMs (hasDef != 0) (openPass != 0)}")
        | _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | "cmd_def_post" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some passOpen, some passes, some queries, some hasNext, some hasInFlight =>
          (cmdState, some s!"{CommandRing.classifyDeferredCbPostChunkActionCode (passOpen != 0) passes queries (hasNext != 0) (hasInFlight != 0)}")
        | _, _, _, _, _ => (cmdState, some "error bad_args")
      else (cmdState, some "error bad_args")
    | _ => (cmdState, some "error unknown_cmd")

def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut cmdState := CommandRing.init 4
  repeat do
    let line ← stdin.getLine
    if line.isEmpty then
      break
    let (nextState, respOpt) := handleLine cmdState line
    cmdState := nextState
    match respOpt with
    | none => break
    | some "" => pure ()
    | some resp =>
      stdout.putStrLn resp
      stdout.flush
