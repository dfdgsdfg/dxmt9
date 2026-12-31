import Dxmt9Formal

/-!
# Executable Lean 4 Differential Oracle (`dxmt9-formal-lean-oracle`, R-VERIF-12..16)

Line-oriented stdin/stdout oracle for Tier 1b, Tier 2a–2c, and Tier 3
differential C++ specs (`dxmt9-formal-lean-differential-spec`).
-/

private def parseNat? (s : String) : Option Nat := s.toNat?
private def bool01 (b : Bool) : String := if b then "1" else "0"

private def parsePassPlan (toks : Array String) (idx : Nat) : List Dxmt9Reduction.PassReduction.PassOp :=
  if h : idx < toks.size then
    match toks[idx] with
    | "C" =>
      if idx + 2 < toks.size then
        match parseNat? toks[idx + 1]!, parseNat? toks[idx + 2]! with
        | some rt, some val =>
          .fullClear rt val :: parsePassPlan toks (idx + 3)
        | _, _ => []
      else []
    | "B" =>
      if idx + 2 < toks.size then
        match parseNat? toks[idx + 1]!, parseNat? toks[idx + 2]! with
        | some src, some dst =>
          .blit src dst :: parsePassPlan toks (idx + 3)
        | _, _ => []
      else []
    | "R" =>
      -- R <rt> <loadTag:0=load,1=clear,2=dontCare> <clearVal> <opTag> <samp0> (99=none)
      if idx + 5 < toks.size then
        match parseNat? toks[idx + 1]!, parseNat? toks[idx + 2]!, parseNat? toks[idx + 3]!,
              parseNat? toks[idx + 4]!, parseNat? toks[idx + 5]! with
        | some rt, some ldTag, some clrVal, some opTag, some samp =>
          let ld :=
            if ldTag == 0 then Dxmt9Reduction.PassReduction.PassLoad.load
            else if ldTag == 1 then .clear clrVal
            else .dontCare
          let sampList := if samp == 99 then [] else [samp]
          .render { rt := rt, load := ld, store := .store, sampled := sampList, opTag := opTag } ::
            parsePassPlan toks (idx + 6)
        | _, _, _, _, _ => []
      else []
    | _ => []
  else []
termination_by toks.size - idx

private def countDontCareStores : List Dxmt9Reduction.PassReduction.PassOp → Nat
  | [] => 0
  | .render p :: rest =>
    (if p.store == .dontCare then 1 else 0) + countDontCareStores rest
  | _ :: rest => countDontCareStores rest

private def parseConstWrites (toks : Array String) (idx : Nat) : List Dxmt9Reduction.TraceReduction.ConstWrite :=
  if h : idx + 1 < toks.size then
    match parseNat? toks[idx], parseNat? toks[idx + 1] with
    | some reg, some val =>
      { reg := reg, val := val } :: parseConstWrites toks (idx + 2)
    | _, _ => []
  else []
termination_by toks.size - idx

private def parseNatList (toks : Array String) (idx : Nat) : List Nat :=
  if h : idx < toks.size then
    match parseNat? toks[idx] with
    | some n => n :: parseNatList toks (idx + 1)
    | none => []
  else []
termination_by toks.size - idx

-- Stateful trace validator for shrinker oracle:
-- op 0 = push (legal if depth < cap), op 1 = pop (legal if depth > 0), op 2 = nop (always legal).
private def ringDepthStep (cap : Nat) (depth op : Nat) : Option Nat :=
  if op == 0 then if depth < cap then some (depth + 1) else none
  else if op == 1 then if depth > 0 then some (depth - 1) else none
  else if op == 2 then some depth
  else none

-- Bug witness: trace reaches depth >= bugDepth AND subsequently executes a pop (op 1).
private def reachesDepthThenPops (bugDepth : Nat) (ops : List Nat) : Bool :=
  let rec go (d : Nat) (hit : Bool) : List Nat → Bool
    | [] => false
    | op :: rest =>
      if op == 0 then
        let d' := d + 1
        go d' (hit || d' ≥ bugDepth) rest
      else if op == 1 then
        if hit then true else go (d - 1) hit rest
      else
        go d hit rest
  go 0 false ops

private structure OracleState where
  wl : Dxmt9Lifetime.WaterlineState := {}
  stall : Dxmt9Query.PeQueryStallState := {}
  budget : Dxmt9Query.PeOcclusionHintBudgetState := {}

private def subpassGateToNat : Dxmt9Pass.SubpassReplayGate → Nat
  | .allow => 0
  | .blockedQuery => 1
  | .blockedUmaNoRing => 2

private def handleLine (st : OracleState) (line : String) :
    OracleState × Option String :=
  let toks := (line.trimAscii.toString.splitOn " ").filter (· ≠ "") |>.toArray
  if toks.isEmpty then
    (st, some "")
  else
    match toks[0]! with
    | "quit" => (st, none)
    | "ping" => (st, some "pong")
    -- Tier 1b: TBDR subresource mask & subpass/overwrite predicates
    | "tbdr_subres" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some mip, some sl => (st, some s!"{Dxmt9Pass.subresourceMask mip sl}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_replay_gate" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some hq, some hu, some hr =>
          let g := Dxmt9Pass.evalSubpassReplayGate (hq != 0) (hu != 0) (hr != 0)
          (st, some s!"{subpassGateToNat g} {bool01 (Dxmt9Pass.allowIslandHoist (hu != 0))}")
        | _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_island_policy" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some hq, some hu, some hs, some hup, some hr =>
          let g := Dxmt9Pass.evalSubpassReplayGateEx (hq != 0) (hu != 0) (hs != 0) (hr != 0)
          let h := Dxmt9Pass.allowIslandHoistEx (hu != 0) (hs != 0) (hup != 0)
          (st, some s!"{subpassGateToNat g} {bool01 h}")
        | _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_schedule_gate" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some hu, some hs, some hup, some hr, some hat =>
          let ok := Dxmt9Pass.allowIslandSchedule (hu != 0) (hs != 0) (hup != 0) (hr != 0) (hat != 0)
          (st, some (bool01 ok))
        | _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_coalesce_pair" =>
      if toks.size == 9 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]! with
        | some pv, some cv, some stg, some ss, some oi, some cc, some sr, some cf =>
          let ok := Dxmt9Pass.canCoalesceScheduledPair
            (pv != 0) (cv != 0) (stg != 0) (ss != 0) (oi != 0) (cc != 0) (sr != 0) (cf != 0)
          (st, some (bool01 ok))
        | _, _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_group_store_hints" =>
      if toks.size == 8 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]! with
        | some gv, some inv, some tcd, some tdd, some tdfc, some tdfd, some topen =>
          let h := Dxmt9Pass.finalizeGroupStoreHints
            (gv != 0) (inv != 0) tcd tdd tdfc (tdfd != 0) (topen != 0)
          (st, some s!"{h.colorDiscardMask} {h.dsDiscardMask} {h.deferColorStoreMask} {bool01 h.deferDsStore} {bool01 h.openAtChunkEnd}")
        | _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_pair_gate" =>
      if toks.size == 8 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]! with
        | some sc, some pn, some qr, some hs, some hr, some bc, some bu =>
          let ord := Dxmt9Pass.evalSubpassPairGateOrd
            (sc != 0) (pn != 0) (qr != 0) (hs != 0) (hr != 0) (bc != 0) (bu != 0)
          (st, some s!"{ord}")
        | _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_pair_prefilter" =>
      if toks.size == 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]! with
        | some fr, some po, some sr, some dc, some sc, some sh =>
          let ord := Dxmt9Pass.evalFusionPairPreFilterOrd
            (fr != 0) (po != 0) (sr != 0) (dc != 0) (sc != 0) sh
          (st, some s!"{ord}")
        | _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_slot_prefilter" =>
      if toks.size == 8 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]! with
        | some iv, some ip, some pk, some pv, some pp, some vk, some vv =>
          let ord := Dxmt9Pass.evalConsumerSlotPreRejectOrd
            (iv != 0) (ip != 0) (pk != 0) (pv != 0) (pp != 0) (vk != 0) (vv != 0)
          (st, some s!"{ord}")
        | _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_combine_prefilter" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some w, some p, some v =>
          let ord := Dxmt9Pass.combineConsumerPreRejectOrd w (p != 0) (v != 0)
          (st, some s!"{ord}")
        | _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_vs_pos_xform" =>
      if toks.size == 2 then
        match parseNat? toks[1]! with
        | some k =>
          let v := bool01 (Dxmt9Pass.vsPosTransformIsValid k)
          let d := bool01 (Dxmt9Pass.vsPosTransformIsDirectNdc k)
          let m := bool01 (Dxmt9Pass.vsPosTransformIsMatrix k)
          let w1 := bool01 (Dxmt9Pass.vsPosTransformForcesWOne k)
          (st, some s!"{v} {d} {m} {w1}")
        | none => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_upload_lookup" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some off, some dst, some sz, some disc =>
          let ord := Dxmt9Pass.evalPendingUploadRangeLookup off dst sz (disc != 0)
          (st, some s!"{ord}")
        | _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_alpha_always" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some en, some fn => (st, some (bool01 (Dxmt9Pass.alphaTestIsAlwaysPass en fn)))
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_stencil_always" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some en, some fn, some ts, some ccw =>
          (st, some (bool01 (Dxmt9Pass.stencilTestIsAlwaysPass en fn ts ccw)))
        | _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "pass_blend_opaque" =>
      if toks.size == 9 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]! with
        | some en, some sr, some dr, some or_, some sep, some sa, some da, some oa =>
          (st, some (bool01 (Dxmt9Pass.blendIsOpaqueOverwrite en sr dr or_ sep sa da oa)))
        | _, _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    -- Tier 2a: mark/reclaim + stateful ReplayWaterlineTracker
    | "life_reclaim" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some dp, some lu, some comp =>
          (st, some (bool01 (Dxmt9Lifetime.canReclaimRecord (dp != 0) lu comp)))
        | _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "life_stamp" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some cur, some stVal => (st, some s!"{Dxmt9Lifetime.markStampUpper cur stVal}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "wl_reset" => ({ st with wl := {} }, some "0")
    | "wl_begin" =>
      let (wl', tok) := Dxmt9Lifetime.beginToken st.wl
      ({ st with wl := wl' }, some s!"{tok} {wl'.completedWaterline}")
    | "wl_end" =>
      match toks[1]? >>= parseNat? with
      | some tok =>
        let wl' := Dxmt9Lifetime.endToken st.wl tok
        ({ st with wl := wl' }, some s!"{wl'.completedWaterline}")
      | none => (st, some "error bad_args")
    | "wl_resident" =>
      match toks[1]? >>= parseNat? with
      | some seq => (st, some (bool01 (Dxmt9Lifetime.isResident st.wl seq)))
      | none => (st, some "error bad_args")
    -- Readback staging buffer pool & source residency policy
    | "rb_bucket" =>
      if toks.size == 2 then
        match parseNat? toks[1]! with
        | some req => (st, some s!"{Dxmt9Lifetime.readbackStagingBucketBytes req}")
        | none => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "rb_reuse" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some sc, some cap, some bkt, some lu, some comp =>
          (st, some (bool01 (Dxmt9Lifetime.readbackStagingSlotCanReuse sc cap bkt lu comp)))
        | _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "rb_release" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some sub, some done =>
          (st, some s!"{Dxmt9Lifetime.readbackStagingReleaseNextState sub (done != 0)}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "rb_reclaim" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some sc, some ret, some comp =>
          (st, some (bool01 (Dxmt9Lifetime.readbackStagingCanReclaimRetired sc ret comp)))
        | _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "rb_evict" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some sc, some lu, some comp =>
          (st, some (bool01 (Dxmt9Lifetime.readbackStagingCanEvictSlot sc lu comp)))
        | _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "rb_budget" =>
      if toks.size == 4 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]! with
        | some live, some tot, some bkt =>
          (st, some (bool01 (Dxmt9Lifetime.readbackStagingFitsBudget live tot bkt)))
        | _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "rb_src_res" =>
      if toks.size == 6 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]! with
        | some al, some res, some up, some ph, some hh =>
          (st, some s!"{Dxmt9Lifetime.readbackSourceResidencyMode (al != 0) (res != 0) (up != 0) (ph != 0) (hh != 0)}")
        | _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    -- Tier 2b: Query replay receipt, PE stall tracker & occlusion hint budget
    | "qry_receipt" =>
      if toks.size == 5 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]! with
        | some cap, some adm, some rep, some term =>
          let r := Dxmt9Query.classifyReplayReceipt cap adm rep (term != 0)
          (st, some s!"{r.toNat}")
        | _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "qry_stall_reset" =>
      match toks[1]? >>= parseNat? with
      | some pol =>
        ({ st with stall := { policy := Dxmt9Query.PeQueryStallPolicy.fromNat pol } }, some "ok")
      | none => (st, some "error bad_args")
    | "qry_stall_end" =>
      match toks[1]? >>= parseNat? with
      | some ec =>
        let (stall', hint) := Dxmt9Query.peQueryStallOnEnd st.stall (ec != 0)
        ({ st with stall := stall' }, some (bool01 hint))
      | none => (st, some "error bad_args")
    | "qry_stall_pending" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some fl, some ce =>
          let stall' := Dxmt9Query.peQueryStallNotePending st.stall (fl != 0) (ce != 0)
          ({ st with stall := stall' }, some "ok")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "qry_budget_reset" => ({ st with budget := {} }, some "ok")
    | "qry_budget_end" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some owns, some ep =>
          let (b', ok) := Dxmt9Query.peOcclusionBudgetOnQualifiedEnd st.budget (owns != 0) ep
          ({ st with budget := b' },
           some s!"{bool01 ok} {bool01 (Dxmt9Query.peOcclusionBudgetGroupPending b')} {bool01 (Dxmt9Query.peOcclusionBudgetReadyForDraw b')}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "qry_budget_boundary" =>
      match toks[1]? >>= parseNat? with
      | some isB =>
        let b' := Dxmt9Query.peOcclusionBudgetOnBoundary st.budget (isB != 0)
        ({ st with budget := b' },
         some s!"{bool01 (Dxmt9Query.peOcclusionBudgetGroupPending b')} {bool01 (Dxmt9Query.peOcclusionBudgetReadyForDraw b')}")
      | none => (st, some "error bad_args")
    | "qry_budget_draw" =>
      if toks.size == 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some live, some ep =>
          let (b', cut) := Dxmt9Query.peOcclusionBudgetBeforeDraw st.budget (live != 0) ep
          ({ st with budget := b' },
           some s!"{bool01 cut} {bool01 (Dxmt9Query.peOcclusionBudgetGroupPending b')} {bool01 (Dxmt9Query.peOcclusionBudgetReadyForDraw b')}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "qry_budget_close" =>
      match toks[1]? >>= parseNat? with
      | some pub =>
        let b' := Dxmt9Query.peOcclusionBudgetOnWriterClosed st.budget (pub != 0)
        ({ st with budget := b' },
         some s!"{bool01 (Dxmt9Query.peOcclusionBudgetGroupPending b')} {bool01 (Dxmt9Query.peOcclusionBudgetReadyForDraw b')}")
      | none => (st, some "error bad_args")
    -- Tier 2c: Wire V2 chunk geometry, record slice & section slice
    | "wire_geom" =>
      if toks.size == 12 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]!,
              parseNat? toks[9]!, parseNat? toks[10]!, parseNat? toks[11]! with
        | some blobSz, some ver, some hdrB, some recS, some hdlS, some rtOff, some rCnt,
          some htOff, some hCnt, some paOff, some paB =>
          let hdr : Dxmt9Wire.ChunkHeader :=
            { version := ver, headerBytes := hdrB, recordStride := recS, handleStride := hdlS
            , recordTableOffset := rtOff, recordCount := rCnt, handleTableOffset := htOff
            , handleCount := hCnt, payloadArenaOffset := paOff, payloadArenaBytes := paB }
          (st, some (bool01 (Dxmt9Wire.validateChunkGeometry blobSz hdr)))
        | _, _, _, _, _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "wire_rec_slice" =>
      if toks.size == 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]! with
        | some paB, some hCnt, some pOff, some pSz, some fH, some hc =>
          let hdr : Dxmt9Wire.ChunkHeader :=
            { version := Dxmt9Wire.kChunkVersion, headerBytes := Dxmt9Wire.kHeaderBytes
            , recordStride := Dxmt9Wire.kRecordStride, handleStride := Dxmt9Wire.kHandleStride
            , recordTableOffset := Dxmt9Wire.kHeaderBytes, recordCount := 1
            , handleTableOffset := Dxmt9Wire.kHeaderBytes + Dxmt9Wire.kRecordStride
            , handleCount := hCnt
            , payloadArenaOffset := Dxmt9Wire.kHeaderBytes + Dxmt9Wire.kRecordStride + hCnt * Dxmt9Wire.kHandleStride
            , payloadArenaBytes := paB }
          let rec_ : Dxmt9Wire.RecordSlice :=
            { payloadOffset := pOff, payloadSize := pSz, firstHandle := fH, handleCount := hc }
          (st, some (bool01 (Dxmt9Wire.validateRecordSlice hdr rec_)))
        | _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "wire_sec_slice" =>
      if toks.size == 9 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]! with
        | some recPaySz, some secTabOff, some secCnt, some secPayOff,
          some elemSz, some cnt, some payOff, some byteSz =>
          let sec : Dxmt9Wire.SectionDesc :=
            { elementSize := elemSz, count := cnt, payloadOffset := payOff, byteSize := byteSz }
          (st, some (bool01 (Dxmt9Wire.validateSectionSlice recPaySz secTabOff secCnt secPayOff sec)))
        | _, _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    -- Tier 3: AIR sampler cache axes & VS direct constant banks
    | "air_axes" =>
      if toks.size == 11 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!, parseNat? toks[4]!,
              parseNat? toks[5]!, parseNat? toks[6]!, parseNat? toks[7]!, parseNat? toks[8]!,
              parseNat? toks[9]!, parseNat? toks[10]! with
        | some boundM, some halfM, some f4M, some x8M, some depM, some shM,
          some unb, some samp, some decl, some ps1 =>
          let ctx : Dxmt9ShaderPolicy.AirSamplerContext :=
            { boundTexMask := boundM, halfSampleSafeMask := halfM, fetch4SamplerMask := f4M
            , x8AlphaOneTextureMask := x8M, sampledDepthTextureMask := depM
            , shadowCompareMask := shM, unboundTextureFallback := unb != 0
            , textureTypes := fun s => (s % 4) + 1 }
          let ax := Dxmt9ShaderPolicy.makeAirSamplerCacheAxes ctx samp decl (ps1 != 0)
          (st, some s!"{ax.sampledSamplers} {ax.declaredSamplers} {ax.boundTextureMask} {ax.halfSampleSafeMask} {ax.fetch4SamplerMask} {ax.x8AlphaOneTextureMask} {ax.sampledDepthTextureMask} {ax.shadowCompareMask} {bool01 ax.unboundTextureFallback}")
        | _, _, _, _, _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | "vs_bank_reg" =>
      match toks[1]? >>= parseNat? with
      | some reg =>
        let b := Dxmt9ShaderPolicy.vsDirectBankForReg reg
        let sr := Dxmt9ShaderPolicy.vsDirectBankStartReg b
        let rc := Dxmt9ShaderPolicy.vsDirectBankRegCount b
        let loc := Dxmt9ShaderPolicy.vsDirectBankLocalOffset reg
        let slot := Dxmt9ShaderPolicy.vsDirectBankMetalSlot b
        (st, some s!"{b} {sr} {rc} {loc} {slot}")
      | none => (st, some "error bad_args")
    | "vs_bank_upload" =>
      if toks.size == 7 then
        match parseNat? toks[1]!, parseNat? toks[2]!, parseNat? toks[3]!,
              parseNat? toks[4]!, parseNat? toks[5]!, parseNat? toks[6]! with
        | some usedM, some staleM, some idx, some ever, some val, some upB =>
          let d := Dxmt9ShaderPolicy.decideVsBankUpload usedM staleM (idx != 0) (ever != 0)
            (val != 0) upB
          (st, some s!"{bool01 d.useDummy} {bool01 d.needUpload} {d.floatCount} {d.uploadBytes}")
        | _, _, _, _, _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    -- Part A: Safe multi-pass reduction (store elision, clear fusion, blit hoist)
    | "pass_reduce" =>
      if toks.size >= 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some liveMask, some undef =>
          let liveOut : Nat → Bool := fun a => ((liveMask >>> a) &&& 1) != 0
          let plan := parsePassPlan toks 3
          let red := Dxmt9Reduction.PassReduction.reducePassPlan liveOut plan
          let initMem : Dxmt9Reduction.PassReduction.AttachMem := fun a => (a + 1) * 10
          let mOrig := Dxmt9Reduction.PassReduction.evalPlan undef initMem plan
          let mRed := Dxmt9Reduction.PassReduction.evalPlan undef initMem red
          let allLiveEq := [0, 1, 2, 3].all fun a => !liveOut a || mRed a == mOrig a
          let dcCnt := countDontCareStores red
          (st, some s!"{red.length} {dcCnt} {bool01 allLiveEq} {mRed 0} {mRed 1} {mRed 2} {mRed 3}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    -- Part A: Safe constant-write coalescing
    | "const_coalesce" =>
      let ws := parseConstWrites toks 1
      let red := Dxmt9Reduction.TraceReduction.coalesceConstWrites ws
      let rf0 : Dxmt9Reduction.TraceReduction.RegFile := fun _ => 0
      let rOrig := Dxmt9Reduction.TraceReduction.evalConstWrites rf0 ws
      let rRed := Dxmt9Reduction.TraceReduction.evalConstWrites rf0 red
      let eq8 := [0, 1, 2, 3, 4, 5, 6, 7].all fun i => rRed i == rOrig i
      (st, some s!"{red.length} {bool01 eq8} {rRed 0} {rRed 1} {rRed 2} {rRed 3} {rRed 4} {rRed 5} {rRed 6} {rRed 7}")
    -- Part B: Safe 1-minimal counterexample shrinker (well-founded, zero fuel)
    | "shrink_witness" =>
      if toks.size >= 3 then
        match parseNat? toks[1]!, parseNat? toks[2]! with
        | some cap, some bugDepth =>
          let trace := parseNatList toks 3
          let step := ringDepthStep cap
          let fails := reachesDepthThenPops bugDepth
          let shrunk := Dxmt9Reduction.Shrinker.shrinkToFixpoint step 0 fails trace
          let valid := Dxmt9Reduction.Shrinker.isValidTrace step 0 shrunk
          let stillFail := fails shrunk
          let oneMin := (List.range shrunk.length).all fun i =>
            !(Dxmt9Reduction.Shrinker.isWitness step 0 fails (Dxmt9Reduction.Shrinker.deleteAt shrunk i))
          (st, some s!"{shrunk.length} {bool01 valid} {bool01 stillFail} {bool01 oneMin}")
        | _, _ => (st, some "error bad_args")
      else (st, some "error bad_args")
    | _ => (st, some "error unknown_cmd")

def main : IO Unit := do
  let stdin ← IO.getStdin
  let stdout ← IO.getStdout
  let mut st : OracleState := {}
  repeat do
    let line ← stdin.getLine
    if line.isEmpty then break
    let (st', respOpt) := handleLine st line
    st := st'
    match respOpt with
    | none => break
    | some "" => pure ()
    | some resp =>
      stdout.putStrLn resp
      stdout.flush
