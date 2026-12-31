import Dxmt9Semantics

/-!
# Pinned Headline Theorem Signatures for `Dxmt9Semantics` (`R-VERIF-17.4`)

Proof-only signature audit pinning exact types of headline theorems across
`Dxmt9Semantics` (including all `MANIFEST.toml` `required_theorems`,
`SubresourceLockFsm` `stepPeDirectRingLease_*` FSM safety, `TbdrPassKernel`
typed-decision equivalence, and domain headline theorems).
Never imported by `Dxmt9Semantics.lean`, `OracleMain.lean`, or `CodegenMain.lean`.
-/

-- Priority 1 (R-VERIF-18): Coordinate, Rasterization & Screen-Space Semantics

example : ∀ (vp : Dxmt9Semantics.Coord.Viewport)
    (nx ny : Dxmt9Semantics.RatQ),
    have m :=
      Dxmt9Semantics.Coord.semMetalNdcToFb vp (Dxmt9Semantics.Coord.applyHalfPixelFixupNdc vp nx ny).fst
        (Dxmt9Semantics.Coord.applyHalfPixelFixupNdc vp nx ny).snd;
    have l := Dxmt9Semantics.Coord.liftD3d9ScreenToMetalFb (Dxmt9Semantics.Coord.semD3d9NdcToScreen vp nx ny);
    m.fst ≈ l.fst ∧ m.snd ≈ l.snd :=
  Dxmt9Semantics.Coord.half_pixel_fixup_lifts_d3d9_to_metal_center

example : ∀ (vp : Dxmt9Semantics.Coord.Viewport)
    (cx cy cz cw : Dxmt9Semantics.RatQ) (hcw : 0 < cw.num),
    match Dxmt9Semantics.Coord.applyHalfPixelFixupClip vp cx cy cz cw with
    | (cx', cy', _, _) =>
      have nx := cx.divPos cw (by omega);
      have ny := cy.divPos cw (by omega);
      have nx' := cx'.divPos cw (by omega);
      have ny' := cy'.divPos cw (by omega);
      nx' ≈ (Dxmt9Semantics.Coord.applyHalfPixelFixupNdc vp nx ny).fst ∧
        ny' ≈ (Dxmt9Semantics.Coord.applyHalfPixelFixupNdc vp nx ny).snd :=
  Dxmt9Semantics.Coord.half_pixel_fixup_clip_div_equiv

example : ∀ (sx sy : Dxmt9Semantics.RatQ),
    have vpos := Dxmt9Semantics.Coord.vposFromMetalFrag (Dxmt9Semantics.Coord.liftD3d9ScreenToMetalFb (sx, sy));
    vpos.fst ≈ sx ∧ vpos.snd ≈ sy :=
  Dxmt9Semantics.Coord.vpos_recovers_d3d9_pixel_coord

example : ∀ (mode : Dxmt9Semantics.Coord.D3dCullMode)
    (isCw : Bool),
    Dxmt9Semantics.Coord.semMetalCullsTriangle (Dxmt9Semantics.Coord.toMetalCullMode mode) isCw =
        Dxmt9Semantics.Coord.semD3d9CullsTriangle mode isCw ∧
      Dxmt9Semantics.Coord.semMetalVfaceSign isCw = Dxmt9Semantics.Coord.semD3d9VfaceSign isCw :=
  Dxmt9Semantics.Coord.cull_and_vface_preserve_d3d9_orientation

example : ∀ (attW attH : Nat) (l t r b : Int),
    have sc := Dxmt9Semantics.Coord.clipScissorRect attW attH l t r b;
    sc.x + sc.w ≤ attW ∧ sc.y + sc.h ≤ attH :=
  Dxmt9Semantics.Coord.scissor_clip_contained

example : ∀ (vp : Dxmt9Semantics.Coord.Viewport) (cx cy cz cw : Dxmt9Semantics.RatQ),
    (Dxmt9Semantics.Coord.applyHalfPixelFixupClip vp cx cy cz cw).snd.snd.fst = cz :=
  Dxmt9Semantics.Coord.clip_z_preserved

-- Reflected SubresourceLockFsm & PE Direct-Ring Lease FSM Safety (Stage 1-B1)

example : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState.wf {} :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_init_wf

example : ∀
    (st : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState)
    (ev : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent),
    ev.tag = Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag.configure →
      (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).effect.tag =
          Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffectTag.applyConfigure →
        have st' := (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).next;
        st.enabled = false ∧
          st'.enabled = true ∧
            st'.active = true ∧
              2 ≤ st'.slabCount ∧
                st'.slabCount ≤ Dxmt9Rings.RenameRing.kDirectRingMaxSlabs ∧
                  st'.activeSlab < st'.slabCount ∧ ev.minSize ≤ st'.slabSize :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_configure_bounds

example : ∀
    (st : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState)
    (ev : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent),
    ev.tag = Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag.commitSlabSwitch →
      st.enabled = false →
        Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev =
          { next := st,
            effect := { tag := Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffectTag.rejectSlabSwitch } } :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_commitSlabSwitch_disabled_rejected

example : ∀
    (st : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState)
    (ev : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent),
    ev.tag = Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag.commitSlabSwitch →
      ev.newSlab ≥ st.slabCount →
        Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev =
          { next := st,
            effect := { tag := Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffectTag.rejectSlabSwitch } } :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_commitSlabSwitch_oob_rejected

example : ∀
    (st : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState)
    (ev : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent),
    st.wf → (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).next.wf :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_preserves_wf

example : ∀
    (st : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState)
    (ev : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent),
    ev.tag = Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag.stampOutgoing →
      (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).effect.tag =
          Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEffectTag.writeSlabStamp →
        st.active = true ∧
          st.activeSlab < st.slabCount ∧
            (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).effect.slabIndex = st.activeSlab ∧
              (st.activeSlabSwitchSeq > ev.producerSeq →
                ev.producerSeq + 1 ≤ (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).effect.stampSeq) :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_stamp_requires_active_and_covers_uncommitted_switch

example : ∀
    (st : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState)
    (ev : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent),
    ev.tag = Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag.exitToFallback →
      (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).next.active = false ∧
        (st.active = true →
            ev.stampedOutgoing = false →
              (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).next.enabled = false) ∧
          (st.active = false → (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).next.enabled = st.enabled) :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_exit_unstamped_active_clears_enabled

example : ∀
    (st : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseState)
    (ev : Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEvent),
    ev.tag = Dxmt9Semantics.SubresourceLockFsm.PeDirectRingLeaseEventTag.noteWritableLock →
      st.priorWritableLocks ≤ Dxmt9Semantics.SubresourceLockFsm.kPeDirectRingWarmupWrites →
        (Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease st ev).next.priorWritableLocks ≤
          Dxmt9Semantics.SubresourceLockFsm.kPeDirectRingWarmupWrites :=
  Dxmt9Semantics.SubresourceLockFsm.stepPeDirectRingLease_noteWritableLock_bounded

example : ∀
    (kind : Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind)
    (curState : Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag),
    curState ≠ Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag.idle →
      ∀ (hasUserMemory hasWireObject haveDesc isRtOrDs : Bool) (pool usage : Nat) (isFullExtent : Bool)
        (sanitizedFlags : Nat)
        (sanitizeOk defaultPoolAllowed written allowUmaFastPath writableInitialManagedLock hasPendingUmaUpload
          umaUploadCompleted : Bool),
        have p :=
          Dxmt9Semantics.SubresourceLockFsm.planPeSubresourceLock kind curState hasUserMemory hasWireObject haveDesc
            isRtOrDs pool usage isFullExtent sanitizedFlags sanitizeOk defaultPoolAllowed written allowUmaFastPath
            writableInitialManagedLock hasPendingUmaUpload umaUploadCompleted;
        p.rejectInvalidCall = true ∧ p.route = Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockRoute.reject :=
  Dxmt9Semantics.SubresourceLockFsm.peSubresourceLock_nonIdle_rejects

example : ∀
    (kind : Dxmt9Semantics.SubresourceLockFsm.PeSubresourceKind)
    (curState : Dxmt9Semantics.SubresourceLockFsm.SubresourceLockTag)
    (hasUserMemory hasWireObject haveDesc isRtOrDs : Bool) (pool usage : Nat) (isFullExtent : Bool) (sanitizedFlags : Nat)
    (sanitizeOk defaultPoolAllowed written allowUmaFastPath writableInitialManagedLock hasPendingUmaUpload
      umaUploadCompleted : Bool),
    (Dxmt9Semantics.SubresourceLockFsm.planPeSubresourceLock kind curState hasUserMemory hasWireObject haveDesc isRtOrDs
            pool usage isFullExtent sanitizedFlags sanitizeOk defaultPoolAllowed written allowUmaFastPath
            writableInitialManagedLock hasPendingUmaUpload umaUploadCompleted).route =
        Dxmt9Semantics.SubresourceLockFsm.PeSubresourceLockRoute.tryUmaFastPath →
      have eff :=
        Dxmt9Semantics.SubresourceLockFsm.applyInitialManagedLockRule kind haveDesc written isFullExtent pool
          sanitizedFlags writableInitialManagedLock;
      isFullExtent = true ∧
        eff &&& Dxmt9Semantics.SubresourceLockFsm.kD3DLockReadOnly = 0 ∧
          (written = false ∨ eff &&& Dxmt9Semantics.SubresourceLockFsm.kD3DLockDiscard ≠ 0) ∧
            isRtOrDs = false ∧
              (pool = Dxmt9Semantics.SubresourceLockFsm.kD3DPoolManaged ∨
                pool = Dxmt9Semantics.SubresourceLockFsm.kD3DPoolDefault ∧
                  usage &&& Dxmt9Semantics.SubresourceLockFsm.kD3DUsageDynamic ≠ 0) :=
  Dxmt9Semantics.SubresourceLockFsm.peSubresourceLock_uma_requires_fresh_or_discard_and_writable

example : ∀
    (sem : Dxmt9Semantics.SubresourceLockFsm.D3d9DynamicBufferSem) (src oldDst patch : Nat → Nat) (touched : Nat → Bool)
    (prevValidEnd off size activeSlab dstSlab completedSeq : Nat) (direct : Bool) (lastUse : Nat → Nat),
    (∀ (a : Nat), a < sem.bufSize → sem.written a = true → src a = sem.bytes a) →
      (∀ (a : Nat), a < sem.bufSize → sem.written a = true → a < prevValidEnd) →
        Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeSlab dstSlab direct (lastUse dstSlab) completedSeq = true →
          have dstAfter :=
            Dxmt9Semantics.SubresourceLockFsm.applyPartialWrite
              (Dxmt9Semantics.SubresourceLockFsm.copyPrefix src oldDst prevValidEnd) patch off size touched;
          have sem' := Dxmt9Semantics.SubresourceLockFsm.semApplyPreservingWrite sem off size patch touched;
          (∀ (a : Nat), a < sem.bufSize → sem'.written a = true → dstAfter a = sem'.bytes a) ∧
            lastUse dstSlab ≤ completedSeq ∧ (direct = true → dstSlab ≠ activeSlab) :=
  Dxmt9Semantics.SubresourceLockFsm.directRing_syncWrite_refines_d3d9_and_noninterfering

example : ∀
    (activeSlab j curSeq completedSeq completedSeq' lastUseJ : Nat),
    completedSeq ≤ curSeq →
      lastUseJ ≤ completedSeq' →
        Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeSlab activeSlab false (curSeq + 1) completedSeq = false ∧
          Dxmt9Rings.RenameRing.isDirectRingRetiredSlab activeSlab j false lastUseJ completedSeq' = true :=
  Dxmt9Semantics.SubresourceLockFsm.directRing_exit_stamp_and_return_safe

example : ∀ (prevLastUse curSeq : Nat)
    (refInOpen lastShared : Bool),
    (refInOpen = true ∨ lastShared = false →
        curSeq + 1 ≤
          Dxmt9Semantics.SubresourceLockFsm.directRingOutgoingSlabStampSeq prevLastUse curSeq refInOpen lastShared) ∧
      (refInOpen = false →
        lastShared = true →
          curSeq ≤
            Dxmt9Semantics.SubresourceLockFsm.directRingOutgoingSlabStampSeq prevLastUse curSeq refInOpen lastShared) :=
  Dxmt9Semantics.SubresourceLockFsm.directRingOutgoingSlabStampSeq_covers_live_use

-- TBDR Pass Kernel & Typed-Decision Equivalence (R-VERIF-12 / R-BACK-46)

example : ∀
    (input : Dxmt9Semantics.TbdrPassKernel.InPassClearGuardInput),
    Dxmt9Semantics.TbdrPassKernel.canEmitInPassClearGuardTyped input =
      Dxmt9Semantics.TbdrPassKernel.canEmitInPassClearGuard input.tbdr input.passOpen input.fusedSubpassActive
        input.hasActiveOcclusion input.validAspectMask input.colorOk input.depthOk input.stencilOk
        input.noReadOnlyDsConflict input.noMixedSrgbConflict :=
  Dxmt9Semantics.TbdrPassKernel.canEmitInPassClearGuardTyped_eq

example : ∀
    (input : Dxmt9Semantics.TbdrPassKernel.ClearLoweringInput),
    (Dxmt9Semantics.TbdrPassKernel.decideClearLoweringActionTyped input).toNat =
      Dxmt9Semantics.TbdrPassKernel.decideClearLoweringActionOrd input.tbdr input.passOpen input.fullCover
        input.preservesUncleared input.requestedAspects input.backingPresentAspects input.openLiveAspects
        input.canInPassDraw :=
  Dxmt9Semantics.TbdrPassKernel.decideClearLoweringActionTyped_toNat_eq

example : ∀ (rectCount req back : Nat)
    (scEn scCov vpCov pres : Bool),
    Dxmt9Semantics.TbdrPassKernel.canCoalescePendingClear rectCount scEn scCov vpCov req back true pres = false :=
  Dxmt9Semantics.TbdrPassKernel.canCoalescePendingClear_requires_closed_pass

example : ∀ (sameDs vpCov scEn scCov pres : Bool)
    (req back rects : Nat),
    Dxmt9Semantics.TbdrPassKernel.computePassCloseDiscardAspects sameDs vpCov scEn scCov pres req back rects ≤ 6 :=
  Dxmt9Semantics.TbdrPassKernel.computePassCloseDiscardAspects_subset_ds

example : ∀ (hz wt : Nat),
    (Dxmt9Semantics.TbdrPassKernel.decideTbdrBarrierSync hz wt true).waitNeeded = decide (hz > wt) ∧
      (Dxmt9Semantics.TbdrPassKernel.decideTbdrBarrierSync hz wt true).needsDeviceVisibility = decide (hz > wt) :=
  Dxmt9Semantics.TbdrPassKernel.decideTbdrBarrierSync_write_requires_visibility

example : ∀
    (isTbdr isDepthStencil isDiscardable : Bool),
    (!isTbdr || !isDepthStencil || !isDiscardable) = true →
      Dxmt9Semantics.TbdrPassKernel.d3d9CrossFrameDiscardMask isTbdr isDepthStencil isDiscardable = 0 :=
  Dxmt9Semantics.TbdrPassKernel.d3d9_cross_frame_discard_requires_explicit_discardable

example : ∀ (eff defM sampled writable writeCount : Nat),
    Dxmt9Semantics.TbdrPassKernel.tbdrActiveTexBindMask eff defM sampled writable writeCount &&&
          Dxmt9Semantics.TbdrPassKernel.tbdrDeferredTexBindMask eff defM sampled writable writeCount =
        0 ∧
      Dxmt9Semantics.TbdrPassKernel.tbdrActiveTexBindMask eff defM sampled writable writeCount |||
            Dxmt9Semantics.TbdrPassKernel.tbdrDeferredTexBindMask eff defM sampled writable writeCount =
          (eff ||| defM) &&& Dxmt9Semantics.TbdrPassKernel.kTbdrAllTexSlotsMask ∧
        (writeCount ≠ 0 →
          eff &&& writable &&& Dxmt9Semantics.TbdrPassKernel.kTbdrAllTexSlotsMask &&&
              Dxmt9Semantics.TbdrPassKernel.tbdrActiveTexBindMask eff defM sampled writable writeCount =
            eff &&& writable &&& Dxmt9Semantics.TbdrPassKernel.kTbdrAllTexSlotsMask) :=
  Dxmt9Semantics.TbdrPassKernel.tbdrTexBind_partition_and_alias_safety

example : Dxmt9Semantics.TbdrPassKernel.canApplyDeferredCloseLookahead
      Dxmt9Semantics.TbdrPassKernel.DeferredCloseReason.normalFlush true true true true false true =
    true :=
  Dxmt9Semantics.TbdrPassKernel.deferredClose_normal_fresh_eligible

-- Shader, ALU, Control Flow, Optimization, _pp Narrowing, Bank ABI, AIR Cache & FFP

example : ∀ (host : Nat → Int) (defs : List (Nat × Int)) (base : Nat)
    (a0 : Int) (maxIdx : Nat),
    Dxmt9Semantics.Shader.lowerConstAirFlatRelative host defs base a0 maxIdx =
        Dxmt9Semantics.Shader.lowerConstMsl host defs base (some a0) maxIdx ∧
      Dxmt9Semantics.Shader.lowerConstAirBankedRelative host defs base a0 maxIdx =
        Dxmt9Semantics.Shader.lowerConstMsl host defs base (some a0) maxIdx :=
  Dxmt9Semantics.Shader.dual_backend_const_load_equiv

example : ∀ (s0 s1 s2 : Dxmt9Semantics.RatQ),
    (Dxmt9Semantics.RatQ.zero.le s0 → Dxmt9Semantics.Shader.d3d9Cmp s0 s1 s2 = s1) ∧
      (s0.lt Dxmt9Semantics.RatQ.zero → Dxmt9Semantics.Shader.d3d9Cmp s0 s1 s2 = s2) ∧
        Dxmt9Semantics.Shader.d3d9Cmp Dxmt9Semantics.RatQ.zero s1 s2 = s1 :=
  Dxmt9Semantics.Shader.d3d9_cmp_threshold_sound

example : ∀ (x : Dxmt9Semantics.Shader.ExtVal),
    Dxmt9Semantics.Shader.d3d9Mul Dxmt9Semantics.Shader.ExtVal.zero x = Dxmt9Semantics.Shader.ExtVal.zero ∧
      Dxmt9Semantics.Shader.d3d9Mul x Dxmt9Semantics.Shader.ExtVal.zero = Dxmt9Semantics.Shader.ExtVal.zero :=
  Dxmt9Semantics.Shader.d3d9_mul_zero_absorbs_nan_inf

example : ∀ (u : Fin 14) (i : Fin 16),
    Dxmt9Semantics.Shader.isSm3Interpolator ↑u ↑i = true →
      have l := Dxmt9Semantics.Shader.recordLiveSm3Varying { } ↑u ↑i;
      have r := Dxmt9Semantics.Shader.resolveSm3VaryingSlot l ↑u ↑i;
      r.isLiveLocn = true ∧
        r.locn < 30 ∧ r.locn ≠ Dxmt9Semantics.Shader.kPointSize0Locn ∧ r.locn ≠ Dxmt9Semantics.Shader.kClipDistanceLocn :=
  Dxmt9Semantics.Shader.sm3_varying_roundtrip_sound

example : ∀ (l : Dxmt9Semantics.Shader.VsOutLayoutModel),
    l.extraVaryings.length ≤ Dxmt9Semantics.Shader.kMaxVsOutExtraVaryings →
      ∀ (u : Fin 14) (i : Fin 16),
        have r := Dxmt9Semantics.Shader.resolveSm3VaryingSlot l ↑u ↑i;
        r.isLiveLocn = true →
          r.locn < 30 ∧ r.locn ≠ Dxmt9Semantics.Shader.kPointSize0Locn ∧ r.locn ≠ Dxmt9Semantics.Shader.kClipDistanceLocn :=
  Dxmt9Semantics.Shader.sm3_varying_location_in_metal_budget

example : ∀
    (l : Dxmt9Semantics.Shader.VsOutLayoutModel) (u i : Nat),
    have extraSlot :=
      match Dxmt9Semantics.Shader.findExtraSlot l.extraVaryings u i with
      | some s => Int.ofNat s
      | none => -1;
    Dxmt9Semantics.Shader.resolveSm3VaryingSlotFlat l.color l.secondaryColor l.fogFactor l.texcoordMask extraSlot u i =
      Dxmt9Semantics.Shader.resolveSm3VaryingSlot l u i :=
  Dxmt9Semantics.Shader.resolveSm3VaryingSlotFlat_eq_resolveSm3VaryingSlot

example : ∀ (x : Dxmt9Semantics.Shader.ExtVal),
    Dxmt9Semantics.ShaderAluParity.guardedRcpExt x = Dxmt9Semantics.ShaderAluParity.d3d9RcpExt x :=
  Dxmt9Semantics.ShaderAluParity.rcp_zero_and_clamp_msl_air_parity

example : (∀ (base : Dxmt9Semantics.Shader.ExtVal),
      Dxmt9Semantics.ShaderAluParity.d3d9GuardedPowExt base Dxmt9Semantics.Shader.ExtVal.zero =
        Dxmt9Semantics.ShaderAluParity.extOne) ∧
    ∀ (e : Dxmt9Semantics.RatQ) (hnz : e.num ≠ 0),
      e.num > 0 →
        Dxmt9Semantics.ShaderAluParity.d3d9GuardedPowExt Dxmt9Semantics.Shader.ExtVal.zero
            (Dxmt9Semantics.Shader.ExtVal.finite e hnz) =
          Dxmt9Semantics.Shader.ExtVal.zero :=
  Dxmt9Semantics.ShaderAluParity.pow_zero_exponent_is_one_msl_air_parity

example : ∀
    (op : Dxmt9Semantics.ShaderControlFlow.D3dCmpCtrl) (a b : Dxmt9Semantics.Shader.ExtVal),
    Dxmt9Semantics.ShaderControlFlow.evalLlvmFcmp (Dxmt9Semantics.ShaderControlFlow.toLlvmFcmp op) a b =
      Dxmt9Semantics.ShaderControlFlow.evalMslCompare op a b :=
  Dxmt9Semantics.ShaderControlFlow.ifc_compare_msl_air_extval_parity

example : ∀ (rawCount initVal stepVal : Int),
    match Dxmt9Semantics.ShaderControlFlow.runD3d9Loop rawCount initVal stepVal with
    | (executed, finalAl) =>
      executed = Dxmt9Semantics.ShaderControlFlow.clampD3d9LoopCount rawCount ∧
        executed ≤ Dxmt9Semantics.ShaderControlFlow.kMaxD3d9LoopIterations ∧
          finalAl = Dxmt9Semantics.ShaderControlFlow.loopAlAt initVal stepVal executed :=
  Dxmt9Semantics.ShaderControlFlow.loop_execution_terminates_exact_iterations

example : ∀ (r : Nat),
    r < 256 →
      have b := Dxmt9Semantics.ShaderBankAbi.vsDirectBankForReg r;
      have loc := Dxmt9Semantics.ShaderBankAbi.vsDirectBankLocalOffset r;
      b < Dxmt9Semantics.ShaderBankAbi.kVsDirectBankCount ∧
        loc < Dxmt9Semantics.ShaderBankAbi.vsDirectBankRegCount b ∧
          Dxmt9Semantics.ShaderBankAbi.vsDirectBankStartReg b + loc = r :=
  Dxmt9Semantics.ShaderBankAbi.vsDirectBank_bijection

example : Dxmt9Semantics.ShaderBankAbi.allVsBufferSlots.Nodup ∧
    (Dxmt9Semantics.ShaderBankAbi.allVsBufferSlots.all fun x => decide (x < 30)) = true :=
  Dxmt9Semantics.ShaderBankAbi.vsBufferSlots_pairwise_disjoint_lt30

example : Dxmt9Semantics.ShaderBankAbi.allPsBufferSlots.Nodup ∧
    (Dxmt9Semantics.ShaderBankAbi.allPsBufferSlots.all fun x => decide (x < 13)) = true :=
  Dxmt9Semantics.ShaderBankAbi.psBufferSlots_pairwise_disjoint_lt13

example : ∀ (x : Dxmt9Semantics.RatQ),
    Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.sign x ≈
        Dxmt9Semantics.D3dbc.ratTwo.mul (Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.bias x) ∧
      Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.comp
            (Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.comp x) ≈
          x ∧
        Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.neg
              (Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.neg x) ≈
            x ∧
          Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.biasNeg x =
              (Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.bias x).neg ∧
            Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.signNeg x =
                (Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.sign x).neg ∧
              Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.x2Neg x =
                  (Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.x2 x).neg ∧
                Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.absNeg x =
                  (Dxmt9Semantics.D3dbc.evalLaneSrcMod Dxmt9Semantics.D3dbc.D3dSrcMod.abs x).neg :=
  Dxmt9Semantics.D3dbc.src_mod_algebraic_laws

example : ∀ (m : Fin 16),
    (Dxmt9Semantics.D3dbc.effectiveTexkillMask 1 ↑m &&& 8 == 0) = true ∧
      Dxmt9Semantics.D3dbc.effectiveTexkillMask 2 ↑m = ↑m ∧ Dxmt9Semantics.D3dbc.effectiveTexkillMask 3 ↑m = ↑m :=
  Dxmt9Semantics.D3dbc.texkill_sm1_ignores_w_and_sm2_preserves_mask

example : ∀
    (stk : List Dxmt9Semantics.D3dbcTexSample.CfFrame),
    Dxmt9Semantics.D3dbcTexSample.runCfOps stk
          [Dxmt9Semantics.D3dbcTexSample.CfOp.opIf, Dxmt9Semantics.D3dbcTexSample.CfOp.opOther,
            Dxmt9Semantics.D3dbcTexSample.CfOp.opElse, Dxmt9Semantics.D3dbcTexSample.CfOp.opOther,
            Dxmt9Semantics.D3dbcTexSample.CfOp.opEndif] =
        some stk ∧
      Dxmt9Semantics.D3dbcTexSample.runCfOps stk
            [Dxmt9Semantics.D3dbcTexSample.CfOp.opLoop, Dxmt9Semantics.D3dbcTexSample.CfOp.opOther,
              Dxmt9Semantics.D3dbcTexSample.CfOp.opEndloop] =
          some stk ∧
        Dxmt9Semantics.D3dbcTexSample.runCfOps stk
            [Dxmt9Semantics.D3dbcTexSample.CfOp.opRep, Dxmt9Semantics.D3dbcTexSample.CfOp.opOther,
              Dxmt9Semantics.D3dbcTexSample.CfOp.opEndrep] =
          some stk :=
  Dxmt9Semantics.D3dbcTexSample.cf_stack_balanced_blocks_preserve_outer

example : ∀ (is3d mayCompareZ needsW : Bool),
    have m := Dxmt9Semantics.Opt.sampleTexDemandedCoordMask is3d mayCompareZ needsW;
    (m &&& 3 == 3) = true ∧ (m &&& 4 != 0) = (is3d || mayCompareZ) ∧ (m &&& 8 != 0) = needsW :=
  Dxmt9Semantics.Opt.sampleTex_demanded_mask_sound

example : ∀ (a b c : Dxmt9Semantics.Shader.ExtVal),
    Dxmt9Semantics.Opt.d3d9Mad Dxmt9Semantics.Shader.ExtVal.zero b c = c ∧
      Dxmt9Semantics.Opt.d3d9Mad a Dxmt9Semantics.Shader.ExtVal.zero c = c :=
  Dxmt9Semantics.Opt.opt_d3d9_mad_zero_sound

example : ∀ (b : UInt32),
    Dxmt9Semantics.Opt.isExactPow2F32Bits b = true →
      Dxmt9Semantics.Opt.recipPow2F32Bits (Dxmt9Semantics.Opt.recipPow2F32Bits b) = b :=
  Dxmt9Semantics.Opt.recipPow2F32Bits_involutive

example : ∀ (op : Nat),
    (Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeUnaryOrd op &&
        Dxmt9Semantics.PpNarrowPolicy.ppIsPrecisionHazardUnaryOrd op) =
      false :=
  Dxmt9Semantics.PpNarrowPolicy.ppSafeUnary_disjoint_hazard

example : ∀ (op : Nat),
    (Dxmt9Semantics.PpNarrowPolicy.ppIsFp16SafeBinaryOrd op &&
        Dxmt9Semantics.PpNarrowPolicy.ppIsPrecisionHazardBinaryOrd op) =
      false :=
  Dxmt9Semantics.PpNarrowPolicy.ppSafeBinary_disjoint_hazard

example : ∀
    (isHalfSafe isShadow isFetch4TwoD : Bool),
    Dxmt9Semantics.PpNarrowPolicy.ppSampleHalfEligible false isHalfSafe true isShadow isFetch4TwoD = false ∧
      Dxmt9Semantics.PpNarrowPolicy.ppSampleHalfEligible false isHalfSafe false true isFetch4TwoD = false :=
  Dxmt9Semantics.PpNarrowPolicy.ppSampleHalfEligible_rejects_depth_and_shadow

example : ∀ (c1 c2 : Dxmt9Semantics.AirCacheFp16.PixelAirContext),
    Dxmt9Semantics.AirCacheFp16.projectPixelAirKey c1 = Dxmt9Semantics.AirCacheFp16.projectPixelAirKey c2 →
      Dxmt9Semantics.AirCacheFp16.computeEffectivePixelAirAbi c1 =
        Dxmt9Semantics.AirCacheFp16.computeEffectivePixelAirAbi c2 :=
  Dxmt9Semantics.AirCacheFp16.air_cache_key_non_interference

example : ∀ (op : Dxmt9Semantics.Ffp.D3dTexOp),
    Dxmt9Semantics.Ffp.lowerFfpTexOpMsl op = Dxmt9Semantics.Ffp.semD3d9TexOpKind op ∧
      Dxmt9Semantics.Ffp.lowerFfpTexOpAir op = Dxmt9Semantics.Ffp.semD3d9TexOpKind op :=
  Dxmt9Semantics.Ffp.ffp_all_26_texops_sound

example : ∀ (slots : Dxmt9Semantics.FfpLighting.ActiveLightSlots)
    (logicalIdx : Nat) (enable : Bool),
    Dxmt9Semantics.FfpLighting.NoDupActiveSlots slots →
      Dxmt9Semantics.FfpLighting.NoDupActiveSlots
        (Dxmt9Semantics.FfpLighting.applyLightEnablePlan slots logicalIdx
          (Dxmt9Semantics.FfpLighting.planLightEnable slots logicalIdx enable)) :=
  Dxmt9Semantics.FfpLighting.planLightEnable_preserves_nodup

example : ∀ (w0 w1 w2 : Dxmt9Semantics.RatQ),
    w0.add (Dxmt9Semantics.FfpSkinningPoint.lastBoneWeight [w0]) ≈ Dxmt9Semantics.RatQ.one ∧
      (w0.add w1).add (Dxmt9Semantics.FfpSkinningPoint.lastBoneWeight [w0, w1]) ≈ Dxmt9Semantics.RatQ.one ∧
        ((w0.add w1).add w2).add (Dxmt9Semantics.FfpSkinningPoint.lastBoneWeight [w0, w1, w2]) ≈ Dxmt9Semantics.RatQ.one :=
  Dxmt9Semantics.FfpSkinningPoint.vertex_blend_weights_partition_of_unity

-- Format, State, Depth/Stencil, Vertex, Sampler, Resource, Blend, Draw & Geometry

example : ∀ (f : Dxmt9Semantics.StateFormat.D3dFormat)
    (d24 d32s8 : Bool),
    Dxmt9Semantics.StateFormat.semMetalSampleRgba (Dxmt9Semantics.StateFormat.toMetalPixelFormat d24 d32s8 f)
        (Dxmt9Semantics.StateFormat.toShaderReadSwizzle f) =
      Dxmt9Semantics.StateFormat.semD3d9FormatRgba f :=
  Dxmt9Semantics.StateFormat.format_swizzle_preserves_d3d9_rgba

example : ∀ (m : Fin 16),
    Dxmt9Semantics.StateFormat.normalizeD3d9LockFlags
        (Dxmt9Semantics.StateFormat.normalizeD3d9LockFlags (Dxmt9Semantics.StateFormat.lockBitsMask m)) =
      Dxmt9Semantics.StateFormat.normalizeD3d9LockFlags (Dxmt9Semantics.StateFormat.lockBitsMask m) :=
  Dxmt9Semantics.StateFormat.lock_flags_normalize_idempotent

example : ∀ (m : Fin 16) (isDynamic : Bool),
    have raw := Dxmt9Semantics.StateFormat.lockBitsMask m;
    have eff := Dxmt9Semantics.StateFormat.semD3d9BufferLockEffect raw isDynamic;
    Dxmt9Semantics.StateFormat.classifyD3d9BufferLock raw = eff.intent ∧
      Dxmt9Semantics.StateFormat.d3d9BufferLockRequiresHazardFlush raw = eff.requiresHazardSeal ∧
        Dxmt9Semantics.StateFormat.coreBufferLockResetsOffset (Dxmt9Semantics.StateFormat.lockFlagsToCore raw) isDynamic =
          eff.mayResetOffsetAndRotate :=
  Dxmt9Semantics.StateFormat.lock_flags_pe_unix_core_agree

example : ∀ (m : Fin 16)
    (ch : Dxmt9Semantics.StateFormat.ColorChan),
    Dxmt9Semantics.StateFormat.semMetalWriteMaskEnabled (Dxmt9Semantics.StateFormat.toMetalColorWriteMask ↑m) ch =
      Dxmt9Semantics.StateFormat.semD3d9WriteMaskEnabled (↑m) ch :=
  Dxmt9Semantics.StateFormat.color_write_mask_preserves_channels

example : ∀ (info : Dxmt9Semantics.FormatLayout.FormatLayoutInfo)
    (width height left top : Nat),
    width > 0 →
      height > 0 →
        info.blockWidth > 0 →
          info.blockHeight > 0 →
            info.blockBytes > 0 →
              Dxmt9Semantics.FormatLayout.lockSubrectByteOffset info width height
                    (Dxmt9Semantics.FormatLayout.formatRowPitch info width) left top +
                  info.blockBytes ≤
                Dxmt9Semantics.FormatLayout.formatSliceBytes info width height :=
  Dxmt9Semantics.FormatLayout.lock_subrect_offset_in_bounds

example : ∀ (d3dFmt width height : Nat)
    (u : Dxmt9Semantics.FormatLayout.UmaUploadLayout),
    Dxmt9Semantics.FormatLayout.computeDirectUmaUploadLayout d3dFmt width height = some u →
      ∃ info,
        Dxmt9Semantics.FormatLayout.lookupD3d9FormatLayout d3dFmt = some info ∧
          u.rowPitch = Dxmt9Semantics.FormatLayout.formatRowPitch info width ∧
            u.byteSize = Dxmt9Semantics.FormatLayout.formatSliceBytes info width height ∧
              u.needsX8AlphaFill = info.needsX8AlphaFill :=
  Dxmt9Semantics.FormatLayout.uma_direct_upload_layout_agrees_with_core

example : ∀ (f : Dxmt9Semantics.FormatCaps.CoreFormat)
    (u : Dxmt9Semantics.FormatCaps.UsageQuery) (lim : Dxmt9Semantics.FormatCaps.CapLimits),
    u.renderTarget = true →
      Dxmt9Semantics.FormatCaps.formatSupportsUsage f u lim = true →
        f = Dxmt9Semantics.FormatCaps.CoreFormat.nullRt ∨
          ∃ w,
            Dxmt9Semantics.FormatCaps.coreFormatToMetalWitness f = some w ∧
              Dxmt9Semantics.StateFormat.formatHasDepthAspect w = false :=
  Dxmt9Semantics.FormatCaps.check_format_rt_implies_valid_metal_color

example : ∀ (f : Dxmt9Semantics.FormatCaps.CoreFormat)
    (u : Dxmt9Semantics.FormatCaps.UsageQuery) (lim : Dxmt9Semantics.FormatCaps.CapLimits),
    u.depthStencil = true →
      Dxmt9Semantics.FormatCaps.formatSupportsUsage f u lim = true →
        ∃ w,
          Dxmt9Semantics.FormatCaps.coreFormatToMetalWitness f = some w ∧
            Dxmt9Semantics.StateFormat.formatHasDepthAspect w = true :=
  Dxmt9Semantics.FormatCaps.check_format_ds_implies_metal_depth_aspect

example : ∀ (twoSided : Bool) (cullMode : Nat),
    Dxmt9Semantics.DepthStencil.effectiveTwoSidedStencil twoSided cullMode = true ↔
      twoSided = true ∧ cullMode = Dxmt9Semantics.DepthStencil.kD3dCullNone :=
  Dxmt9Semantics.DepthStencil.effective_two_sided_stencil_requires_cull_none

example : ∀
    (s : Dxmt9Semantics.DepthStencil.D3dDepthStencilState) (face : Dxmt9Semantics.DepthStencil.FaceWinding)
    (srcZ dstZ : Int) (sPass zPass : Bool) (refVal bufVal : Nat),
    Dxmt9Semantics.DepthStencil.semMetalDepthPass (Dxmt9Semantics.DepthStencil.translateDepthStencil s) srcZ dstZ =
        Dxmt9Semantics.DepthStencil.semD3d9DepthPass s srcZ dstZ ∧
      (Dxmt9Semantics.DepthStencil.translateDepthStencil s).depthWrite =
          Dxmt9Semantics.DepthStencil.semD3d9DepthWrites s ∧
        Dxmt9Semantics.DepthStencil.semMetalStencilPass (Dxmt9Semantics.DepthStencil.translateDepthStencil s) face refVal
              bufVal =
            Dxmt9Semantics.DepthStencil.semD3d9StencilPass s face refVal bufVal ∧
          Dxmt9Semantics.DepthStencil.semMetalStencilWrite (Dxmt9Semantics.DepthStencil.translateDepthStencil s) face
              sPass zPass refVal bufVal =
            Dxmt9Semantics.DepthStencil.semD3d9StencilWrite s face sPass zPass refVal bufVal :=
  Dxmt9Semantics.DepthStencil.depth_stencil_translation_preserves_d3d9

example : ∀ (t : Dxmt9Semantics.Vertex.D3dDeclType),
    Dxmt9Semantics.Vertex.semMetalStageInFetch t = Dxmt9Semantics.Vertex.semD3d9VertexFetch t ∧
      Dxmt9Semantics.Vertex.semMetalRawPullFetch t = Dxmt9Semantics.Vertex.semD3d9VertexFetch t :=
  Dxmt9Semantics.Vertex.vertex_decl_all_paths_preserve_d3d9

example : ∀ (isStream0 : Bool) (flags : Fin 4),
    have raw := Dxmt9Semantics.Vertex.streamFreqRaw flags 4;
    Dxmt9Semantics.Vertex.streamIsPerVertexStep isStream0 raw =
      (Dxmt9Semantics.Vertex.semD3d9StreamStep isStream0 raw == Dxmt9Semantics.Vertex.StreamStepKind.perVertex) :=
  Dxmt9Semantics.Vertex.stream_step_preserves_d3d9

example : ∀ (rawFvf : Nat),
    Dxmt9Semantics.FvfTopology.elementsContiguousAligned 0 (Dxmt9Semantics.FvfTopology.decodeFvfElements rawFvf)
      (Dxmt9Semantics.FvfTopology.fvfVertexStride rawFvf) :=
  Dxmt9Semantics.FvfTopology.fvf_elements_contiguous_and_aligned

example : ∀ (pt primCount : Nat),
    match Dxmt9Semantics.FvfTopology.d3dPrimitiveTypeOfNat? pt with
    | none => Dxmt9Semantics.FvfTopology.checkedPrimitiveVertexCount pt primCount = none
    | some p =>
      have exp := Dxmt9Semantics.FvfTopology.primitiveVertexCount p primCount;
      Dxmt9Semantics.FvfTopology.checkedPrimitiveVertexCount pt primCount = if exp > 4294967295 then none else some exp :=
  Dxmt9Semantics.FvfTopology.checkedPrimitiveVertexCount_matches_spec

example : ∀ (a b : Dxmt9Semantics.Sampler.SamplerRawInput),
    Dxmt9Semantics.Sampler.canonicalSamplerKey a = Dxmt9Semantics.Sampler.canonicalSamplerKey b →
      Dxmt9Semantics.Sampler.buildMetalSamplerDesc a = Dxmt9Semantics.Sampler.buildMetalSamplerDesc b :=
  Dxmt9Semantics.Sampler.sampler_cache_key_sound

example : ∀ (op : Dxmt9Semantics.ResourceCopy.CopyOp)
    (src dst : Dxmt9Semantics.ResourceCopy.D3dPool),
    (Dxmt9Semantics.ResourceCopy.copyOpPoolsValid op src dst = true →
        src ≠ Dxmt9Semantics.ResourceCopy.D3dPool.scratch ∧
          dst ≠ Dxmt9Semantics.ResourceCopy.D3dPool.scratch ∧
            src ≠ Dxmt9Semantics.ResourceCopy.D3dPool.managed ∧ dst ≠ Dxmt9Semantics.ResourceCopy.D3dPool.managed) ∧
      Dxmt9Semantics.ResourceCopy.copyOpPoolsValid Dxmt9Semantics.ResourceCopy.CopyOp.getRenderTargetData src dst =
        Dxmt9Semantics.ResourceCopy.copyOpPoolsValid Dxmt9Semantics.ResourceCopy.CopyOp.updateSurface dst src :=
  Dxmt9Semantics.ResourceCopy.copy_op_pool_matrix_laws

example : ∀ (srcW srcH srcD srcLevels dstW dstH dstD dstLevels : Nat)
    (plan : Dxmt9Semantics.ResourceCopy.UpdateTextureMipPlan),
    Dxmt9Semantics.ResourceCopy.resolveUpdateTextureMipPlan srcW srcH srcD srcLevels dstW dstH dstD dstLevels =
        some plan →
      plan.copyLevels > 0 ∧
        plan.srcBase + plan.copyLevels ≤ srcLevels ∧
          plan.dstBase + plan.copyLevels ≤ dstLevels ∧
            ∀ (l : Nat),
              l < plan.copyLevels →
                Dxmt9Semantics.ResourceCopy.mipDim srcW (plan.srcBase + l) =
                    Dxmt9Semantics.ResourceCopy.mipDim dstW (plan.dstBase + l) ∧
                  Dxmt9Semantics.ResourceCopy.mipDim srcH (plan.srcBase + l) =
                      Dxmt9Semantics.ResourceCopy.mipDim dstH (plan.dstBase + l) ∧
                    Dxmt9Semantics.ResourceCopy.mipDim srcD (plan.srcBase + l) =
                      Dxmt9Semantics.ResourceCopy.mipDim dstD (plan.dstBase + l) :=
  Dxmt9Semantics.ResourceCopy.update_texture_mip_plan_sound

example : ∀
    (kind : Dxmt9Semantics.ResourceCreate.ResourceKind) (usage : Nat),
    Dxmt9Semantics.ResourceCreate.validateResourcePoolAndUsage kind true Dxmt9Semantics.ResourceCreate.kPoolManaged
        usage =
      false :=
  Dxmt9Semantics.ResourceCreate.ex_rejects_managed_pool_for_all_resources

example : ∀ (rawPool rawUsage : Nat),
    Dxmt9Semantics.ResourceCreate.coreBufferHasVersionedBacking rawPool
        (Dxmt9Semantics.ResourceCreate.translateD3d9UsageToCore rawUsage) =
      Dxmt9Semantics.ResourceCreate.d3d9BufferMayHaveVersionedBacking rawPool rawUsage :=
  Dxmt9Semantics.ResourceCreate.buffer_versioned_backing_raw_core_equiv

example : ∀ (k : Dxmt9Semantics.BlendMrtPso.BlendKey),
    Dxmt9Semantics.BlendMrtPso.canonicalizeBlendKey (Dxmt9Semantics.BlendMrtPso.canonicalizeBlendKey k) =
      Dxmt9Semantics.BlendMrtPso.canonicalizeBlendKey k :=
  Dxmt9Semantics.BlendMrtPso.canonicalize_blend_key_idempotent

example : ∀ (fmt : Nat) (bl sep : Bool)
    (rgbOp aOp sRgb dRgb sA dA wm : Nat),
    Dxmt9Semantics.BlendMrtPso.canonicalizeBlendKey
        (Dxmt9Semantics.BlendMrtPso.resolveBlendKey fmt bl sep rgbOp aOp sRgb dRgb sA dA wm) =
      Dxmt9Semantics.BlendMrtPso.resolveBlendKey fmt bl sep rgbOp aOp sRgb dRgb sA dA wm :=
  Dxmt9Semantics.BlendMrtPso.resolve_blend_key_already_canonical

example : ∀
    (primitives first ibBytes : Nat) (wide : Bool),
    first ≤ Dxmt9Semantics.DrawIndexedBounds.kUInt32Max →
      Dxmt9Semantics.DrawIndexedBounds.indexedTrianglesFit primitives first ibBytes wide = true →
        have elemBytes := if wide = true then 4 else 2;
        (first + 3 * primitives) * elemBytes ≤ Dxmt9Semantics.DrawIndexedBounds.kUInt64Max ∧
          first * elemBytes + 3 * primitives * elemBytes ≤ ibBytes :=
  Dxmt9Semantics.DrawIndexedBounds.indexed_triangles_fit_implies_byte_bounds_and_no_u64_overflow

example : ∀
    (streamOffset stride idx baseVertexNat : Nat) (perVertexStep : Bool),
    Dxmt9Semantics.DrawIndexedBounds.stageInShiftedVertexByteAddr streamOffset stride idx baseVertexNat perVertexStep =
      Dxmt9Semantics.DrawIndexedBounds.rawPullVertexByteAddr streamOffset stride idx (Int.ofNat baseVertexNat)
        perVertexStep :=
  Dxmt9Semantics.DrawIndexedBounds.stage_in_and_raw_pull_vertex_address_equivalence

example : ∀ (en : Bool)
    (r : Dxmt9Semantics.RectBlitClear.RectI) (rtW rtH : Nat),
    have sc := Dxmt9Semantics.RectBlitClear.clampScissorRect en r rtW rtH;
    sc.x + sc.width ≤ rtW ∧ sc.y + sc.height ≤ rtH :=
  Dxmt9Semantics.RectBlitClear.scissor_clamp_always_valid_metal_bounds

example : have vp :=
    { left := 0, top := 0, right := 64, bottom := 64 };
    have sr := { left := 20, top := 20, right := 24, bottom := 24 };
    Dxmt9Semantics.RectBlitClear.computeClearClipRect vp none (some sr) 64 64 =
      some { x := 20, y := 20, width := 4, height := 4 } ∧
    Dxmt9Semantics.RectBlitClear.computeClearClipRect vp none (some sr) 64 64 ≠
      Dxmt9Semantics.RectBlitClear.computeClearClipRect vp none none 64 64 :=
  Dxmt9Semantics.RectBlitClear.clear_respects_scissor_clipping

example : ∀ (a b c : Dxmt9Semantics.TransformMatrix.Mat4),
    Dxmt9Semantics.TransformMatrix.matMul (Dxmt9Semantics.TransformMatrix.matMul a b) c =
      Dxmt9Semantics.TransformMatrix.matMul a (Dxmt9Semantics.TransformMatrix.matMul b c) :=
  Dxmt9Semantics.TransformMatrix.mat4_mul_assoc

example : ∀ (raw : Nat),
    have c := Dxmt9Semantics.FactoryCapsAlgebra.resolveShaderModelCaps raw;
    (c.supportsVs20 = true) = (raw ≥ 2) ∧
      (c.supportsPs20 = true) = (raw ≥ 2) ∧
        c.maxVsConst ≤ 256 ∧ (raw ≥ 3 → c = Dxmt9Semantics.FactoryCapsAlgebra.resolveShaderModelCaps 3) :=
  Dxmt9Semantics.FactoryCapsAlgebra.shader_model_caps_consistent

example : ∀ (fillMode wrapActiveMask primType : Nat),
    fillMode ≠ Dxmt9Semantics.ApiConstants.kD3DFILL_POINT →
      wrapActiveMask = 0 →
        Dxmt9Semantics.MeshPrimitive.resolveMeshEmulationMode fillMode wrapActiveMask primType =
          Dxmt9Semantics.MeshPrimitive.MeshEmulationMode.none :=
  Dxmt9Semantics.MeshPrimitive.mesh_emulation_zero_overhead_normal

-- Present, WSI, Device Lifecycle, Query & Texture/Heap Policy

example : ∀
    (q : Dxmt9Semantics.PresentParams.PresentParamsQuery),
    Dxmt9Semantics.PresentParams.validatePresentParams q = Dxmt9Semantics.PresentParams.PresentValidationResult.ok →
      q.multiSampleType ≠ 0 → q.swapEffect = Dxmt9Semantics.PresentParams.kSwapDiscard :=
  Dxmt9Semantics.PresentParams.present_multisample_requires_discard

example : ∀ (raw : Nat),
    Dxmt9Semantics.PresentParams.normalizeBackBufferCount raw ≥ 1 ∧
      Dxmt9Semantics.PresentParams.normalizeBackBufferCount 0 = 1 ∧
        (raw > 0 → Dxmt9Semantics.PresentParams.normalizeBackBufferCount raw = raw) :=
  Dxmt9Semantics.PresentParams.normalize_backbuffer_count_positive

example : ∀ (q : Dxmt9Semantics.PresentParams.PresentParamsQuery),
    Dxmt9Semantics.PresentParams.validatePresentParametersFlat q.swapEffect q.backBufferCount q.presentationInterval
        q.multiSampleType q.multiSampleQuality q.extended =
      Dxmt9Semantics.PresentParams.validatePresentParams q :=
  Dxmt9Semantics.PresentParams.validatePresentParametersFlat_eq

example : ∀
    (c1 c2 : Dxmt9Semantics.WsiLifecycle.WsiRuntimeCaps) (hl : Bool),
    (c1.hasUnixCallSurface = c2.hasUnixCallSurface →
        c1.hasOwnedLayer = c2.hasOwnedLayer →
          c1.hasExtEscape = c2.hasExtEscape →
            c1.hasLegacyMacdrv = c2.hasLegacyMacdrv →
              Dxmt9Semantics.WsiLifecycle.selectWsiAdapter c1 hl = Dxmt9Semantics.WsiLifecycle.selectWsiAdapter c2 hl) ∧
      Dxmt9Semantics.WsiLifecycle.selectWsiAdapter
            { hasUnixCallSurface := false, hasOwnedLayer := false, hasExtEscape := false, hasLegacyMacdrv := false,
              unixlibLoaded := true }
            false =
          Dxmt9Semantics.WsiLifecycle.WsiAdapter.unavailable ∧
        Dxmt9Semantics.WsiLifecycle.selectWsiAdapter
              { hasUnixCallSurface := true, hasOwnedLayer := true, hasExtEscape := true, hasLegacyMacdrv := true,
                unixlibLoaded := false }
              false =
            Dxmt9Semantics.WsiLifecycle.WsiAdapter.wineSurfaceUnixCall ∧
          Dxmt9Semantics.WsiLifecycle.selectWsiAdapter
                { hasUnixCallSurface := false, hasOwnedLayer := true, hasExtEscape := true, hasLegacyMacdrv := true,
                  unixlibLoaded := false }
                false =
              Dxmt9Semantics.WsiLifecycle.WsiAdapter.ownedLayer ∧
            Dxmt9Semantics.WsiLifecycle.selectWsiAdapter
                  { hasUnixCallSurface := false, hasOwnedLayer := false, hasExtEscape := true, hasLegacyMacdrv := true,
                    unixlibLoaded := false }
                  false =
                Dxmt9Semantics.WsiLifecycle.WsiAdapter.extEscape ∧
              Dxmt9Semantics.WsiLifecycle.selectWsiAdapter
                    { hasUnixCallSurface := false, hasOwnedLayer := false, hasExtEscape := false, hasLegacyMacdrv := true,
                      unixlibLoaded := false }
                    false =
                  Dxmt9Semantics.WsiLifecycle.WsiAdapter.legacyMacdrv ∧
                Dxmt9Semantics.WsiLifecycle.selectWsiAdapter
                    { hasUnixCallSurface := true, hasOwnedLayer := true, hasExtEscape := true, hasLegacyMacdrv := true,
                      unixlibLoaded := true }
                    true =
                  Dxmt9Semantics.WsiLifecycle.WsiAdapter.headless :=
  Dxmt9Semantics.WsiLifecycle.wsi_adapter_priority_and_unixlib_orthogonality

example : ∀
    (ev : Dxmt9Semantics.WsiLifecycle.WsiLifecycleEvent),
    have active :=
      Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle
        (Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle Dxmt9Semantics.WsiLifecycle.WsiLifecycleState.init
          Dxmt9Semantics.WsiLifecycle.WsiLifecycleEvent.beginAcquire)
        Dxmt9Semantics.WsiLifecycle.WsiLifecycleEvent.acquireOk;
    have qu :=
      Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle
        (Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle active Dxmt9Semantics.WsiLifecycle.WsiLifecycleEvent.beginQuiesce)
        Dxmt9Semantics.WsiLifecycle.WsiLifecycleEvent.quiesceDone;
    have rOk := Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle qu Dxmt9Semantics.WsiLifecycle.WsiLifecycleEvent.releaseOk;
    have rErr := Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle qu Dxmt9Semantics.WsiLifecycle.WsiLifecycleEvent.releaseErr;
    rOk.phase = Dxmt9Semantics.WsiLifecycle.WsiSurfacePhase.released ∧
      rOk.releaseCount = 1 ∧
        rOk.releaseAttempted = true ∧
          rErr.phase = Dxmt9Semantics.WsiLifecycle.WsiSurfacePhase.released ∧
            rErr.releaseCount = 1 ∧
              rErr.releaseAttempted = true ∧
                Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle rOk ev = rOk ∧
                  Dxmt9Semantics.WsiLifecycle.stepWsiLifecycle rErr ev = rErr :=
  Dxmt9Semantics.WsiLifecycle.wsi_release_at_most_once_and_released_absorbing

example : ∀ (caps : Dxmt9Semantics.WsiLifecycle.WsiRuntimeCaps)
    (headless : Bool),
    Dxmt9Semantics.WsiLifecycle.selectWsiAdapterFlat caps.hasUnixCallSurface caps.hasOwnedLayer caps.hasExtEscape
        caps.hasLegacyMacdrv headless =
      Dxmt9Semantics.WsiLifecycle.selectWsiAdapter caps headless :=
  Dxmt9Semantics.WsiLifecycle.selectWsiAdapterFlat_eq

example : ∀
    (a b c : Dxmt9Semantics.TexturePolicyPresent.TextureUsageBits),
    Dxmt9Semantics.TexturePolicyPresent.promoteUsage a b = Dxmt9Semantics.TexturePolicyPresent.promoteUsage b a ∧
      Dxmt9Semantics.TexturePolicyPresent.promoteUsage (Dxmt9Semantics.TexturePolicyPresent.promoteUsage a b) c =
          Dxmt9Semantics.TexturePolicyPresent.promoteUsage a (Dxmt9Semantics.TexturePolicyPresent.promoteUsage b c) ∧
        Dxmt9Semantics.TexturePolicyPresent.promoteUsage a a = a ∧
          Dxmt9Semantics.TexturePolicyPresent.usageLeq a (Dxmt9Semantics.TexturePolicyPresent.promoteUsage a b) ∧
            Dxmt9Semantics.TexturePolicyPresent.usageLeq b (Dxmt9Semantics.TexturePolicyPresent.promoteUsage a b) :=
  Dxmt9Semantics.TexturePolicyPresent.promote_usage_join_semilattice

example : ∀
    (app : Dxmt9Semantics.TexturePolicyPresent.AppPresentInterval) (ov : Int) (dv lds hl : Bool),
    (hl = true →
        Dxmt9Semantics.TexturePolicyPresent.resolvePresentPacingMode app ov dv lds hl =
          Dxmt9Semantics.TexturePolicyPresent.PresentPacingMode.headless) ∧
      (dv = true →
          (Dxmt9Semantics.TexturePolicyPresent.resolvePresentPacingMode app ov dv lds hl).blocksOnVsync = false) ∧
        (ov = 0 → (Dxmt9Semantics.TexturePolicyPresent.resolvePresentPacingMode app ov dv lds hl).blocksOnVsync = false) ∧
          (app = Dxmt9Semantics.TexturePolicyPresent.AppPresentInterval.immediate →
            ov < 0 →
              (Dxmt9Semantics.TexturePolicyPresent.resolvePresentPacingMode app ov dv lds hl).blocksOnVsync = false) :=
  Dxmt9Semantics.TexturePolicyPresent.present_immediate_and_headless_never_block_vsync

example : ∀ (live lastSeq compSeq : Nat),
    Dxmt9Semantics.TexturePolicyPresent.heapEligibleForReclaim live lastSeq compSeq = true ↔ live = 0 ∧ lastSeq ≤ compSeq :=
  Dxmt9Semantics.TexturePolicyPresent.heap_reclaim_requires_zero_live_and_waterline

example : ∀ (hasTex : Bool),
    Dxmt9Semantics.TexturePolicyPresent.surfaceShouldRegisterInResidency hasTex true = false :=
  Dxmt9Semantics.TexturePolicyPresent.memoryless_never_registered_in_residency

example : ∀ (hadAnchor : Bool)
    (pt tgt delta period : Nat),
    delta ≤ period * 3 / 2 →
      Dxmt9Semantics.TexturePolicyPresent.detectAsyncPresentDeadlineMiss hadAnchor pt tgt delta period = false :=
  Dxmt9Semantics.TexturePolicyPresent.async_present_steady_composited_cadence_not_deadline_miss

example : ∀
    (phase : Dxmt9Semantics.DeviceLifecycle.DevicePhase),
    Dxmt9Semantics.DeviceLifecycle.queryCooperativeLevel true phase = Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok :=
  Dxmt9Semantics.DeviceLifecycle.ex_test_cooperative_level_always_ok

example : ∀
    (s : Dxmt9Semantics.DeviceLifecycle.DeviceLifecycleState) (vp fs bo : Bool),
    ((Dxmt9Semantics.DeviceLifecycle.stepDeviceLifecycle s
              (Dxmt9Semantics.DeviceLifecycle.LifecycleOp.Reset vp fs bo)).fst =
          Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok →
        have s' :=
          (Dxmt9Semantics.DeviceLifecycle.stepDeviceLifecycle s
              (Dxmt9Semantics.DeviceLifecycle.LifecycleOp.Reset vp fs bo)).snd;
        s'.phase = Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active ∧
          s'.occluded = false ∧ s'.inScene = false ∧ s'.epoch = s.epoch + 1) ∧
      ((Dxmt9Semantics.DeviceLifecycle.stepDeviceLifecycle s
              (Dxmt9Semantics.DeviceLifecycle.LifecycleOp.ResetEx vp fs bo)).fst =
          Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok →
        have s' :=
          (Dxmt9Semantics.DeviceLifecycle.stepDeviceLifecycle s
              (Dxmt9Semantics.DeviceLifecycle.LifecycleOp.ResetEx vp fs bo)).snd;
        s'.phase = Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active ∧
          s'.occluded = false ∧ s'.inScene = false ∧ s'.epoch = s.epoch + 1) :=
  Dxmt9Semantics.DeviceLifecycle.successful_reset_restores_active_clears_scene_and_advances_epoch

example : ∀
    (phase : Dxmt9Semantics.QueryApi.QueryApiPhase),
    Dxmt9Semantics.QueryApi.stepQueryApi Dxmt9Semantics.QueryApi.kQueryOcclusion phase
          Dxmt9Semantics.QueryApi.kIssueBegin =
        (Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok, Dxmt9Semantics.QueryApi.QueryApiPhase.Building) ∧
      Dxmt9Semantics.QueryApi.stepQueryApi Dxmt9Semantics.QueryApi.kQueryTimestampDisjoint phase
            Dxmt9Semantics.QueryApi.kIssueBegin =
          (Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok, Dxmt9Semantics.QueryApi.QueryApiPhase.Building) ∧
        Dxmt9Semantics.QueryApi.stepQueryApi Dxmt9Semantics.QueryApi.kQueryEvent phase
              Dxmt9Semantics.QueryApi.kIssueBegin =
            (Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall, phase) ∧
          Dxmt9Semantics.QueryApi.stepQueryApi Dxmt9Semantics.QueryApi.kQueryTimestamp phase
                Dxmt9Semantics.QueryApi.kIssueBegin =
              (Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall, phase) ∧
            Dxmt9Semantics.QueryApi.stepQueryApi Dxmt9Semantics.QueryApi.kQueryTimestampFreq phase
                  Dxmt9Semantics.QueryApi.kIssueBegin =
                (Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall, phase) ∧
              Dxmt9Semantics.QueryApi.stepQueryApi Dxmt9Semantics.QueryApi.kQueryVCache phase
                  Dxmt9Semantics.QueryApi.kIssueBegin =
                (Dxmt9Semantics.QueryApi.QueryApiOutcome.InvalidCall, phase) :=
  Dxmt9Semantics.QueryApi.query_issue_begin_restricted_to_scoped_types

example : ∀
    (phase : Dxmt9Semantics.QueryApi.QueryApiPhase) (pDataNull : Bool) (size requiredSize rawFlags : Nat)
    (gpuReady : Bool),
    have res := Dxmt9Semantics.QueryApi.classifyQueryGetData phase pDataNull size requiredSize rawFlags gpuReady;
    res.snd ≤ size ∧
      res.snd ≤ requiredSize ∧
        (rawFlags ≤ Dxmt9Semantics.QueryApi.kGetDataFlush →
          (!(pDataNull && decide (size > 0))) = true →
            (phase = Dxmt9Semantics.QueryApi.QueryApiPhase.Signaled →
                res.fst = Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok) ∧
              (phase = Dxmt9Semantics.QueryApi.QueryApiPhase.Building →
                  res.fst = Dxmt9Semantics.QueryApi.QueryApiOutcome.FalsePending) ∧
                (phase = Dxmt9Semantics.QueryApi.QueryApiPhase.Issued →
                  (res.fst = Dxmt9Semantics.QueryApi.QueryApiOutcome.Ok ↔ gpuReady = true))) :=
  Dxmt9Semantics.QueryApi.query_get_data_phase_semantics_and_copy_bounds

-- Config, PSO Cache, COM/VRAM, StateBlock, Wire Codec, Cross-Path, PE, ProgressLedger & Tracing

example : ∀ {K V : Type}
    (a b c : Dxmt9Semantics.ConfigPrecedence.ConfigLayer K V),
    Dxmt9Semantics.ConfigPrecedence.mergeLayer (Dxmt9Semantics.ConfigPrecedence.mergeLayer a b) c =
        Dxmt9Semantics.ConfigPrecedence.mergeLayer a (Dxmt9Semantics.ConfigPrecedence.mergeLayer b c) ∧
      Dxmt9Semantics.ConfigPrecedence.mergeLayer Dxmt9Semantics.ConfigPrecedence.emptyLayer a = a ∧
        Dxmt9Semantics.ConfigPrecedence.mergeLayer a Dxmt9Semantics.ConfigPrecedence.emptyLayer = a ∧
          Dxmt9Semantics.ConfigPrecedence.mergeLayer a a = a :=
  @Dxmt9Semantics.ConfigPrecedence.merge_layer_monoid_and_idempotent

example : ∀ {K V : Type} (defVal : K → V)
    (bi cg ca inl env : Dxmt9Semantics.ConfigPrecedence.ConfigLayer K V) (k : K) (v : V),
    (env k = some v → Dxmt9Semantics.ConfigPrecedence.resolveFiveTiers defVal bi cg ca inl env k = v) ∧
      (env k = none → inl k = some v → Dxmt9Semantics.ConfigPrecedence.resolveFiveTiers defVal bi cg ca inl env k = v) ∧
        (env k = none →
            inl k = none →
              ca k = some v → Dxmt9Semantics.ConfigPrecedence.resolveFiveTiers defVal bi cg ca inl env k = v) ∧
          (env k = none →
              inl k = none →
                ca k = none →
                  cg k = some v → Dxmt9Semantics.ConfigPrecedence.resolveFiveTiers defVal bi cg ca inl env k = v) ∧
            (env k = none →
                inl k = none →
                  ca k = none →
                    cg k = none →
                      bi k = some v → Dxmt9Semantics.ConfigPrecedence.resolveFiveTiers defVal bi cg ca inl env k = v) ∧
              (env k = none →
                inl k = none →
                  ca k = none →
                    cg k = none →
                      bi k = none → Dxmt9Semantics.ConfigPrecedence.resolveFiveTiers defVal bi cg ca inl env k = defVal k) :=
  @Dxmt9Semantics.ConfigPrecedence.five_tier_strict_dominance

example : Dxmt9Semantics.ConfigPrecedence.classifyKeyChars
        ['d', '3', 'd', '9', '.', 'p'] =
      Dxmt9Semantics.ConfigPrecedence.KeyNamespace.d3d9 ∧
    Dxmt9Semantics.ConfigPrecedence.isAcceptedNamespace
          (Dxmt9Semantics.ConfigPrecedence.classifyKeyChars ['d', '3', 'd', '9', '.', 'p']) =
        true ∧
      Dxmt9Semantics.ConfigPrecedence.classifyKeyChars ['d', 'x', 'm', 't', '9', '.', 'b'] =
          Dxmt9Semantics.ConfigPrecedence.KeyNamespace.dxmt9 ∧
        Dxmt9Semantics.ConfigPrecedence.isAcceptedNamespace
              (Dxmt9Semantics.ConfigPrecedence.classifyKeyChars ['d', 'x', 'm', 't', '9', '.', 'b']) =
            true ∧
          Dxmt9Semantics.ConfigPrecedence.classifyKeyChars ['d', 'x', 'm', 't', '.', 'h', 'u', 'd'] =
              Dxmt9Semantics.ConfigPrecedence.KeyNamespace.dxmtExcluded ∧
            Dxmt9Semantics.ConfigPrecedence.isAcceptedNamespace
                  (Dxmt9Semantics.ConfigPrecedence.classifyKeyChars ['d', 'x', 'm', 't', '.', 'h', 'u', 'd']) =
                false ∧
              ∀ (cs : List Char),
                Dxmt9Semantics.ConfigPrecedence.classifyKeyChars cs =
                    Dxmt9Semantics.ConfigPrecedence.KeyNamespace.dxmtExcluded →
                  Dxmt9Semantics.ConfigPrecedence.isAcceptedNamespace
                      (Dxmt9Semantics.ConfigPrecedence.classifyKeyChars cs) =
                    false :=
  Dxmt9Semantics.ConfigPrecedence.namespace_partition_disjoint_from_dxmt

example : ∀
    (s : Dxmt9Semantics.PsoCacheNonInterference.DrawPipelineState),
    Dxmt9Semantics.PsoCacheNonInterference.buildStandardPsoKey s =
      Dxmt9Semantics.PsoCacheNonInterference.buildDirectPsoKey s :=
  Dxmt9Semantics.PsoCacheNonInterference.dual_path_pso_key_equivalence

example : ∀
    (flags : Dxmt9Semantics.PsoCacheNonInterference.DebugEnvFlags) (air : Bool),
    (Dxmt9Semantics.PsoCacheNonInterference.isProductionArchiveEligible flags air = true ↔
        flags = Dxmt9Semantics.PsoCacheNonInterference.defaultDebugEnvFlags) ∧
      Dxmt9Semantics.PsoCacheNonInterference.archiveBackendNamespace false ≠
        Dxmt9Semantics.PsoCacheNonInterference.archiveBackendNamespace true :=
  Dxmt9Semantics.PsoCacheNonInterference.archive_excludes_diagnostics_and_partitions_backends

example : ∀ {Snap : Type}
    (hashFn : Snap → Nat),
    (∀ (a b : Snap), hashFn a = hashFn b → a = b) →
      ∀ (s1 s2 : Snap) (e1 e2 : Nat) (dirty : Bool),
        Dxmt9Semantics.PsoCacheNonInterference.snapshotCacheEntryValid e1 e2 (hashFn s1) (hashFn s2) dirty = true →
          s1 = s2 ∧ e1 = e2 ∧ dirty = false :=
  @Dxmt9Semantics.PsoCacheNonInterference.snapshot_cache_hit_implies_identical_snapshot

example : ∀ (packed : Nat)
    (act : Dxmt9Semantics.ComOwnershipVram.CachedComAction),
    (Dxmt9Semantics.ComOwnershipVram.planCachedComTransition 0 act).valid = false ∧
      ((Dxmt9Semantics.ComOwnershipVram.planCachedComTransition packed act).valid = true →
        ((Dxmt9Semantics.ComOwnershipVram.planCachedComTransition packed act).destroy = true ↔
          (Dxmt9Semantics.ComOwnershipVram.planCachedComTransition packed act).next = 0)) :=
  Dxmt9Semantics.ComOwnershipVram.com_zero_terminal_and_destroy_iff_next_zero

example : ∀ (mib live a b : Nat),
    Dxmt9Semantics.ComOwnershipVram.replayLiveBytes live
          [Dxmt9Semantics.ComOwnershipVram.VramEvent.alloc a, Dxmt9Semantics.ComOwnershipVram.VramEvent.alloc b,
            Dxmt9Semantics.ComOwnershipVram.VramEvent.free b, Dxmt9Semantics.ComOwnershipVram.VramEvent.free a] =
        live ∧
      Dxmt9Semantics.ComOwnershipVram.computeAvailableTextureMem mib
          (Dxmt9Semantics.ComOwnershipVram.replayLiveBytes 0
            [Dxmt9Semantics.ComOwnershipVram.VramEvent.alloc a, Dxmt9Semantics.ComOwnershipVram.VramEvent.alloc b,
              Dxmt9Semantics.ComOwnershipVram.VramEvent.free b, Dxmt9Semantics.ComOwnershipVram.VramEvent.free a]) =
        Dxmt9Semantics.ComOwnershipVram.vramCeilingBytes mib :=
  Dxmt9Semantics.ComOwnershipVram.vram_balanced_alloc_free_conservation

example : ∀ (pub priv : Nat)
    (act : Dxmt9Semantics.ComOwnershipVram.DualComAction),
    pub ≤ Dxmt9Semantics.ComOwnershipVram.kDualRefMax →
      Dxmt9Semantics.ComOwnershipVram.pubIndicator pub + priv < Dxmt9Semantics.ComOwnershipVram.kDualRefMax →
        have s := Dxmt9Semantics.ComOwnershipVram.encodeIndicatorDual pub priv;
        have ci := Dxmt9Semantics.ComOwnershipVram.stepIndicatorDual s act;
        have ca := Dxmt9Semantics.ComOwnershipVram.planDualComTransition pub priv act;
        ci.valid = ca.valid ∧
          ci.acquireParents = ca.acquireParents ∧
            ci.releaseParents = ca.releaseParents ∧
              ci.destroy = ca.destroy ∧
                Dxmt9Semantics.ComOwnershipVram.decodeIndicatorDual ci.next = (ca.nextPublic, ca.nextPrivate) ∧
                  ci.next.wf ∧
                    (Dxmt9Semantics.ComOwnershipVram.stepIndicatorDual
                          { pub := pub, total := Dxmt9Semantics.ComOwnershipVram.kDualRefMax }
                          Dxmt9Semantics.ComOwnershipVram.DualComAction.acquirePrivate).valid =
                      false :=
  Dxmt9Semantics.ComOwnershipVram.indicator_dual_step_refines_abstract

example : ∀ {K V : Type} (mask : K → Bool) (s0 s1 : K → V)
    (b1 b2 : K → Option V) (k : K),
    Dxmt9Semantics.StateBlock.applyState (Dxmt9Semantics.StateBlock.captureState mask s0) s0 k = s0 k ∧
      (mask k = true →
          Dxmt9Semantics.StateBlock.applyState (Dxmt9Semantics.StateBlock.captureState mask s0) s1 k = s0 k) ∧
        (mask k = false →
            Dxmt9Semantics.StateBlock.applyState (Dxmt9Semantics.StateBlock.captureState mask s0) s1 k = s1 k) ∧
          Dxmt9Semantics.StateBlock.applyState b1 (Dxmt9Semantics.StateBlock.applyState b1 s1) k =
              Dxmt9Semantics.StateBlock.applyState b1 s1 k ∧
            Dxmt9Semantics.StateBlock.applyState b2 (Dxmt9Semantics.StateBlock.applyState b1 s1) k =
              Dxmt9Semantics.StateBlock.applyState (Dxmt9Semantics.StateBlock.composeBlocks b1 b2) s1 k :=
  @Dxmt9Semantics.StateBlock.stateBlock_capture_apply_laws

example : ∀ (s : Dxmt9Semantics.StateBlock.StateBlockScope),
    Dxmt9Semantics.StateBlock.scopeIncludesPixel s =
        Dxmt9Semantics.StateBlock.scopeSelected Dxmt9Semantics.StateBlock.StateBlockDisposition.pixelState s ∧
      Dxmt9Semantics.StateBlock.scopeIncludesVertex s =
        Dxmt9Semantics.StateBlock.scopeSelected Dxmt9Semantics.StateBlock.StateBlockDisposition.vertexState s :=
  Dxmt9Semantics.StateBlock.scopeIncludes_exact

example : ∀ (p : Dxmt9Semantics.FlatOpcodeCodec.FlatPacket)
    (rest : List Nat),
    p.isValid →
      Dxmt9Semantics.FlatOpcodeCodec.decodePacket (Dxmt9Semantics.FlatOpcodeCodec.encodePacket p ++ rest) = some (p, rest) :=
  Dxmt9Semantics.FlatOpcodeCodec.flat_opcode_encode_decode_roundtrip

example : ∀ (op pay rem : Nat),
    Dxmt9Semantics.FlatOpcodeCodec.validateFlatRecordHeader op pay rem = true →
      Dxmt9Semantics.FlatOpcodeCodec.kMinOpcode ≤ op ∧
        op ≤ Dxmt9Semantics.FlatOpcodeCodec.kMaxOpcode ∧
          pay % 4 = 0 ∧ Dxmt9Semantics.FlatOpcodeCodec.totalFrameBytes pay ≤ rem :=
  Dxmt9Semantics.FlatOpcodeCodec.validateFlatRecordHeader_sound

example : ∀
    (st : Dxmt9Semantics.CrossPathRefinement.DrawBindingShadow),
    have sNonIdx :=
      Dxmt9Semantics.CrossPathRefinement.applyPostUpBindingEffect st
        Dxmt9Semantics.CrossPathRefinement.UpDrawKind.publicNonIndexed true;
    have sIdx :=
      Dxmt9Semantics.CrossPathRefinement.applyPostUpBindingEffect st
        Dxmt9Semantics.CrossPathRefinement.UpDrawKind.publicIndexed true;
    sNonIdx.stream0Vb = 0 ∧
      sNonIdx.stream0Offset = 0 ∧
        sNonIdx.stream0Stride = 0 ∧
          sNonIdx.indexBuffer = st.indexBuffer ∧
            sNonIdx.sbRecordedStream0 = st.sbRecordedStream0 ∧
              sNonIdx.sbRecordedIb = st.sbRecordedIb ∧
                sIdx.stream0Vb = 0 ∧
                  sIdx.stream0Offset = 0 ∧
                    sIdx.stream0Stride = 0 ∧
                      sIdx.indexBuffer = 0 ∧
                        sIdx.sbRecordedStream0 = st.sbRecordedStream0 ∧ sIdx.sbRecordedIb = st.sbRecordedIb :=
  Dxmt9Semantics.CrossPathRefinement.public_up_resets_live_bindings_without_stateblock_pollution

example : ∀ {S D : Type} (step : S → D → S)
    (s0 : S) (slices : List (List D)),
    List.foldl (fun acc sl => List.foldl step acc sl) s0 slices = List.foldl step s0 slices.flatten :=
  @Dxmt9Semantics.CrossPathRefinement.mid_chunk_split_preserves_serial_draw_order

example : ∀ (ev : Dxmt9Semantics.PeRecorder.PeChunkCommitEvent),
    ev ≠ Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.Discard →
      ev ≠ Dxmt9Semantics.PeRecorder.PeChunkCommitEvent.Poison →
        (Dxmt9Semantics.PeRecorder.stepPeChunkCommit Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Poisoned ev).valid =
            false ∧
          (Dxmt9Semantics.PeRecorder.stepPeChunkCommit Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Poisoned ev).next =
            Dxmt9Semantics.PeRecorder.PeChunkCommitPhase.Poisoned :=
  Dxmt9Semantics.PeRecorder.poisoned_only_cleared_by_discard

example : ∀ (head tail reservedTail : Nat),
    head ≤ tail →
      tail ≤ reservedTail →
        have s0 := { head := head, tail := tail, reservedTail := reservedTail, payloadValid := false };
        have s1 := Dxmt9Semantics.PeRecorder.stepRingPayloadWrite s0;
        have s2 := Dxmt9Semantics.PeRecorder.stepReleasePublish s1;
        s1.head = head ∧ s1.tail = tail ∧ s2.head ≤ s2.tail ∧ s2.tail = reservedTail ∧ s2.payloadValid = true :=
  Dxmt9Semantics.PeRecorder.ring_payload_release_bracket_sound

example : ∀
    (mode : Dxmt9Semantics.PeRecorder.SyncBoundaryMode) (k : Dxmt9Semantics.PeRecorder.CoreCallKind) (reg : Nat),
    have s0 :=
      have __src := Dxmt9Semantics.PeRecorder.initSyncBoundary mode;
      { mode := __src.mode, lockDepth := __src.lockDepth, reentryCount := __src.reentryCount, registryDepth := reg,
        topLevelActive := __src.topLevelActive };
    have s1 := Dxmt9Semantics.PeRecorder.stepSyncEnter s0 k;
    have s2 := Dxmt9Semantics.PeRecorder.stepSyncLeave s1;
    Dxmt9Semantics.PeRecorder.legacyGuardSatisfied s0 = true ∧
      Dxmt9Semantics.PeRecorder.legacyGuardSatisfied s1 = true ∧
        Dxmt9Semantics.PeRecorder.legacyGuardSatisfied s2 = true ∧ s1.registryDepth = reg ∧ s2.registryDepth = reg :=
  Dxmt9Semantics.PeRecorder.top_level_boundary_refines_legacy_guard

example : ∀
    (mode : Dxmt9Semantics.PeRecorder.SyncBoundaryMode) (k : Dxmt9Semantics.PeRecorder.CoreCallKind),
    have v := Dxmt9Semantics.PeRecorder.selectDeviceVtable mode;
    have s0 := Dxmt9Semantics.PeRecorder.initSyncBoundary mode;
    have s1 := Dxmt9Semantics.PeRecorder.stepSyncEnter s0 k;
    have s2 := Dxmt9Semantics.PeRecorder.stepSyncLeave s1;
    Dxmt9Semantics.PeRecorder.vtableMatchesMode mode v = true ∧
      Dxmt9Semantics.PeRecorder.legacyGuardSatisfied s0 = true ∧
        Dxmt9Semantics.PeRecorder.legacyGuardSatisfied s1 = true ∧
          Dxmt9Semantics.PeRecorder.legacyGuardSatisfied s2 = true ∧
            (v = Dxmt9Semantics.PeRecorder.VtableDispatchKind.stVtable → s1.lockDepth = 0 ∧ s1.reentryCount = 0) ∧
              (v = Dxmt9Semantics.PeRecorder.VtableDispatchKind.mtVtable → s1.lockDepth = 1 ∧ s1.reentryCount = 0) :=
  Dxmt9Semantics.PeRecorder.dual_vtable_dispatch_preserves_sync_boundary

example : ∀ (cur target : Nat),
    cur ≤ Dxmt9Semantics.ProgressLedger.advanceWatermarkMonotonic cur target :=
  Dxmt9Semantics.ProgressLedger.advanceWatermarkMonotonic_ge_left

example : ∀
    (curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq curCompletedPresentOrd lastAdmittedSeq lastAdmittedOrd
      lastPresentOrd : Nat),
    have r :=
      Dxmt9Semantics.ProgressLedger.computeQueueFailStopRebase curCompletedSeq curPresentCompletedSeq curDirectEncodedSeq
        curCompletedPresentOrd lastAdmittedSeq lastAdmittedOrd lastPresentOrd;
    curCompletedSeq ≤ r.newCompletedSeq ∧
      lastAdmittedSeq ≤ r.newCompletedSeq ∧
        curPresentCompletedSeq ≤ r.newPresentCompletedSeq ∧
          lastAdmittedSeq ≤ r.newPresentCompletedSeq ∧
            curDirectEncodedSeq ≤ r.newDirectEncodedSeq ∧
              lastAdmittedSeq ≤ r.newDirectEncodedSeq ∧
                curCompletedPresentOrd ≤ r.newCompletedPresentOrdinal ∧ lastPresentOrd ≤ r.newCompletedPresentOrdinal :=
  Dxmt9Semantics.ProgressLedger.computeQueueFailStopRebase_monotonic

example : ∀
    (cmdProducerSeq cmdProducerPresentOrd uploadProducerCursor constProducerCursor : Nat),
    have r :=
      Dxmt9Semantics.ProgressLedger.computeSharedRingRebase cmdProducerSeq cmdProducerPresentOrd uploadProducerCursor
        constProducerCursor;
    r.newConsumerSeq = cmdProducerSeq ∧
      r.newCompletedProducerSeq = cmdProducerSeq ∧
        r.newRequestedFlushSeq = cmdProducerSeq ∧
          r.newCompletedPresentOrdinal = cmdProducerPresentOrd ∧
            r.newUploadConsumerCursor = uploadProducerCursor ∧ r.newConstGpuCompletedCursor = constProducerCursor :=
  Dxmt9Semantics.ProgressLedger.computeSharedRingRebase_drained

example : ∀ {E Ev : Type} (stepEngine : E → Ev → E) (e0 : E)
    (obs1 obs2 : Dxmt9Semantics.TracingHresult.ObserverState) (evs : List Ev),
    (Dxmt9Semantics.TracingHresult.runObserved stepEngine (e0, obs1) evs).fst = List.foldl stepEngine e0 evs ∧
      (Dxmt9Semantics.TracingHresult.runObserved stepEngine (e0, obs1) evs).fst =
        (Dxmt9Semantics.TracingHresult.runObserved stepEngine (e0, obs2) evs).fst :=
  @Dxmt9Semantics.TracingHresult.tracing_observer_non_interference

example : ∀ (a b unc : Int),
    (0 ≤ unc → a ≤ b → Dxmt9Semantics.TracingHresult.checkCausalBracket a b unc = true) ∧
      (a > b + unc → Dxmt9Semantics.TracingHresult.checkCausalBracket a b unc = false) :=
  Dxmt9Semantics.TracingHresult.causal_bracket_accepts_monotone_and_rejects_inversion

example : ∀
    (s : Dxmt9Semantics.TracingHresult.Dxmt9Status) (raw : Nat),
    Dxmt9Semantics.TracingHresult.decodeBridgeHresult (Dxmt9Semantics.TracingHresult.statusToHresult s) = s ∧
      (s ≠ Dxmt9Semantics.TracingHresult.Dxmt9Status.ok →
          s ≠ Dxmt9Semantics.TracingHresult.Dxmt9Status.falsePending →
            s ≠ Dxmt9Semantics.TracingHresult.Dxmt9Status.presentOccluded →
              Dxmt9Semantics.TracingHresult.hresultSucceeded (Dxmt9Semantics.TracingHresult.statusToHresult s) = false) ∧
        (raw ≠ 0 →
          raw ≠ 1 →
            raw ≠ 141953144 →
              Dxmt9Semantics.TracingHresult.hresultSucceeded
                  (Dxmt9Semantics.TracingHresult.statusToHresult
                    (Dxmt9Semantics.TracingHresult.decodeBridgeHresult raw)) =
                false) :=
  Dxmt9Semantics.TracingHresult.hresult_codec_roundtrip_and_fail_closed

example : ∀ (fires maxFires nowNs lastFireNs cooldownMs : Nat),
    Dxmt9Semantics.TracingHresult.triggerCanFireNow fires maxFires nowNs lastFireNs cooldownMs = true →
      fires + 1 ≤ maxFires :=
  Dxmt9Semantics.TracingHresult.trigger_never_exceeds_max_fires

example : ∀ (fires maxFires nowNs lastFireNs cooldownMs : Nat),
    0 < fires →
      0 < cooldownMs →
        Dxmt9Semantics.TracingHresult.triggerCanFireNow fires maxFires nowNs lastFireNs cooldownMs = true →
          lastFireNs ≤ nowNs ∧ cooldownMs * 1000000 ≤ nowNs - lastFireNs :=
  Dxmt9Semantics.TracingHresult.trigger_respects_cooldown
