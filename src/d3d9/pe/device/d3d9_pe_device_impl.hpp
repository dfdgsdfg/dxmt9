#pragma once

// @formal-binding: domain=pe tla=formal/tla/pe/PeMultithreadedSerialization.tla

/* src/d3d9/pe/d3d9_pe_device_impl.hpp — PE-side IDirect3DDevice9Ex and recorder glue.
 * All methods delegate to the dxmt9c_* C API from dxmt9/device_c.h.
 *
 * This is a header rather than a TU so the cold subsystems (SWVP, PE
 * diagnostics, cold COM) can be compiled separately
 * while the hot recorder/append path stays visible for inlining. Everything
 * at namespace scope here is `inline`: a `static` would give each including
 * TU its own copy, and for mutable PE call-tracking thread_locals separate copies
 * would be a correctness bug, not just duplication. */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>

#include "config/runtime_config.hpp"
#include "pe/abi/d3d9_pe.hpp"
#include "pe/resources/d3d9_pe_wsi.hpp"
#include "wire/generated/d3d9_present_params_tables.generated.hpp"
#include "wire/generated/d3d9_query_api_tables.generated.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"
#include "wire/d3d9_shared_ring_abi.hpp"

#ifndef S_PRESENT_OCCLUDED
#define S_PRESENT_OCCLUDED ((HRESULT)0x08760878L)
#endif
#include <utility>
#include <vector>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif
#include "pe/lifetime/d3d9_pe_hot_child_header.hpp"
#include "pe/abi/d3d9_pe_hot_knobs.hpp"
#if defined(_WIN32)
// tlhelp32.h requires windows.h (pulled in by d3d9_pe.hpp above) to already
// be visible for HANDLE / DWORD / SIZE_T / ULONG_PTR / WINBOOL.
#include <tlhelp32.h>
#endif
#include "pe/resources/d3d9_pe_child_context.hpp"
#include "pe/resources/d3d9_pe_child_factories.hpp"
#include "pe/resources/d3d9_pe_child_scopes.hpp"
#include "pe/resources/d3d9_pe_child_validation.hpp"
#include "pe/resources/d3d9_pe_autogen_mipmap.hpp"
#include "pe/state/d3d9_pe_stateblock_shadow.hpp"
#include "pe/lifetime/d3d9_pe_com_cache.hpp"
#include "pe/recorder/d3d9_pe_commit_transition.hpp"
#include "pe/lifetime/d3d9_pe_wire_types.hpp"
#include "pe/recorder/d3d9_pe_retained_binding.hpp"
#include "pe/state/d3d9_pe_fvf_transaction.hpp"
#include "pe/recorder/d3d9_pe_producer.hpp"
#include "pe/swvp/d3d9_pe_process_vertices.hpp"
#include "pe/abi/d3d9_pe_public_allocation.hpp"
#include "pe/recorder/d3d9_pe_recorder.hpp"
#include "pe/recorder/d3d9_pe_recorder_transaction.hpp"
#include "pe/recorder/d3d9_pe_recorder_settlement.hpp"
#include "pe/recorder/d3d9_pe_recorder_state.hpp"
#include "pe/lifetime/d3d9_pe_recorder_fault.hpp"
#include "pe/recorder/d3d9_pe_semantic_recorder_state.hpp"
#include "pe/state/d3d9_pe_state_shadow.hpp"
#include "pe/state/d3d9_pe_default_state.hpp"
#include "pe/state/d3d9_pe_stateblock_transaction.hpp"
#include "pe/swvp/d3d9_pe_swvp_stream_override.hpp"
#include "pe/abi/d3d9_pe_wire_handle.hpp"
#include "dxmt9/assert.hpp"
#include "pe/recorder/d3d9_pe_recorder_lock.hpp"
#include "dxmt9/thread_ownership.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"
#include "wire/d3d9_raster_status.hpp"
#include "pe/abi/d3d9_pe_hresult.hpp"
#include "config/config.hpp"
#include "log/log.hpp"

using dxmt9::d3d9::pe::process_vertices::analyzeSimpleProcessVertexShader;
using dxmt9::d3d9::pe::process_vertices::Context;
using dxmt9::d3d9::pe::process_vertices::describeProcessDeclaration;
using dxmt9::d3d9::pe::process_vertices::describeProcessFvf;
using dxmt9::d3d9::pe::process_vertices::FvfProcessLayout;
using dxmt9::d3d9::pe::process_vertices::processFvfXyzbPosition;
using dxmt9::d3d9::pe::process_vertices::ProcessShaderIo;
using dxmt9::d3d9::pe::process_vertices::processVertices;
using dxmt9::d3d9::pe::process_vertices::vertexElementTypeSize;

inline D3DFORMAT exposeAdapterDisplayFormat(D3DFORMAT fmt) {
  if (fmt == D3DFMT_A8R8G8B8) return D3DFMT_X8R8G8B8;
  return fmt;
}

inline void dxmt9DeviceDebugLogImpl(const char* fmt, ...) noexcept {
  va_list args;
  va_start(args, fmt);
  try {
    dxmt9::util::vlogf(dxmt9::util::LogLevel::Debug, "dxmt9-device", fmt, args);
  } catch (...) {
    // Logging is diagnostic-only and may allocate internally.  No COM/
    // Wine entry point may terminate because that allocation failed.
  }
  va_end(args);
}

inline bool dxmt9DeviceDebugLogEnabled() noexcept {
  return dxmt9::d3d9::pe::dxmt9PeHotDebugLogEnabledDirect();
}

// Keep disabled debug calls at one cached branch: arguments are not evaluated,
// and no varargs frame/function call is emitted on the hot PE path.
#define dxmt9DeviceDebugLog(...)            \
  do {                                      \
    if (dxmt9DeviceDebugLogEnabled()) {     \
      dxmt9DeviceDebugLogImpl(__VA_ARGS__); \
    }                                       \
  } while (false)

inline void dxmt9DeviceInfoLog(const char* fmt, ...) noexcept {
  va_list args;
  va_start(args, fmt);
  try {
    dxmt9::util::vlogf(dxmt9::util::LogLevel::Info, "dxmt9-device", fmt, args);
  } catch (...) {
    // Best-effort diagnostics cannot escape a noexcept COM boundary.
  }
  va_end(args);
}

inline bool dxmt9PeRecorderChunkLogEnabled() noexcept {
  return dxmt9::d3d9::pe::peHotKnobs.recorderChunkLog;
}

// DXMT9_PE_MODULE_MAP (diagnostic, Tier 1 of PE 32-bit symbolication): dump
// the process's loaded-module base/size map and one validation probe address
// so xctrace `time-profile` samples of the opaque 32-bit game thread can be
// joined against real module ranges by
// scripts/tracing/symbolicate_xctrace_pe.py. Read once at first use; zero cost
// when unset. Windows-only (Toolhelp32) — this translation unit is compiled
// only in the win32 PE lanes (src/d3d9/meson.build), but the implementation
// is still guarded with #ifdef _WIN32 in case this ever gets pulled into a
// shared header compiled on the host/unix lane.
inline bool dxmt9PeModuleMapEnabled() {
  static const bool enabled = dxmt9::util::getenvFlag("DXMT9_PE_MODULE_MAP");
  return enabled;
}

inline void dxmt9PeModuleMapInfoLog(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  dxmt9::util::vlogf(dxmt9::util::LogLevel::Info, "dxmt9-pe-module-map", fmt, args);
  va_end(args);
}

#ifdef _WIN32
// Marker function used purely as the module-map validation probe: its own
// runtime address, logged alongside the module map, must fall inside our own
// d3d9.dll's [base, base+size) range. The join script asserts this to verify
// its address space matches the Win32 VA space it is joining against.
inline void dxmt9PeModuleMapProbeMarker() {}

inline void dxmt9PeDumpModuleMap() {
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

  // The probe address must land inside our own d3d9.dll's logged module
  // range: if it does not, the enumerated module list does not describe
  // this process's own address space and the join in
  // symbolicate_xctrace_pe.py cannot be trusted.
  DXMT9_ASSERT(probeContained);
}
#else
inline void dxmt9PeDumpModuleMap() {
  // Non-Windows build of this translation unit: no Toolhelp32 API
  // available. Should not be reachable — src/d3d9/meson.build only
  // compiles d3d9_pe_device.cpp on the windows host_machine lane — but
  // kept as a safe no-op guard in case that build wiring ever changes.
  if (dxmt9PeModuleMapEnabled()) {
    dxmt9PeModuleMapInfoLog("unsupported_platform");
  }
}
#endif

// DXMT9_PE_FORCE_RECORDER_LOCK: rollback/insurance lane for wild apps that
// release resources from loader threads despite not passing
// D3DCREATE_MULTITHREADED. See dxmt9PeRecorderLockRequired() below.
inline bool dxmt9PeForceRecorderLockEnabled() {
  static const bool enabled = dxmt9::util::getenvFlag("DXMT9_PE_FORCE_RECORDER_LOCK");
  return enabled;
}

// Native D3D9 semantics: the device lock is taken only when the app passed
// D3DCREATE_MULTITHREADED in CreateDevice's BehaviorFlags; without it, the
// app promises single-threaded access and dxmt9 must not pay a
// recursive-mutex lock/unlock on every PE recorder append (measured ~9.6%
// of hot d3d9.dll self-PC on GT2, which does not pass the flag). Pure so it
// is host-testable without a device: flag set -> locked; flag clear + env
// set -> locked (rollback lane); flag clear + env clear -> unlocked.
inline bool dxmt9PeRecorderLockRequired(DWORD behaviorFlags, bool forceLockEnv) noexcept {
  return dxmt9::d3d9::pe::recorderLockRequired(static_cast<std::uint32_t>(behaviorFlags),
                                               forceLockEnv);
}

// Conditional guard for D3D9DeviceImpl::recorderState_.recorderMutex. When
// recorderState_.recorderLockRequired is false (the common case: the app did not pass
// D3DCREATE_MULTITHREADED), this costs exactly one branch on construction
// and one on destruction — no atomic, no clock, no syscall. When true, it
// behaves exactly like the std::lock_guard it replaces.
using PeRecorderGuard = dxmt9::d3d9::pe::RecorderLockGuard;

// Structural invariant: the chunk recorder and PE state shadow are the
// production path. Draw / Set* hot paths have no runtime env opt-out to
// per-call bridge mode for dxmt9c_device_set_render_state /
// set_texture / set_stream_source / set_fvf / set_vs / set_ps /
// set_vertex_declaration / set_render_target / set_depth_stencil_surface
// / set_viewport / set_scissor_rect / set_texture_stage_state /
// set_sampler_state / set_material / set_clip_plane / set_transform /
// set_light / light_enable / set_indices unix-calls. New Set*-style code
// should update PE shadow state and encode it into command records.
//
// Phase 16: full-snapshot mode. When set, every draw record carries the
// COMPLETE state -- every category populated from the PE shadow, including null
// unbinds -- instead of the delta since the previous record. Wire size grows
// (typical record ~100B to ~1KB) but each record is replayable independently of
// the ones before it, which is what makes isolated and out-of-order replay
// meaningful for debug and stress.
//
// APPLICATION SITE: buildSparseState() in d3d9_pe_producer.cpp, which per
// category selects the shadow table instead of the pending set (`snapshot ?
// shadow.renderStateShadow : shadow.pendingRenderStates` and its four siblings)
// and emits every bound slot rather than only the dirty ones.
// addChunkContextSections() takes the same verdict and then leaves the stream
// set alone: a delta-shaped rebuild there silently dropped the very sections
// snapshot mode exists to emit, which is what c3e18446 fixed.
//
// One caveat the name oversells: the index-buffer section is still subject to
// chunk retention under snapshot, so a snapshot record is not literally
// self-contained for the IB. That matches what the legacy format did, and the
// goldens pin it.
//
// Equivalence guard: tests/native/bridge/pe_full_snapshot_equivalence_spec.cpp
// runs the real producer in both modes over identical inputs and asserts the
// snapshot record is self-contained and the delta record is a subset of it.
// dxmt9PeFullSnapshotEnabled() now lives in d3d9_pe_producer.hpp beside the
// producer that reads it. Keeping a second copy here would be exactly the
// drift hazard that motivated sharing toWireHandle.

inline D9CRect toR(const RECT& r) {
  D9CRect c;
  c.left = r.left;
  c.top = r.top;
  c.right = r.right;
  c.bottom = r.bottom;
  return c;
}

// T4 (D3D9Ex shared-handle, SYSTEMMEM partial): format byte size for the
// formats the SYSTEMMEM user-memory paths actually exercise. The PE side
// is intentionally walled off from dxmt9::core helpers — keeping a tiny
// table here avoids dragging core_format into the PE TU. Returns 0 for
// unknown/unsupported formats; the caller must fall through to the
// normal create path on 0.

/* =========================================================================
 * Shader bytecode + vertex declaration validators.
 *
 * Wine semantics (dlls/d3d9/tests/device.c::test_unsupported_shaders,
 * test_unused_declaration_type, test_vertex_declaration):
 *
 *   - CreateVertexShader / CreatePixelShader reject NULL bytecode and any
 *     header whose top 16 bits do not match the expected stage (0xFFFE for
 *     VS, 0xFFFF for PS), or whose major version exceeds 3 (the highest
 *     real D3D9 shader model). Both Device9 and Device9Ex apply identical
 *     validation.
 *   - CreateVertexDeclaration rejects misaligned offsets (must be a
 *     multiple of 4 for FLOAT/COLOR/UBYTE4 etc.) and any in-band element
 *     with D3DDECLTYPE_UNUSED — only the explicit D3DDECL_END() sentinel
 *     ({stream=0xFF, type=UNUSED}) is allowed to carry UNUSED. Wine
 *     returns E_FAIL for in-band UNUSED (not D3DERR_INVALIDCALL).
 * ========================================================================= */

/// D3D9 shader-version token form: ((stageHi << 16) | (major << 8) | minor).
/// stageHi == 0xFFFE for vertex shaders, 0xFFFF for pixel shaders.
constexpr uint32_t kShaderHeaderVS = 0xFFFEu;
constexpr uint32_t kShaderHeaderPS = 0xFFFFu;
constexpr uint32_t kShaderMaxMajor = 3u; /* vs_3_0 / ps_3_0 are the cap */
constexpr uint32_t kShaderEndToken = 0x0000FFFFu;
constexpr size_t kShaderBoundedScan = 1u << 16;

/// Convert a small set of FVF combinations to a Wine-compatible
/// D3DVERTEXELEMENT9 array. Only the subset exercised by Wine's
/// test_fvf_decl_management is required to be lossless; unsupported
/// combinations fall through with an "XYZ FLOAT3 + END" minimum so the
/// resulting decl is still a valid object (which is what Wine produces
/// for arbitrary user FVFs).
inline void fvfToVertexElements(DWORD fvf, std::vector<D3DVERTEXELEMENT9>& out) {
  out.clear();
  uint16_t offset = 0;
  // Proved FVF position & texcoord decoders (FvfTopologySemantics.lean, R-VERIF-30.1).
  if (const auto posInfo = dxmt9::d3d9::generated::lookupFvfPosition(fvf)) {
    out.push_back({0, offset, posInfo->declType, D3DDECLMETHOD_DEFAULT, posInfo->usage, 0});
    offset += posInfo->byteSize;
    if (posInfo->betaCount > 0u) {
      const uint32_t blend = posInfo->betaCount;
      const bool lastBetaUbyte4 = (fvf & D3DFVF_LASTBETA_UBYTE4) != 0;
      const bool lastBetaD3dcolor = (fvf & D3DFVF_LASTBETA_D3DCOLOR) != 0;
      const bool hasBlendIdx = (blend == 5u) || lastBetaUbyte4 || lastBetaD3dcolor;
      const uint32_t weightCount = hasBlendIdx ? blend - 1u : blend;
      if (weightCount >= 1u) {
        const uint8_t blendType =
            weightCount == 1u
                ? D3DDECLTYPE_FLOAT1
                : (weightCount == 2u
                       ? D3DDECLTYPE_FLOAT2
                       : (weightCount == 3u ? D3DDECLTYPE_FLOAT3 : D3DDECLTYPE_FLOAT4));
        out.push_back({0, offset, blendType, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDWEIGHT, 0});
        offset += vertexElementTypeSize(blendType);
      }
      if (hasBlendIdx) {
        const uint8_t idxType =
            lastBetaUbyte4 ? D3DDECLTYPE_UBYTE4
                           : (lastBetaD3dcolor ? D3DDECLTYPE_D3DCOLOR : D3DDECLTYPE_FLOAT1);
        out.push_back({0, offset, idxType, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDINDICES, 0});
        offset += 4;
      }
    }
  }
  if (fvf & D3DFVF_NORMAL) {
    out.push_back({0, offset, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0});
    offset += 12;
  }
  if (fvf & D3DFVF_PSIZE) {
    out.push_back({0, offset, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_PSIZE, 0});
    offset += 4;
  }
  if (fvf & D3DFVF_DIFFUSE) {
    out.push_back({0, offset, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0});
    offset += 4;
  }
  if (fvf & D3DFVF_SPECULAR) {
    out.push_back({0, offset, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 1});
    offset += 4;
  }
  const uint32_t texCount = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
  for (uint32_t i = 0; i < texCount && i < 8; ++i) {
    const auto tcFmt = dxmt9::d3d9::generated::lookupFvfTexcoordFormat(fvf, i);
    out.push_back({0, offset, tcFmt.declType, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD,
                   static_cast<uint8_t>(i)});
    offset += tcFmt.byteSize;
  }
  /* If no recognized position bit was set, emit a minimum (no-op) decl
     * so the resulting object is still well-formed. */
  if (out.empty()) {
    out.push_back({0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0});
  }
  out.push_back({0xFF, 0, D3DDECLTYPE_UNUSED, 0, 0, 0});
}

// (end of the formerly-anonymous namespace; see the note above it)

/* R-FORMAT-11 — RESZ MSAA depth-resolve trigger. RESZ is a *command*, not
 * storage: an app requests a multisample depth resolve into the bound INTZ
 * depth texture by writing this exact sentinel to D3DRS_POINTSIZE while the
 * multisampled depth surface is bound as a texture. Any other D3DRS_POINTSIZE
 * value keeps its ordinary point-size meaning. The value-level classification
 * is unit-pinned by core::isReszDepthResolveSentinel (core_constants.hpp); it
 * is duplicated here as a literal because this PE translation unit speaks the
 * C ABI (device_c.h), not the C++ core header. See
 * specs/d3d9/formats/{requirements,spec}.md. */
static constexpr DWORD kReszDepthResolveSentinel = 0x7FA05000u;

/* =========================================================================
 * D3D9DeviceImpl — IDirect3DDevice9Ex
 * ========================================================================= */

class D3D9DeviceStImpl;
class Dxmt9InternalD3D9DeviceStTearOff;
class Dxmt9InternalD3D9DeviceMtTearOff;

class D3D9DeviceImpl : public IDirect3DDevice9Ex {
  friend class D3D9DeviceStImpl;
  friend class Dxmt9InternalD3D9DeviceStTearOff;
  friend class Dxmt9InternalD3D9DeviceMtTearOff;
  friend struct D3D9PeStateBlockContext;
  friend struct D3D9PeBufferContext;
  friend struct D3D9PeSurfaceTextureContext;
  friend struct D3D9PeQueryContext;
  friend struct D3D9PePresentationContext;
  friend struct D3D9PeShaderDeclarationContext;
  // Chunk-flush thresholds. The historical defaults (64 records /
  // 256 KiB, tuned around Phase 5) were promoted to 4x on 2026-08-19
  // after the measured GT2 evidence in
  // docs/performance/state-churn-encode/state-churn-encode-append-decomposition.21.md:
  // fewer, larger chunk seals return ~1.2 ms/present of game-thread
  // CPU (44 -> 8 seals/present) for a reproducible median fps win
  // (GT2 +2.0% non-overlapping, GT1 +3.5%, GT3 +2.5%, SFIV
  // percentile-equal) with byte-identical locality (CB/pass/subCB
  // per present) and conserved encode pacing. Both remain
  // env-overridable via DXMT9_PE_CHUNK_MAX_RECORDS /
  // DXMT9_PE_CHUNK_MAX_BYTES — the pre-promotion cadence is
  // DXMT9_PE_CHUNK_MAX_RECORDS=64 DXMT9_PE_CHUNK_MAX_BYTES=262144 —
  // and the helpers below cap env values to prevent pathological
  // inputs from blowing chunk-side allocations. Note the two move
  // together: the frozen stable cadence estimates make the byte precheck
  // bind near 53 draw records at the old byte cap, so raising only
  // the record cap is inert.
  static constexpr UINT kDefaultMaxPendingCommandRecords = 2048;
  // Keep default pending command bytes at 896 KB so mid-frame chunks overlap
  // PE recording with Unix Metal 4 encoding while D9C_SHARED_COMMAND_RING_SLOT_SIZE
  // (2048 KB) provides 2x headroom without segmented fallback.
  static constexpr size_t kDefaultMaxPendingCommandBytes = 896u * 1024u;
  static constexpr UINT kAbsoluteMaxPendingCommandRecords = 4096;
  static constexpr size_t kAbsoluteMaxPendingCommandBytes = 16 * 1024 * 1024;
  static UINT maxPendingCommandRecords() noexcept {
    return dxmt9::d3d9::pe::dxmt9PeHotMaxPendingCommandRecordsDirect();
  }
  static size_t maxPendingCommandBytes() noexcept {
    return dxmt9::d3d9::pe::dxmt9PeHotMaxPendingCommandBytesDirect();
  }

  std::atomic<ULONG> refs_{1};
  D9CDevice* dev_;
  IDirect3D9Ex* factory_;
  UINT adapter_ = 0;
  D3DDEVTYPE deviceType_ = D3DDEVTYPE_HAL;
  DWORD behaviorFlags_ = 0;
  // Native D3D9 semantics: the device lock is taken only when the app
  // passed D3DCREATE_MULTITHREADED; otherwise the app promises
  // single-threaded access and recorderState_.recorderMutex is skipped on the
  // hot append path. Resolved once at construction — see
  // dxmt9PeRecorderLockRequired(). DXMT9_PE_FORCE_RECORDER_LOCK is the
  // rollback/insurance lane for apps that violate the contract.
  dxmt9::d3d9::pe::PeRecorderState recorderState_{};
  D3D9PeStateBlockContext stateBlockContext_{};
  D3D9PeBufferContext bufferContext_{};
  D3D9PeSurfaceTextureContext surfaceTextureContext_{};
  D3D9PeQueryContext queryContext_{};
  D3D9PePresentationContext presentationContext_{};
  D3D9PeShaderDeclarationContext shaderDeclarationContext_{};
  static constexpr std::size_t kPeStagedMaxSingleRange = 4u * 1024u * 1024u;
  void ensureSharedCommandRingInitializedLocked() noexcept;
  void ensureSharedUploadRingInitializedLocked() noexcept;
  void ensureDirectRingSlotAttachedLocked() noexcept;
  HRESULT maybeEmitInStreamSharedUploadRangesLocked(bool allowFlushBeforeDiscard) noexcept;
  HRESULT flushPeStagedBufferUploadsLocked() noexcept;
  // R-BACK-43.4 `producer-owned` (PE game thread) — the PE recorder, the
  // chunk builder it owns, and their retainer are written and read only on
  // the thread that constructed this device, EXCEPT under the documented
  // R-BACK-43.5 shape-(c) exception: with D3DCREATE_MULTITHREADED (or the
  // DXMT9_PE_FORCE_RECORDER_LOCK rollback lane) recorderState_.recorderMutex
  // covers cross-thread access instead.
  //
  // Debug-only thread-confinement companion to the conditional lock: this
  // token binds to the constructing thread and assertRecorderThreadConfined()
  // DXMT9_ASSERTs that no other thread calls a recorder-guarded path while the
  // lock is skipped — catching app UB (calling cross-thread without
  // D3DCREATE_MULTITHREADED) loudly in debug builds instead of silently
  // corrupting the recorder. Shared helper per R-BACK-43.5; this site is the
  // reference shape the helper was extracted from.
  BOOL softwareVertexProcessing_ = FALSE;
  // Wine d3d9ex test_frame_latency: default Ex device latency is 3.
  UINT maxFrameLatencyShadow_ = 3;
  // Wine d3d9 base_vidmem_accounting_policy + ex_vidmem_accounting_policy:
  // GetAvailableTextureMem decreases as textures are allocated on non-Ex
  // devices and recovers when textures are destroyed so long-running
  // streaming engines do not deplete the pseudo-budget to 0.
  std::atomic<uint64_t> vidmemBytesUsedShadow_{0};
  bool extended_ = false;
  bool cursorSurfaceSet_ = false;
  bool cursorVisible_ = false;
  bool deviceNotReset_ = false;
  std::atomic<uint32_t> defaultPoolResourceRefs_{0};

  void recordPrimaryPresentStats() noexcept {
    if (!semanticRecorderState_) return;
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    semanticRecorderState_->primaryPresentQpc.store(static_cast<std::int64_t>(qpc.QuadPart),
                                                    std::memory_order_relaxed);
    semanticRecorderState_->primaryPresentCount.fetch_add(1u, std::memory_order_release);
  }
  void resetPrimaryPresentStats() noexcept {
    if (!semanticRecorderState_) return;
    semanticRecorderState_->primaryPresentCount.store(0u, std::memory_order_release);
    semanticRecorderState_->primaryPresentQpc.store(0, std::memory_order_relaxed);
  }

public:
  void queryPrimaryPresentStats(UINT& countOut, LARGE_INTEGER& qpcOut) const noexcept {
    if (!semanticRecorderState_) {
      countOut = 0u;
      qpcOut.QuadPart = 0;
      return;
    }
    countOut = semanticRecorderState_->primaryPresentCount.load(std::memory_order_acquire);
    qpcOut.QuadPart = static_cast<LONGLONG>(
        semanticRecorderState_->primaryPresentQpc.load(std::memory_order_relaxed));
  }

private:
  /* bound resource tracking (AddRef'd) */
  IDirect3DBaseTexture9* textures_[D9C_DRAW_PACKET_MAX_TEXTURES] = {};
  IDirect3DVertexShader9* vs_ = nullptr;
  IDirect3DPixelShader9* ps_ = nullptr;
  IDirect3DVertexBuffer9* streamSrc_[16] = {};
  IDirect3DIndexBuffer9* indexBuf_ = nullptr;
  std::uint64_t submittedIndexBufferWireValue_ = 0;
  bool submittedIndexBufferKnown_ = false;
  dxmt9::d3d9::pe::BoundAutogenTextureSlots boundAutogenTextureSlots_{};
  static_assert(dxmt9::d3d9::pe::BoundAutogenTextureSlots::kSlotCount ==
                D9C_DRAW_PACKET_MAX_TEXTURES);
  IDirect3DVertexDeclaration9* vdecl_ = nullptr;
  DWORD fvf_ = 0;
  /* Cache of implicit FVF→decl shadow objects. Wine's
     * test_fvf_decl_management requires that two SetFVF(F) calls return
     * the SAME IDirect3DVertexDeclaration9* via GetVertexDeclaration, so
     * we memoize by FVF. The map owns one reference per entry; entries
     * are released in releaseAllBound(). */
  std::unordered_map<DWORD, IDirect3DVertexDeclaration9*> fvfDeclCache_{};
  // Borrowed from the canonical swap-chain/back-buffer allocation caches;
  // guarded with those caches and cleared before their private credits.
  IDirect3DSurface9* cachedBackBuffer0_ = nullptr;
  D3D9PeValidatedSurface cachedPresentSource0_{};
  /* Per-swap-chain wrapper cache: Wine d3d9 contract
     * (test_swapchain_backbuffer_getter_policy) is that
     * IDirect3DDevice9::GetBackBuffer(sc, idx, …) returns the same COM
     * pointer as the prior IDirect3DSwapChain9::GetBackBuffer(idx, …)
     * called against the same swap-chain. Achieve this by routing both
     * device-level GetBackBuffer and GetSwapChain through a stable
     * per-sc wrapper that owns the back-buffer cache. */
  std::unordered_map<UINT, IDirect3DSwapChain9*> swapchainWrappers_{};
  /* Per-index unix swap-chain handle, owned for exactly as long as
     * swapchainWrappers_ above (both are dropped by releaseAllBound(), which
     * runs on the device destructor, Reset and ResetEx). Every call to
     * dxmt9c_device_get_swap_chain allocates a fresh D9CSwapChain wrapper AND
     * its bridge entry carries a deferred-replay drain fence — GT2 measured it
     * at 617.9 us/call, the single most expensive getter crossing in the run —
     * while the object it wraps is stable: core::Device::swapChains_ is only
     * appended to (CreateAdditionalSwapChain) and resized in place
     * (resetValidated), never erased or replaced. Resolve one handle per index
     * and borrow it. */
  std::unordered_map<UINT, D9CSwapChain*> swapchainHandles_{};

  IDirect3DSurface9* rtSlots_[4]{};
  bool rtSlotExplicit_[4]{};
  IDirect3DSurface9* dsSurface_ = nullptr;

  // Section-sized sparse preparation storage lives in recorderState_. Every
  // production draw/APPLY_STATE variant synchronously transfers those typed
  // views into the mandatory semantic owner before the recorder guard ends.
  bool dsSurfaceExplicit_ = false;
  std::uint8_t boundAutogenRtMask_ = 0u;
  bool inScene_ = false;
  bool deferredWsiPending_ = false;
  bool windowedShadow_ = true;
  // The production all-family transaction is mandatory. Its heap owner
  // keeps the large fixed arenas out of the COM object and makes allocation
  // failure a device-creation failure, never a legacy final-wire fallback.
  std::unique_ptr<PeProductionSemanticRecorderState> semanticRecorderState_{};

  /* present params copy for GetCreationParameters */
  HWND creationWindow_ = nullptr;
  D3D9PeWsiBinding implicitWsiBinding_{};
  // Wine reset_lockable_backbuffer_policy: the implicit swap-chain's
  // PresentParameters.Flags is captured at CreateDevice and re-captured at
  // Reset because the C ABI does not yet round-trip the field.
  DWORD implicitSwapchainFlagsShadow_ = 0;
  /* Palette shadow for Wine conformance round-trip and active P8/A8P8
     * texture expansion. Set/Get remain PE-owned state; when a current
     * palette is selected, bound palettized textures push expanded
     * A8R8G8B8 texels to the backend for sampling. */
  std::unordered_map<UINT, std::array<PALETTEENTRY, 256>> palettes_{};
  UINT currentPaletteIndex_ = 0;
  bool currentPaletteSet_ = false;

  /* gamma ramp shadow — Set/GetGammaRamp round-trip (G1-4 audit
     * dispatch, Option B). CAMetalLayer has no per-channel gamma LUT
     * and Quartz Display Services mutates the entire display, so the
     * present-time apply pass is a follow-up track. For now we shadow
     * Set/Get so apps that probe the ramp round-trip see byte-equal
     * values, and SetGammaRamp no longer silently drops the ramp.
     *
     * Default is the identity ramp (ramp[i] = i << 8 per channel),
     * which is what wined3d also reports as the "original" gamma at
     * swap-chain creation when the platform exposes no real ramp.
     *
     * Wire-side apply (present-pass fullscreen-quad MSL gather with a
     * 256-entry LUT uniform) is intentionally deferred — it requires
     * a new Presenter pipeline variant + a 1.5 KB uniform-buffer
     * transport across the PE/unix boundary, both of which would
     * widen the winemetal ABI and are out of scope for this track.
     * The shadow is therefore sufficient for the Wine round-trip
     * conformance shape but does NOT calibrate the displayed image.
     *
     * Option A follow-up: `dxmt9c_device_set_gamma_ramp` now pushes
     * the same payload across the PE/unix boundary into core::Device
     * on every SetGammaRamp, so the present-pass actually applies the
     * ramp; this shadow remains the source of truth for Get reads. */
  D3DGAMMARAMP gammaRamp_{};

  // Initialize the gamma ramp shadow to the identity ramp. Called
  // from the constructor; the all-zero default-constructed state is
  // observably different from identity and would surprise apps that
  // never call SetGammaRamp.
  void initGammaRampIdentity() noexcept;

  template <typename T>
  static void setRef(T*& slot, T* newVal) noexcept {
    if (slot == newVal) return;
    if (newVal) d3d9PeAcquirePrivateRef(newVal);
    T* const prev = slot;
    slot = newVal;
    if (prev) d3d9PeReleasePrivateRef(prev);
  }

  template <typename T>
  static void adoptPrivateRef(T*& slot, T* ownedPrivateRef) noexcept {
    if (slot == ownedPrivateRef) {
      if (ownedPrivateRef) d3d9PeReleasePrivateRef(ownedPrivateRef);
      return;
    }
    T* const prev = slot;
    slot = ownedPrivateRef;
    if (prev) d3d9PeReleasePrivateRef(prev);
  }

  struct RetainStateBlockPrivateRef {
    template <typename Ref>
    void operator()(Ref value) const noexcept {
      if (auto* object = value.raw()) d3d9PeAcquirePrivateRef(object);
    }
  };

  struct ReleaseStateBlockPrivateRef {
    template <typename Ref>
    void operator()(Ref value) const noexcept {
      if (auto* object = value.raw()) d3d9PeReleasePrivateRef(object);
    }
  };

  static constexpr RetainStateBlockPrivateRef d3d9PeRetainStateBlockPrivateRef{};
  static constexpr ReleaseStateBlockPrivateRef d3d9PeReleaseStateBlockPrivateRef{};

  void clearFastTextureTrust(std::size_t slot) noexcept {
    if (semanticRecorderState_) {
      semanticRecorderState_->fastTextureSlotMask &= ~(std::uint32_t{1u} << slot);
    }
  }
  void clearFastStreamTrust(std::size_t slot) noexcept {
    if (semanticRecorderState_) {
      semanticRecorderState_->fastStreamSlotMask &=
          static_cast<std::uint16_t>(~(std::uint32_t{1u} << slot));
    }
  }
  void clearFastSingleTrust(std::uint8_t bit) noexcept {
    if (semanticRecorderState_) {
      semanticRecorderState_->fastSingleSlotMask &= static_cast<std::uint8_t>(~bit);
    }
  }
  void clearAllFastSlotTrust() noexcept {
    if (semanticRecorderState_) {
      semanticRecorderState_->fastTextureSlotMask = 0u;
      semanticRecorderState_->fastStreamSlotMask = 0u;
      semanticRecorderState_->fastSingleSlotMask = 0u;
    }
  }

  template <typename Fn>
  void forEachLiveBorrowedHeader(Fn&& fn) noexcept {
    if (!semanticRecorderState_) return;
    auto& pins = semanticRecorderState_->stBindingPins;
    auto touch = [&](void* ptr) noexcept {
      if (!ptr) return;
      auto* const hdr = reinterpret_cast<dxmt9::d3d9::pe::PeHotChildHeader*>(
          reinterpret_cast<char*>(ptr) + dxmt9::d3d9::pe::kPeHotChildHeaderOffset);
      fn(hdr);
    };
    std::uint32_t texMask = pins.borrowedTextureMask;
    while (texMask != 0u) {
      const auto slot = static_cast<std::size_t>(std::countr_zero(texMask));
      texMask &= texMask - 1u;
      touch(textures_[slot]);
    }
    std::uint16_t streamMask = pins.borrowedStreamMask;
    while (streamMask != 0u) {
      const auto slot = static_cast<std::size_t>(std::countr_zero(streamMask));
      streamMask &= static_cast<std::uint16_t>(streamMask - 1u);
      touch(streamSrc_[slot]);
    }
    const std::uint8_t singleMask = pins.borrowedSingleMask;
    if ((singleMask & dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVs) != 0u) touch(vs_);
    if ((singleMask & dxmt9::d3d9::pe::PeStBindingPinCache::kSinglePs) != 0u) touch(ps_);
    if ((singleMask & dxmt9::d3d9::pe::PeStBindingPinCache::kSingleIb) != 0u) touch(indexBuf_);
    if ((singleMask & dxmt9::d3d9::pe::PeStBindingPinCache::kSingleVdecl) != 0u) touch(vdecl_);
  }

  static void releaseStBindingPinEntry(dxmt9::d3d9::pe::PeStBindingPinKind kind, void* comPtr,
                                       dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept {
    if (!comPtr) return;
    if (hdr && hdr->tryReleasePrivateNonTerminal()) {
      return;
    }
    switch (kind) {
      case dxmt9::d3d9::pe::PeStBindingPinKind::Texture:
        D3D9PeReleasePrivateTexture(static_cast<IDirect3DBaseTexture9*>(comPtr));
        break;
      case dxmt9::d3d9::pe::PeStBindingPinKind::VertexBuffer:
        D3D9PeReleasePrivateVertexBuffer(static_cast<IDirect3DVertexBuffer9*>(comPtr));
        break;
      case dxmt9::d3d9::pe::PeStBindingPinKind::IndexBuffer:
        D3D9PeReleasePrivateIndexBuffer(static_cast<IDirect3DIndexBuffer9*>(comPtr));
        break;
      case dxmt9::d3d9::pe::PeStBindingPinKind::VertexShader:
        D3D9PeReleasePrivateVertexShader(static_cast<IDirect3DVertexShader9*>(comPtr));
        break;
      case dxmt9::d3d9::pe::PeStBindingPinKind::PixelShader:
        D3D9PeReleasePrivatePixelShader(static_cast<IDirect3DPixelShader9*>(comPtr));
        break;
      case dxmt9::d3d9::pe::PeStBindingPinKind::VertexDecl:
        D3D9PeReleasePrivateVertexDecl(static_cast<IDirect3DVertexDeclaration9*>(comPtr));
        break;
    }
  }

  void endStBindingPinEpoch() noexcept {
    if (!semanticRecorderState_ || recorderState_.recorderLockRequired) return;
    semanticRecorderState_->stBindingPins.endEpoch(
        [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
        releaseStBindingPinEntry);
  }

  void evictUnboundStBindingPins() noexcept {
    if (!semanticRecorderState_ || recorderState_.recorderLockRequired) return;
    semanticRecorderState_->stBindingPins.evictUnbound(
        [&](auto&& touch) noexcept { forEachLiveBorrowedHeader(touch); },
        releaseStBindingPinEntry);
  }

  void drainStBindingPins() noexcept {
    if (!semanticRecorderState_) return;
    semanticRecorderState_->stBindingPins.drainAll(releaseStBindingPinEntry);
  }

  void assignTextureSlotOwned(std::size_t slot, IDirect3DBaseTexture9* newVal) noexcept {
    IDirect3DBaseTexture9*& slotRef = textures_[slot];
    if (slotRef == newVal) return;
    if (newVal) d3d9PeAcquirePrivateRef(newVal);
    const bool wasBorrowed =
        semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeTextureBorrowed(slot);
    clearFastTextureTrust(slot);
    IDirect3DBaseTexture9* const prev = slotRef;
    slotRef = newVal;
    if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
  }

  void adoptTextureSlotOwned(std::size_t slot, IDirect3DBaseTexture9* ownedRef) noexcept {
    IDirect3DBaseTexture9*& slotRef = textures_[slot];
    if (slotRef == ownedRef) {
      if (ownedRef) d3d9PeReleasePrivateRef(ownedRef);
      return;
    }
    const bool wasBorrowed =
        semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeTextureBorrowed(slot);
    clearFastTextureTrust(slot);
    IDirect3DBaseTexture9* const prev = slotRef;
    slotRef = ownedRef;
    if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
  }

  void assignStreamSlotOwned(std::size_t slot, IDirect3DVertexBuffer9* newVal) noexcept {
    IDirect3DVertexBuffer9*& slotRef = streamSrc_[slot];
    if (slotRef == newVal) return;
    if (newVal) d3d9PeAcquirePrivateRef(newVal);
    const bool wasBorrowed =
        semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeStreamBorrowed(slot);
    clearFastStreamTrust(slot);
    IDirect3DVertexBuffer9* const prev = slotRef;
    slotRef = newVal;
    if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
  }

  void adoptStreamSlotOwned(std::size_t slot, IDirect3DVertexBuffer9* ownedRef) noexcept {
    IDirect3DVertexBuffer9*& slotRef = streamSrc_[slot];
    if (slotRef == ownedRef) {
      if (ownedRef) d3d9PeReleasePrivateRef(ownedRef);
      return;
    }
    const bool wasBorrowed =
        semanticRecorderState_ && semanticRecorderState_->stBindingPins.takeStreamBorrowed(slot);
    clearFastStreamTrust(slot);
    IDirect3DVertexBuffer9* const prev = slotRef;
    slotRef = ownedRef;
    if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
  }

  template <typename T>
  void assignSingleSlotOwned(std::uint8_t singleBit, T*& slotRef, T* newVal) noexcept {
    if (slotRef == newVal) return;
    if (newVal) d3d9PeAcquirePrivateRef(newVal);
    const bool wasBorrowed = semanticRecorderState_ &&
                             semanticRecorderState_->stBindingPins.takeSingleBorrowed(singleBit);
    clearFastSingleTrust(singleBit);
    T* const prev = slotRef;
    slotRef = newVal;
    if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
  }

  template <typename T>
  void adoptSingleSlotOwned(std::uint8_t singleBit, T*& slotRef, T* ownedRef) noexcept {
    if (slotRef == ownedRef) {
      if (ownedRef) d3d9PeReleasePrivateRef(ownedRef);
      return;
    }
    const bool wasBorrowed = semanticRecorderState_ &&
                             semanticRecorderState_->stBindingPins.takeSingleBorrowed(singleBit);
    clearFastSingleTrust(singleBit);
    T* const prev = slotRef;
    slotRef = ownedRef;
    if (!wasBorrowed && prev) d3d9PeReleasePrivateRef(prev);
  }

  DXMT9_PE_SYNC_COLD_ATTR HRESULT bindHotTexturePinMissSync(
      std::uint32_t textureSlot, IDirect3DBaseTexture9* pTex,
      dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept;
  DXMT9_PE_SYNC_COLD_ATTR HRESULT bindHotStreamPinMissSync(
      UINT stream, IDirect3DVertexBuffer9* pBuf, UINT offset, UINT stride,
      dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept;
  DXMT9_PE_SYNC_COLD_ATTR HRESULT bindHotIndicesPinMissSync(
      IDirect3DIndexBuffer9* pIBuf, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept;
  DXMT9_PE_SYNC_COLD_ATTR HRESULT bindHotVertexShaderPinMissSync(
      IDirect3DVertexShader9* pVS, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept;
  DXMT9_PE_SYNC_COLD_ATTR HRESULT bindHotPixelShaderPinMissSync(
      IDirect3DPixelShader9* pPS, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept;
  DXMT9_PE_SYNC_COLD_ATTR HRESULT bindHotVertexDeclPinMissSync(
      IDirect3DVertexDeclaration9* pVD, dxmt9::d3d9::pe::PeHotChildHeader* hdr) noexcept;

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT
  setVertexShaderStNv(IDirect3DVertexShader9* pVS) noexcept;
  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR HRESULT
  setVertexDeclarationStNv(IDirect3DVertexDeclaration9* pVD) noexcept;

  [[gnu::cold]] [[gnu::noinline]] HRESULT setTextureSlowLocked(
      std::uint32_t textureSlot, IDirect3DBaseTexture9* pTex) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setVertexDeclarationSlowLocked(
      IDirect3DVertexDeclaration9* pVD) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setVertexShaderSlowLocked(
      IDirect3DVertexShader9* pVS) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setStreamSourceSlowLocked(UINT stream,
                                                                    IDirect3DVertexBuffer9* pBuf,
                                                                    UINT offset,
                                                                    UINT stride) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setIndicesSlowLocked(
      IDirect3DIndexBuffer9* pIBuf) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setPixelShaderSlowLocked(
      IDirect3DPixelShader9* pPS) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT drawPrimitiveSlowLocked(D3DPRIMITIVETYPE type,
                                                                  UINT startVertex,
                                                                  UINT count) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT drawIndexedPrimitiveSlowLocked(
      D3DPRIMITIVETYPE type, INT baseVertex, UINT minVertex, UINT numVertices, UINT startIndex,
      UINT count) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT drawPrimitiveUpSlowLocked(D3DPRIMITIVETYPE type,
                                                                    UINT count, const void* pData,
                                                                    UINT stride) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT drawIndexedPrimitiveUpSlowLocked(
      D3DPRIMITIVETYPE type, UINT minVertex, UINT numVertices, UINT count, const void* pIdxData,
      D3DFORMAT idxFmt, const void* pVtxData, UINT stride) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setTextureStageStateRecordingLocked(
      TextureStageIndex stageKey, TextureStageStateType typeKey, DWORD value) noexcept;
  [[gnu::cold]] [[gnu::noinline]] HRESULT setSamplerStateRecordingLocked(
      SamplerIndex samplerIndexKeyVal, SamplerStateType stateTypeKeyVal, DWORD value) noexcept;
  HRESULT setFvfLocked(DWORD fvf) noexcept;
  __attribute__((always_inline)) HRESULT setVertexDeclarationLocked(
      IDirect3DVertexDeclaration9* pVD) noexcept;
  __attribute__((always_inline)) HRESULT setVertexShaderLocked(
      IDirect3DVertexShader9* pVS) noexcept;
  HRESULT setRenderTargetLocked(DWORD idx, IDirect3DSurface9* pSurf) noexcept;
  HRESULT setDepthStencilSurfaceLocked(IDirect3DSurface9* pSurf) noexcept;

  StateBlockTextureRef stateBlockTextureRef(IDirect3DBaseTexture9* value) const noexcept;
  StateBlockStreamSourceValue::BufferRef stateBlockBufferRef(
      IDirect3DVertexBuffer9* value) const noexcept;
  StateBlockVertexShaderRef stateBlockVertexShaderRef(IDirect3DVertexShader9* value) const noexcept;
  StateBlockPixelShaderRef stateBlockPixelShaderRef(IDirect3DPixelShader9* value) const noexcept;
  StateBlockVertexDeclarationRef stateBlockVertexDeclarationRef(
      IDirect3DVertexDeclaration9* value) const noexcept;
  StateBlockIndexBufferRef stateBlockIndexBufferRef(IDirect3DIndexBuffer9* value) const noexcept;
  StateBlockRenderTargetRef stateBlockSurfaceRef(IDirect3DSurface9* value) const noexcept;
  StateBlockDepthStencilRef stateBlockDepthStencilRef(IDirect3DSurface9* value) const noexcept;
  void discardPreparedStateBlockApply() noexcept;

  dxmt9::d3d9::generated::DevicePhase currentDevicePhase() const noexcept;
  [[nodiscard]] HRESULT failRecorder(HRESULT hr = D3DERR_DEVICELOST,
                                     bool enterNotReset = false) noexcept;
  void poisonStateBlockTransaction() noexcept;
  HRESULT executeResetTransaction(D3DPRESENT_PARAMETERS* pPP, const D3DDISPLAYMODEEX* pFsMode,
                                  bool isEx) noexcept;

  template <typename Table, typename Key, typename Validated>
  static void setRecordedRef(Table table, Key slot, const Validated& validated) noexcept {
    // Invalid capabilities are rejected before either mutation or retain.
    if (!slot.valid()) return;
    using Ref = typename Table::value_type;
    Ref prior{};
    (void)table.get(slot, prior);
    using Tag = typename StateBlockComRefTagFor<Ref>::type;
    if (prior.raw() == validated.publicIdentity()) return;
    const Ref next =
        StateBlockComRefFactory<Tag>::fromValidated(validated.template stateBlockCapability<Tag>());
    d3d9PeRetainStateBlockRef(next);
    d3d9PeReleaseStateBlockRef(prior);
    table.set(slot, next);
  }

  template <typename Table, typename Key, typename Validated>
  static void setRecordedStreamRef(Table table, Key slot, const Validated& validated) noexcept {
    if (!slot.valid()) return;
    StateBlockStreamSourceValue prior{};
    (void)table.get(slot, prior);
    if (prior.buffer == validated.publicIdentity()) return;
    const auto next =
        StateBlockBufferRefFactory::fromValidated(validated.stateBlockBufferCapability());
    d3d9PeRetainStateBlockRef(next);
    d3d9PeReleaseStateBlockRef(prior.buffer);
    prior.buffer = next;
    table.set(slot, prior);
  }

  void releaseRecordedStateBlockRefs() noexcept;

  D9CTexture* validatedRawTexture(IDirect3DBaseTexture9* texture) const noexcept;

  D9CSurface* validatedRawSurface(IDirect3DSurface9* surface) const noexcept;

  bool applyCurrentPaletteToTexture(IDirect3DBaseTexture9* texture);

  void applyCurrentPaletteToBoundTextures();

  DWORD renderStateValue(D3DRENDERSTATETYPE state) const;

  /* Borrowed per-index unix swap-chain handle; see swapchainHandles_.
     * The returned pointer must NOT be released by the caller — it is dropped
     * with the rest of the swap-chain cache in releaseAllBound(). */
  D9CSwapChain* borrowSwapChainHandle(UINT index);

  void releaseBoundSlots();
  void releaseImplicitCaches();
  void invalidateImplicitCachesForReset(DWORD newFlags);
  void releaseAllBound();

  bool clearPendingCommandChunk(dxmt9::d3d9::pe::RecorderCommitEvent discardEvent =
                                    dxmt9::d3d9::pe::RecorderCommitEvent::ExplicitDiscard);

  PeProductionSemanticBatchOwner* semanticBatchOwner() noexcept;
  const PeProductionSemanticBatchOwner* semanticBatchOwner() const noexcept;

  void armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind producer, std::uint32_t recordType,
                         const dxmt9::d3d9::pe::PeSemanticRecordInput& input) noexcept;
  void armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind producer, std::uint32_t recordType,
                         const D9CCommandChunkWireDrawHeader& draw,
                         const dxmt9::d3d9::pe::SparseStateInput& sparse) noexcept;
  void armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind producer, std::uint32_t recordType,
                         const D9CCommandChunkWireSetConst& setConst,
                         std::span<const std::byte> constantBytes) noexcept;
  void armSemanticSparsePlan(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                             std::uint32_t recordType) noexcept;
  void clearSemanticRecordInput() noexcept;

  bool settleSemanticRecord(const dxmt9::d3d9::pe::PeSemanticRecordInputView& input,
                            std::uint64_t recordOrdinal) noexcept;
  bool settleSemanticSparsePlan(const dxmt9::d3d9::pe::RecorderLockCapability& access,
                                const dxmt9::d3d9::pe::SparseStatePlan& plan,
                                std::uint64_t recordOrdinal) noexcept;
  HRESULT appendSemanticRecord(std::uint32_t type, std::size_t bytes);
  template <typename Preparation>
  dxmt9::d3d9::pe::PeNvSemanticAppendOutcome tryAppendSemanticConstantInChunkFastNv(
      std::uint32_t type, std::size_t bytes, std::size_t maxRecords, std::size_t maxBytes,
      PeProductionSemanticBatchOwner* semanticOwner, Preparation& preparation) noexcept;
  template <typename Preparation>
  HRESULT appendSemanticRecordPrepared(
      std::uint32_t type, std::size_t bytes, PeProductionSemanticBatchOwner* semanticOwner,
      Preparation& preparation,
      const dxmt9::d3d9::pe::RecorderLockCapability* heldAccess = nullptr);
  HRESULT retryPendingSemanticChunk();
  HRESULT appendSemanticRecordBoundary(std::uint32_t type, std::size_t bytes,
                                       std::uint64_t sourceOrdinal);

  bool clearPeStateTracking();

  bool hasPendingHotState() const;

  void clearPendingHotState();
  void resetUpBindingsLocked(bool indexed) noexcept;

  bool shadowedRenderStateEquals(DWORD state, DWORD value) const;

  bool shadowedStreamSourceEquals(UINT stream, IDirect3DVertexBuffer9* buffer, UINT offset,
                                  UINT stride) const {
    return stream < 16 && streamSrc_[stream] == buffer &&
           recorderState_.peBindingView.streams[stream].offset == offset &&
           recorderState_.peBindingView.streams[stream].stride == stride;
  }

  dxmt9::d3d9::pe::PeRtExplicitMask currentRtExplicitMask() const;

  dxmt9::d3d9::pe::PeChunkContext currentChunkContext() const;

  // Value-owned sparse producer shared by ordinary draws, oversized batches,
  // SWVP overrides.
  bool buildSparseStateForRecord(const dxmt9::d3d9::pe::PeDrawParams& params,
                                 bool inlineConstDelta = false);
  bool buildSparseStatePlanForRecord(const dxmt9::d3d9::pe::RecorderLockCapability& access,
                                     const dxmt9::d3d9::pe::PeDrawParams& params,
                                     bool inlineConstDelta = false);
  static std::optional<UINT> checkedPrimitiveVertexCountOpt(D3DPRIMITIVETYPE type,
                                                            UINT primitiveCount) noexcept {
    return dxmt9::d3d9::generated::checkedPrimitiveVertexCount(static_cast<std::uint32_t>(type),
                                                               primitiveCount);
  }

  static bool checkedByteCount(UINT count, UINT stride, std::uint32_t& bytes);
  static bool checkedByteCount(std::optional<UINT> count, UINT stride, std::uint32_t& bytes);

  struct SoftwareFfpDrawData {
    std::vector<std::uint8_t> vertices;
    DWORD fvf = 0;
    UINT stride = 0;
    UINT primitiveCount = 0;
    D3DPRIMITIVETYPE primitiveType = D3DPT_POINTLIST;
    bool bypassVertexShader = false;
  };

  enum : std::uint32_t {
    kSwvpClipOutsideEye = 1u << 0,
    kSwvpClipOutsideLeft = 1u << 1,
    kSwvpClipOutsideRight = 1u << 2,
    kSwvpClipOutsideTop = 1u << 3,
    kSwvpClipOutsideBottom = 1u << 4,
    kSwvpClipOutsideNear = 1u << 5,
    kSwvpClipOutsideFar = 1u << 6,
    kSwvpClipOutsideUserPlane0 = 1u << 7,
    kSwvpClipOutsideAll = kSwvpClipOutsideEye | kSwvpClipOutsideLeft | kSwvpClipOutsideRight |
        kSwvpClipOutsideTop | kSwvpClipOutsideBottom | kSwvpClipOutsideNear | kSwvpClipOutsideFar |
        (0x3fu << 7),
  };

  std::uint32_t transformedSwvpVertexClipFlags(const std::vector<std::uint8_t>& vertices,
                                               UINT stride, UINT index) const;

  static HRESULT appendTransformedSwvpVertex(const std::vector<std::uint8_t>& source, UINT stride,
                                             UINT index, std::vector<std::uint8_t>& out);

  struct SwvpClippedVertex {
    std::vector<std::uint8_t> bytes;
  };

  static HRESULT copyTransformedSwvpVertex(const std::vector<std::uint8_t>& source, UINT stride,
                                           UINT index, SwvpClippedVertex& out);

  static float swvpReadFloat(const std::vector<std::uint8_t>& bytes, UINT offset);

  static void swvpWriteFloat(std::vector<std::uint8_t>& bytes, UINT offset, float value);

  static DWORD swvpReadDword(const std::vector<std::uint8_t>& bytes, UINT offset);

  static void swvpWriteDword(std::vector<std::uint8_t>& bytes, UINT offset, DWORD value);

  static DWORD interpolateD3dColor(DWORD a, DWORD b, float t);

  static SwvpClippedVertex interpolateTransformedSwvpVertex(const SwvpClippedVertex& a,
                                                            const SwvpClippedVertex& b, DWORD fvf,
                                                            UINT stride, float t);

  std::vector<std::uint32_t> transformedSwvpActiveClipPlanes() const;

  float transformedSwvpVertexPlaneDistance(const SwvpClippedVertex& vertex,
                                           std::uint32_t planeFlag) const;

  HRESULT clipTransformedSwvpTriangle(DWORD fvf, UINT stride, const SwvpClippedVertex& a,
                                      const SwvpClippedVertex& b, const SwvpClippedVertex& c,
                                      std::vector<std::uint8_t>& out, UINT& primitiveCount) const;

  HRESULT clipTransformedSwvpLine(DWORD fvf, UINT stride, const SwvpClippedVertex& a,
                                  const SwvpClippedVertex& b, std::vector<std::uint8_t>& out,
                                  UINT& primitiveCount) const;

  static DWORD processFfpDeclarationOutputFvf(const FvfProcessLayout& srcLayout, bool lighting,
                                              bool specularLighting, bool allowBlendAttributes);

  HRESULT describeSoftwareFfpDrawTarget(DWORD& outputFvf, FvfProcessLayout& srcLayout,
                                        FvfProcessLayout& dstLayout);

  static DWORD processProgrammableOutputFvf(const ProcessShaderIo& shaderIo);

  static bool processLayoutUsesOnlyStream0(const FvfProcessLayout& layout);

  static bool softwareDrawCanConcatenateInstances(D3DPRIMITIVETYPE type);

  static bool softwareDrawCanExpandInstances(D3DPRIMITIVETYPE type);

  static D3DPRIMITIVETYPE softwareDrawExpandedPrimitiveType(D3DPRIMITIVETYPE type);

  static HRESULT appendSoftwarePrimitiveVertices(const std::vector<std::uint8_t>& source,
                                                 UINT stride, D3DPRIMITIVETYPE type,
                                                 UINT primitiveCount,
                                                 std::vector<std::uint8_t>& out);

  HRESULT filterSoftwareDrawOutsideClipPrimitives(SoftwareFfpDrawData& draw);

  static HRESULT readSoftwareIndexValue(const std::vector<std::uint8_t>& indices,
                                        D3DFORMAT indexFormat, UINT ordinal, DWORD& out);

  static HRESULT appendSoftwareIndex32(std::vector<std::uint8_t>& indices, DWORD index);

  HRESULT filterSoftwareIndexedDrawOutsideClipPrimitives(SoftwareFfpDrawData& draw,
                                                         std::vector<std::uint8_t>& indices,
                                                         D3DFORMAT& indexFormat);

  UINT softwareDrawInstanceCount() const;

  HRESULT applySoftwareInstanceStreamOffsets(UINT instance);

  // SWVP draw preparation owns all candidate vectors until the public draw
  // has accepted the candidate. Keep the temporary UP stream override and
  // instancing offsets reversible even when vector growth throws.
  template <typename Prepare>
  __attribute__((noinline)) HRESULT prepareSoftwareDrawCandidate(Prepare&& prepare) noexcept;

  HRESULT describeSoftwareProgrammableDrawTarget(DWORD& outputFvf, FvfProcessLayout& srcLayout,
                                                 FvfProcessLayout& dstLayout);

  HRESULT readTransformedVertexBuffer(IDirect3DVertexBuffer9* dstBuffer, UINT bytes,
                                      SoftwareFfpDrawData& out, DWORD outputFvf, UINT outputStride);

  HRESULT trySoftwareProgrammableTransformBoundVertices(UINT startVertex, UINT vertexCount,
                                                        SoftwareFfpDrawData& out);

  HRESULT trySoftwareFfpTransformBoundVertices(UINT startVertex, UINT vertexCount,
                                               SoftwareFfpDrawData& out);

  HRESULT trySoftwareFfpDrawPrimitive(D3DPRIMITIVETYPE type, UINT startVertex, UINT primitiveCount,
                                      SoftwareFfpDrawData& out);

  HRESULT trySoftwareProgrammableDrawPrimitive(D3DPRIMITIVETYPE type, UINT startVertex,
                                               UINT primitiveCount, SoftwareFfpDrawData& out);

  HRESULT readSoftwareFfpAdjustedIndices(UINT startIndex, UINT indexCount, UINT minVertex,
                                         UINT numVertices, std::vector<std::uint8_t>& out,
                                         D3DFORMAT& indexFormat);

  static HRESULT appendSoftwareIndicesWithBase32(const std::vector<std::uint8_t>& source,
                                                 D3DFORMAT sourceFormat, UINT indexCount,
                                                 UINT baseVertex, std::vector<std::uint8_t>& out);

  static HRESULT appendSoftwarePrimitiveIndicesWithBase32(const std::vector<std::uint8_t>& source,
                                                          D3DFORMAT sourceFormat,
                                                          D3DPRIMITIVETYPE type,
                                                          UINT primitiveCount, UINT baseVertex,
                                                          std::vector<std::uint8_t>& out);

  HRESULT trySoftwareFfpDrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT baseVertex, UINT minVertex,
                                             UINT numVertices, UINT startIndex, UINT primitiveCount,
                                             SoftwareFfpDrawData& out,
                                             std::vector<std::uint8_t>& indices,
                                             D3DFORMAT& indexFormat);

  HRESULT trySoftwareProgrammableDrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT baseVertex,
                                                      UINT minVertex, UINT numVertices,
                                                      UINT startIndex, UINT primitiveCount,
                                                      SoftwareFfpDrawData& out,
                                                      std::vector<std::uint8_t>& indices,
                                                      D3DFORMAT& indexFormat);

  HRESULT trySoftwareFfpDrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT primitiveCount,
                                        const void* data, UINT stride, SoftwareFfpDrawData& out);

  HRESULT trySoftwareProgrammableDrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT primitiveCount,
                                                 const void* data, UINT stride,
                                                 SoftwareFfpDrawData& out);

  HRESULT trySoftwareFfpDrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minVertex,
                                               UINT numVertices, UINT primitiveCount,
                                               const void* vertexData, UINT stride,
                                               SoftwareFfpDrawData& out);

  HRESULT trySoftwareProgrammableDrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minVertex,
                                                        UINT numVertices, UINT primitiveCount,
                                                        const void* vertexData, UINT stride,
                                                        SoftwareFfpDrawData& out);

  HRESULT commitPendingCommandChunk(
      PeRecorderFlushReason commitReason, const D9CCommandChunk& chunk,
      const PeCommandChunkCommitInfo& info,
      dxmt9::d3d9::pe::RecorderCommitPhase* settledPhase = nullptr,
      std::uint32_t sharedCommandSlotIndex = D9C_SHARED_QUERY_INVALID_SLOT);

  HRESULT flushPendingCommandChunk(
      PeRecorderFlushReason reason,
      PeRecorderFlushDisposition disposition = PeRecorderFlushDisposition::Submit);
  HRESULT submitDeferredOcclusionLocked() noexcept;
  // Transformed software draws enter the UP writers directly. All draw
  // paths must cut before consuming the next draw's constants and state.
  [[nodiscard]] HRESULT prepareQuerySubmissionForDrawLocked() noexcept {
    if (__builtin_expect(
            semanticRecorderState_ && semanticRecorderState_->occlusionHintBudget.readyForDraw(),
            0)) {
      return submitDeferredOcclusionLocked();
    }
    return S_OK;
  }

  // Append envelope. Owns the recorder mutex, the negotiation gate, the
  // CapacityPre and CapacityPost flushes, and every append telemetry site.
  //
  // `sizeHint` feeds the capacity precheck and therefore decides where
  // chunks are cut. These values retain the established production cadence;
  // changing them shifts chunk boundaries, which no per-record test observes.
  //
  // Chunk seal cadence is a behavioural contract, not a size. appendRecord's
  // sizeHint is what the capacity precheck compares against, so changing it
  // moves where chunks seal and therefore which draws share a chunk. These are
  // frozen historical record-size estimates, preserved verbatim so cadence
  // stays bit-identical across the ownership migration.
  //
  // Frozen deliberately. Their former sizeof() origin is no longer part of
  // the production route: the number is the cadence contract now. Every
  // sparse record is smaller than its estimate, so the estimate remains in
  // the safe direction (seal earlier, never overrun a chunk).
  //
  // Worth revisiting, but NOT here: using true sparse sizes would seal chunks
  // far less often, which is a perf change
  // needing paired GT1/GT2 evidence, not a side effect of a deletion commit.
  static constexpr std::size_t kStableApplyStateCadenceBytes = 512u;
  static constexpr std::size_t kStableClearCadenceBytes = 32u;
  static constexpr std::size_t kStableColorFillCadenceBytes = 40u;
  static constexpr std::size_t kStableDrawIndexedPrimitiveCadenceBytes = 512u;
  static constexpr std::size_t kStableDrawIndexedPrimitiveUPCadenceBytes = 516u;
  static constexpr std::size_t kStableDrawPrimitiveCadenceBytes = 512u;
  static constexpr std::size_t kStableDrawPrimitiveUPCadenceBytes = 516u;
  static constexpr std::size_t kStablePresentCadenceBytes = 64u;
  static constexpr std::size_t kStableQueryIssueCadenceBytes = 24u;
  static constexpr std::size_t kStableReadbackCadenceBytes = 24u;
  static constexpr std::size_t kStableReszDepthResolveCadenceBytes = 24u;
  static constexpr std::size_t kStableSetConstCadenceBytes = 16u;
  static constexpr std::size_t kStableStretchRectCadenceBytes = 72u;
  static constexpr std::size_t kStableUpdateSurfaceCadenceBytes = 64u;
  static constexpr std::size_t kStableUpdateTextureCadenceBytes = 24u;

  template <typename Fn>
  bool withHeldRecorderCapability(Fn&& fn) noexcept {
    return PeRecorderGuard::withHeldCapability(
        recorderState_.recorderLockRequired, recorderState_.recorderOwnership,
        recorderState_.stateBlockTransaction.capabilityEpoch(), std::forward<Fn>(fn));
  }

  HRESULT appendRecord(uint32_t type, size_t sizeHint) {
    const size_t bytes = sizeHint;
    // F-REC-1.4: caller holds the single top-level synchronization boundary.
    // The common append boundary owns the fail-stop gate so child writers
    // such as Query::Issue cannot bypass the setter-specific checks. This
    // precedes negotiation, capacity accounting, and either flush edge;
    // Reset recovery does not append and remains able to clear poison.
    if (recorderState_.stateBlockTransaction.isPoisoned()) {
      clearSemanticRecordInput();
      return D3DERR_DEVICELOST;
    }
    if (!dev_ || bytes == 0u || bytes > 0xffffffffull) {
      clearSemanticRecordInput();
      return dev_ ? D3DERR_INVALIDCALL : D3DERR_NOTAVAILABLE;
    }
    auto* const semanticOwner = semanticBatchOwner();
    // The all-family owner is the sole production transaction. A missing
    // owner is a construction invariant failure; never fall back to a
    // second builder after semantic state may have been prepared.
    if (!semanticOwner) {
      clearSemanticRecordInput();
      return D3DERR_NOTAVAILABLE;
    }
    if (recorderState_.chunkTransaction.retryable() &&
        recorderState_.chunkTransaction.retryAtSeal()) {
      const HRESULT retryHr = retryPendingSemanticChunk();
      if (FAILED(retryHr)) {
        clearSemanticRecordInput();
        return retryHr;
      }
    }
    const HRESULT semanticHr = appendSemanticRecordBoundary(type, bytes, 0u);
    if (FAILED(semanticHr)) clearSemanticRecordInput();
    if (FAILED(semanticHr) && dxmt9PeRecorderChunkLogEnabled()) {
      dxmt9DeviceInfoLog(
          "pe_semantic_append_failed device=%p type=%u bytes=%zu "
          "hr=0x%08x records=%zu",
          this, type, bytes, static_cast<unsigned>(semanticHr), semanticOwner->size());
    }
    return semanticHr;
  }

  DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR DXMT9_PE_NV_NOINLINE_ATTR dxmt9::d3d9::pe::PeNvDrawFastOutcome
  tryAppendDrawInChunkFastNv(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                             std::uint32_t recordType,
                             const D9CCommandChunkWireDrawHeader& zeroDeltaHeader,
                             const dxmt9::d3d9::pe::PeDrawPayloads& upPayloads = {}) noexcept;
  HRESULT appendDrawRecordFast(dxmt9::d3d9::pe::PeSemanticProducerKind producer,
                               std::uint32_t recordType, std::size_t baseCadenceBytes,
                               const D9CCommandChunkWireDrawHeader& zeroDeltaHeader,
                               const dxmt9::d3d9::pe::PeDrawPayloads& upPayloads = {});

  // Non-indexed draw: fold or flush pending constants, then emit one sparse
  // canonical draw record through the appendRecord envelope.
  HRESULT appendDrawPrimitiveRecord(D3DPRIMITIVETYPE type, UINT startVertex, UINT count);

  HRESULT appendDrawIndexedPrimitiveRecord(D3DPRIMITIVETYPE type, INT baseVertex, UINT minVertex,
                                           UINT numVertices, UINT startIndex, UINT count);

  bool pendingChunkReferencesBuffer(const dxmt9::d3d9::pe::BufferRef& buffer) const;

  HRESULT appendDrawPrimitiveUPRecord(D3DPRIMITIVETYPE type, UINT count, const void* data,
                                      UINT stride);

  HRESULT appendDrawPrimitiveUPRecordWithFvf(D3DPRIMITIVETYPE type, UINT count, const void* data,
                                             UINT stride, bool overrideFvf, DWORD packetFvf,
                                             bool overrideVertexShaderNull = false);

  HRESULT appendDrawIndexedPrimitiveUPRecord(D3DPRIMITIVETYPE type, UINT minVertex,
                                             UINT numVertices, UINT count, const void* indexData,
                                             D3DFORMAT indexFormat, const void* vertexData,
                                             UINT stride);

  HRESULT appendDrawIndexedPrimitiveUPRecordWithFvf(D3DPRIMITIVETYPE type, UINT minVertex,
                                                    UINT numVertices, UINT count,
                                                    const void* indexData, D3DFORMAT indexFormat,
                                                    const void* vertexData, UINT stride,
                                                    bool overrideFvf, DWORD packetFvf,
                                                    bool overrideVertexShaderNull = false);

  HRESULT flushPeRecorder(
      PeRecorderFlushReason reason = PeRecorderFlushReason::Barrier,
      PeRecorderFlushDisposition disposition = PeRecorderFlushDisposition::Submit);

  // Variable-size const-array record append. The record is
  // header + (start, count) + count * elemSize bytes of payload.
  // Caller must supply the matching D9C_COMMAND_RECORD_SET_*_CONST_*
  // type tag; decoder will validate header.size against count*elemSize.
  HRESULT appendSetConstRecord(uint32_t recordType, UINT start, UINT count, const void* data,
                               std::size_t elemSize);

  // Recording is cold and width-independent. Keep its callback outside the
  // LiveApply template so width/observer specializations do not duplicate it.
  HRESULT recordConstStateWrite(ConstShadow& live,
                                StateBlockConstShadow PeStateBlockConstRecorded::* recordedMember,
                                std::uint32_t start, std::uint32_t count, const void* data,
                                std::size_t elemSize) noexcept {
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

  template <typename LiveApply>
  HRESULT __attribute__((always_inline)) applyConstStateWriteImpl(
      ConstShadow& live, StateBlockConstShadow PeStateBlockConstRecorded::* recordedMember,
      std::uint32_t start, std::uint32_t count, const void* data, std::size_t elemSize,
      LiveApply&& applyLive) noexcept {
    if (__builtin_expect(recorderState_.stateBlockTransaction.isIdle(), 1)) {
      if (__builtin_expect(count == 0u, 0)) return S_OK;
      std::forward<LiveApply>(applyLive)(live, start, count, data);
      return S_OK;
    }
    if (!recorderState_.stateBlockTransaction.writeAllowed()) {
      return D3DERR_DEVICELOST;
    }
    if (count == 0u) return S_OK;
    if (recorderState_.stateBlockTransaction.isRecording()) {
      return recordConstStateWrite(live, recordedMember, start, count, data, elemSize);
    }
    std::forward<LiveApply>(applyLive)(live, start, count, data);
    return S_OK;
  }

  template <std::size_t ElemSize>
  HRESULT applyConstStateWriteFixed(
      ConstShadow& live, StateBlockConstShadow PeStateBlockConstRecorded::* recordedMember,
      std::uint32_t start, std::uint32_t count, const void* data) noexcept {
    static_assert(ElemSize == 4u || ElemSize == 16u);
    return applyConstStateWriteImpl(live, recordedMember, start, count, data, ElemSize,
                                    [](ConstShadow& shadow, std::uint32_t applyStart,
                                       std::uint32_t applyCount, const void* applyData) noexcept {
                                      applyConstShadowLiveFixedWidth<ElemSize>(
                                          shadow, applyStart, applyCount, applyData);
                                    });
  }

  template <std::size_t ElemSize, std::uint32_t MaxRegisters>
  HRESULT __attribute__((always_inline)) applyConstStateWriteValidated(
      ConstShadow& live, StateBlockConstShadow PeStateBlockConstRecorded::* recordedMember,
      std::uint32_t start, std::uint32_t count, const void* data) noexcept {
    if (__builtin_expect(recorderState_.stateBlockTransaction.isIdle(), 1)) {
      const auto status =
          applyConstShadowLiveNonVolatile<ElemSize, MaxRegisters>(live, start, count, data);
      return __builtin_expect(status == ConstWriteNvStatus::Ok, 1) ? S_OK : D3DERR_INVALIDCALL;
    }
    if (recorderState_.stateBlockTransaction.isPoisoned()) return D3DERR_DEVICELOST;
    return ValidatedConstWrite<ElemSize>::template withCheckedRange<MaxRegisters>(
        start, count, data,
        [&](const auto& write) __attribute__((always_inline)) -> HRESULT {
          return applyConstStateWriteImpl(
              live, recordedMember, start, count, data, ElemSize,
              [&](ConstShadow& shadow, auto, auto, auto) noexcept { write.applyLive(shadow); });
        },
        [&]() __attribute__((always_inline)) -> HRESULT {
          return applyConstStateWriteFixed<ElemSize>(live, recordedMember, start, 0u, data);
        },
        []() noexcept -> HRESULT { return D3DERR_INVALIDCALL; });
  }

  // Emit one record covering the pending merged dirty range, then clear it.
  HRESULT flushConstShadow(ConstShadow& shadow, uint32_t recordType, std::size_t elemSize);

  // Drain all 6 const shadows. Called before each appended Draw record
  // and at chunk flush so the chunk's record stream replays
  // constants → draw in API order.
  HRESULT flushPendingConsts();

  // Phase 28: chunk-mode barrier flush. Replaces flushPendingHotState's
  // bridge-emit path with a chunk-record path that preserves the
  // "Set* never crosses PE/unix in default chunk mode" invariant.
  //
  // Drains pending consts (existing per-record stream) THEN, if hot
  // state is pending, packages the delta into a D9C_COMMAND_RECORD_
  // APPLY_STATE record + appends to the chunk + clears the pending
  // bits. Server importer dispatches APPLY_STATE via the same
  // canonical state replay that draw records use, so the server
  // shadow is updated before the upcoming barrier record runs.
  //
  // Caller still appends the actual barrier record afterwards;
  // chunk-commit flushes everything in the recorded order.
  HRESULT chunkBarrierFlush();

  // One APPLY_STATE record carrying exactly one category's batch. The
  // The stable cadence estimate preserves the established seal boundaries.
  // Flags stay 0: these are batches, never snapshots.
  template <typename Fill>
  HRESULT appendSingleCategoryApplyState(Fill fill);

  HRESULT drainOversizedPendingStateAsApplyStateRecords();

public:
  // KEY FUNCTION. QueryInterface is deliberately declaration-only and its
  // unchanged body is owned by d3d9_pe_device.cpp. It is the first
  // non-pure, non-inline virtual in declaration order, so the Itanium ABI
  // anchors this device's vtable -- and the out-of-line copies of its inline
  // COM surface -- in the hot owning TU. Keep AddRef/Release inline.
private:
  HRESULT FlushPeRecorderForChild() noexcept;

public:
  void LockRecorderForChild() noexcept;
  void UnlockRecorderForChild() noexcept;
  bool IsStateBlockRecorderPoisonedForChild() const noexcept;
  void DiscardPreparedStateBlockApplyForChild() noexcept;
  void PoisonStateBlockRecorderForChild() noexcept;
  HRESULT FlushPeRecorderForBufferHazardForChild(const dxmt9::d3d9::pe::BufferRef& buffer) noexcept;
  bool CanUseStagedDynamicUploadForChild(std::uint32_t size) noexcept;
  bool TryAcquireStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                       std::uint32_t dstOffset, std::uint32_t size, bool isDiscard,
                                       void** outPtr, std::uint32_t& outSrcOffset) noexcept;
  bool TryUploadStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                      std::uint32_t dstOffset, std::uint32_t size,
                                      const void* srcData, bool isDiscard) noexcept;
  HRESULT CommitStagedDynamicForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                      std::uint32_t dstOffset, std::uint32_t srcOffset,
                                      std::uint32_t size, bool isDiscard) noexcept;
  bool QueryDirectRingCommandSeqsForChild(std::uint64_t& outProducerSeq,
                                          std::uint64_t& outCompletedProducerSeq) noexcept;
  HRESULT CommitDirectSlabSwitchForChild(const dxmt9::d3d9::pe::BufferRef& buffer,
                                         std::uint32_t slabIndex) noexcept;
  HRESULT FlushStagedBufferUploadsIfPendingForChild() noexcept;
  HRESULT FlushPeRecorderForTextureHazardForChild(
      const dxmt9::d3d9::pe::TextureRef& texture) noexcept;
  HRESULT FlushPeRecorderForSurfaceHazardForChild(
      const dxmt9::d3d9::pe::SurfaceRef& surface,
      const dxmt9::d3d9::pe::TextureRef& ownerTexture) noexcept;
  bool TryAcquirePeTextureUmaUploadForChild(std::uint32_t byteSize, void** outPtr,
                                            std::uint32_t& outRingOffset) noexcept;
  HRESULT CommitPeTextureUmaUploadForChild(const dxmt9::d3d9::pe::TextureRef& texture,
                                           std::uint32_t subresource, std::uint32_t width,
                                           std::uint32_t height, std::uint32_t rowPitch,
                                           std::uint32_t ringOffset,
                                           std::uint32_t byteSize) noexcept;
  void AbortPeTextureUmaUploadForChild() noexcept;
  std::uint64_t CurrentSharedCommandProducerSeqForChild() const noexcept;
  std::uint64_t CompletedSharedCommandSeqForChild() const noexcept;
  bool IsStateBlockRecordingForChild() const noexcept;
  void InvalidateStateBlockShadowForChild() noexcept;
  void AddDefaultPoolResourceRefForChild() noexcept;
  void ReleaseDefaultPoolResourceRefForChild() noexcept;
  void ReleaseVidmemBytesForChild(std::uint64_t bytes) noexcept;
  void ReleaseUnixHandleDeferredForChild(std::uint32_t kind, void* ptr) noexcept;
  void drainAllDeferredUnixReleasesLocked() noexcept;
  bool IsChunkRecorderEnabledForChild() const noexcept;
  bool PendingChunkReferencesQueryForChild(const dxmt9::d3d9::pe::QueryRef& query) noexcept;
  const D9CSharedQueueProgress* SharedQueueProgressForChild() const noexcept;
  bool RequestSharedRingFlushForChild() noexcept;
  HRESULT TryHintOcclusionForChild(const dxmt9::d3d9::pe::QueryRef& query,
                                   std::uint32_t issueEpoch) noexcept;

  HRESULT AppendQueryIssueForChild(std::uint32_t flags, const dxmt9::d3d9::pe::QueryRef& query,
                                   bool occlusion) noexcept;

  // PE-shadow stateblock support.
  //
  // Initial snapshot mode (called from D3D9StateBlockImpl ctor inside
  // EndStateBlock, when `stateBlockTransformRecorded` is still populated):
  // copy the recorded transform set into `out.transforms` to fix the
  // *tracked keys* — those will be the only transforms the stateblock
  // replays on Apply. Keys touched only by MultiplyTransform are absent
  // from this table (wined3d quirk), so they will not be captured or
  // replayed. Shader constants and the bound vdecl are captured from the
  // matching fixed recorded set.
  //
  // Refresh mode (called from D3D9StateBlockImpl::Capture, post-End,
  // when `stateBlockTransformRecorded` is empty): re-read the value of
  // each already-tracked key from the live `transformShadow`. The set
  // of tracked keys is FIXED at End; mid-game Captures only refresh
  // values, never add keys. Shader constants and the vdecl likewise refresh
  // only keys already tracked by the stateblock.
  HRESULT CaptureStateBlockShadowForChild(D3D9StateBlockShadow& out,
                                          StateBlockCaptureDisposition disposition) noexcept;

  D3D9DeviceImpl(D9CDevice* dev, IDirect3D9Ex* factory, UINT adapter, D3DDEVTYPE deviceType,
                 DWORD behaviorFlags, HWND window, bool extended, DWORD implicitSwapchainFlags);
  void takeImplicitWsiBinding(D3D9PeWsiBinding& binding) noexcept;
  void setDeferredWsiState(HWND targetHwnd, bool deferred, bool windowed) noexcept {
    if (targetHwnd && implicitWsiBinding_.hwnd == 0u) {
      implicitWsiBinding_.hwnd =
          static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(targetHwnd));
    }
    deferredWsiPending_ = deferred;
    windowedShadow_ = windowed;
  }
  bool commandChunkReady() const noexcept;

  D3D9PeStateBlockContext* stateBlockContext() noexcept;
  D3D9PeBufferContext* bufferContext() noexcept;
  D3D9PeSurfaceTextureContext* surfaceTextureContext() noexcept;
  D3D9PeQueryContext* queryContext() noexcept;
  D3D9PePresentationContext* presentationContext() noexcept;
  D3D9PeShaderDeclarationContext* shaderDeclarationContext() noexcept;

  // Debug-only companion to recorderState_.recorderLockRequired: when the recorder lock
  // is being skipped (the app did not pass D3DCREATE_MULTITHREADED and
  // DXMT9_PE_FORCE_RECORDER_LOCK is not set), assert that the calling
  // thread is the thread that created this device. A real cross-thread
  // call here is app UB per the D3D9 contract; catch it loudly in debug
  // builds instead of racing the unlocked recorder state. Compiles out
  // under NDEBUG (release), same as every other DXMT9_ASSERT.
  //
  // R-BACK-43.5 shape (c): `recorderState_.recorderLockRequired` is the lock witness —
  // when it is set, recorderState_.recorderMutex (not thread confinement) is what makes
  // the recorder safe, so any thread may proceed.
  void assertRecorderThreadConfined() const noexcept {
    DXMT9_ASSERT_OWNED_BY_OR_LOCKED(recorderState_.recorderOwnership,
                                    recorderState_.recorderLockRequired);
  }

  void logCommandStats() const noexcept;
  void resetCursorState() noexcept;
  ~D3D9DeviceImpl();

  /* ── IUnknown ── */

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const ULONG r = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (!r) {
      // D3D9DeviceStImpl overrides Release() with its own `delete this;` and adds
      // no data members; reaching this body implies dynamic type D3D9DeviceImpl.
      this->D3D9DeviceImpl::~D3D9DeviceImpl();
      ::operator delete(this);
    }
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override;

  /* ── device info ── */

  HRESULT STDMETHODCALLTYPE TestCooperativeLevel() noexcept override;
  UINT STDMETHODCALLTYPE GetAvailableTextureMem() noexcept override;
  HRESULT STDMETHODCALLTYPE EvictManagedResources() noexcept override;

  HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** ppD3D) noexcept override;

  HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* pCaps) noexcept override;

  HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT sc, D3DDISPLAYMODE* pMode) noexcept override;

  HRESULT STDMETHODCALLTYPE
  GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* pParams) noexcept override;

  /* ── cursor (stubs) ── */
  HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT x, UINT y,
                                                IDirect3DSurface9* surface) noexcept override;
  void STDMETHODCALLTYPE SetCursorPosition(int x, int y, DWORD flags) noexcept override;
  BOOL STDMETHODCALLTYPE ShowCursor(BOOL show) noexcept override;

  /* ── swap chains ── */

  HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pPP,
                                                      IDirect3DSwapChain9** ppSC) noexcept override;

  HRESULT STDMETHODCALLTYPE GetSwapChain(UINT index, IDirect3DSwapChain9** ppSC) noexcept override;

  UINT STDMETHODCALLTYPE GetNumberOfSwapChains() noexcept override;

  HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pPP) noexcept override;

  HRESULT presentRecordedChunkLocked(const RECT* src, const RECT* dst, HWND wnd,
                                     const RGNDATA* dirty, DWORD flags,
                                     IDirect3DSurface9* explicitSource = nullptr) noexcept {
    if (deviceNotReset_) {
      return D3DERR_DEVICELOST;
    }
    const HWND activeFocusHwnd =
        implicitWsiBinding_.hwnd
            ? reinterpret_cast<HWND>(static_cast<std::uintptr_t>(implicitWsiBinding_.hwnd))
            : creationWindow_;
    if (deferredWsiPending_) {
      const HWND targetHwnd = activeFocusHwnd ? activeFocusHwnd : wnd;
      D3D9PeWsiBinding candidate = dxmt9PeAcquireWsiBinding(targetHwnd);
      if (!dxmt9::wsi::validAdoptionCandidate(candidate) ||
          FAILED(dxmt9PeAdoptDeviceWsiBinding(dev_, candidate))) {
        dxmt9PeReleaseWsiBindingAfterQuiescence(candidate);
        return D3DERR_NOTAVAILABLE;
      }
      implicitWsiBinding_ = std::move(candidate);
      deferredWsiPending_ = false;
    }
    const auto& rtCfg = dxmt9::util::runtimeConfig();
    if ((rtCfg.handleAltTab || rtCfg.deviceLossOnFocusLoss) && !windowedShadow_ &&
        activeFocusHwnd) {
      HWND fg = GetForegroundWindow();
      if (IsIconic(activeFocusHwnd) ||
          (fg != nullptr && fg != activeFocusHwnd && !IsChild(activeFocusHwnd, fg))) {
        if (!extended_ && rtCfg.deviceLossOnFocusLoss) {
          deviceNotReset_ = true;
          return D3DERR_DEVICELOST;
        }
        return extended_ ? S_PRESENT_OCCLUDED : S_OK;
      }
    }
    dxmt9DeviceDebugLog("device_present device=%p wnd=%p src=%s dst=%s dirty=%p flags=0x%x", this,
                        wnd, src ? "<custom>" : "<full>", dst ? "<custom>" : "<full>", dirty,
                        static_cast<unsigned>(flags));
    D9CRect cs{}, cd{};
    if (src) cs = toR(*src);
    if (dst) cd = toR(*dst);
    if (!dev_) {
      const HRESULT flushHr = flushPeRecorder(PeRecorderFlushReason::Present);
      if (FAILED(flushHr)) return flushHr;
      return hr32(dxmt9c_device_present(dev_, src ? &cs : nullptr, dst ? &cd : nullptr,
                                        (uint64_t)(uintptr_t)wnd, dirty, flags));
    }
    const HRESULT barrierHr = chunkBarrierFlush();
    if (FAILED(barrierHr)) {
      return barrierHr;
    }
    IDirect3DSurface9* presentSource = nullptr;
    D3D9PeValidatedSurface validatedPresentSource{};
    if (explicitSource) {
      presentSource = explicitSource;
      presentSource->AddRef();
      const HRESULT presentValidationHr = D3D9PeValidateSurface(
          presentSource, static_cast<IDirect3DDevice9*>(this), &validatedPresentSource);
      if (FAILED(presentValidationHr) || !validatedPresentSource.wire().valid()) {
        presentSource->Release();
        return D3DERR_INVALIDCALL;
      }
    } else if (cachedPresentSource0_.publicIdentity() && cachedPresentSource0_.wire().valid()) {
      presentSource = cachedPresentSource0_.publicIdentity();
      presentSource->AddRef();
      validatedPresentSource = cachedPresentSource0_;
    } else {
      const HRESULT presentSourceHr =
          GetBackBuffer(0u, 0u, D3DBACKBUFFER_TYPE_MONO, &presentSource);
      if (FAILED(presentSourceHr) || !presentSource) {
        return FAILED(presentSourceHr) ? presentSourceHr : D3DERR_INVALIDCALL;
      }
      const HRESULT presentValidationHr = D3D9PeValidateSurface(
          presentSource, static_cast<IDirect3DDevice9*>(this), &validatedPresentSource);
      if (FAILED(presentValidationHr) || !validatedPresentSource.wire().valid()) {
        presentSource->Release();
        return D3DERR_INVALIDCALL;
      }
      cachedPresentSource0_ = validatedPresentSource;
    }
    const auto presentSourceWire = validatedPresentSource.wire();
    const dxmt9::d3d9::pe::PePresentBatch presentBatch{
        .command = D9CCommandChunkWirePresent{.hwnd = (uint64_t)(uintptr_t)wnd,
                                              .flags = flags,
                                              .hasSrc = src ? 1u : 0u,
                                              .hasDst = dst ? 1u : 0u,
                                              .sourceHandleIndex = 0u,
                                              .src = src ? cs : D9CRect{},
                                              .dst = dst ? cd : D9CRect{}},
        .source = presentSourceWire,
    };
    armSemanticRecord(dxmt9::d3d9::pe::PeSemanticProducerKind::Present, D9C_COMMAND_RECORD_PRESENT,
                      dxmt9::d3d9::pe::PeSemanticRecordInput{.present = presentBatch.command,
                                                             .surface0 = presentBatch.source});
    const HRESULT appendHr = appendRecord(D9C_COMMAND_RECORD_PRESENT, kStablePresentCadenceBytes);
    presentSource->Release();
    if (FAILED(appendHr)) {
      return appendHr;
    }
    const HRESULT flushHr = flushPendingCommandChunk(PeRecorderFlushReason::Present);
    if (SUCCEEDED(flushHr) && !explicitSource) {
      recordPrimaryPresentStats();
    }
    return flushHr;
  }

  HRESULT STDMETHODCALLTYPE Present(const RECT* src, const RECT* dst, HWND wnd,
                                    const RGNDATA* dirty) noexcept override {
    assertRecorderThreadConfined();
    PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
    return presentRecordedChunkLocked(src, dst, wnd, dirty, 0u);
  }

  HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT sc, UINT idx, D3DBACKBUFFER_TYPE type,
                                          IDirect3DSurface9** ppS) noexcept override;

  HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT swapChain, D3DRASTER_STATUS* p) noexcept override;
  HRESULT STDMETHODCALLTYPE SetDialogBoxMode(BOOL enableDialogs) noexcept override;
  // SetGammaRamp / GetGammaRamp — G2-B PE shadow + Option A unix push.
  // D3D9 returns void; Wine wined3d ignores unknown flag bits ("FIXME:
  // Ignoring flags") so we accept any flags value as opaque. iSwapChain
  // is unused for the shadow since there is no error channel on the
  // void-return D3D9 contract — the per-output forwarding in wined3d
  // is observationally invisible to the caller. SetGammaRamp also
  // pushes the payload through the D9C bridge to core::Device so the
  // unix-side Presenter can apply it on the next Present without a
  // second ABI roundtrip per frame.
  void STDMETHODCALLTYPE SetGammaRamp(UINT swapChain, DWORD flags,
                                      const D3DGAMMARAMP* ramp) noexcept override;
  void STDMETHODCALLTYPE GetGammaRamp(UINT swapChain, D3DGAMMARAMP* p) noexcept override;

  /* ── resource creation ── */

  HRESULT STDMETHODCALLTYPE CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt,
                                          D3DPOOL pool, IDirect3DTexture9** ppTex,
                                          HANDLE* psh) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT w, UINT h, UINT d, UINT levels, DWORD usage,
                                                D3DFORMAT fmt, D3DPOOL pool,
                                                IDirect3DVolumeTexture9** ppTex,
                                                HANDLE* psh) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT size, UINT levels, DWORD usage, D3DFORMAT fmt,
                                              D3DPOOL pool, IDirect3DCubeTexture9** ppTex,
                                              HANDLE* psh) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool,
                                               IDirect3DVertexBuffer9** ppBuf,
                                               HANDLE* psh) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                              IDirect3DIndexBuffer9** ppBuf,
                                              HANDLE* psh) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt,
                                               D3DMULTISAMPLE_TYPE ms, DWORD msQual, BOOL lockable,
                                               IDirect3DSurface9** ppS,
                                               HANDLE* psh) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt,
                                                      D3DMULTISAMPLE_TYPE ms, DWORD msQual,
                                                      BOOL discard, IDirect3DSurface9** ppS,
                                                      HANDLE* psh) noexcept override;

  HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* src, const RECT* srcRect,
                                          IDirect3DSurface9* dst,
                                          const POINT* dstPt) noexcept override;

  HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* src,
                                          IDirect3DBaseTexture9* dst) noexcept override;

  HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* rt,
                                                IDirect3DSurface9* dst) noexcept override;

  HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT sc,
                                               IDirect3DSurface9* surface) noexcept override;

  HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* src, const RECT* srcRect,
                                        IDirect3DSurface9* dst, const RECT* dstRect,
                                        D3DTEXTUREFILTERTYPE filter) noexcept override;

  HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* pSurf, const RECT* pRect,
                                      D3DCOLOR color) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool,
                                                        IDirect3DSurface9** ppS,
                                                        HANDLE* psh) noexcept override;

  /* ── render targets ── */

  HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD idx, IDirect3DSurface9* pSurf) noexcept override;

  HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD idx, IDirect3DSurface9** ppS) noexcept override;

  HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* pSurf) noexcept override;

  HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** ppS) noexcept override;

  /* ── scene ── */
  HRESULT STDMETHODCALLTYPE BeginScene() noexcept override;
  HRESULT STDMETHODCALLTYPE EndScene() noexcept override;

  HRESULT STDMETHODCALLTYPE Clear(DWORD count, const D3DRECT* pRects, DWORD flags, D3DCOLOR color,
                                  float z, DWORD stencil) noexcept override;

  /* ── transforms ── */
  HRESULT setTransformNormalized(D3DTRANSFORMSTATETYPE state, const D9CMatrix& wireM,
                                 dxmt9::d3d9::pe::WriteOrigin origin) noexcept;

  HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state,
                                         const D3DMATRIX* pM) noexcept override;
  HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE state,
                                         D3DMATRIX* pM) noexcept override;
  HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE state,
                                              const D3DMATRIX* pM) noexcept override;

  /* ── viewport / scissor ── */
  HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* pVP) noexcept override;
  HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* pVP) noexcept override;
  HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT* pR) noexcept override;
  HRESULT STDMETHODCALLTYPE GetScissorRect(RECT* pR) noexcept override;

  /* ── material / lights ── */
  HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9* pM) noexcept override;
  HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* pM) noexcept override;
  HRESULT STDMETHODCALLTYPE SetLight(DWORD idx, const D3DLIGHT9* pL) noexcept override;
  HRESULT STDMETHODCALLTYPE GetLight(DWORD idx, D3DLIGHT9* pL) noexcept override;
  HRESULT STDMETHODCALLTYPE LightEnable(DWORD idx, BOOL en) noexcept override;
  HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD idx, BOOL* pEn) noexcept override;

  /* ── clip planes ── */
  HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD idx, const float* pPlane) noexcept override;
  HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD idx, float* pPlane) noexcept override;
  HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9* p) noexcept override;
  HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* p) noexcept override;

  HRESULT requestReszDepthResolve() noexcept;

  // Wine's AUTOGEN contract is a small recorder-thread-confined state
  // machine: rendering/clearing a texture-backed RT marks its hidden mip
  // pyramid dirty; the next draw that samples it first drains earlier
  // replay, generates the pyramid, and only then records the draw.
  HRESULT generateBoundAutogenMipmaps() noexcept;
  void markBoundRenderTargetsAutogenDirty() noexcept;
  HRESULT ensureBoundAutogenMipmapsGenerated() noexcept {
    if (boundAutogenTextureSlots_.mask() == 0u) return S_OK;
    return generateBoundAutogenMipmaps();
  }
  void markBoundRenderTargetsAutogenDirtyIfNeeded() noexcept {
    if (boundAutogenRtMask_ != 0u) {
      markBoundRenderTargetsAutogenDirty();
    }
  }
  void updateBoundAutogenRtSlot(std::uint32_t slot, IDirect3DSurface9* surface) noexcept {
    if (slot >= 4u) return;
    const auto bit = static_cast<std::uint8_t>(1u << slot);
    if (surface && D3D9PeSurfaceHasAutogenTexture(surface)) {
      boundAutogenRtMask_ |= bit;
    } else {
      boundAutogenRtMask_ &= static_cast<std::uint8_t>(~bit);
    }
  }

  /* ── render states ── */
  HRESULT setRenderStateCore(D3DRENDERSTATETYPE state, DWORD value) noexcept;

  HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE state, DWORD value) noexcept override;
  HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE state,
                                           DWORD* pValue) noexcept override;

  /* ── state blocks ── */
  HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type,
                                             IDirect3DStateBlock9** ppSB) noexcept override;
  HRESULT STDMETHODCALLTYPE BeginStateBlock() noexcept override;
  HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** ppSB) noexcept override;

  /* ── texture stage / sampler states ── */
  // Wine d3d9 texture-stage-state input validation. Tested by
  // test_texture_stage_states (line ~1535): the stage must be within
  // [0..MaxTextureBlendStages-1] and the type id must be a defined
  // D3DTSS_*. dxmt9 reports MaxTextureBlendStages=8.
  static constexpr DWORD kFragmentBlendStageCount = 8;
  static bool isValidTextureStageStateType(D3DTEXTURESTAGESTATETYPE type) noexcept;
  HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type,
                                                 DWORD value) noexcept override;
  HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type,
                                                 DWORD* pValue) noexcept override;
  HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type,
                                            DWORD value) noexcept override;
  HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type,
                                            DWORD* pValue) noexcept override;
  HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* pPasses) noexcept override;

  /* ── palette — PE shadow plus P8/A8P8 backend expansion
     *    (test_set_palette_roundtrip, test_palette_alpha_caps_policy,
     *     test_palette_current_entry_isolation, dxmt9-core-device-com-spec).
     *     P8 resources keep index data PE/C-side and re-expand through
     *     the active palette into the backend A8R8G8B8 backing texture.
     * ─────────────────────────────────────────────────────────────── */
  HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT palette,
                                              const PALETTEENTRY* entries) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT palette, PALETTEENTRY* out) noexcept override;
  HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT palette) noexcept override;
  HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* p) noexcept override;

  /* ── soft VP / NPatches ── */
  HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL enable) noexcept override;
  BOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() noexcept override;
  HRESULT STDMETHODCALLTYPE SetNPatchMode(float segments) noexcept override;
  float STDMETHODCALLTYPE GetNPatchMode() noexcept override;

  /* ── textures ── */
  // Wine d3d9 texture-stage validation (test_limits: "There are 16
  // pixel samplers. We should be able to access all of them" —
  // SetTexture/SetSamplerState succeed for stages 0..15 regardless of
  // caps.MaxSimultaneousTextures, which only describes the FFP blend
  // stage count). Valid stages are the ps_2_0+ fragment sampler range
  // [0..15] plus the vertex texture sampler range
  // D3DVERTEXTEXTURESAMPLER0..D3DVERTEXTEXTURESAMPLER3. A former
  // guard capped this at 8 citing a nonexistent test_get_set_texture
  // assertion; that dropped s8+ bindings (3DMark05 GT3 binds the
  // water reflection at stage 8) and the translator's unbound-texture
  // fallback then sampled constant black.
  static constexpr DWORD kFragmentTextureStageCount = kPeFragmentSamplerSlots;
  static bool fragmentTextureStageSlot(DWORD stage, uint32_t& slot) noexcept;
  HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture9* pTex) noexcept override;
  HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage,
                                       IDirect3DBaseTexture9** ppTex) noexcept override;

  /* ── FVF / vertex declaration ── */
  /// Resolve (and cache) the implicit IDirect3DVertexDeclaration9 for an
  /// FVF. The cache owns one ref per entry; this function does NOT add a
  /// new reference for the caller. All allocation/backend/wrapper failures
  /// are translated to HRESULT so noexcept COM entries cannot terminate.
  HRESULT resolveImplicitDeclForFvf(DWORD fvf, IDirect3DVertexDeclaration9** out) noexcept;

  HRESULT EnsureStateBlockApplyCapacityForChild(const D3D9StateBlockShadow& shadow) noexcept;

  HRESULT PrepareStateBlockApplyForChild(const D3D9StateBlockShadow& shadow) noexcept;

  HRESULT CommitStateBlockApplyForChild(const D3D9StateBlockShadow& shadow,
                                        StateBlockCaptureDisposition disposition) noexcept;

  HRESULT STDMETHODCALLTYPE SetFVF(DWORD fvf) noexcept override;
  HRESULT STDMETHODCALLTYPE GetFVF(DWORD* pFVF) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(
      const D3DVERTEXELEMENT9* pElems, IDirect3DVertexDeclaration9** ppVD) noexcept override;
  HRESULT STDMETHODCALLTYPE
  SetVertexDeclaration(IDirect3DVertexDeclaration9* pVD) noexcept override;
  HRESULT STDMETHODCALLTYPE
  GetVertexDeclaration(IDirect3DVertexDeclaration9** ppVD) noexcept override;

  /* ── vertex shaders ── */
  HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD* pFn,
                                               IDirect3DVertexShader9** ppVS) noexcept override;
  HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* pVS) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** ppVS) noexcept override;
  /* Constant register-file caps. The Wine constant-roundtrip tests use
     * D3DCAPS9::MaxVertexShaderConst as the F-register cap (256 for the
     * sm3-class caps we report); I/B are fixed at 16 across all real
     * D3D9 hardware. */
  static constexpr UINT kVsConstFMax = 256;
  static constexpr UINT kVsConstIMax = 16;
  static constexpr UINT kVsConstBMax = 16;
  static constexpr UINT kPsConstFMax = 224;
  static constexpr UINT kPsConstIMax = 16;
  static constexpr UINT kPsConstBMax = 16;

  /// Common range-validity check. count==0 short-circuits to S_OK (a
  /// documented no-op); pData==NULL with count>0 fails INVALIDCALL.
  /// Overflow-safe.
  [[nodiscard]] static HRESULT validateConstRange(UINT start, UINT count, const void* pData,
                                                  UINT maxRegisters);

  /// Read a contiguous range out of a PE const shadow.
  /// If the shadow has not been grown to cover [start, start+count),
  /// the missing tail is zero-filled (matching the post-Reset default
  /// register state).
  static void readConstShadow(const ConstShadow& shadow, UINT start, void* pData, UINT count,
                              std::size_t elemSize);

  HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT start, const float* pData,
                                                     UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT start, float* pData,
                                                     UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT start, const INT* pData,
                                                     UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT start, INT* pData,
                                                     UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT start, const BOOL* pData,
                                                     UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT start, BOOL* pData,
                                                     UINT count) noexcept override;

  /* ── stream sources ── */
  HRESULT STDMETHODCALLTYPE SetStreamSource(UINT stream, IDirect3DVertexBuffer9* pBuf, UINT offset,
                                            UINT stride) noexcept override {
    assertRecorderThreadConfined();
    PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
    dxmt9DeviceDebugLog("device_set_stream_source device=%p stream=%u buf=%p offset=%u stride=%u",
                        this, stream, pBuf, offset, stride);
    const bool isIdlePhase = recorderState_.stateBlockTransaction.isIdle();
    if (__builtin_expect(!isIdlePhase && !recorderState_.stateBlockTransaction.writeAllowed(), 0)) {
      return D3DERR_DEVICELOST;
    }
    if (__builtin_expect(stream >= 16u, 0)) return D3DERR_INVALIDCALL;
    if (__builtin_expect(isIdlePhase, 1)) {
      auto& binding = recorderState_.peBindingView.streams[stream];
      if (streamSrc_[stream] == pBuf) {
        if (pBuf == nullptr) {
          if ((offset == 0u && stride == 0u) ||
              (binding.offset == offset && binding.stride == stride)) {
            return S_OK;
          }
        } else {
          if (binding.offset != offset || binding.stride != stride) {
            recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
              binding.offset = offset;
              binding.stride = stride;
            });
          }
          return S_OK;
        }
      } else if (auto* const hdr = dxmt9::d3d9::pe::tryFastValidateHotChild(
                     pBuf, dxmt9::d3d9::pe::peVertexBufferVtable,
                     static_cast<IDirect3DDevice9*>(this), D9C_CHUNK_HANDLE_KIND_BUFFER)) {
        recorderState_.peState.transition().bindStream(stream, [&]() noexcept {
          bool prevTrusted = false;
          if (semanticRecorderState_) {
            const auto bit = static_cast<std::uint16_t>(1u << stream);
            prevTrusted = (semanticRecorderState_->fastStreamSlotMask & bit) != 0u;
            semanticRecorderState_->fastStreamSlotMask |= bit;
            semanticRecorderState_->nonNullStreamMask |= bit;
            semanticRecorderState_->chunkRetainedStreamMask &= static_cast<std::uint16_t>(~bit);
          }
          dxmt9::d3d9::pe::swapHotChildRefTrusted(
              streamSrc_[stream], pBuf, hdr, prevTrusted, dxmt9::d3d9::pe::peVertexBufferVtable,
              D3D9PeAcquirePrivateVertexBuffer, D3D9PeReleasePrivateVertexBuffer);
          binding.buffer = hdr->wireAs<D9C_CHUNK_HANDLE_KIND_BUFFER>();
          binding.offset = offset;
          binding.stride = stride;
        });
        return S_OK;
      }
    }
    return setStreamSourceSlowLocked(stream, pBuf, offset, stride);
  }
  HRESULT STDMETHODCALLTYPE GetStreamSource(UINT stream, IDirect3DVertexBuffer9** ppBuf,
                                            UINT* pOffset, UINT* pStride) noexcept override;
  HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT stream, UINT freq) noexcept override;
  HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT stream, UINT* pFreq) noexcept override;

  /* ── indices ── */
  HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* pIBuf) noexcept override;
  HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** ppIBuf) noexcept override;

  /* ── pixel shaders ── */
  HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD* pFn,
                                              IDirect3DPixelShader9** ppPS) noexcept override;
  HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* pPS) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** ppPS) noexcept override;
  HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT start, const float* pData,
                                                    UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT start, float* pData,
                                                    UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT start, const INT* pData,
                                                    UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT start, INT* pData,
                                                    UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT start, const BOOL* pData,
                                                    UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT start, BOOL* pData,
                                                    UINT count) noexcept override;

  /* ── draw calls ── */
  __attribute__((always_inline)) HRESULT drawPrimitiveCore(D3DPRIMITIVETYPE type, UINT startVertex,
                                                           UINT count) noexcept {
    assertRecorderThreadConfined();
    PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
    if (__builtin_expect(
            !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
      if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                               D9C_DRAW_PACKET_MAX_RENDER_STATES,
                           0)) {
        const HRESULT barrierHr = chunkBarrierFlush();
        if (FAILED(barrierHr)) return barrierHr;
      }
      const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
      if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
      const HRESULT hr = appendDrawPrimitiveRecord(type, startVertex, count);
      if (__builtin_expect(SUCCEEDED(hr), 1)) {
        markBoundRenderTargetsAutogenDirtyIfNeeded();
      }
      return hr;
    }
    return drawPrimitiveSlowLocked(type, startVertex, count);
  }

  HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, UINT startVertex,
                                          UINT count) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT baseVertex,
                                                 UINT minVertex, UINT numVertices, UINT startIndex,
                                                 UINT count) noexcept override {
    assertRecorderThreadConfined();
    PeRecorderGuard recorderLock(recorderState_.recorderMutex, recorderState_.recorderLockRequired);
    if (__builtin_expect(
            !deviceNotReset_ && !softwareVertexProcessing_ && !dxmt9DeviceDebugLogEnabled(), 1)) {
      if (__builtin_expect(recorderState_.peState.pendingRenderStatesTyped().size() >
                               D9C_DRAW_PACKET_MAX_RENDER_STATES,
                           0)) {
        const HRESULT barrierHr = chunkBarrierFlush();
        if (FAILED(barrierHr)) return barrierHr;
      }
      const HRESULT mipHr = ensureBoundAutogenMipmapsGenerated();
      if (__builtin_expect(FAILED(mipHr), 0)) return mipHr;
      const HRESULT hr = appendDrawIndexedPrimitiveRecord(type, baseVertex, minVertex, numVertices,
                                                          startIndex, count);
      if (__builtin_expect(SUCCEEDED(hr), 1)) {
        markBoundRenderTargetsAutogenDirtyIfNeeded();
      }
      return hr;
    }
    return drawIndexedPrimitiveSlowLocked(type, baseVertex, minVertex, numVertices, startIndex,
                                          count);
  }
  HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void* pData,
                                            UINT stride) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minVertex,
                                                   UINT numVertices, UINT count,
                                                   const void* pIdxData, D3DFORMAT idxFmt,
                                                   const void* pVtxData,
                                                   UINT stride) noexcept override;
  HRESULT STDMETHODCALLTYPE ProcessVertices(UINT srcStart, UINT dstIndex, UINT vertexCount,
                                            IDirect3DVertexBuffer9* dstBuffer,
                                            IDirect3DVertexDeclaration9* declaration,
                                            DWORD flags) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT, const float*,
                                          const D3DRECTPATCH_INFO*) noexcept override;
  HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT, const float*,
                                         const D3DTRIPATCH_INFO*) noexcept override;
  HRESULT STDMETHODCALLTYPE DeletePatch(UINT) noexcept override;

  /* ── query ── */
  HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9** ppQ) noexcept override;

  /* ── IDirect3DDevice9Ex ── */

  HRESULT STDMETHODCALLTYPE SetConvolutionMonoKernel(UINT, UINT, float*, float*) noexcept override;
  HRESULT STDMETHODCALLTYPE ComposeRects(IDirect3DSurface9*, IDirect3DSurface9*,
                                         IDirect3DVertexBuffer9*, UINT, IDirect3DVertexBuffer9*,
                                         D3DCOMPOSERECTSOP, int, int) noexcept override;

  HRESULT STDMETHODCALLTYPE PresentEx(const RECT* src, const RECT* dst, HWND wnd,
                                      const RGNDATA* dirty, DWORD flags) noexcept override;

  HRESULT STDMETHODCALLTYPE GetGPUThreadPriority(INT* p) noexcept override;
  HRESULT STDMETHODCALLTYPE SetGPUThreadPriority(INT) noexcept override;

  HRESULT STDMETHODCALLTYPE WaitForVBlank(UINT sc) noexcept override;

  HRESULT STDMETHODCALLTYPE CheckResourceResidency(IDirect3DResource9**, UINT32) noexcept override;

  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT maxLatency) noexcept override;
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* p) noexcept override;

  HRESULT STDMETHODCALLTYPE CheckDeviceState(HWND wnd) noexcept override;

  HRESULT STDMETHODCALLTYPE CreateRenderTargetEx(UINT w, UINT h, D3DFORMAT fmt,
                                                 D3DMULTISAMPLE_TYPE ms, DWORD msQual,
                                                 BOOL lockable, IDirect3DSurface9** ppS,
                                                 HANDLE* psh, DWORD usage) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurfaceEx(UINT w, UINT h, D3DFORMAT fmt,
                                                          D3DPOOL pool, IDirect3DSurface9** ppS,
                                                          HANDLE* psh,
                                                          DWORD usage) noexcept override;
  HRESULT STDMETHODCALLTYPE CreateDepthStencilSurfaceEx(UINT w, UINT h, D3DFORMAT fmt,
                                                        D3DMULTISAMPLE_TYPE ms, DWORD msQual,
                                                        BOOL discard, IDirect3DSurface9** ppS,
                                                        HANDLE* psh, DWORD usage) noexcept override;

  HRESULT STDMETHODCALLTYPE ResetEx(D3DPRESENT_PARAMETERS* pPP,
                                    D3DDISPLAYMODEEX* pFsMode) noexcept override;

  HRESULT STDMETHODCALLTYPE GetDisplayModeEx(UINT sc, D3DDISPLAYMODEEX* pMode,
                                             D3DDISPLAYROTATION* pRot) noexcept override;
};

#include "pe/device/d3d9_pe_device_swvp_templates.inc.hpp"
