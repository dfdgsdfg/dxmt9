#pragma once

// Per-encoder draw-uniforms dirty tracking. Pure value-transform header
// shared by C1 (chunk-record import — sets bits + range counters) and
// C2 (encoder consumption — reads + clears bits and decides which
// uniform sub-allocations to bind for the next draw).
//
// DirtyState is intentionally POD-like (16-bit mask + six 16-bit range
// counters); the apply* helpers below are pure value transforms with
// no side effects beyond mutating the passed DirtyState&. They live in
// the matching .cpp.

#include "dxmt9/core_constants.hpp"

#include <cstdint>

namespace dxmt9::uniform {

// Single-bit dirty markers, one per uniform category the encoder may
// sub-allocate / bind. Values are uint16_t so DirtyState::mask packs all
// of them in a single field. Ordering matches spec.md §4.
enum class DirtyBit : std::uint16_t {
  VsF = 1u << 0,
  VsI = 1u << 1,
  VsB = 1u << 2,
  PsF = 1u << 3,
  PsI = 1u << 4,
  PsB = 1u << 5,
  FfpVsTransforms = 1u << 6,
  FfpVsClip = 1u << 7,
  FfpVsViewport = 1u << 8,
  FfpPsFog = 1u << 9,
  FfpPsAlpha = 1u << 10,
  FfpPsTexFactor = 1u << 11,
  FfpPsTssConstant = 1u << 12,
};

// Dirty state carried by EncodeContext. Default-constructed = nothing
// dirty. C2 calls markAllDirty(...) at encoder init per R-BACK-12.12.
//
// The maxChanged* counters track the highest (startReg + count) seen
// per shader-constant category while the matching dirty bit is pending.
// C2 clears both the bit and its high-water counter after consuming the
// upload, so an old high-register write does not inflate later unrelated
// range uploads.
struct DirtyState {
  std::uint16_t mask = 0;
  std::uint16_t maxChangedVsF = 0;
  std::uint16_t maxChangedVsI = 0;
  std::uint16_t maxChangedVsB = 0;
  std::uint16_t maxChangedPsF = 0;
  std::uint16_t maxChangedPsI = 0;
  std::uint16_t maxChangedPsB = 0;
};

struct DirectCbufPayloadSourceHashes {
  std::uint64_t vertexConstants = 0;
  std::uint64_t pixelConstants = 0;
};

struct DirectCbufPayloadCounts {
  std::uint16_t vertexFloat = 0;
  std::uint16_t vertexInt = 0;
  std::uint16_t vertexBool = 0;
  std::uint16_t pixelFloat = 0;
  std::uint16_t pixelInt = 0;
  std::uint16_t pixelBool = 0;

  friend constexpr bool operator==(const DirectCbufPayloadCounts&,
                                   const DirectCbufPayloadCounts&) = default;
};

struct DirectCbufPayloadSourceChange {
  bool vertex = false;
  bool pixel = false;
};

// Binding ABI carried by the selected PSO. Stage 1 and Stage 2b currently
// share the direct slot-0/3 constant-buffer signature; the Stage 2 table lane
// reads those constants through slot 30 and is not interchangeable with a
// child encoder that emits direct bindings.
enum class DrawBindingAbi : std::uint8_t {
  Stage1Direct,
  Stage2DirectCbuf,
  Stage2ArgumentTable,
};

enum class DrawBindingPath : std::uint8_t {
  Direct,
  ArgumentTable,
};

// Exact identity of the source-owned immutable hot row. fixedFunction below
// covers only the uniform payload; FFP VS/PS also read viewport, render states,
// and texture-stage states from this row. Segment-local tables may reuse row
// indices within one source; the sequence and segment qualify them without
// hashing inputs or retaining a hot-view pointer. The source remains retained
// and its published rows immutable for the encoder/session binding lifetime.
struct DrawBindingHotStateIdentity {
  std::uint64_t sourceSequence = 0;
  std::uint32_t segmentIndex = 0;
  std::uint32_t stateIndex = 0;

  friend constexpr bool operator==(const DrawBindingHotStateIdentity&,
                                   const DrawBindingHotStateIdentity&) = default;
};

struct DrawBindingPayloadIdentity {
  std::uint64_t vertexConstants = 0;
  std::uint64_t pixelConstants = 0;
  std::uint64_t fixedFunction = 0;
  DrawBindingHotStateIdentity hotState{};

  friend bool operator==(const DrawBindingPayloadIdentity&,
                         const DrawBindingPayloadIdentity&) = default;
};

struct DrawBindingTransition {
  DrawBindingPayloadIdentity next{};
  DirectCbufPayloadSourceChange constantSourceChange{};
  bool fixedFunctionChanged = false;
  bool psoBindingAbiCompatible = false;
};

inline constexpr bool drawBindingAbiMatchesPath(DrawBindingAbi abi, DrawBindingPath path) noexcept {
  if (path == DrawBindingPath::Direct) {
    return abi == DrawBindingAbi::Stage1Direct || abi == DrawBindingAbi::Stage2DirectCbuf;
  }
  return abi == DrawBindingAbi::Stage2ArgumentTable;
}

// Pure model/code refinement seam used by both the serial encoder and each
// parallel child. The first draw relies on markAllDirty at encoder creation;
// later draws recreate every payload-identity edge independently per child.
inline constexpr DrawBindingTransition planDrawBindingTransition(
    bool hasPrevious, DrawBindingPayloadIdentity previous, DrawBindingPayloadIdentity current,
    DrawBindingAbi psoAbi, DrawBindingPath bindingPath) noexcept {
  return DrawBindingTransition{
      .next = current,
      .constantSourceChange = hasPrevious
          ? DirectCbufPayloadSourceChange{
                .vertex = previous.vertexConstants != current.vertexConstants,
                .pixel = previous.pixelConstants != current.pixelConstants,
            }
          : DirectCbufPayloadSourceChange{},
      .fixedFunctionChanged = hasPrevious &&
          (previous.fixedFunction != current.fixedFunction ||
           previous.hotState != current.hotState),
      .psoBindingAbiCompatible = drawBindingAbiMatchesPath(
          psoAbi, bindingPath),
  };
}

inline constexpr DirectCbufPayloadSourceChange classifyDirectCbufPayloadSourceChange(
    bool hasPrevious, DirectCbufPayloadSourceHashes previous,
    DirectCbufPayloadSourceHashes current) noexcept {
  if (!hasPrevious) {
    return {};
  }
  return DirectCbufPayloadSourceChange{
      .vertex = previous.vertexConstants != current.vertexConstants,
      .pixel = previous.pixelConstants != current.pixelConstants,
  };
}

using ShaderConstantUsageBounds = core::ShaderConstantUsageBounds;

struct ShaderConstantUploadPlan {
  std::uint16_t floatCount = 0;
  std::uint16_t intCount = 0;
  std::uint16_t boolCount = 0;
  bool fullStructRequired = true;
};

// Composite per-frequency masks. The encoder consumes the per-frequency
// UBOs as a unit (one sub-allocation, one bind, one clear), so it
// checks/clears all bits in a category in one shot. Defining these once
// here keeps the call sites readable and matches the C2 mental model.
inline constexpr std::uint16_t kVsAny = static_cast<std::uint16_t>(DirtyBit::VsF) |
                                        static_cast<std::uint16_t>(DirtyBit::VsI) |
                                        static_cast<std::uint16_t>(DirtyBit::VsB);
inline constexpr std::uint16_t kPsAny = static_cast<std::uint16_t>(DirtyBit::PsF) |
                                        static_cast<std::uint16_t>(DirtyBit::PsI) |
                                        static_cast<std::uint16_t>(DirtyBit::PsB);
inline constexpr std::uint16_t kFfpVsAny = static_cast<std::uint16_t>(DirtyBit::FfpVsTransforms) |
                                           static_cast<std::uint16_t>(DirtyBit::FfpVsClip) |
                                           static_cast<std::uint16_t>(DirtyBit::FfpVsViewport);
inline constexpr std::uint16_t kFfpPsAny = static_cast<std::uint16_t>(DirtyBit::FfpPsFog) |
                                           static_cast<std::uint16_t>(DirtyBit::FfpPsAlpha) |
                                           static_cast<std::uint16_t>(DirtyBit::FfpPsTexFactor) |
                                           static_cast<std::uint16_t>(DirtyBit::FfpPsTssConstant);

// Bit-level helpers — pure value transforms.
void markAllDirty(DirtyState& state);
void clearBit(DirtyState& state, DirtyBit bit);
void clearBits(DirtyState& state, std::uint16_t mask);
void setBit(DirtyState& state, DirtyBit bit);
bool isDirty(const DirtyState& state, DirtyBit bit);
bool anyDirty(const DirtyState& state, std::uint16_t mask);

// Per-record apply helpers. The chunk-record importer calls these as
// it processes records; each ORs in the matching DirtyBit and (for
// constant-set categories) bumps the high-water counter via saturating
// add so a malformed (startReg + count) overflow can never wrap below
// the previous max. Counts are clamped at u16 max — the actual D3D9
// limits (kMaxVertex/PixelConstants <= 256) are well within range, and
// the saturate is purely a safety guard against malformed records.
void applyConstantSetVsF(DirtyState& state, std::uint32_t startReg, std::uint32_t count);
void applyConstantSetVsI(DirtyState& state, std::uint32_t startReg, std::uint32_t count);
void applyConstantSetVsB(DirtyState& state, std::uint32_t startReg, std::uint32_t count);
void applyConstantSetPsF(DirtyState& state, std::uint32_t startReg, std::uint32_t count);
void applyConstantSetPsI(DirtyState& state, std::uint32_t startReg, std::uint32_t count);
void applyConstantSetPsB(DirtyState& state, std::uint32_t startReg, std::uint32_t count);

// Direct-cbuf removes the argbuf-table repoint side effect. When a DrawRun
// switches compact uniform payload sources, recreate that edge by dirtying the
// live ranges of the new source. A zero-count stage still dirties its float
// category so the direct slot moves to the minimum valid backing slab.
void applyDirectCbufPayloadSourceChange(DirtyState& state, DirectCbufPayloadSourceChange change,
                                        DirectCbufPayloadCounts counts);

// Applies a planned direct-binding transition. Returns false without mutating
// state when the selected PSO expects a different binding ABI.
bool applyDrawBindingTransition(DirtyState& state, const DrawBindingTransition& transition,
                                DirectCbufPayloadCounts counts);

// Coarse FFP / fixed-uniform-block apply helpers. These OR the matching
// DirtyBit; they do not carry per-element ranges because the FFP
// uniform sub-blocks are uploaded whole when any contributor changes.
void applyTransformChange(DirtyState& state);  // ANY world/view/proj/tex transform
void applyClipPlaneChange(DirtyState& state);
void applyViewportChange(DirtyState& state);
void applyRenderStateFog(DirtyState& state);        // RS_FOG* family
void applyRenderStateAlpha(DirtyState& state);      // RS_ALPHA_TEST_ENABLE/FUNC/REF
void applyRenderStateTexFactor(DirtyState& state);  // RS_TEXTURE_FACTOR
void applyTextureStageConstant(DirtyState& state);  // D3DTSS_CONSTANT

// Conservative planning helper for the shader-usage-aware upload path.
// The current MSL ABI still binds full VsConsts/PsConsts structs; these
// pure transforms expose the future range boundary without changing live
// binding lifetime or buffer layout.
ShaderConstantUploadPlan makeVsConstantUploadPlan(const DirtyState& state,
                                                  ShaderConstantUsageBounds usage);
ShaderConstantUploadPlan makePsConstantUploadPlan(const DirtyState& state,
                                                  ShaderConstantUsageBounds usage);

// Byte prefix required by the current MSL-visible VsConsts/PsConsts ABI.
// Fixed-range plans may upload only the prefix that reaches the last used
// member. Unknown or indexed plans return the full host-struct size.
std::uint64_t vsConstantUploadBytes(ShaderConstantUploadPlan plan) noexcept;
std::uint64_t psConstantUploadBytes(ShaderConstantUploadPlan plan) noexcept;

}  // namespace dxmt9::uniform
