import Dxmt9D3d8

/-!
# Pinned Headline Theorem Signatures for `Dxmt9D3d8` (`R-VERIF-17.4`)
-/

example : ∀ count : Nat, count < 16 →
    let tok := (2 <<< 29) ||| (1 <<< 28) ||| (count <<< 16)
    Dxmt9D3d8.Decl.tokenType tok = 2 ∧
    Dxmt9D3d8.Decl.tokenFlag28 tok = true ∧
    Dxmt9D3d8.Decl.skipCount tok = count ∧
    Dxmt9D3d8.Decl.skipBytes (Dxmt9D3d8.Decl.skipCount tok) = 4 * count :=
  Dxmt9D3d8.Decl.skip_token_advances_exact_4n

example : ∀ slot fvf : Nat, (fvf &&& Dxmt9D3d8.HandleStateBlock.kD3dFvfReserved0) = 0 →
    Dxmt9D3d8.HandleStateBlock.allocVsHandle slot ≠ fvf :=
  Dxmt9D3d8.HandleStateBlock.allocVsHandle_disjoint_from_fvf

example : ∀ pp : Dxmt9D3d8.StateTranslate.PresentParams8,
    (Dxmt9D3d8.StateTranslate.translatePresentParams8To9 pp).swapEffect ≠
      Dxmt9D3d8.StateTranslate.kSwapEffectCopyVsync :=
  Dxmt9D3d8.StateTranslate.pp8_never_emits_copy_vsync

example : ∀ c : Dxmt9D3d8.StateTranslate.Caps9Summary,
    let out := Dxmt9D3d8.StateTranslate.clampCaps9To8 c
    out.vsVersion ≤ Dxmt9D3d8.StateTranslate.kVs11Version ∧
    out.psVersion ≤ Dxmt9D3d8.StateTranslate.kPs14Version ∧
    out.maxVsConst ≤ 256 ∧
    (out.caps2 &&& Dxmt9D3d8.StateTranslate.kCaps2CanAutoGenMipMap) = 0 :=
  Dxmt9D3d8.StateTranslate.caps8_clamps_versions_const_and_autogen

example : ∀ st : Dxmt9D3d8.WrapperCache.State,
    Dxmt9D3d8.WrapperCache.Inv st →
    Dxmt9D3d8.WrapperCache.Inv (Dxmt9D3d8.WrapperCache.wrapGet st) :=
  Dxmt9D3d8.WrapperCache.inv_preserved_wrapGet

example : ∀ slot : Nat,
    Dxmt9D3d8.HandleStateBlock.sbTokenToSlot
      (Dxmt9D3d8.HandleStateBlock.allocSbToken slot) = some slot :=
  Dxmt9D3d8.HandleStateBlock.sbTokenToSlot_roundtrip

example : ∀ st : Dxmt9D3d8.WrapperCache.State,
    Dxmt9D3d8.WrapperCache.Inv st →
    st.wrapperAlive = false →
    st.cached = false →
    Dxmt9D3d8.WrapperCache.Inv (Dxmt9D3d8.WrapperCache.adoptNew st) :=
  Dxmt9D3d8.WrapperCache.inv_preserved_adoptNew

example : ∀ st st' : Dxmt9D3d8.WrapperCache.PinnedState,
    Dxmt9D3d8.WrapperCache.PinnedInv st →
    Dxmt9D3d8.WrapperCache.pinnedRelease st = some st' →
    Dxmt9D3d8.WrapperCache.PinnedInv st' :=
  Dxmt9D3d8.WrapperCache.pinnedInv_preserved_release

example : ∀ st : Dxmt9D3d8.WrapperCache.PinnedState,
    Dxmt9D3d8.WrapperCache.PinnedInv st →
    Dxmt9D3d8.WrapperCache.PinnedInv (Dxmt9D3d8.WrapperCache.pinnedUnpin st) :=
  Dxmt9D3d8.WrapperCache.pinnedInv_preserved_unpin
