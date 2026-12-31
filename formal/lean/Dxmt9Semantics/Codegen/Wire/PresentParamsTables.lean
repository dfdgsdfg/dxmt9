import Dxmt9Semantics
import Dxmt9Semantics.Codegen.Common
import Dxmt9Semantics.Codegen.CppExtract

namespace Dxmt9Semantics.Codegen

-- ============================================================================
-- Target 10: `src/d3d9/wire/generated/d3d9_present_params_tables.generated.hpp`
-- ============================================================================

def emitPresentParamsTablesHeader : String :=
  joinLines <|
    banner "formal/lean/Dxmt9Semantics/{PresentParams,TransformMatrix}Semantics.lean (R-VERIF-39, R-VERIF-40)" ++
    [ ""
    , "#include <cstdint>"
    , "#include <optional>"
    , ""
    , "namespace dxmt9::d3d9::generated {"
    , ""
    , "enum class PresentValidationResult : std::uint8_t {"
    , "  Ok = 0u,"
    , "  InvalidSwapEffect = 1u,"
    , "  BackBufferCountExceeded = 2u,"
    , "  CopySwapBackBufferLimit = 3u,"
    , "  InvalidPresentationInterval = 4u,"
    , "  MultisampleRequiresDiscard = 5u,"
    , "  MultisampleQualityWithoutType = 6u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.isValidPresentationIntervalRaw
        as "isValidPresentationIntervalRaw" (interval : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.isValidSwapEffect
        as "isValidSwapEffect" (swapEffect : "std::uint32_t", extended : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.normalizeBackBufferCount
        as "normalizeBackBufferCount" (rawCount : "std::uint32_t") -> "std::uint32_t"
    , ""
    , "// Proved extraFrontbuffer adjustment preserving D3DSWAPEFFECT_COPY <= 1 (R-VERIF-39.4)."
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.effectiveBackBufferCountWithExtraFrontbuffer
        as "effectiveBackBufferCountWithExtraFrontbuffer"
        (swapEffect : "std::uint32_t", count : "std::uint32_t",
         extraFrontbuffer : "bool") -> "std::uint32_t"
    , ""
    , "// Proved D3D9Ex SetMaximumFrameLatency contract (R-VERIF-39.5): 0 -> 3, 1..30 -> req, >30 -> nullopt."
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.normalizeMaxFrameLatency
        as "normalizeMaxFrameLatency"
        (requested : "std::uint32_t") -> "std::optional<std::uint32_t>"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.validatePresentParametersFlat
        as "validatePresentParameters"
        (swapEffect : "std::uint32_t", backBufferCount : "std::uint32_t",
         presentationInterval : "std::uint32_t", multiSampleType : "std::uint32_t",
         multiSampleQuality : "std::uint32_t", extended : "bool") -> "PresentValidationResult"
        using (Dxmt9Semantics.PresentParams.isValidSwapEffect => "isValidSwapEffect",
               Dxmt9Semantics.PresentParams.isValidPresentationIntervalRaw => "isValidPresentationIntervalRaw")
        ctors (Dxmt9Semantics.PresentParams.PresentValidationResult.ok => "PresentValidationResult::Ok",
               Dxmt9Semantics.PresentParams.PresentValidationResult.invalidSwapEffect => "PresentValidationResult::InvalidSwapEffect",
               Dxmt9Semantics.PresentParams.PresentValidationResult.backBufferCountExceeded => "PresentValidationResult::BackBufferCountExceeded",
               Dxmt9Semantics.PresentParams.PresentValidationResult.copySwapBackBufferLimit => "PresentValidationResult::CopySwapBackBufferLimit",
               Dxmt9Semantics.PresentParams.PresentValidationResult.invalidPresentationInterval => "PresentValidationResult::InvalidPresentationInterval",
               Dxmt9Semantics.PresentParams.PresentValidationResult.multisampleRequiresDiscard => "PresentValidationResult::MultisampleRequiresDiscard",
               Dxmt9Semantics.PresentParams.PresentValidationResult.multisampleQualityWithoutType => "PresentValidationResult::MultisampleQualityWithoutType")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.PresentParams.validateResetExMode
        as "validateResetExMode"
        (windowed : "bool", hasMode : "bool", modeSize : "std::uint32_t",
         expectedModeSize : "std::uint32_t", modeW : "std::uint32_t",
         modeH : "std::uint32_t", ppW : "std::uint32_t", ppH : "std::uint32_t") -> "bool"
    , ""
    , "// Proved D3D9 row-major MultiplyTransform(state, pM): M_new = arg * cur"
    , "// so row-vector transform v * M_new = (v * arg) * cur (R-VERIF-40.2)."
    , "inline constexpr void multiplyTransformRowMajor(const float cur[16], const float arg[16],"
    , "                                                float out[16]) noexcept {"
    , "  for (int r = 0; r < 4; ++r) {"
    , "    for (int c = 0; c < 4; ++c) {"
    , "      float s = 0.0f;"
    , "      for (int k = 0; k < 4; ++k) {"
    , "        s += arg[r * 4 + k] * cur[k * 4 + c];"
    , "      }"
    , "      out[r * 4 + c] = s;"
    , "    }"
    , "  }"
    , "}"
    , ""
    , "// ============================================================================"
    , "// F-CORE-2.1..2.2: Device Lifecycle, Cooperative Level, Reset & Scene FSM"
    , "// ============================================================================"
    , ""
    , "enum class DevicePhase : std::uint8_t {"
    , "  Active = 0u,"
    , "  Lost = 1u,"
    , "  NotReset = 2u,"
    , "};"
    , ""
    , "enum class LifecycleOutcome : std::uint8_t {"
    , "  Ok = 0u,"
    , "  InvalidCall = 1u,"
    , "  DeviceLost = 2u,"
    , "  DeviceNotReset = 3u,"
    , "  PresentOccluded = 4u,"
    , "};"
    , ""
    , "struct SceneStepResult {"
    , "  LifecycleOutcome outcome = LifecycleOutcome::Ok;"
    , "  bool inScene = false;"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.queryCooperativeLevel
        as "queryCooperativeLevel"
        (isEx : "bool", phase : "DevicePhase") -> "LifecycleOutcome"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok => "LifecycleOutcome::Ok",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.InvalidCall => "LifecycleOutcome::InvalidCall",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceLost => "LifecycleOutcome::DeviceLost",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceNotReset => "LifecycleOutcome::DeviceNotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.PresentOccluded => "LifecycleOutcome::PresentOccluded")
        default "LifecycleOutcome::DeviceNotReset"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.queryCheckDeviceState
        as "queryCheckDeviceState"
        (phase : "DevicePhase", occluded : "bool") -> "LifecycleOutcome"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok => "LifecycleOutcome::Ok",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.InvalidCall => "LifecycleOutcome::InvalidCall",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceLost => "LifecycleOutcome::DeviceLost",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceNotReset => "LifecycleOutcome::DeviceNotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.PresentOccluded => "LifecycleOutcome::PresentOccluded")
        default "LifecycleOutcome::DeviceNotReset"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.deriveDevicePhase
        as "deriveDevicePhase"
        (isEx : "bool", notReset : "bool", recorderPoisoned : "bool",
         queueTerminal : "bool", coreLost : "bool") -> "DevicePhase"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.stepSceneToggle
        as "stepSceneToggle"
        (isEx : "bool", phase : "DevicePhase", inScene : "bool",
         isBegin : "bool") -> "SceneStepResult"
        ctors (Dxmt9Semantics.DeviceLifecycle.DevicePhase.Active => "DevicePhase::Active",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.Lost => "DevicePhase::Lost",
               Dxmt9Semantics.DeviceLifecycle.DevicePhase.NotReset => "DevicePhase::NotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.Ok => "LifecycleOutcome::Ok",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.InvalidCall => "LifecycleOutcome::InvalidCall",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceLost => "LifecycleOutcome::DeviceLost",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.DeviceNotReset => "LifecycleOutcome::DeviceNotReset",
               Dxmt9Semantics.DeviceLifecycle.LifecycleOutcome.PresentOccluded => "LifecycleOutcome::PresentOccluded")
        structs (Prod.mk => "SceneStepResult" ["LifecycleOutcome", "bool"])
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.resetPoolDefaultBlocked
        as "resetPoolDefaultBlocked"
        (isEx : "bool", poolDefaultCount : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.DeviceLifecycle.resetFailureEntersNotReset
        as "resetFailureEntersNotReset" (isEx : "bool") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-WSI-1.1..1.2: WSI Adapter Selection Priority & Surface Lifecycle FSM"
    , "// ============================================================================"
    , ""
    , "enum class WsiAdapterKind : std::uint8_t {"
    , "  WineSurfaceUnixCall = 0u,"
    , "  OwnedLayer = 1u,"
    , "  ExtEscape = 2u,"
    , "  LegacyMacdrv = 3u,"
    , "  Headless = 4u,"
    , "  Unavailable = 5u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.selectWsiAdapterFlat
        as "selectWsiAdapter"
        (hasUnixCallSurface : "bool", hasOwnedLayer : "bool", hasExtEscape : "bool",
         hasLegacyMacdrv : "bool", headlessTarget : "bool") -> "WsiAdapterKind"
        ctors (Dxmt9Semantics.WsiLifecycle.WsiAdapter.wineSurfaceUnixCall => "WsiAdapterKind::WineSurfaceUnixCall",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.ownedLayer => "WsiAdapterKind::OwnedLayer",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.extEscape => "WsiAdapterKind::ExtEscape",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.legacyMacdrv => "WsiAdapterKind::LegacyMacdrv",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.headless => "WsiAdapterKind::Headless",
               Dxmt9Semantics.WsiLifecycle.WsiAdapter.unavailable => "WsiAdapterKind::Unavailable")
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.selectCurrentSurfaceProtocol
        as "selectCurrentSurfaceProtocolOrd"
        (escapeQuerySupported : "bool", legacyQualified : "bool", ownedLayerQualified : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.validWsiAdoptionCandidate
        as "validWsiAdoptionCandidate"
        (protocolOrd : "std::uint32_t", hwnd : "std::uint64_t",
         surfaceToken : "std::uint64_t", layerToken : "std::uint64_t",
         releaseAttempted : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.validWsiPresenterRestore
        as "validWsiPresenterRestore"
        (protocolOrd : "std::uint32_t", hwnd : "std::uint64_t",
         layerToken : "std::uint64_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.canAttemptWsiWineRelease
        as "canAttemptWsiWineRelease"
        (protocolOrd : "std::uint32_t", surfaceToken : "std::uint64_t",
         hasAcquisitionDc : "bool", unixQuiescent : "bool",
         releaseAttempted : "bool") -> "bool"
    , ""
    , "// F-WSI-1.3: Primary & additional SwapChain Present DirectWire routing."
    , "enum class SwapChainPresentRoute : std::uint8_t {"
    , "  DirectWirePrimary = 0u,"
    , "  DirectWireAdditional = 1u,"
    , "  LegacyUnixFallback = 2u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.resolveSwapChainPresentRoute
        as "resolveSwapChainPresentRoute"
        (isPrimary : "bool", hasRecorderContext : "bool",
         hasDirtyRegion : "bool", hasBackBuffer0 : "bool") -> "SwapChainPresentRoute"
        ctors (Dxmt9Semantics.WsiLifecycle.SwapChainPresentRoute.directWirePrimary => "SwapChainPresentRoute::DirectWirePrimary",
               Dxmt9Semantics.WsiLifecycle.SwapChainPresentRoute.directWireAdditional => "SwapChainPresentRoute::DirectWireAdditional",
               Dxmt9Semantics.WsiLifecycle.SwapChainPresentRoute.legacyUnixFallback => "SwapChainPresentRoute::LegacyUnixFallback")
    , ""
    , "// R-BACK-6.15: MetalFX Spatial upscaling factor clamp, target dimensions & eligibility."
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.clampMetalFxSpatialFactorMilli
        as "clampMetalFxSpatialFactorMilli" (milli : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.computeMetalFxScaledDim
        as "computeMetalFxScaledDim"
        (srcDim : "std::uint32_t", factorMilli : "std::uint32_t", maxDim : "std::uint32_t") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.metalFxSpatialEligible
        as "metalFxSpatialEligible"
        (enabled : "bool", hardwareSupported : "bool",
         srcW : "std::uint32_t", srcH : "std::uint32_t",
         dstW : "std::uint32_t", dstH : "std::uint32_t", applyGamma : "bool") -> "bool"
    , ""
    , "// Track C (3.9): macdrv Objective-C handle & layer token guards."
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.isPlausibleObjCHandle
        as "isPlausibleObjCHandle"
        (handle : "std::uint64_t") -> "bool"
        wide64
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.WsiLifecycle.canBorrowLayerToken
        as "canBorrowLayerToken"
        (hwnd : "std::uint64_t", layerToken : "std::uint64_t") -> "bool"
        wide64
    , ""
    , "// F-CORE-3.1: Implicit backbuffer/container child pool-default reset contribution."
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.poolDefaultResetContribution
        as "poolDefaultResetContribution"
        (poolOrd : "std::uint32_t", isImplicitContainerChild : "bool") -> "std::uint32_t"
    , ""
    , "// F-CORE-3.1: D3D9 surface/subresource COM ownership classification and delegated"
    , "// container-subresource refcount/device/default-pool policy."
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.classifySurfaceComOwnership
        as "classifySurfaceComOwnership"
        (hasContainer : "bool", containerIsTexture : "bool") -> "std::uint32_t"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.comSubresourceDelegatesRefcount
        as "comSubresourceDelegatesRefcount"
        (ownershipKind : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.comSubresourceHoldsDeviceRef
        as "comSubresourceHoldsDeviceRef"
        (ownershipKind : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.comSubresourceTracksDefaultPool
        as "comSubresourceTracksDefaultPool"
        (ownershipKind : "std::uint32_t", poolOrd : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.surfaceHoldsSwapChainPrivateRef
        as "surfaceHoldsSwapChainPrivateRef"
        (ownershipKind : "std::uint32_t", containerIsDevice : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.implicitSurfaceTracksResetPoolDefault
        as "implicitSurfaceTracksResetPoolDefault"
        (ownershipKind : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.swapChainTracksResetPoolDefault
        as "swapChainTracksResetPoolDefault"
        (isPrimary : "bool") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.ComOwnershipVram.implicitSwapChainIndexValid
        as "implicitSwapChainIndexValid"
        (index : "std::uint32_t", implicitCount : "std::uint32_t") -> "bool"
    , ""
    , "// ============================================================================"
    , "// F-CORE-4.2: Wire Fail-Closed HRESULT Codec"
    , "// ============================================================================"
    , ""
    , "enum class Dxmt9WireStatus : std::uint8_t {"
    , "  Ok = 0u,"
    , "  FalsePending = 1u,"
    , "  PresentOccluded = 2u,"
    , "  InvalidCall = 3u,"
    , "  NotAvailable = 4u,"
    , "  DeviceLost = 5u,"
    , "  DeviceNotReset = 6u,"
    , "  NotFound = 7u,"
    , "  OutOfVideoMemory = 8u,"
    , "  OutOfMemory = 9u,"
    , "  NotImpl = 10u,"
    , "  GenericFail = 11u,"
    , "};"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.statusToHresult
        as "wireStatusToHresult" (s : "Dxmt9WireStatus") -> "std::uint32_t"
        ctors (Dxmt9Semantics.TracingHresult.Dxmt9Status.ok => "Dxmt9WireStatus::Ok",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.falsePending => "Dxmt9WireStatus::FalsePending",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.presentOccluded => "Dxmt9WireStatus::PresentOccluded",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.invalidCall => "Dxmt9WireStatus::InvalidCall",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notAvailable => "Dxmt9WireStatus::NotAvailable",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceLost => "Dxmt9WireStatus::DeviceLost",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceNotReset => "Dxmt9WireStatus::DeviceNotReset",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notFound => "Dxmt9WireStatus::NotFound",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfVideoMemory => "Dxmt9WireStatus::OutOfVideoMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfMemory => "Dxmt9WireStatus::OutOfMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notImpl => "Dxmt9WireStatus::NotImpl",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.genericFail => "Dxmt9WireStatus::GenericFail")
        default "2147500037u"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.hresultSucceeded
        as "wireHresultSucceeded" (hr : "std::uint32_t") -> "bool"
    , ""
    , dxmt9_cpp_fn% Dxmt9Semantics.TracingHresult.decodeBridgeHresult
        as "decodeBridgeHresultFailClosed" (rawHr : "std::uint32_t") -> "Dxmt9WireStatus"
        ctors (Dxmt9Semantics.TracingHresult.Dxmt9Status.ok => "Dxmt9WireStatus::Ok",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.falsePending => "Dxmt9WireStatus::FalsePending",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.presentOccluded => "Dxmt9WireStatus::PresentOccluded",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.invalidCall => "Dxmt9WireStatus::InvalidCall",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notAvailable => "Dxmt9WireStatus::NotAvailable",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceLost => "Dxmt9WireStatus::DeviceLost",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.deviceNotReset => "Dxmt9WireStatus::DeviceNotReset",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notFound => "Dxmt9WireStatus::NotFound",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfVideoMemory => "Dxmt9WireStatus::OutOfVideoMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.outOfMemory => "Dxmt9WireStatus::OutOfMemory",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.notImpl => "Dxmt9WireStatus::NotImpl",
               Dxmt9Semantics.TracingHresult.Dxmt9Status.genericFail => "Dxmt9WireStatus::GenericFail")
    , ""
    , "}  // namespace dxmt9::d3d9::generated"
    ]

end Dxmt9Semantics.Codegen
