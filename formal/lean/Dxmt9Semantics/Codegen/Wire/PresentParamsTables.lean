import Dxmt9Semantics
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 10: `src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp`
-- ============================================================================

def emitPresentParamsTablesHeader : String :=
  dxmt9_cpp_header%
    namespace "dxmt9::d3d9::generated"
    source "formal/lean/Dxmt9Semantics/{PresentParams,TransformMatrix}Semantics.lean (R-VERIF-39, R-VERIF-40)"
    {
      export_enum Dxmt9Semantics.PresentParams.PresentValidationResult
        as "PresentValidationResult"

      export_fn Dxmt9Semantics.PresentParams.isValidPresentationIntervalRaw
        as "isValidPresentationIntervalRaw" (interval : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.PresentParams.isValidSwapEffect
        as "isValidSwapEffect" (swapEffect : "std::uint32_t", extended : "bool") -> "bool"
      export_fn Dxmt9Semantics.PresentParams.normalizeBackBufferCount
        as "normalizeBackBufferCount" (rawCount : "std::uint32_t") -> "std::uint32_t"
      verbatim "// Proved extraFrontbuffer adjustment preserving D3DSWAPEFFECT_COPY <= 1 (R-VERIF-39.4)."
      export_fn Dxmt9Semantics.PresentParams.effectiveBackBufferCountWithExtraFrontbuffer
        as "effectiveBackBufferCountWithExtraFrontbuffer"
        (swapEffect : "std::uint32_t", count : "std::uint32_t",
         extraFrontbuffer : "bool") -> "std::uint32_t"
      verbatim "// Proved D3D9Ex SetMaximumFrameLatency contract (R-VERIF-39.5): 0 -> 3, 1..30 -> req, >30 -> nullopt."
      export_fn Dxmt9Semantics.PresentParams.normalizeMaxFrameLatency
        as "normalizeMaxFrameLatency"
        (requested : "std::uint32_t") -> "std::optional<std::uint32_t>"
      export_fn Dxmt9Semantics.PresentParams.validatePresentParametersFlat
        as "validatePresentParameters"
        (swapEffect : "std::uint32_t", backBufferCount : "std::uint32_t",
         presentationInterval : "std::uint32_t", multiSampleType : "std::uint32_t",
         multiSampleQuality : "std::uint32_t", extended : "bool") -> "PresentValidationResult"
      export_fn Dxmt9Semantics.PresentParams.validateResetExMode
        as "validateResetExMode"
        (windowed : "bool", hasMode : "bool", modeSize : "std::uint32_t",
         expectedModeSize : "std::uint32_t", modeW : "std::uint32_t",
         modeH : "std::uint32_t", ppW : "std::uint32_t", ppH : "std::uint32_t") -> "bool"

      verbatim "// Proved D3D9 row-major MultiplyTransform(state, pM): M_new = arg * cur\n// so row-vector transform v * M_new = (v * arg) * cur (R-VERIF-40.2).\ninline constexpr void multiplyTransformRowMajor(const float cur[16], const float arg[16],\n                                                float out[16]) noexcept {\n  for (int r = 0; r < 4; ++r) {\n    for (int c = 0; c < 4; ++c) {\n      float s = 0.0f;\n      for (int k = 0; k < 4; ++k) {\n        s += arg[r * 4 + k] * cur[k * 4 + c];\n      }\n      out[r * 4 + c] = s;\n    }\n  }\n}"

      heading "F-CORE-2.1..2.2: Device Lifecycle, Cooperative Level, Reset & Scene FSM"
      export_enum Dxmt9Semantics.DeviceLifecycle.DevicePhase as "DevicePhase"
      export_enum Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome as "LifecycleOutcome"
      verbatim "struct SceneStepResult {\n  LifecycleOutcome outcome = LifecycleOutcome::Ok;\n  bool inScene = false;\n};"

      export_fn Dxmt9Semantics.DeviceLifecycle.queryCooperativeLevel
        as "queryCooperativeLevel"
        (isEx : "bool", phase : "DevicePhase") -> "LifecycleOutcome"
        default "LifecycleOutcome::DeviceNotReset"
      export_fn Dxmt9Semantics.DeviceLifecycle.queryCheckDeviceState
        as "queryCheckDeviceState"
        (phase : "DevicePhase", occluded : "bool") -> "LifecycleOutcome"
        default "LifecycleOutcome::DeviceNotReset"
      export_fn Dxmt9Semantics.DeviceLifecycle.deriveDevicePhase
        as "deriveDevicePhase"
        (isEx : "bool", notReset : "bool", recorderPoisoned : "bool",
         queueTerminal : "bool", coreLost : "bool") -> "DevicePhase"
      export_fn Dxmt9Semantics.DeviceLifecycle.stepSceneToggle
        as "stepSceneToggle"
        (isEx : "bool", phase : "DevicePhase", inScene : "bool",
         isBegin : "bool") -> "SceneStepResult"
        structs (Prod.mk => "SceneStepResult" ["LifecycleOutcome", "bool"])
      export_fn Dxmt9Semantics.DeviceLifecycle.resetPoolDefaultBlocked
        as "resetPoolDefaultBlocked"
        (isEx : "bool", poolDefaultCount : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.DeviceLifecycle.resetFailureEntersNotReset
        as "resetFailureEntersNotReset" (isEx : "bool") -> "bool"

      heading "F-WSI-1.1..1.2: WSI Adapter Selection Priority & Surface Lifecycle FSM"
      export_enum Dxmt9Semantics.WsiLifecycle.WsiAdapter as "WsiAdapterKind"

      export_fn Dxmt9Semantics.WsiLifecycle.selectWsiAdapterFlat
        as "selectWsiAdapter"
        (hasUnixCallSurface : "bool", hasOwnedLayer : "bool", hasExtEscape : "bool",
         hasLegacyMacdrv : "bool", headlessTarget : "bool") -> "WsiAdapterKind"
      export_fn Dxmt9Semantics.WsiLifecycle.selectCurrentSurfaceProtocol
        as "selectCurrentSurfaceProtocolOrd"
        (escapeQuerySupported : "bool", legacyQualified : "bool",
         ownedLayerQualified : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.WsiLifecycle.validWsiAdoptionCandidate
        as "validWsiAdoptionCandidate"
        (protocolOrd : "std::uint32_t", hwnd : "std::uint64_t",
         surfaceToken : "std::uint64_t", layerToken : "std::uint64_t",
         releaseAttempted : "bool") -> "bool"
      export_fn Dxmt9Semantics.WsiLifecycle.validWsiPresenterRestore
        as "validWsiPresenterRestore"
        (protocolOrd : "std::uint32_t", hwnd : "std::uint64_t",
         layerToken : "std::uint64_t") -> "bool"
      export_fn Dxmt9Semantics.WsiLifecycle.canAttemptWsiWineRelease
        as "canAttemptWsiWineRelease"
        (protocolOrd : "std::uint32_t", surfaceToken : "std::uint64_t",
         hasAcquisitionDc : "bool", unixQuiescent : "bool",
         releaseAttempted : "bool") -> "bool"

      verbatim "// F-WSI-1.3: Primary & additional SwapChain Present DirectWire routing."
      export_enum Dxmt9Semantics.WsiLifecycle.SwapChainPresentRoute as "SwapChainPresentRoute"
      export_fn Dxmt9Semantics.WsiLifecycle.resolveSwapChainPresentRoute
        as "resolveSwapChainPresentRoute"
        (isPrimary : "bool", hasRecorderContext : "bool",
         hasDirtyRegion : "bool", hasBackBuffer0 : "bool") -> "SwapChainPresentRoute"

      verbatim "// R-BACK-6.15: MetalFX Spatial upscaling factor clamp, target dimensions & eligibility."
      export_fn Dxmt9Semantics.WsiLifecycle.clampMetalFxSpatialFactorMilli
        as "clampMetalFxSpatialFactorMilli" (milli : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.WsiLifecycle.computeMetalFxScaledDim
        as "computeMetalFxScaledDim"
        (srcDim : "std::uint32_t", factorMilli : "std::uint32_t",
         maxDim : "std::uint32_t") -> "std::uint32_t"
      export_fn Dxmt9Semantics.WsiLifecycle.metalFxSpatialEligible
        as "metalFxSpatialEligible"
        (enabled : "bool", hardwareSupported : "bool",
         srcW : "std::uint32_t", srcH : "std::uint32_t",
         dstW : "std::uint32_t", dstH : "std::uint32_t", applyGamma : "bool") -> "bool"

      verbatim "// Track C (3.9): macdrv Objective-C handle & layer token guards."
      export_fn Dxmt9Semantics.WsiLifecycle.isPlausibleObjCHandle
        as "isPlausibleObjCHandle"
        (handle : "std::uint64_t") -> "bool" wide64
      export_fn Dxmt9Semantics.WsiLifecycle.canBorrowLayerToken
        as "canBorrowLayerToken"
        (hwnd : "std::uint64_t", layerToken : "std::uint64_t") -> "bool" wide64

      verbatim "// F-CORE-3.1: Implicit backbuffer/container child pool-default reset contribution."
      export_fn Dxmt9Semantics.ComOwnershipVram.poolDefaultResetContribution
        as "poolDefaultResetContribution"
        (poolOrd : "std::uint32_t", isImplicitContainerChild : "bool") -> "std::uint32_t"

      verbatim "// F-CORE-3.1: D3D9 surface/subresource COM ownership classification and delegated\n// container-subresource refcount/device/default-pool policy."
      export_fn Dxmt9Semantics.ComOwnershipVram.classifySurfaceComOwnership
        as "classifySurfaceComOwnership"
        (hasContainer : "bool", containerIsTexture : "bool") -> "std::uint32_t"
      export_fn Dxmt9Semantics.ComOwnershipVram.comSubresourceDelegatesRefcount
        as "comSubresourceDelegatesRefcount"
        (ownershipKind : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.ComOwnershipVram.comSubresourceHoldsDeviceRef
        as "comSubresourceHoldsDeviceRef"
        (ownershipKind : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.ComOwnershipVram.comSubresourceTracksDefaultPool
        as "comSubresourceTracksDefaultPool"
        (ownershipKind : "std::uint32_t", poolOrd : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.ComOwnershipVram.surfaceHoldsSwapChainPrivateRef
        as "surfaceHoldsSwapChainPrivateRef"
        (ownershipKind : "std::uint32_t", containerIsDevice : "bool") -> "bool"
      export_fn Dxmt9Semantics.ComOwnershipVram.implicitSurfaceTracksResetPoolDefault
        as "implicitSurfaceTracksResetPoolDefault"
        (ownershipKind : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.ComOwnershipVram.swapChainTracksResetPoolDefault
        as "swapChainTracksResetPoolDefault"
        (isPrimary : "bool") -> "bool"
      export_fn Dxmt9Semantics.ComOwnershipVram.implicitSwapChainIndexValid
        as "implicitSwapChainIndexValid"
        (index : "std::uint32_t", implicitCount : "std::uint32_t") -> "bool"

      heading "F-CORE-4.2: Wire Fail-Closed HRESULT Codec"
      export_enum Dxmt9Semantics.TracingHresult.Dxmt9Status as "Dxmt9WireStatus"

      export_fn Dxmt9Semantics.TracingHresult.statusToHresult
        as "wireStatusToHresult" (s : "Dxmt9WireStatus") -> "std::uint32_t"
        default "2147500037u"
      export_fn Dxmt9Semantics.TracingHresult.hresultSucceeded
        as "wireHresultSucceeded" (hr : "std::uint32_t") -> "bool"
      export_fn Dxmt9Semantics.TracingHresult.decodeBridgeHresult
        as "decodeBridgeHresultFailClosed" (rawHr : "std::uint32_t") -> "Dxmt9WireStatus"
    }

end Dxmt9Semantics.Codegen
