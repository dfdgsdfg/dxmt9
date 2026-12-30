/* src/d3d9/pe/d3d9_pe_device_com_cold.cpp — D3D9DeviceImpl cold COM surface.
 *
 * The IDirect3DDevice9Ex entry points an app calls at load, on a device
 * reset, or once per resource — not per draw and not per frame: every
 * Get* accessor, every Create* factory, the resource copy/fill operations
 * (UpdateSurface, UpdateTexture, StretchRect, ColorFill, ProcessVertices),
 * Reset/ResetEx and the device-lost queries, cursor/gamma/palette, the caps
 * and display-mode queries, and the state-block plumbing.
 *
 * All 96 are virtual overrides. Out-lining them here is only safe because
 * d3d9_pe_device.cpp pins an explicit key function (out-of-line
 * QueryInterface, the first non-pure non-inline virtual in declaration order); without it the
 * first cold TU to out-line a virtual claims the vtable and the whole COM
 * surface with it. See the QueryInterface key-function comment in the class
 * header and agents/rules/codebase_conventions.rules.md.
 *
 * The two validator regions below are reached only from these definitions, so
 * they move out of the class header and become this TU's anonymous namespace.
 * The wrapper is what gives them internal linkage; the file bodies are
 * unchanged. */

// @formal-binding: domain=pe lean=Dxmt9Semantics.StateBlockSemantics tla=formal/tla/pe/PeStateBlockTransaction.tla
// @formal-binding: domain=pe lean=Dxmt9Semantics.PeEffectPlaneSemantics tla=formal/tla/pe/PeNonVolatilePlaneBoundary.tla

#include "pe/device/d3d9_pe_device_impl.hpp"
#include "pe/device/d3d9_pe_device_com_cold_helpers.hpp"
#include "pe/device/d3d9_pe_device_com_shader_validators.hpp"
#include "pe/abi/d3d9_pe_nv_plane.hpp"
#include "pe/lifetime/d3d9_pe_recorder_fault.hpp"
#include "pe/state/d3d9_pe_default_state.hpp"
#include "pe/state/d3d9_pe_fvf_transaction.hpp"
#include "pe/state/d3d9_pe_stateblock_fault.hpp"
#include "pe/swvp/d3d9_pe_process_vertices.hpp"
#include "pe/abi/d3d9_pe_volatile_section.hpp"

#include <cstdlib>
#include <new>
#include <string_view>
#if defined(_WIN32)
#include <tlhelp32.h>
#endif

using namespace dxmt9::d3d9::pe::device_cold;
using dxmt9::d3d9::pe::process_vertices::Context;
using dxmt9::d3d9::pe::process_vertices::processVertices;

namespace {

bool dxmt9PeModuleMapEnabled() {
  static const bool enabled = dxmt9::util::getenvFlag("DXMT9_PE_MODULE_MAP");
  return enabled;
}

void dxmt9PeModuleMapInfoLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Info, "dxmt9-pe-module-map", fmt, args);
  va_end(args);
}

#ifdef _WIN32
void dxmt9PeModuleMapProbeMarker() {}

void dxmt9PeDumpModuleMap() {
  if (!dxmt9PeModuleMapEnabled()) {
    return;
  }

  const DWORD pid = GetCurrentProcessId();
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
  if (snapshot == INVALID_HANDLE_VALUE) {
    dxmt9PeModuleMapInfoLog("snapshot_failed error=0x%08lx",
                            static_cast<unsigned long>(GetLastError()));
    return;
  }

  MODULEENTRY32W entry{};
  entry.dwSize = sizeof(entry);

  const auto probeAddr = reinterpret_cast<std::uintptr_t>(&dxmt9PeModuleMapProbeMarker);
  bool probeContained = false;

  if (Module32FirstW(snapshot, &entry)) {
    do {
      char baseName[MAX_PATH]{};
      const int written = WideCharToMultiByte(CP_UTF8, 0, entry.szModule, -1, baseName,
                                              sizeof(baseName), nullptr, nullptr);
      if (written <= 0) {
        std::snprintf(baseName, sizeof(baseName), "<unnamed>");
      }

      const auto base = reinterpret_cast<std::uintptr_t>(entry.modBaseAddr);
      const auto size = static_cast<std::uintptr_t>(entry.modBaseSize);

      dxmt9PeModuleMapInfoLog("module=%s base=0x%llx size=0x%llx", baseName,
                              static_cast<unsigned long long>(base),
                              static_cast<unsigned long long>(size));

      if (probeAddr >= base && probeAddr < base + size) {
        probeContained = true;
      }
    } while (Module32NextW(snapshot, &entry));
  } else {
    dxmt9PeModuleMapInfoLog("module_enum_failed error=0x%08lx",
                            static_cast<unsigned long>(GetLastError()));
  }

  CloseHandle(snapshot);

  dxmt9PeModuleMapInfoLog("probe=dxmt9PeModuleMapProbeMarker addr=0x%llx contained=%u",
                          static_cast<unsigned long long>(probeAddr), probeContained ? 1u : 0u);
  DXMT9_ASSERT(probeContained);
}
#else
void dxmt9PeDumpModuleMap() {
  if (dxmt9PeModuleMapEnabled()) {
    dxmt9PeModuleMapInfoLog("unsupported_platform");
  }
}
#endif

DXMT9_PE_EFFECT_RING_PAYLOAD_BEGIN

[[gnu::noinline]] void copyStateBlockConstRangeNv(std::uint8_t* dstBase, std::uint32_t start,
                                                  std::uint32_t count, const std::uint8_t* bytes,
                                                  std::size_t elemSize) noexcept {
  const std::size_t begin = static_cast<std::size_t>(start) * elemSize;
  const std::size_t total = static_cast<std::size_t>(count) * elemSize;
  if (total > 0u) {
    std::memcpy(dstBase + begin, bytes, total);
  }
}

[[gnu::noinline]] void diffAndCopyStateBlockConstRangeNv(ConstShadow& live, std::uint32_t start,
                                                         std::uint32_t count,
                                                         const std::uint8_t* bytes,
                                                         std::size_t elemSize) noexcept {
  std::uint32_t firstChanged = count;
  std::uint32_t lastChanged = 0u;
  for (std::uint32_t i = 0u; i < count; ++i) {
    const std::size_t dstOff = static_cast<std::size_t>(start + i) * elemSize;
    const std::uint8_t* srcPtr = bytes + static_cast<std::size_t>(i) * elemSize;
    if (std::memcmp(live.values.data() + dstOff, srcPtr, elemSize) == 0) {
      continue;
    }
    std::memcpy(live.values.data() + dstOff, srcPtr, elemSize);
    live.markDirty(start + i);
    firstChanged = std::min(firstChanged, i);
    lastChanged = i + 1u;
  }
  if (firstChanged < count) {
    const std::uint32_t changedStart = start + firstChanged;
    const std::uint32_t changedEnd = start + lastChanged;
    if (!live.dirty()) {
      live.dirtyStart = changedStart;
      live.dirtyEnd = changedEnd;
    } else {
      live.dirtyStart = std::min(live.dirtyStart, changedStart);
      live.dirtyEnd = std::max(live.dirtyEnd, changedEnd);
    }
  }
}

[[gnu::noinline]] void applyStateBlockKeyedTablesNv(
    D3D9StateBlockShadow::Snapshot snapshot, RenderStateTableView liveRs,
    PendingRenderStateTableView pendingRs, TssTableView liveTss, PendingTssTableView pendingTss,
    SamplerStateTableView liveSampler, PendingSamplerStateTableView pendingSampler,
    TypedTransformTableView liveTransform, PendingTypedTransformTableView pendingTransform,
    bool replayThroughPe, bool autoDsForApply) noexcept {
  snapshot.renderStates().forEach([&](RenderStateSlot key, DWORD value) {
    if (replayThroughPe) {
      std::uint32_t current{};
      if (!liveRs.get(key, current)) {
        current = dxmt9::d3d9::defaultRenderStateValue(rawSlot(key), autoDsForApply);
      }
      if (current == static_cast<std::uint32_t>(value)) {
        return;
      }
    }
    liveRs.set(key, value);
    if (replayThroughPe) {
      pendingRs.set(key, value);
    } else {
      pendingRs.erase(key);
    }
  });
  snapshot.textureStageStates().forEach(
      [&](TextureStageIndex stage, TextureStageStateType type, DWORD value) {
        if (replayThroughPe) {
          std::uint32_t current{};
          if (!liveTss.get(stage, type, current)) {
            current = dxmt9::d3d9::defaultTextureStageStateValue(rawSlot(stage), rawSlot(type));
          }
          if (current == static_cast<std::uint32_t>(value)) {
            return;
          }
        }
        liveTss.set(stage, type, value);
        if (replayThroughPe) {
          pendingTss.set(stage, type, value);
        } else {
          pendingTss.erase(stage, type);
        }
      });
  snapshot.samplerStates().forEach([&](SamplerIndex sampler, SamplerStateType type, DWORD value) {
    if (replayThroughPe) {
      std::uint32_t current{};
      if (!liveSampler.get(sampler, type, current)) {
        current = dxmt9::d3d9::defaultSamplerStateValue(rawSlot(sampler), rawSlot(type));
      }
      if (current == static_cast<std::uint32_t>(value)) {
        return;
      }
    }
    liveSampler.set(sampler, type, value);
    if (replayThroughPe) {
      pendingSampler.set(sampler, type, value);
    } else {
      pendingSampler.erase(sampler, type);
    }
  });
  snapshot.transforms().forEach([&](TransformState key, const D9CMatrix& value) {
    if (replayThroughPe) {
      D9CMatrix current{};
      if (!liveTransform.get(key, current)) {
        current = identityTransformMatrix();
      }
      if (std::memcmp(&current, &value, sizeof(D9CMatrix)) == 0) {
        return;
      }
    }
    liveTransform.set(key, value);
    if (replayThroughPe) {
      pendingTransform.set(key, value);
    } else {
      pendingTransform.erase(key);
    }
  });
}

// F-REC-1.7 Plane 1 (.textnv, eff <= RingPayload): apply all pure POD
// StateBlock categories (streamFrequencies, viewport, scissor, material,
// clipPlanes, lights, lightEnables) without touching COM refcounts or atomics,
// and return CommittedLocal when no COM-slot swaps are present so Plane 2 can
// bypass the COM refcount loop entirely.
template <typename StateMaint>
[[nodiscard]] DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR
    dxmt9::d3d9::pe::PeNvStateBlockApplyOutcome
    applyStateBlockPodCategoriesNv(D3D9StateBlockShadow::Snapshot snapshot, StateMaint maint,
                                   dxmt9::d3d9::pe::PeBindingView& bindingView,
                                   dxmt9::d3d9::pe::PeLightBank* lightBank,
                                   bool replayThroughPe) noexcept {
  using Category = StateBlockRecorded::Category;
  using Outcome = dxmt9::d3d9::pe::PeNvStateBlockApplyOutcome;
  using Commit = dxmt9::d3d9::pe::PeNvStateBlockApplyCommitIntent;

  std::uint32_t comSlotMask = 0u;

  snapshot.categories().forEachTypedCategory([&]<Category category>(const auto& values) {
    if constexpr (category == Category::streamFrequencies) {
      values.forEach([&](std::size_t slot, std::uint32_t value) {
        if (bindingView.streamFrequencies[slot] == value) {
          return;
        }
        bindingView.streamFrequencies[slot] = value;
        if (replayThroughPe) {
          maint.pendingStreamMask() |= 1u << slot;
        }
      });
    } else if constexpr (category == Category::viewport) {
      values.forEach([&](std::size_t, const D9CViewport& value) {
        maint.viewportShadow() = value;
        maint.pendingViewport() = replayThroughPe;
      });
    } else if constexpr (category == Category::scissor) {
      values.forEach([&](std::size_t, const D9CRect& value) {
        maint.scissorShadow() = value;
        maint.pendingScissor() = replayThroughPe;
      });
    } else if constexpr (category == Category::material) {
      values.forEach([&](std::size_t, const D9CMaterial& value) {
        maint.materialShadow() = value;
        maint.pendingMaterial() = replayThroughPe;
      });
    } else if constexpr (category == Category::clipPlanes) {
      values.forEach([&](std::size_t idx, const auto& value) {
        std::memcpy(maint.clipPlaneShadow() + idx * 4u, value.data(), sizeof(value));
        if (replayThroughPe) {
          maint.pendingClipPlaneMask() |= 1u << idx;
        } else {
          maint.pendingClipPlaneMask() &= ~(1u << idx);
        }
      });
    } else if constexpr (category == Category::lights) {
      if (lightBank != nullptr) {
        values.forEach([&](std::size_t idx, const D9CLight& value) {
          const auto res = lightBank->setLight(static_cast<std::uint32_t>(idx), value);
          if (res.hwDirty) {
            maint.lightShadow()[res.hwSlot] = value;
            if (replayThroughPe) {
              maint.pendingLightSlotMask() |= 1u << res.hwSlot;
            } else {
              maint.pendingLightSlotMask() &= ~(1u << res.hwSlot);
            }
          }
        });
      }
    } else if constexpr (category == Category::lightEnables) {
      if (lightBank != nullptr) {
        values.forEach([&](std::size_t idx, std::uint32_t value) {
          const auto res = lightBank->setLightEnable(static_cast<std::uint32_t>(idx), value != 0u);
          if (res.op == dxmt9::d3d9::pe::PeLightBank::LightEnableOp::BindSlot) {
            const std::uint32_t bit = 1u << res.hwSlot;
            maint.lightShadow()[res.hwSlot] = res.light;
            maint.lightEnableShadow() |= bit;
            if (replayThroughPe) {
              maint.pendingLightSlotMask() |= bit;
              maint.pendingLightEnableValidMask() |= bit;
              maint.pendingLightEnableMask() |= bit;
            } else {
              maint.pendingLightSlotMask() &= ~bit;
              maint.pendingLightEnableValidMask() &= ~bit;
              maint.pendingLightEnableMask() &= ~bit;
            }
          } else if (res.op == dxmt9::d3d9::pe::PeLightBank::LightEnableOp::UnbindSlot) {
            const std::uint32_t bit = 1u << res.hwSlot;
            maint.lightEnableShadow() &= ~bit;
            if (replayThroughPe) {
              maint.pendingLightEnableValidMask() |= bit;
              maint.pendingLightEnableMask() &= ~bit;
            } else {
              maint.pendingLightEnableValidMask() &= ~bit;
              maint.pendingLightEnableMask() &= ~bit;
            }
          }
        });
      }
    } else {
      if (!values.empty()) {
        comSlotMask |= (std::uint32_t{1} << static_cast<std::uint32_t>(category));
      }
    }
  });

  if (snapshot.hasVdecl()) {
    comSlotMask |= (std::uint32_t{1} << static_cast<std::uint32_t>(Category::vertexDeclaration));
  }
  if (comSlotMask == 0u) {
    return Outcome::committedLocal();
  }
  return Outcome::needsCommit(Commit{
      .comSlotMask = comSlotMask,
      .hasComRefSwaps = true,
  });
}

[[gnu::noinline]] void captureStateBlockKeyedTablesNv(
    D3D9StateBlockShadow::Writer outWriter, bool isInsideEnd,
    StateBlockCaptureDisposition effectiveDisposition, bool autoDs,
    ConstRenderStateTableView renderSource, ConstTssTableView tssSource,
    ConstSamplerStateTableView samplerSource,
    ConstTypedTransformTableView transformSource) noexcept {
  if (isInsideEnd) {
    renderSource.forEach([&](RenderStateSlot state, std::uint32_t value) {
      if (stateBlockRenderStateSelected(effectiveDisposition, rawSlot(state))) {
        outWriter.renderStates().set(state, value);
      }
    });
  } else {
    for (std::uint32_t rs = 0u; rs < kPeRenderStateSlots; ++rs) {
      if (dxmt9::d3d9::generated::lookupRenderStateScope(rs) ==
          dxmt9::d3d9::generated::StateBlockScope::None) {
        continue;
      }
      if (!stateBlockRenderStateSelected(effectiveDisposition, rs)) continue;
      const RenderStateSlot key = RenderStateSlot::fromRaw(rs);
      std::uint32_t value = 0u;
      if (!renderSource.get(key, value)) {
        value = dxmt9::d3d9::defaultRenderStateValue(rs, autoDs);
      }
      outWriter.renderStates().set(key, value);
    }
  }
  if (isInsideEnd) {
    tssSource.forEach(
        [&](TextureStageIndex stage, TextureStageStateType type, std::uint32_t value) {
          if (stateBlockTextureStageStateSelected(effectiveDisposition, rawSlot(type))) {
            outWriter.textureStageStates().set(stage, type, value);
          }
        });
  } else {
    for (std::uint32_t type = 0u; type < kPeTextureStageStateSlots; ++type) {
      if (dxmt9::d3d9::generated::lookupTssScope(type) ==
          dxmt9::d3d9::generated::StateBlockScope::None) {
        continue;
      }
      if (!stateBlockTextureStageStateSelected(effectiveDisposition, type)) continue;
      const TextureStageStateType typeKey = TextureStageStateType::fromRaw(type);
      for (std::uint32_t stage = 0u; stage < kPeTextureStageSlots; ++stage) {
        const TextureStageIndex stageKey = TextureStageIndex::fromRaw(stage);
        std::uint32_t value = 0u;
        if (!tssSource.get(stageKey, typeKey, value)) {
          value = dxmt9::d3d9::defaultTextureStageStateValue(stage, type);
        }
        outWriter.textureStageStates().set(stageKey, typeKey, value);
      }
    }
  }
  if (isInsideEnd) {
    samplerSource.forEach([&](SamplerIndex sampler, SamplerStateType type, std::uint32_t value) {
      if (stateBlockSamplerStateSelected(effectiveDisposition, rawSlot(type))) {
        outWriter.samplerStates().set(sampler, type, value);
      }
    });
  } else {
    for (std::uint32_t type = 0u; type < kPeSamplerStateSlots; ++type) {
      if (dxmt9::d3d9::generated::lookupSamplerStateScope(type) ==
          dxmt9::d3d9::generated::StateBlockScope::None) {
        continue;
      }
      if (!stateBlockSamplerStateSelected(effectiveDisposition, type)) continue;
      const SamplerStateType typeKey = SamplerStateType::fromRaw(type);
      for (std::uint32_t sampler = 0u; sampler < kPeSamplerSlots; ++sampler) {
        const SamplerIndex samplerKey = SamplerIndex::fromRaw(sampler);
        std::uint32_t value = 0u;
        if (!samplerSource.get(samplerKey, typeKey, value)) {
          value = dxmt9::d3d9::defaultSamplerStateValue(sampler, type);
        }
        outWriter.samplerStates().set(samplerKey, typeKey, value);
      }
    }
  }
  if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                        StateBlockCaptureCategory::Transform)) {
    if (!isInsideEnd) {
      // Seed canonical D3D9 transforms (VIEW, PROJECTION, TEXTURE0..7, WORLD0..3)
      // so unmodified identity transforms are captured and restored on Apply().
      constexpr std::uint32_t kCanonicalTransforms[] = {
          D3DTS_VIEW,     D3DTS_PROJECTION, D3DTS_TEXTURE0, D3DTS_TEXTURE1, D3DTS_TEXTURE2,
          D3DTS_TEXTURE3, D3DTS_TEXTURE4,   D3DTS_TEXTURE5, D3DTS_TEXTURE6, D3DTS_TEXTURE7,
          D3DTS_WORLD,    D3DTS_WORLD1,     D3DTS_WORLD2,   D3DTS_WORLD3,
      };
      for (std::uint32_t rawState : kCanonicalTransforms) {
        const TransformState key = TransformState::fromRaw(rawState);
        if (!key.valid()) continue;
        D9CMatrix value{};
        if (!transformSource.get(key, value)) {
          value = identityTransformMatrix();
        }
        outWriter.transforms().set(key, value);
      }
    }
    transformSource.forEach([&](TransformState state, const D9CMatrix& value) {
      outWriter.transforms().set(state, value);
    });
  }
}

DXMT9_PE_EFFECT_RING_PAYLOAD_END

}  // namespace

D3D9DeviceImpl::D3D9DeviceImpl(D9CDevice* dev, IDirect3D9Ex* factory, UINT adapter,
                               D3DDEVTYPE deviceType, DWORD behaviorFlags, HWND window,
                               bool extended, DWORD implicitSwapchainFlags)
    : dev_(dev),
      factory_(factory),
      adapter_(adapter),
      deviceType_(deviceType),
      behaviorFlags_(behaviorFlags),
      recorderState_(dxmt9PeRecorderLockRequired(behaviorFlags, dxmt9PeForceRecorderLockEnabled()))
      // recorderState_.recorderOwnership binds to this thread through its default member
      // initializer, so it needs no entry here.
      ,
      softwareVertexProcessing_((behaviorFlags & D3DCREATE_SOFTWARE_VERTEXPROCESSING) ? TRUE
                                                                                      : FALSE),
      extended_(extended),
      semanticRecorderState_(std::make_unique<PeProductionSemanticRecorderState>()),
      creationWindow_(window),
      implicitSwapchainFlagsShadow_(implicitSwapchainFlags) {
  dxmt9::d3d9::pe::dxmt9PeEnsureHotKnobsInitialized();
  // A second device can be created while the first reads these cached
  // flags without locking. Only the first constructor may publish them.
  static std::once_flag deviceFlags;
  std::call_once(deviceFlags, [] {
    dxmt9::d3d9::pe::peHotKnobs.debugLog = dxmt9::util::shouldLog(dxmt9::util::LogLevel::Debug);
    dxmt9::d3d9::pe::peHotKnobs.writableInitialManagedLock =
        std::string_view(dxmt9::util::runtimeConfig().detectedAppProfileName) == "gothic-3";
  });
  stateBlockContext_.device = this;
  bufferContext_.device = this;
  surfaceTextureContext_.device = this;
  queryContext_.device = this;
  presentationContext_.device = this;
  shaderDeclarationContext_.device = this;
  if (dev_) {
    const UINT initialChains = dxmt9c_device_get_swap_chain_count(dev_);
    if (semanticRecorderState_) {
      semanticRecorderState_->implicitSwapChainCount = initialChains != 0u ? initialChains : 1u;
    }
    std::uint64_t sharedProgressAddr = 0u;
    if (semanticRecorderState_ &&
        SUCCEEDED(hr32(dxmt9c_device_get_shared_progress(dev_, &sharedProgressAddr))) &&
        dxmt9::d3d9::sharedRingRangeFitsClient(sharedProgressAddr,
                                               sizeof(D9CSharedQueueProgress))) {
      semanticRecorderState_->sharedQueueProgress = reinterpret_cast<const D9CSharedQueueProgress*>(
          static_cast<std::uintptr_t>(sharedProgressAddr));
    }
  }
  // T2: Initialize viewport/scissor PE shadow from the implicit
  // swapchain's back-buffer rect so GetViewport/GetScissorRect
  // round-trip correctly before any Set call (Wine conformance:
  // test_viewport_scissor_state_getters). Mirrors the Reset()
  // / ResetEx() block at lines ~1601 / ~3154.
  if (dev_) {
    D9CSwapChain* chain = dxmt9c_device_get_swap_chain(dev_, 0);
    if (chain) {
      D9CPresentParams cpp{};
      if (SUCCEEDED(hr32(dxmt9c_swapchain_get_present_params(chain, &cpp)))) {
        if (semanticRecorderState_) {
          semanticRecorderState_->enableAutoDepthStencil = cpp.enableAutoDepthStencil != 0u;
        }
        const uint32_t w = std::max<uint32_t>(1u, cpp.backBufferWidth);
        const uint32_t h = std::max<uint32_t>(1u, cpp.backBufferHeight);
        recorderState_.peState.maintenance().viewportShadow() = D9CViewport{0, 0, w, h, 0.0f, 1.0f};
        recorderState_.peState.maintenance().scissorShadow() =
            D9CRect{0, 0, (int32_t)w, (int32_t)h};
      }
      dxmt9c_swapchain_release(chain);
    }
  }
  initGammaRampIdentity();
  // DXMT9_PE_MODULE_MAP: dump the loaded-module map after all modules
  // (game exe, our PE d3d9.dll/winemetal_dxmt9.dll, Wine DLLs) are loaded.
  // Device creation happens well after process/module init, so this is
  // a safe, one-time-per-device site for the Tier 1 PE symbolication
  // diagnostic.
  dxmt9PeDumpModuleMap();
  dxmt9DeviceDebugLog(
      "device_ctor this=%p dev=%p factory=%p adapter=%u devType=%u behavior=0x%x window=%p "
      "extended=%u",
      this, static_cast<void*>(dev_), static_cast<void*>(factory_), adapter_, (unsigned)deviceType_,
      (unsigned)behaviorFlags_, window, extended_ ? 1u : 0u);
  // Acquire the raw COM member only after all constructor work that can
  // fail. A throwing constructor does not run ~D3D9DeviceImpl(), so taking
  // this reference at entry would leak it on an allocation failure.
  if (factory_) factory_->AddRef();
}

HRESULT D3D9DeviceImpl::recordConstStateWrite(
    ConstShadow& live, StateBlockConstShadow PeStateBlockConstRecorded::* recordedMember,
    std::uint32_t start, std::uint32_t count, const void* data, std::size_t elemSize) noexcept {
  HRESULT recordingHr = D3DERR_INVALIDCALL;
  const bool entered =
      recorderState_.stateBlockTransaction.withRecordingWriter([&](auto& writer) noexcept {
        StateBlockConstShadow& recorded = writer.constants().*recordedMember;
        try {
          const auto transition = reduceConstShadowTransition(
              live, dxmt9::d3d9::pe::RecorderPhase::Recording, ConstShadowTransitionMode::Observe,
              start, count, data, elemSize);
          if (!transition.valid || !transition.writesRecorded() || transition.writesLive() ||
              transition.writesPending()) {
            recordingHr = D3DERR_INVALIDCALL;
            return;
          }
          recorded.record(start, count, data, elemSize);
          recordingHr = S_OK;
        } catch (const std::bad_alloc&) {
          recordingHr = E_OUTOFMEMORY;
        }
      });
  return entered ? recordingHr : D3DERR_INVALIDCALL;
}

void D3D9DeviceImpl::logCommandStats() const noexcept {
  const auto& knobs = dxmt9::d3d9::pe::peHotKnobs;
  if (!semanticRecorderState_ || !knobs.perfCounters) return;
  const auto& stats = semanticRecorderState_->commandStats;
  dxmt9DeviceInfoLog(
      "command_stream presents=%llu prefixes=%llu prefix_checks=%llu "
      "prefix_busy=%llu prefix_grouped=%llu prefix_cpu_bound=%llu const_written=%llu "
      "const_reserved=%llu const_filtered=%llu up_shared=%llu up_inline=%llu",
      static_cast<unsigned long long>(semanticRecorderState_->wirePresentOrdinal),
      static_cast<unsigned long long>(stats.prefixPublications),
      static_cast<unsigned long long>(stats.prefixChecks),
      static_cast<unsigned long long>(stats.prefixBusy),
      static_cast<unsigned long long>(stats.prefixGrouped),
      static_cast<unsigned long long>(stats.prefixCpuBound),
      static_cast<unsigned long long>(stats.constBytesWritten),
      static_cast<unsigned long long>(stats.constBytesReserved),
      static_cast<unsigned long long>(stats.constBytesFiltered),
      static_cast<unsigned long long>(stats.upShared),
      static_cast<unsigned long long>(stats.upInline));
  dxmt9DeviceInfoLog(
      "indexed_constants presents=%llu flat_stages=%llu flat_bytes=%llu "
      "inline_stages=%llu inline_bytes=%llu inline_full_bytes=%llu "
      "ring_fallbacks=%llu sparse_retries=%llu",
      static_cast<unsigned long long>(semanticRecorderState_->wirePresentOrdinal),
      static_cast<unsigned long long>(stats.indexedFlatStages),
      static_cast<unsigned long long>(stats.indexedFlatBytes),
      static_cast<unsigned long long>(stats.indexedInlineStages),
      static_cast<unsigned long long>(stats.indexedInlineBytes),
      static_cast<unsigned long long>(stats.indexedInlineFullBytes),
      static_cast<unsigned long long>(stats.indexedRingFallbacks),
      static_cast<unsigned long long>(stats.sparseCapacityRetries));
}

D3D9DeviceImpl::~D3D9DeviceImpl() {
  logCommandStats();
  resetCursorState();
  std::int32_t teardownFaultHr = 0;
  // Teardown is terminal by definition: consume the probe for matrix
  // accounting, but never turn destruction into a recoverable operation.
  (void)dxmt9PeConsumeRecorderFault(PeRecorderFaultPoint::Teardown, teardownFaultHr);
  {
    PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
    (void)flushPeRecorder(PeRecorderFlushReason::Destructor,
                          PeRecorderFlushDisposition::DiscardForRecovery);
  }
  dxmt9DeviceInfoLog(
      "command chunk totals selected=canonical chunks=%llu records=%llu bytes=%llu "
      "identity_getter_calls=%llu",
      static_cast<unsigned long long>(recorderState_.commandChunkCommits),
      static_cast<unsigned long long>(recorderState_.commandChunkRecords),
      static_cast<unsigned long long>(recorderState_.commandChunkBytes),
      static_cast<unsigned long long>(dxmt9::d3d9::pe::wireIdentityGetterCallCount()));
  recorderState_.stateBlockTransaction.discardAll(d3d9PeReleaseStateBlockRef,
                                                  d3d9PeReleaseStateBlockPrivateRef);
  dxmt9PeFinalizeDeviceAndReleaseWsiBinding(dev_, implicitWsiBinding_);
  releaseAllBound();
  drainAllDeferredUnixReleasesLocked();
  dxmt9c_device_release(dev_);
  if (factory_) factory_->Release();
}

HRESULT D3D9DeviceImpl::CaptureStateBlockShadowForChild(
    D3D9StateBlockShadow& out, StateBlockCaptureDisposition disposition) noexcept {
  try {
    auto outWriter = out.writer();
    const auto outSnapshot = out.snapshot();
    const bool initialSnapshot = !outSnapshot.initialized();
    const StateBlockCaptureDisposition effectiveDisposition =
        recorderState_.stateBlockTransaction.isInsideEnd() ? StateBlockCaptureDisposition::Explicit
                                                           : disposition;
    if (initialSnapshot) {
      outWriter.renderStates().clear();
      outWriter.textureStageStates().clear();
      outWriter.samplerStates().clear();
      outWriter.transforms().clear();
      outWriter.coldTransforms().clear();
      outWriter.extendedLights().clear();
      outWriter.extendedLightEnables().clear();
      if (semanticRecorderState_) {
        if (recorderState_.stateBlockTransaction.isInsideEnd()) {
          if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                                StateBlockCaptureCategory::Transform)) {
            outWriter.coldTransforms() = semanticRecorderState_->recordedColdTransforms;
          }
          if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                                StateBlockCaptureCategory::Light)) {
            outWriter.extendedLights() = semanticRecorderState_->recordedExtendedLights;
          }
          if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                                StateBlockCaptureCategory::LightEnable)) {
            outWriter.extendedLightEnables() = semanticRecorderState_->recordedExtendedLightEnables;
          }
        } else {
          if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                                StateBlockCaptureCategory::Transform)) {
            outWriter.coldTransforms() = semanticRecorderState_->coldTransforms;
          }
          if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                                StateBlockCaptureCategory::Light)) {
            semanticRecorderState_->lightBank_.forEachLight(
                [&](std::uint32_t idx, const D9CLight& l) {
                  if (idx >= D9C_DRAW_PACKET_MAX_LIGHTS) {
                    outWriter.extendedLights()[idx] = l;
                  }
                });
          }
          if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                                StateBlockCaptureCategory::LightEnable)) {
            semanticRecorderState_->lightBank_.forEachLight(
                [&](std::uint32_t idx, const D9CLight&) {
                  if (idx >= D9C_DRAW_PACKET_MAX_LIGHTS) {
                    outWriter.extendedLightEnables()[idx] =
                        semanticRecorderState_->lightBank_.isEnabled(idx) ? 1u : 0u;
                  }
                });
          }
        }
      }
      const bool isInsideEnd = recorderState_.stateBlockTransaction.isInsideEnd();
      const auto renderSource =
          isInsideEnd ? recorderState_.stateBlockTransaction.recordedSnapshot().renderStates()
                      : std::as_const(recorderState_.peState).renderStateShadowTyped();
      const bool autoDs = semanticRecorderState_ && semanticRecorderState_->enableAutoDepthStencil;
      const auto tssSource =
          isInsideEnd ? recorderState_.stateBlockTransaction.recordedSnapshot().textureStageStates()
                      : std::as_const(recorderState_.peState).tssShadowTyped();
      const auto samplerSource =
          isInsideEnd ? recorderState_.stateBlockTransaction.recordedSnapshot().samplerStates()
                      : std::as_const(recorderState_.peState).samplerStateShadowTyped();
      const auto transformSource =
          isInsideEnd ? recorderState_.stateBlockTransaction.recordedSnapshot().transforms()
                      : std::as_const(recorderState_.peState).transformShadowTyped();
      captureStateBlockKeyedTablesNv(outWriter, isInsideEnd, effectiveDisposition, autoDs,
                                     renderSource, tssSource, samplerSource, transformSource);

      StateBlockRecorded categorySource{};
      if (recorderState_.stateBlockTransaction.isInsideEnd()) {
        categorySource = recorderState_.stateBlockTransaction.recordedSnapshot();
      } else {
        auto categoryWriter = categorySource.writer();
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::Texture)) {
          for (std::uint32_t slot = 0; slot < kPeTextureSlots; ++slot)
            categoryWriter.textures().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::textures>(slot),
                stateBlockTextureRef(textures_[slot]));
        }
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::StreamSource)) {
          for (std::uint32_t slot = 0; slot < D9C_DRAW_PACKET_MAX_STREAMS; ++slot) {
            categoryWriter.streamSources().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::streamSources>(slot),
                StateBlockStreamSourceValue{
                    .buffer = stateBlockBufferRef(streamSrc_[slot]),
                    .offset = recorderState_.peBindingView.streams[slot].offset,
                    .stride = recorderState_.peBindingView.streams[slot].stride,
                });
          }
        }
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::StreamFrequency)) {
          for (std::uint32_t slot = 0; slot < D9C_DRAW_PACKET_MAX_STREAMS; ++slot)
            categoryWriter.streamFrequencies().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::streamFrequencies>(slot),
                recorderState_.peBindingView.streamFrequencies[slot]);
        }
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::VertexShader))
          categoryWriter.vertexShader().set(
              stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::vertexShader>(0u),
              stateBlockVertexShaderRef(vs_));
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::PixelShader))
          categoryWriter.pixelShader().set(
              stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::pixelShader>(0u),
              stateBlockPixelShaderRef(ps_));
        if (stateBlockCaptureCategorySelected(effectiveDisposition, StateBlockCaptureCategory::Fvf))
          categoryWriter.fvf().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::fvf>(0u),
                                   fvf_);
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::VertexDeclaration))
          categoryWriter.vertexDeclaration().set(
              stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::vertexDeclaration>(0u),
              stateBlockVertexDeclarationRef(vdecl_));
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::IndexBuffer))
          categoryWriter.indexBuffer().set(
              stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::indexBuffer>(0u),
              stateBlockIndexBufferRef(indexBuf_));
        // D3D9 spec: CreateStateBlock(ALL/PIXELSTATE/VERTEXSTATE) never
        // captures RenderTarget or DepthStencil bindings (otherwise applying
        // D3DSBT_ALL would unbind the implicit backbuffer & auto-DS).
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::Viewport))
          categoryWriter.viewport().set(
              stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::viewport>(0u),
              recorderState_.peState.viewportShadow());
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::Scissor))
          categoryWriter.scissor().set(
              stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::scissor>(0u),
              recorderState_.peState.scissorShadow());
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::Material))
          categoryWriter.material().set(
              stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::material>(0u),
              recorderState_.peState.materialShadow());
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::ClipPlane)) {
          for (std::uint32_t idx = 0; idx < 6u; ++idx) {
            std::array<float, 4> plane{};
            std::memcpy(plane.data(), recorderState_.peState.clipPlaneShadow() + idx * 4u,
                        sizeof(plane));
            categoryWriter.clipPlanes().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::clipPlanes>(idx), plane);
          }
        }
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::Light)) {
          for (std::uint32_t idx = 0; idx < D9C_DRAW_PACKET_MAX_LIGHTS; ++idx)
            categoryWriter.lights().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::lights>(idx),
                semanticRecorderState_->lightBank_.getLightOrZero(idx));
        }
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::LightEnable)) {
          for (std::uint32_t idx = 0; idx < D9C_DRAW_PACKET_MAX_LIGHTS; ++idx)
            categoryWriter.lightEnables().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::lightEnables>(idx),
                semanticRecorderState_->lightBank_.isEnabled(idx) ? 1u : 0u);
        }
      }
      out.copyCategoriesFrom(categorySource);

      outWriter.constants().clearForBegin();
      if (recorderState_.stateBlockTransaction.isInsideEnd()) {
        outWriter.constants() =
            recorderState_.stateBlockTransaction.recordedSnapshot().constantSnapshot();
      } else {
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::VertexConstants)) {
          outWriter.constants().vsConstF.captureFullFile(recorderState_.peConsts.vsConstF, 256u,
                                                         sizeof(float) * 4u);
          outWriter.constants().vsConstI.captureFullFile(recorderState_.peConsts.vsConstI, 16u,
                                                         sizeof(std::int32_t) * 4u);
          outWriter.constants().vsConstB.captureFullFile(recorderState_.peConsts.vsConstB, 16u,
                                                         sizeof(std::uint32_t));
        }
        if (stateBlockCaptureCategorySelected(effectiveDisposition,
                                              StateBlockCaptureCategory::PixelConstants)) {
          outWriter.constants().psConstF.captureFullFile(recorderState_.peConsts.psConstF, 224u,
                                                         sizeof(float) * 4u);
          outWriter.constants().psConstI.captureFullFile(recorderState_.peConsts.psConstI, 16u,
                                                         sizeof(std::int32_t) * 4u);
          outWriter.constants().psConstB.captureFullFile(recorderState_.peConsts.psConstB, 16u,
                                                         sizeof(std::uint32_t));
        }
      }
      outWriter.categories().constants() = outWriter.constants();
    } else {
      StateBlockRecorded refreshed = outSnapshot.categories();
      auto refreshedWriter = refreshed.writer();
      outWriter.renderStates().forEach([&](RenderStateSlot state, std::uint32_t /*prior*/) {
        std::uint32_t latest = 0u;
        if (!recorderState_.peState.renderStateShadowTyped().get(state, latest)) {
          latest = dxmt9::d3d9::defaultRenderStateValue(
              rawSlot(state),
              semanticRecorderState_ && semanticRecorderState_->enableAutoDepthStencil);
        }
        outWriter.renderStates().set(state, latest);
      });
      outWriter.textureStageStates().forEach(
          [&](TextureStageIndex stage, TextureStageStateType type, std::uint32_t /*prior*/) {
            std::uint32_t latest = 0u;
            if (!recorderState_.peState.tssShadowTyped().get(stage, type, latest)) {
              latest = dxmt9::d3d9::defaultTextureStageStateValue(rawSlot(stage), rawSlot(type));
            }
            outWriter.textureStageStates().set(stage, type, latest);
          });
      outWriter.samplerStates().forEach(
          [&](SamplerIndex sampler, SamplerStateType type, std::uint32_t /*prior*/) {
            std::uint32_t latest = 0u;
            if (!recorderState_.peState.samplerStateShadowTyped().get(sampler, type, latest)) {
              latest = dxmt9::d3d9::defaultSamplerStateValue(rawSlot(sampler), rawSlot(type));
            }
            outWriter.samplerStates().set(sampler, type, latest);
          });
      outWriter.transforms().forEach([&](TransformState state, const D9CMatrix& /*prior*/) {
        D9CMatrix latest{};
        if (!recorderState_.peState.transformShadowTyped().get(state, latest)) {
          if (semanticRecorderState_) {
            if (const auto it = semanticRecorderState_->coldTransforms.find(rawSlot(state));
                it != semanticRecorderState_->coldTransforms.end()) {
              latest = it->second;
            } else {
              latest = identityTransformMatrix();
            }
          } else {
            latest = identityTransformMatrix();
          }
        }
        outWriter.transforms().set(state, latest);
      });
      outWriter.constants().vsConstF.refreshFrom(recorderState_.peConsts.vsConstF,
                                                 sizeof(float) * 4u);
      outWriter.constants().vsConstI.refreshFrom(recorderState_.peConsts.vsConstI,
                                                 sizeof(std::int32_t) * 4u);
      outWriter.constants().vsConstB.refreshFrom(recorderState_.peConsts.vsConstB,
                                                 sizeof(std::uint32_t));
      outWriter.constants().psConstF.refreshFrom(recorderState_.peConsts.psConstF,
                                                 sizeof(float) * 4u);
      outWriter.constants().psConstI.refreshFrom(recorderState_.peConsts.psConstI,
                                                 sizeof(std::int32_t) * 4u);
      outWriter.constants().psConstB.refreshFrom(recorderState_.peConsts.psConstB,
                                                 sizeof(std::uint32_t));
      refreshed.textures().forEach([&](std::size_t slot, const StateBlockTextureRef& /*prior*/) {
        refreshedWriter.textures().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::textures>(slot),
            stateBlockTextureRef(textures_[slot]));
      });
      refreshed.streamSources().forEach(
          [&](std::size_t slot, const StateBlockStreamSourceValue& prior) {
            StateBlockStreamSourceValue latest = prior;
            latest.buffer = stateBlockBufferRef(streamSrc_[slot]);
            latest.offset = recorderState_.peBindingView.streams[slot].offset;
            latest.stride = recorderState_.peBindingView.streams[slot].stride;
            refreshedWriter.streamSources().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::streamSources>(slot), latest);
          });
      refreshed.streamFrequencies().forEach([&](std::size_t slot, std::uint32_t) {
        refreshedWriter.streamFrequencies().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::streamFrequencies>(slot),
            recorderState_.peBindingView.streamFrequencies[slot]);
      });
      if (refreshed.vertexShader().contains(0u))
        refreshedWriter.vertexShader().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::vertexShader>(0u),
            stateBlockVertexShaderRef(vs_));
      if (refreshed.pixelShader().contains(0u))
        refreshedWriter.pixelShader().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::pixelShader>(0u),
            stateBlockPixelShaderRef(ps_));
      if (refreshed.fvf().contains(0u))
        refreshedWriter.fvf().set(stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::fvf>(0u),
                                  fvf_);
      if (refreshed.vertexDeclaration().contains(0u))
        refreshedWriter.vertexDeclaration().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::vertexDeclaration>(0u),
            stateBlockVertexDeclarationRef(vdecl_));
      if (refreshed.indexBuffer().contains(0u))
        refreshedWriter.indexBuffer().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::indexBuffer>(0u),
            stateBlockIndexBufferRef(indexBuf_));
      refreshed.renderTargets().forEach(
          [&](std::size_t slot, const StateBlockRenderTargetRef& /*prior*/) {
            refreshedWriter.renderTargets().set(
                stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::renderTargets>(slot),
                stateBlockSurfaceRef(rtSlots_[slot]));
          });
      if (refreshed.depthStencil().contains(0u))
        refreshedWriter.depthStencil().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::depthStencil>(0u),
            stateBlockDepthStencilRef(dsSurface_));
      if (refreshed.viewport().contains(0u))
        refreshedWriter.viewport().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::viewport>(0u),
            recorderState_.peState.viewportShadow());
      if (refreshed.scissor().contains(0u))
        refreshedWriter.scissor().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::scissor>(0u),
            recorderState_.peState.scissorShadow());
      if (refreshed.material().contains(0u))
        refreshedWriter.material().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::material>(0u),
            recorderState_.peState.materialShadow());
      refreshed.clipPlanes().forEach([&](std::size_t idx, const std::array<float, 4>&) {
        std::array<float, 4> plane{};
        std::memcpy(plane.data(), recorderState_.peState.clipPlaneShadow() + idx * 4u,
                    sizeof(plane));
        refreshedWriter.clipPlanes().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::clipPlanes>(idx), plane);
      });
      refreshed.lights().forEach([&](std::size_t idx, const D9CLight&) {
        refreshedWriter.lights().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::lights>(idx),
            semanticRecorderState_->lightBank_.getLightOrZero(static_cast<std::uint32_t>(idx)));
      });
      refreshed.lightEnables().forEach([&](std::size_t idx, std::uint32_t) {
        refreshedWriter.lightEnables().set(
            stateBlockFixedSlotKey<StateBlockApplyPhysicalStore::lightEnables>(idx),
            semanticRecorderState_->lightBank_.isEnabled(static_cast<std::uint32_t>(idx)) ? 1u
                                                                                          : 0u);
      });
      if (semanticRecorderState_) {
        for (auto& [state, mat] : outWriter.coldTransforms()) {
          if (const auto it = semanticRecorderState_->coldTransforms.find(state);
              it != semanticRecorderState_->coldTransforms.end()) {
            mat = it->second;
          } else {
            mat = identityTransformMatrix();
          }
        }
        for (auto& [idx, light] : outWriter.extendedLights()) {
          light = semanticRecorderState_->lightBank_.getLightOrZero(idx);
        }
        for (auto& [idx, enabled] : outWriter.extendedLightEnables()) {
          enabled = semanticRecorderState_->lightBank_.isEnabled(idx) ? 1u : 0u;
        }
      }
      refreshedWriter.constants() = outWriter.constants();
      out.copyCategoriesFrom(refreshed);
    }
    // vdecl tracking:
    //   - Initial snapshot, Begin/End path → track only if
    //     SetVertexDeclaration was called during recording.
    //   - Initial snapshot, CreateStateBlock path → always track.
    //   - Mid-game refresh → preserve the initial-time decision
    //     (the snapshot capability preserves the ctor-time decision).
    bool shouldTrackVdecl;
    if (initialSnapshot) {
      shouldTrackVdecl =
          recorderState_.stateBlockTransaction.isInsideEnd()
              ? recorderState_.stateBlockTransaction.recordedSnapshot()
                    .vertexDeclarationWasRecorded()
              : stateBlockCaptureCategorySelected(effectiveDisposition,
                                                  StateBlockCaptureCategory::VertexDeclaration);
    } else {
      shouldTrackVdecl = outSnapshot.hasVdecl();
    }
    IDirect3DVertexDeclaration9* sourceVdecl = vdecl_;
    if (initialSnapshot && recorderState_.stateBlockTransaction.isInsideEnd()) {
      StateBlockVertexDeclarationRef candidateVdecl{};
      if (recorderState_.stateBlockTransaction.recordedSnapshot().vertexDeclaration().get(
              0u, candidateVdecl)) {
        sourceVdecl = reinterpret_cast<IDirect3DVertexDeclaration9*>(candidateVdecl.raw());
      }
    }
    outWriter.replaceVdecl(shouldTrackVdecl, sourceVdecl);
    outWriter.setInitialized(true);
    return S_OK;
  } catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
  }
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::TestCooperativeLevel() noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  dxmt9DeviceDebugLog("device_test_cooperative_level device=%p", this);
  // F-CORE-2.1 / R-CORE-2.5: D3D9Ex TestCooperativeLevel() always returns S_OK.
  if (dxmt9::d3d9::generated::queryCooperativeLevel(extended_,
                                                    dxmt9::d3d9::generated::DevicePhase::Lost) ==
          dxmt9::d3d9::generated::LifecycleOutcome::Ok &&
      extended_) {
    dxmt9DeviceDebugLog("device_test_cooperative_level ex -> S_OK");
    return S_OK;
  }
  if (deviceNotReset_) {
    dxmt9DeviceDebugLog("device_test_cooperative_level -> device not reset");
    return D3DERR_DEVICENOTRESET;
  }
  const auto* const sp =
      semanticRecorderState_ ? semanticRecorderState_->sharedQueueProgress : nullptr;
  if (sp != nullptr && !recorderState_.chunkTransaction.poisoned() &&
      __atomic_load_n(&sp->failStopOrLost, __ATOMIC_ACQUIRE) == 0u) {
    dxmt9DeviceDebugLog("device_test_cooperative_level pe_local -> S_OK");
    return S_OK;
  }
  const HRESULT hr = hr32(dxmt9c_device_test_cooperative_level(dev_));
  dxmt9DeviceDebugLog("device_test_cooperative_level -> hr=0x%08x", (unsigned)hr);
  return hr;
}

HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::ProcessVertices(UINT srcStart, UINT dstIndex,
                                                          UINT vertexCount,
                                                          IDirect3DVertexBuffer9* dstBuffer,
                                                          IDirect3DVertexDeclaration9* declaration,
                                                          DWORD flags) noexcept {
  PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
  // T2 device-lost gate: lost devices must report DEVICELOST before
  // any ProcessVertices validation or unsupported-path rejection.
  if (deviceNotReset_) return D3DERR_DEVICELOST;
  // A28: flush pending recorder records (e.g. DYNAMIC DISCARD slab switches)
  // before ProcessVertices reads source buffers via the provider.
  const HRESULT flushHr = flushPeRecorder(PeRecorderFlushReason::Child);
  if (FAILED(flushHr)) return flushHr;
  std::array<UINT, D9C_DRAW_PACKET_MAX_STREAMS> streamOffsets{};
  std::array<UINT, D9C_DRAW_PACKET_MAX_STREAMS> streamStrides{};
  for (std::size_t stream = 0; stream < D9C_DRAW_PACKET_MAX_STREAMS; ++stream) {
    streamOffsets[stream] = recorderState_.peBindingView.streams[stream].offset;
    streamStrides[stream] = recorderState_.peBindingView.streams[stream].stride;
  }
  const Context context{
      .device = dev_,
      .deviceIdentity = static_cast<IDirect3DDevice9*>(this),
      .fvf = fvf_,
      .vertexDeclaration = vdecl_,
      .vertexShader = vs_,
      .streamSources =
          std::span<IDirect3DVertexBuffer9* const, D9C_DRAW_PACKET_MAX_STREAMS>{streamSrc_},
      .streamOffsets = std::span<const UINT, D9C_DRAW_PACKET_MAX_STREAMS>{streamOffsets},
      .streamStrides = std::span<const UINT, D9C_DRAW_PACKET_MAX_STREAMS>{streamStrides},
      .streamFrequencies =
          std::span<const UINT, D9C_DRAW_PACKET_MAX_STREAMS>{
              recorderState_.peBindingView.streamFrequencies},
      .textures = std::span<IDirect3DBaseTexture9* const, D9C_DRAW_PACKET_MAX_TEXTURES>{textures_},
      .state = recorderState_.peState,
      .constants = recorderState_.peConsts,
      .enableAutoDepthStencil =
          semanticRecorderState_ && semanticRecorderState_->enableAutoDepthStencil,
  };
  return processVertices(context, srcStart, dstIndex, vertexCount, dstBuffer, declaration, flags);
}

HRESULT D3D9DeviceImpl::resolveImplicitDeclForFvf(DWORD fvf,
                                                  IDirect3DVertexDeclaration9** out) noexcept {
  if (!out) return D3DERR_INVALIDCALL;
  *out = nullptr;
  if (fvf == 0) return S_OK;
  if (auto it = fvfDeclCache_.find(fvf); it != fvfDeclCache_.end()) {
    *out = it->second;
    return S_OK;
  }
  try {
    std::vector<D3DVERTEXELEMENT9> elements;
    fvfToVertexElements(fvf, elements);
    D9CVertexElement tmp[MAXD3DDECLLENGTH + 1]{};
    const size_t n = elements.size();
    if (n > MAXD3DDECLLENGTH + 1) return D3DERR_INVALIDCALL;
    for (size_t i = 0; i < n; ++i) {
      tmp[i].stream = elements[i].Stream;
      tmp[i].offset = elements[i].Offset;
      tmp[i].type = elements[i].Type;
      tmp[i].method = elements[i].Method;
      tmp[i].usage = elements[i].Usage;
      tmp[i].usageIndex = elements[i].UsageIndex;
    }
    D9CWireObjectIdentity wireId{};
    const auto result =
        dxmt9::d3d9::pe::createImplicitFvfDeclTransaction<D9CVertexDecl*,
                                                          IDirect3DVertexDeclaration9*>(
            [&]() { return dxmt9c_device_create_vertex_declaration(dev_, tmp, &wireId); },
            [](D9CVertexDecl* decl) noexcept { dxmt9c_vdecl_release(decl); },
            [&](D9CVertexDecl* decl) {
              IDirect3DVertexDeclaration9* wrapper =
                  CreatePeVertexDecl(decl, this, shaderDeclarationContext(), &wireId);
              if (wrapper) {
                // Create must precede any failure cleanup because
                // the wrapper destructor emits ObjectDestroy.
                D3D9PeValidatedDeclaration validated{};
                if (SUCCEEDED(D3D9PeValidateVertexDecl(
                        wrapper, static_cast<IDirect3DDevice9*>(this), &validated))) {
                }
              }
              return wrapper;
            },
            [](IDirect3DVertexDeclaration9* decl) noexcept { decl->Release(); },
            [&](IDirect3DVertexDeclaration9* decl) {
              if (!fvfDeclCache_.emplace(fvf, decl).second) return false;
              // Hold only a private allocation ref in fvfDeclCache_ and drop the
              // initial public ref so cached implicit decls never retain device_.
              D3D9PeAcquirePrivateVertexDecl(decl);
              decl->Release();
              return true;
            });
    if (!result) {
      return result.failure == dxmt9::d3d9::pe::ImplicitFvfDeclFailure::Backend ? D3DERR_INVALIDCALL
                                                                                : E_OUTOFMEMORY;
    }
    *out = result.wrapper;
    return S_OK;
  } catch (...) {
    return E_OUTOFMEMORY;
  }
}

HRESULT D3D9DeviceImpl::EnsureStateBlockApplyCapacityForChild(
    const D3D9StateBlockShadow& shadow) noexcept {
  if (recorderState_.stateBlockTransaction.isPoisoned()) {
    return D3DERR_DEVICELOST;
  }
  const auto snapshot = shadow.snapshot();
  const auto& pending = recorderState_.peState;
  const bool exceedsPendingCaps =
      pending.pendingRenderStatesTyped().size() + snapshot.renderStates().size() >
          D9C_DRAW_PACKET_MAX_RENDER_STATES ||
      pending.pendingTssTyped().size() + snapshot.textureStageStates().size() >
          D9C_DRAW_PACKET_MAX_TSS ||
      pending.pendingSamplerStatesTyped().size() + snapshot.samplerStates().size() >
          D9C_DRAW_PACKET_MAX_SAMPLER ||
      pending.pendingTransformsTyped().size() + snapshot.transforms().size() >
          D9C_DRAW_PACKET_MAX_TRANSFORMS;
  if (exceedsPendingCaps) {
    return chunkBarrierFlush();
  }
  return S_OK;
}

HRESULT D3D9DeviceImpl::PrepareStateBlockApplyForChild(
    const D3D9StateBlockShadow& shadow) noexcept {
  if (recorderState_.stateBlockTransaction.isPoisoned()) return D3DERR_DEVICELOST;
  const auto snapshot = shadow.snapshot();
  discardPreparedStateBlockApply();
  const auto prepareConst = [&](ConstShadow& live, const StateBlockConstShadow& recorded,
                                std::size_t elemSize, std::size_t maxElems) -> HRESULT {
    if (recorded.valueSize > StateBlockConstShadow::kMaxBytes ||
        recorded.trackedSize > StateBlockConstShadow::kMaxElems ||
        recorded.trackedSize > maxElems ||
        recorded.valueSize < static_cast<std::size_t>(recorded.trackedSize) * elemSize) {
      return D3DERR_INVALIDCALL;
    }
    for (std::size_t i = 0; i < recorded.trackedSize; ++i) {
      if (recorded.trackedElems[i] != 0u && (i + 1u) * elemSize > recorded.valueSize) {
        return D3DERR_INVALIDCALL;
      }
    }
    try {
      // Reserve only: preserving live values/dirty bits makes this
      // phase invisible if backend Apply subsequently fails.
      live.reserveCapacity(recorded.valueSize, recorded.trackedSize);
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    }
    return S_OK;
  };
  HRESULT hr = prepareConst(recorderState_.peConsts.vsConstF, snapshot.constants().vsConstF,
                            sizeof(float) * 4u, kVsConstFMax);
  if (FAILED(hr)) return hr;
  hr = prepareConst(recorderState_.peConsts.vsConstI, snapshot.constants().vsConstI,
                    sizeof(std::int32_t) * 4u, kVsConstIMax);
  if (FAILED(hr)) return hr;
  hr = prepareConst(recorderState_.peConsts.vsConstB, snapshot.constants().vsConstB,
                    sizeof(std::uint32_t), kVsConstBMax);
  if (FAILED(hr)) return hr;
  hr = prepareConst(recorderState_.peConsts.psConstF, snapshot.constants().psConstF,
                    sizeof(float) * 4u, kPsConstFMax);
  if (FAILED(hr)) return hr;
  hr = prepareConst(recorderState_.peConsts.psConstI, snapshot.constants().psConstI,
                    sizeof(std::int32_t) * 4u, kPsConstIMax);
  if (FAILED(hr)) return hr;
  hr = prepareConst(recorderState_.peConsts.psConstB, snapshot.constants().psConstB,
                    sizeof(std::uint32_t), kPsConstBMax);
  if (FAILED(hr)) return hr;

  // Resolve/cache and retain by walking the authoritative 26-store
  // APPLY PHYSICAL inventory. Resolution stays before every retain so a failing implicit
  // FVF lookup leaves no staged ownership. Commit can then stay
  // allocation-free after backend mutation; a tracked null remains
  // represented by its occupancy mask.
  HRESULT categoryHr = S_OK;
  snapshot.categories().forEachApplyPhysical(
      [&]<StateBlockApplyPhysicalStore store>(const auto& values) {
        constexpr auto descriptor = stateBlockApplyPhysicalDescriptor<store>();
        constexpr auto role = descriptor.role;
        if constexpr (role == StateBlockApplyCategoryRole::ImplicitFvf) {
          values.forEach([&](std::size_t, DWORD fvf) {
            IDirect3DVertexDeclaration9* decl = nullptr;
            if (SUCCEEDED(categoryHr)) {
              categoryHr = resolveImplicitDeclForFvf(fvf, &decl);
            }
          });
        } else if constexpr (descriptor.kind == StateBlockApplyPhysicalKind::Fixed) {
          static_assert(role == StateBlockApplyCategoryRole::Value ||
                            role == StateBlockApplyCategoryRole::CandidateOwnedVertexDeclaration ||
                            role >= StateBlockApplyCategoryRole::StagedTexture,
                        "StateBlock resolution role is not handled");
        } else if constexpr (descriptor.kind == StateBlockApplyPhysicalKind::Keyed) {
          static_assert(store == StateBlockApplyPhysicalStore::renderStates ||
                            store == StateBlockApplyPhysicalStore::textureStageStates ||
                            store == StateBlockApplyPhysicalStore::samplerStates ||
                            store == StateBlockApplyPhysicalStore::transforms,
                        "StateBlock Prepare keyed store is not bound");
        } else {
          static_assert(store == StateBlockApplyPhysicalStore::vsConstF ||
                            store == StateBlockApplyPhysicalStore::vsConstI ||
                            store == StateBlockApplyPhysicalStore::vsConstB ||
                            store == StateBlockApplyPhysicalStore::psConstF ||
                            store == StateBlockApplyPhysicalStore::psConstI ||
                            store == StateBlockApplyPhysicalStore::psConstB,
                        "StateBlock Prepare constant store is not bound");
        }
      });
  if (FAILED(categoryHr)) return categoryHr;
  snapshot.categories().forEachApplyPhysical(
      [&]<StateBlockApplyPhysicalStore store>(const auto& values) {
        constexpr auto descriptor = stateBlockApplyPhysicalDescriptor<store>();
        constexpr auto role = descriptor.role;
        if constexpr (role == StateBlockApplyCategoryRole::StagedTexture) {
          values.forEach([&](std::size_t slot, auto value) {
            if (!recorderState_.stateBlockTransaction.stageTexture(
                    stateBlockTextureSlotKey(slot), value, d3d9PeRetainStateBlockPrivateRef)) {
              categoryHr = D3DERR_INVALIDCALL;
            }
          });
        } else if constexpr (role == StateBlockApplyCategoryRole::StagedStreamSource) {
          values.forEach([&](std::size_t slot, const auto& value) {
            if (!recorderState_.stateBlockTransaction.stageStream(
                    stateBlockStreamSlotKey(slot), value, d3d9PeRetainStateBlockPrivateRef)) {
              categoryHr = D3DERR_INVALIDCALL;
            }
          });
        } else if constexpr (role == StateBlockApplyCategoryRole::StagedVertexShader) {
          values.forEach([&](std::size_t, auto value) {
            if (!recorderState_.stateBlockTransaction.stageVertexShader(
                    value, d3d9PeRetainStateBlockPrivateRef)) {
              categoryHr = D3DERR_INVALIDCALL;
            }
          });
        } else if constexpr (role == StateBlockApplyCategoryRole::StagedPixelShader) {
          values.forEach([&](std::size_t, auto value) {
            if (!recorderState_.stateBlockTransaction.stagePixelShader(
                    value, d3d9PeRetainStateBlockPrivateRef)) {
              categoryHr = D3DERR_INVALIDCALL;
            }
          });
        } else if constexpr (role == StateBlockApplyCategoryRole::StagedIndexBuffer) {
          values.forEach([&](std::size_t, auto value) {
            if (!recorderState_.stateBlockTransaction.stageIndexBuffer(
                    value, d3d9PeRetainStateBlockPrivateRef)) {
              categoryHr = D3DERR_INVALIDCALL;
            }
          });
        } else if constexpr (role == StateBlockApplyCategoryRole::StagedRenderTarget) {
          values.forEach([&](std::size_t slot, auto value) {
            if (!recorderState_.stateBlockTransaction.stageRenderTarget(
                    stateBlockRenderTargetSlotKey(slot), value, d3d9PeRetainStateBlockPrivateRef)) {
              categoryHr = D3DERR_INVALIDCALL;
            }
          });
        } else if constexpr (role == StateBlockApplyCategoryRole::StagedDepthStencil) {
          values.forEach([&](std::size_t, auto value) {
            if (!recorderState_.stateBlockTransaction.stageDepthStencil(
                    value, d3d9PeRetainStateBlockPrivateRef)) {
              categoryHr = D3DERR_INVALIDCALL;
            }
          });
        } else {
          if constexpr (descriptor.kind == StateBlockApplyPhysicalKind::Keyed) {
            static_assert(store == StateBlockApplyPhysicalStore::renderStates ||
                              store == StateBlockApplyPhysicalStore::textureStageStates ||
                              store == StateBlockApplyPhysicalStore::samplerStates ||
                              store == StateBlockApplyPhysicalStore::transforms,
                          "StateBlock Prepare keyed store is not bound");
          } else if constexpr (descriptor.kind == StateBlockApplyPhysicalKind::Constant) {
            static_assert(store == StateBlockApplyPhysicalStore::vsConstF ||
                              store == StateBlockApplyPhysicalStore::vsConstI ||
                              store == StateBlockApplyPhysicalStore::vsConstB ||
                              store == StateBlockApplyPhysicalStore::psConstF ||
                              store == StateBlockApplyPhysicalStore::psConstI ||
                              store == StateBlockApplyPhysicalStore::psConstB,
                          "StateBlock Prepare constant store is not bound");
          } else {
            static_assert(role == StateBlockApplyCategoryRole::Value ||
                              role == StateBlockApplyCategoryRole::ImplicitFvf ||
                              role == StateBlockApplyCategoryRole::CandidateOwnedVertexDeclaration,
                          "StateBlock Prepare role is not handled");
          }
        }
      });
  if (FAILED(categoryHr)) {
    recorderState_.stateBlockTransaction.discardPrepared(d3d9PeReleaseStateBlockPrivateRef);
    return categoryHr;
  }
  recorderState_.stateBlockTransaction.markApplyPrepared();
  return categoryHr;
}

HRESULT D3D9DeviceImpl::CommitStateBlockApplyForChild(
    const D3D9StateBlockShadow& shadow, StateBlockCaptureDisposition disposition) noexcept {
  if (recorderState_.stateBlockTransaction.isPoisoned()) return D3DERR_DEVICELOST;
  const auto snapshot = shadow.snapshot();
  const bool replayThroughPe =
      stateBlockApplyPublication(disposition) == StateBlockApplyPublication::PeReplayRequired;
  auto copyConst = [](ConstShadow& live, const StateBlockConstShadow& recorded,
                      std::size_t elemSize) noexcept {
    (void)recorded.forEachRange(
        elemSize, [&](std::uint32_t start, std::uint32_t count, const std::uint8_t* bytes) {
          const std::size_t end =
              (static_cast<std::size_t>(start) + static_cast<std::size_t>(count)) * elemSize;
          // PrepareStateBlockApplyForChild reserved this capacity;
          // resize therefore cannot allocate in the commit phase.
          if (live.values.size() < end) live.values.resize(end);
          copyStateBlockConstRangeNv(live.values.data(), start, count, bytes, elemSize);
          return true;
        });
  };

  auto publishConst = [replayThroughPe, &copyConst](ConstShadow& live,
                                                    const StateBlockConstShadow& recorded,
                                                    std::size_t elemSize) noexcept {
    if (!replayThroughPe) {
      copyConst(live, recorded, elemSize);
      live.clear();
      return;
    }
    (void)recorded.forEachRange(
        elemSize, [&](std::uint32_t start, std::uint32_t count, const std::uint8_t* bytes) {
          const std::size_t endBytes = static_cast<std::size_t>(start + count) * elemSize;
          if (live.values.size() < endBytes) live.values.resize(endBytes);
          diffAndCopyStateBlockConstRangeNv(live, start, count, bytes, elemSize);
          return true;
        });
  };

  const bool autoDsForApply =
      semanticRecorderState_ && semanticRecorderState_->enableAutoDepthStencil;
  auto stateMaint = recorderState_.peState.maintenance();
  applyStateBlockKeyedTablesNv(
      snapshot, stateMaint.renderStateShadowTyped(), stateMaint.pendingRenderStatesTyped(),
      stateMaint.tssShadowTyped(), stateMaint.pendingTssTyped(),
      stateMaint.samplerStateShadowTyped(), stateMaint.pendingSamplerStatesTyped(),
      stateMaint.transformShadowTyped(), stateMaint.pendingTransformsTyped(), replayThroughPe,
      autoDsForApply);

  const auto podOutcome = applyStateBlockPodCategoriesNv(
      snapshot, stateMaint, recorderState_.peBindingView,
      semanticRecorderState_ ? &semanticRecorderState_->lightBank_ : nullptr, replayThroughPe);

  // This visitor is deliberately compile-time-only binding for the
  // manually specialized keyed/constant commit code surrounding the
  // generated fixed-category visitor below. A new physical row must be
  // classified here before this PE COM TU can compile.
  snapshot.categories().forEachApplyPhysical([]<StateBlockApplyPhysicalStore store>(const auto&) {
    constexpr auto descriptor = stateBlockApplyPhysicalDescriptor<store>();
    if constexpr (descriptor.kind == StateBlockApplyPhysicalKind::Keyed) {
      static_assert(store == StateBlockApplyPhysicalStore::renderStates ||
                        store == StateBlockApplyPhysicalStore::textureStageStates ||
                        store == StateBlockApplyPhysicalStore::samplerStates ||
                        store == StateBlockApplyPhysicalStore::transforms,
                    "StateBlock Commit keyed store is not bound");
    } else if constexpr (descriptor.kind == StateBlockApplyPhysicalKind::Constant) {
      static_assert(store == StateBlockApplyPhysicalStore::vsConstF ||
                        store == StateBlockApplyPhysicalStore::vsConstI ||
                        store == StateBlockApplyPhysicalStore::vsConstB ||
                        store == StateBlockApplyPhysicalStore::psConstF ||
                        store == StateBlockApplyPhysicalStore::psConstI ||
                        store == StateBlockApplyPhysicalStore::psConstB,
                    "StateBlock Commit constant store is not bound");
    } else {
      static_assert(
          descriptor.role == StateBlockApplyCategoryRole::Value ||
              descriptor.role == StateBlockApplyCategoryRole::ImplicitFvf ||
              descriptor.role == StateBlockApplyCategoryRole::CandidateOwnedVertexDeclaration ||
              descriptor.role >= StateBlockApplyCategoryRole::StagedTexture,
          "StateBlock Commit fixed store is not bound");
    }
  });

  using Category = StateBlockRecorded::Category;
  bool commitPublicationValid = true;
  const auto validateForCommit = [&commitPublicationValid](auto&& validate) noexcept {
    const HRESULT hr = validate();
    DXMT9_ASSERT(SUCCEEDED(hr));
    if (FAILED(hr)) commitPublicationValid = false;
    return SUCCEEDED(hr);
  };
  if (podOutcome.isNeedsCommit()) {
    snapshot.categories().forEachTypedCategory([&]<Category category>(const auto& values) {
      if constexpr (category == Category::textures) {
        values.forEach([&](std::size_t slot, auto) {
          auto* const taken =
              recorderState_.stateBlockTransaction.takeTexture(stateBlockTextureSlotKey(slot))
                  .raw();
          if (textures_[slot] == taken) {
            if (taken) d3d9PeReleasePrivateRef(taken);
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingTextureMask() &= ~(1u << slot);
            }
            return;
          }
          boundAutogenTextureSlots_.publish(slot, false);
          adoptTextureSlotOwned(slot, taken);
          D3D9PeValidatedTexture validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateTexture(textures_[slot], static_cast<IDirect3DDevice9*>(this),
                                             &validated);
              }))
            return;
          recorderState_.peBindingView.textures[slot] = validated.wire();
          boundAutogenTextureSlots_.publish(slot, D3D9PeValidatedTextureAutogenEnabled(validated));
          if (replayThroughPe) {
            recorderState_.peState.maintenance().pendingTextureMask() |= 1u << slot;
          } else {
            recorderState_.peState.maintenance().pendingTextureMask() &= ~(1u << slot);
          }
        });
      } else if constexpr (category == Category::streamSources) {
        values.forEach([&](std::size_t slot, const auto&) {
          const auto staged =
              recorderState_.stateBlockTransaction.takeStream(stateBlockStreamSlotKey(slot));
          auto* const taken = staged.buffer.raw();
          auto& curBinding = recorderState_.peBindingView.streams[slot];
          if (streamSrc_[slot] == taken) {
            if (taken) d3d9PeReleasePrivateRef(taken);
            if (curBinding.offset == staged.offset && curBinding.stride == staged.stride) {
              if (!replayThroughPe) {
                recorderState_.peState.maintenance().pendingStreamMask() &= ~(1u << slot);
              }
              return;
            }
            curBinding.offset = staged.offset;
            curBinding.stride = staged.stride;
            if (replayThroughPe) {
              recorderState_.peState.maintenance().pendingStreamMask() |= 1u << slot;
            } else {
              recorderState_.peState.maintenance().pendingStreamMask() &= ~(1u << slot);
            }
            return;
          }
          adoptStreamSlotOwned(slot, taken);
          D3D9PeValidatedVertexBuffer validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateVertexBuffer(streamSrc_[slot],
                                                  static_cast<IDirect3DDevice9*>(this), &validated);
              }))
            return;
          const auto wire = validated.wire();
          curBinding = {
              .buffer = wire,
              .offset = staged.offset,
              .stride = staged.stride,
          };
          if (semanticRecorderState_) {
            if (wire.object != nullptr) {
              semanticRecorderState_->nonNullStreamMask |= 1u << slot;
            } else {
              semanticRecorderState_->nonNullStreamMask &= ~(1u << slot);
            }
            semanticRecorderState_->chunkRetainedStreamMask &= ~(1u << slot);
          }
          if (replayThroughPe) {
            recorderState_.peState.maintenance().pendingStreamMask() |= 1u << slot;
          } else {
            recorderState_.peState.maintenance().pendingStreamMask() &= ~(1u << slot);
          }
        });
      } else if constexpr (category == Category::streamFrequencies) {
        // Handled in Plane 1 (.textnv) by applyStateBlockPodCategoriesNv.
        (void)values;
      } else if constexpr (category == Category::vertexShader) {
        values.forEach([&](std::size_t, auto) {
          auto* const taken = recorderState_.stateBlockTransaction.takeVertexShader().raw();
          if (vs_ == taken) {
            if (taken) d3d9PeReleasePrivateRef(taken);
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingVs() = false;
            }
            return;
          }
          adoptSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVs, vs_, taken);
          D3D9PeValidatedVertexShader validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateVertexShader(vs_, static_cast<IDirect3DDevice9*>(this),
                                                  &validated);
              }))
            return;
          recorderState_.peBindingView.vs = validated.wire();
          if (semanticRecorderState_) {
            semanticRecorderState_->boundVs = D3D9PeGetVertexShaderConstMeta(vs_);
          }
          recorderState_.peState.maintenance().pendingVs() = replayThroughPe;
        });
      } else if constexpr (category == Category::pixelShader) {
        values.forEach([&](std::size_t, auto) {
          auto* const taken = recorderState_.stateBlockTransaction.takePixelShader().raw();
          if (ps_ == taken) {
            if (taken) d3d9PeReleasePrivateRef(taken);
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingPs() = false;
            }
            return;
          }
          adoptSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSinglePs, ps_, taken);
          D3D9PeValidatedPixelShader validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidatePixelShader(ps_, static_cast<IDirect3DDevice9*>(this),
                                                 &validated);
              }))
            return;
          recorderState_.peBindingView.ps = validated.wire();
          if (semanticRecorderState_) {
            semanticRecorderState_->boundPs = D3D9PeGetPixelShaderConstMeta(ps_);
          }
          recorderState_.peState.maintenance().pendingPs() = replayThroughPe;
        });
      } else if constexpr (category == Category::fvf) {
        values.forEach([&](std::size_t, DWORD value) {
          if (value != 0u && fvf_ == value) {
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingFvf() = false;
              recorderState_.peState.maintenance().pendingVdecl() = false;
            }
            return;
          }
          fvf_ = value;
          recorderState_.peState.maintenance().pendingFvf() = replayThroughPe;
          recorderState_.peState.maintenance().pendingVdecl() = replayThroughPe;
          if (value == 0u) {
            assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl, vdecl_,
                                  static_cast<IDirect3DVertexDeclaration9*>(nullptr));
          } else {
            const auto it = fvfDeclCache_.find(value);
            DXMT9_ASSERT(it != fvfDeclCache_.end());
            if (it == fvfDeclCache_.end()) {
              commitPublicationValid = false;
            }
            assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl, vdecl_,
                                  it == fvfDeclCache_.end() ? nullptr : it->second);
          }
          D3D9PeValidatedDeclaration validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateVertexDecl(vdecl_, static_cast<IDirect3DDevice9*>(this),
                                                &validated);
              }))
            return;
          recorderState_.peBindingView.fvf = value;
          recorderState_.peBindingView.vdecl = validated.wire();
        });
      } else if constexpr (category == Category::vertexDeclaration) {
        std::uint32_t capturedFvf = 0u;
        const bool fvfSupersedes =
            snapshot.categories().fvf().get(0u, capturedFvf) && capturedFvf != 0u;
        values.forEach([&](std::size_t, auto value) {
          if (fvfSupersedes) return;
          if (vdecl_ == value.raw() && fvf_ == 0u) {
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingVdecl() = false;
              recorderState_.peState.maintenance().pendingFvf() = false;
            }
            return;
          }
          assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl, vdecl_,
                                value.raw());
          fvf_ = 0u;
          recorderState_.peBindingView.fvf = 0u;
          D3D9PeValidatedDeclaration validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateVertexDecl(vdecl_, static_cast<IDirect3DDevice9*>(this),
                                                &validated);
              }))
            return;
          recorderState_.peBindingView.vdecl = validated.wire();
          recorderState_.peState.maintenance().pendingVdecl() = replayThroughPe;
          recorderState_.peState.maintenance().pendingFvf() = false;
        });
      } else if constexpr (category == Category::indexBuffer) {
        values.forEach([&](std::size_t, auto) {
          auto* const taken = recorderState_.stateBlockTransaction.takeIndexBuffer().raw();
          if (indexBuf_ == taken) {
            if (taken) d3d9PeReleasePrivateRef(taken);
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingIb() = false;
            }
            return;
          }
          adoptSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleIb, indexBuf_, taken);
          D3D9PeValidatedIndexBuffer validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateIndexBuffer(indexBuf_, static_cast<IDirect3DDevice9*>(this),
                                                 &validated);
              }))
            return;
          recorderState_.peBindingView.indexBuffer = validated.wire();
          if (semanticRecorderState_) {
            semanticRecorderState_->chunkRetainedIndexBuffer = false;
          }
          recorderState_.peState.maintenance().pendingIb() = replayThroughPe;
        });
      } else if constexpr (category == Category::renderTargets) {
        values.forEach([&](std::size_t slot, auto) {
          auto* const taken = recorderState_.stateBlockTransaction
                                  .takeRenderTarget(stateBlockRenderTargetSlotKey(slot))
                                  .raw();
          if (rtSlots_[slot] == taken && rtSlotExplicit_[slot]) {
            if (taken) d3d9PeReleasePrivateRef(taken);
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingRtMask() &= ~(1u << slot);
            }
            return;
          }
          adoptPrivateRef(rtSlots_[slot], taken);
          updateBoundAutogenRtSlot(static_cast<std::uint32_t>(slot), rtSlots_[slot]);
          D3D9PeValidatedSurface validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateSurface(rtSlots_[slot], static_cast<IDirect3DDevice9*>(this),
                                             &validated);
              }))
            return;
          recorderState_.peBindingView.renderTargets[slot] = validated.wire();
          rtSlotExplicit_[slot] = true;
          recorderState_.peBindingView.rtExplicitMask = currentRtExplicitMask();
          if (replayThroughPe) {
            recorderState_.peState.maintenance().pendingRtMask() |= 1u << slot;
          } else {
            recorderState_.peState.maintenance().pendingRtMask() &= ~(1u << slot);
          }
        });
      } else if constexpr (category == Category::depthStencil) {
        values.forEach([&](std::size_t, auto) {
          auto* const taken = recorderState_.stateBlockTransaction.takeDepthStencil().raw();
          if (dsSurface_ == taken && dsSurfaceExplicit_) {
            if (taken) d3d9PeReleasePrivateRef(taken);
            if (!replayThroughPe) {
              recorderState_.peState.maintenance().pendingDs() = false;
            }
            return;
          }
          adoptPrivateRef(dsSurface_, taken);
          D3D9PeValidatedSurface validated{};
          if (!validateForCommit([&] {
                return D3D9PeValidateSurface(dsSurface_, static_cast<IDirect3DDevice9*>(this),
                                             &validated);
              }))
            return;
          recorderState_.peBindingView.depthStencil = validated.wire();
          dsSurfaceExplicit_ = true;
          recorderState_.peState.maintenance().pendingDs() = replayThroughPe;
        });
      } else if constexpr (category == Category::viewport || category == Category::scissor ||
                           category == Category::material || category == Category::clipPlanes ||
                           category == Category::lights || category == Category::lightEnables) {
        // Handled in Plane 1 (.textnv) by applyStateBlockPodCategoriesNv.
        (void)values;
      } else {
        []<bool handled = false>() {
          static_assert(handled, "StateBlock Commit category omitted");
        }();
      }
    });
    if (!commitPublicationValid) {
      poisonStateBlockTransaction();
      return D3DERR_DEVICELOST;
    }
    std::uint32_t capturedFvfForVdecl = 0u;
    const bool fvfSupersedesVdecl =
        snapshot.categories().fvf().get(0u, capturedFvfForVdecl) && capturedFvfForVdecl != 0u;
    if (!fvfSupersedesVdecl && snapshot.hasVdecl() &&
        !snapshot.categories().vertexDeclaration().contains(0u)) {
      assignSingleSlotOwned(dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl, vdecl_,
                            snapshot.vdecl());
      fvf_ = 0u;
      recorderState_.peBindingView.fvf = 0u;
      D3D9PeValidatedDeclaration validated{};
      if (!validateForCommit([&] {
            return D3D9PeValidateVertexDecl(vdecl_, static_cast<IDirect3DDevice9*>(this),
                                            &validated);
          })) {
        poisonStateBlockTransaction();
        return D3DERR_DEVICELOST;
      }
      recorderState_.peBindingView.vdecl = validated.wire();
      recorderState_.peState.maintenance().pendingVdecl() = replayThroughPe;
      recorderState_.peState.maintenance().pendingFvf() = false;
    }
  }
  if (semanticRecorderState_) {
    for (const auto& [state, mat] : snapshot.coldTransforms()) {
      semanticRecorderState_->coldTransforms[state] = mat;
    }
    for (const auto& [idx, light] : snapshot.extendedLights()) {
      const auto res = semanticRecorderState_->lightBank_.setLight(idx, light);
      if (res.hwDirty) {
        recorderState_.peState.maintenance().lightShadow()[res.hwSlot] = light;
        if (replayThroughPe) {
          recorderState_.peState.maintenance().pendingLightSlotMask() |= 1u << res.hwSlot;
        } else {
          recorderState_.peState.maintenance().pendingLightSlotMask() &= ~(1u << res.hwSlot);
        }
      }
    }
    for (const auto& [idx, enabled] : snapshot.extendedLightEnables()) {
      const auto res = semanticRecorderState_->lightBank_.setLightEnable(idx, enabled != 0u);
      if (res.op == dxmt9::d3d9::pe::PeLightBank::LightEnableOp::BindSlot) {
        const std::uint32_t bit = 1u << res.hwSlot;
        recorderState_.peState.maintenance().lightShadow()[res.hwSlot] = res.light;
        recorderState_.peState.maintenance().lightEnableShadow() |= bit;
        if (replayThroughPe) {
          recorderState_.peState.maintenance().pendingLightSlotMask() |= bit;
          recorderState_.peState.maintenance().pendingLightEnableValidMask() |= bit;
          recorderState_.peState.maintenance().pendingLightEnableMask() |= bit;
        } else {
          recorderState_.peState.maintenance().pendingLightSlotMask() &= ~bit;
          recorderState_.peState.maintenance().pendingLightEnableValidMask() &= ~bit;
          recorderState_.peState.maintenance().pendingLightEnableMask() &= ~bit;
        }
      } else if (res.op == dxmt9::d3d9::pe::PeLightBank::LightEnableOp::UnbindSlot) {
        const std::uint32_t bit = 1u << res.hwSlot;
        recorderState_.peState.maintenance().lightEnableShadow() &= ~bit;
        if (replayThroughPe) {
          recorderState_.peState.maintenance().pendingLightEnableValidMask() |= bit;
          recorderState_.peState.maintenance().pendingLightEnableMask() &= ~bit;
        } else {
          recorderState_.peState.maintenance().pendingLightEnableValidMask() &= ~bit;
          recorderState_.peState.maintenance().pendingLightEnableMask() &= ~bit;
        }
      }
    }
  }
  publishConst(recorderState_.peConsts.vsConstF, snapshot.constants().vsConstF, sizeof(float) * 4u);
  publishConst(recorderState_.peConsts.vsConstI, snapshot.constants().vsConstI,
               sizeof(std::int32_t) * 4u);
  publishConst(recorderState_.peConsts.vsConstB, snapshot.constants().vsConstB,
               sizeof(std::uint32_t));
  publishConst(recorderState_.peConsts.psConstF, snapshot.constants().psConstF, sizeof(float) * 4u);
  publishConst(recorderState_.peConsts.psConstI, snapshot.constants().psConstI,
               sizeof(std::int32_t) * 4u);
  publishConst(recorderState_.peConsts.psConstB, snapshot.constants().psConstB,
               sizeof(std::uint32_t));
  DXMT9_ASSERT(!recorderState_.stateBlockTransaction.hasPreparedApply());
  recorderState_.stateBlockTransaction.finishPreparedApply();
  if (replayThroughPe &&
      (recorderState_.peState.pendingRenderStatesTyped().size() >
           D9C_DRAW_PACKET_MAX_RENDER_STATES ||
       recorderState_.peState.pendingTssTyped().size() > D9C_DRAW_PACKET_MAX_TSS ||
       recorderState_.peState.pendingSamplerStatesTyped().size() > D9C_DRAW_PACKET_MAX_SAMPLER ||
       recorderState_.peState.pendingTransformsTyped().size() > D9C_DRAW_PACKET_MAX_TRANSFORMS)) {
    const HRESULT drainHr = drainOversizedPendingStateAsApplyStateRecords();
    if (FAILED(drainHr)) {
      PoisonStateBlockRecorderForChild();
      return drainHr;
    }
  }
  return S_OK;
}

[[nodiscard]] HRESULT D3D9DeviceImpl::validateConstRange(UINT start, UINT count, const void* pData,
                                                         UINT maxRegisters) {
  if (count == 0) return S_OK;
  if (!pData) return D3DERR_INVALIDCALL;
  const uint64_t end = static_cast<uint64_t>(start) + count;
  if (end > maxRegisters) return D3DERR_INVALIDCALL;
  return S_OK;
}

void D3D9DeviceImpl::readConstShadow(const ConstShadow& shadow, UINT start, void* pData, UINT count,
                                     std::size_t elemSize) {
  if (count == 0 || !pData) return;
  std::memset(pData, 0, count * elemSize);
  const std::size_t base = static_cast<std::size_t>(start) * elemSize;
  const std::size_t want = static_cast<std::size_t>(count) * elemSize;
  if (shadow.values.size() <= base) return;
  const std::size_t avail = std::min<std::size_t>(want, shadow.values.size() - base);
  std::memcpy(pData, shadow.values.data() + base, avail);
}
