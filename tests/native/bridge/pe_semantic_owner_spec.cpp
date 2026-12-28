#include "pe/recorder/d3d9_pe_producer.hpp"
#include "pe/recorder/d3d9_pe_recorder.hpp"
#include "pe/recorder/d3d9_pe_recorder_transaction.hpp"
#include "pe/recorder/d3d9_pe_semantic_owner.hpp"
#include "pe/recorder/d3d9_pe_semantic_recorder_state.hpp"
#include "provider/wire/device_c_chunk_validate.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

struct RefCounter {
  std::uint32_t refs = 1u;
};
struct D9CSurface : RefCounter {};
struct D9CTexture : RefCounter {};
struct D9CBuffer : RefCounter {};
struct D9CShader : RefCounter {};
struct D9CVertexDecl : RefCounter {};
struct D9CQuery : RefCounter {};

extern "C" void dxmt9c_surface_addref(D9CSurface* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_surface_release(D9CSurface* p) {
  return --p->refs;
}
extern "C" void dxmt9c_texture_addref(D9CTexture* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_texture_release(D9CTexture* p) {
  return --p->refs;
}
extern "C" void dxmt9c_buffer_addref(D9CBuffer* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_buffer_release(D9CBuffer* p) {
  return --p->refs;
}
extern "C" void dxmt9c_shader_addref(D9CShader* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_shader_release(D9CShader* p) {
  return --p->refs;
}
extern "C" void dxmt9c_vdecl_addref(D9CVertexDecl* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_vdecl_release(D9CVertexDecl* p) {
  return --p->refs;
}
extern "C" void dxmt9c_query_addref(D9CQuery* p) {
  ++p->refs;
}
extern "C" std::uint32_t dxmt9c_query_release(D9CQuery* p) {
  return --p->refs;
}

namespace {

using namespace dxmt9::d3d9;
using namespace dxmt9::d3d9::pe;

struct Failure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool condition, const char* message) {
  if (!condition) throw Failure(message);
}

using DefaultOwner = PeSemanticBatchOwner<>;
using Owner = PeSemanticBatchOwner<64u, 64u, 32768u, 64u, 512u>;

template <typename Ref, typename Obj>
Ref makeRef(Obj& obj, std::uint64_t objectId, std::uint32_t generation = 1u) noexcept {
  Ref out{};
  out.identity = D9CWireObjectIdentity{
      .kind = Ref::kind,
      .generation = generation,
      .objectId = objectId,
  };
  out.object = &obj;
  return out;
}

void validateExactEmission(const PeSemanticExactFixedEmission& emitted,
                           ImportedChunkView* outView = nullptr) {
  check(emitted.valid(), "ExactFixed emission must be valid");
  const CommandChunkEnvelope env{
      .version = D9C_COMMAND_CHUNK_VERSION,
      .recordCount = emitted.header.recordCount,
      .handleCount = emitted.header.handleCount,
      .producerIdentity = emitted.producerIdentity,
  };
  const auto result = validateCommandChunk(emitted.wire, env, outView);
  check(result.valid(), "ExactFixed wire blob must pass validateCommandChunk");
}

void testSizeBudgetsAndUnavailableOwner() {
  static_assert(sizeof(DefaultOwner) <= 512u);
  static_assert(!std::is_copy_constructible_v<Owner>);
  static_assert(!std::is_move_constructible_v<Owner>);
  check(DefaultOwner{}.constructionSucceeded(), "default owner constructs cleanly");

  DefaultOwner unavailable(DefaultOwner::FailConstructionForTesting{});
  PeSemanticRecordInput input{};
  input.producer = PeSemanticProducerKind::Present;
  input.recordType = D9C_COMMAND_RECORD_PRESENT;
  input.sourceOrdinal = 1u;
  input.recordOrdinal = 1u;
  check(!unavailable.constructionSucceeded() && !unavailable.admit(input) && !unavailable.settle(),
        "unavailable owner fails closed");
  unavailable.reset();
  check(!unavailable.constructionSucceeded() && unavailable.retainedCount() == 0u,
        "unavailable owner reset is retain-free");
}

void testPinDeduplicationRetentionAndRollback() {
  Owner owner;
  D9CSurface surfA{}, surfB{};
  const auto refA = makeRef<SurfaceRef>(surfA, 1001u, 1u);
  const auto refB = makeRef<SurfaceRef>(surfB, 1002u, 1u);

  PeSemanticRecordInput stretch{};
  stretch.producer = PeSemanticProducerKind::StretchRect;
  stretch.recordType = D9C_COMMAND_RECORD_STRETCH_RECT;
  stretch.sourceOrdinal = 1u;
  stretch.recordOrdinal = 1u;
  stretch.surface0 = refA;
  stretch.surface1 = refB;

  check(owner.tryAppendOwnedRecord(stretch, []() noexcept { return true; }),
        "append stretch rect succeeds");
  check(surfA.refs == 2u && surfB.refs == 2u, "both distinct surfaces retained once");
  check(owner.size() == 1u && owner.retainedCount() == 2u, "owner counts match");

  // Reusing refA in a second record deduplicates its pin (no extra AddRef).
  PeSemanticRecordInput fill{};
  fill.producer = PeSemanticProducerKind::ColorFill;
  fill.recordType = D9C_COMMAND_RECORD_COLOR_FILL;
  fill.sourceOrdinal = 2u;
  fill.recordOrdinal = 2u;
  fill.surface0 = refA;
  fill.colorFill.colorARGB = 0xff112233u;
  check(owner.tryAppendOwnedRecord(fill, []() noexcept { return true; }),
        "append color fill succeeds");
  check(surfA.refs == 2u, "duplicate surface pin is deduplicated");

  // Settlement callback failure must roll back without leaking a new pin.
  D9CSurface surfC{};
  const auto refC = makeRef<SurfaceRef>(surfC, 1003u, 1u);
  PeSemanticRecordInput badFill = fill;
  badFill.sourceOrdinal = 3u;
  badFill.recordOrdinal = 3u;
  badFill.surface0 = refC;
  check(!owner.tryAppendOwnedRecord(badFill, []() noexcept { return false; }),
        "failed settlement rolls back admission");
  check(surfC.refs == 1u && owner.size() == 2u && owner.retainedCount() == 2u,
        "rollback releases newly retained pin and restores record count");

  PeSemanticExactFixedEmission emitted{};
  check(owner.emitExactFixed(emitted), "emitExactFixed succeeds");
  ImportedChunkView view{};
  validateExactEmission(emitted, &view);
  check(view.records.size() == 2u && view.handles.size() == 3u,
        "emitted chunk has 2 records and 3 per-record wire handle entries");
  check(emitted.producerIdentity.firstEventOrdinal == 1u &&
            emitted.producerIdentity.lastEventOrdinal == 1u &&
            emitted.producerIdentity.firstSourceOrdinal == 1u &&
            emitted.producerIdentity.lastSourceOrdinal == 2u,
        "producer identity tracks settled range");

  owner.reset();
  check(surfA.refs == 1u && surfB.refs == 1u && owner.retainedCount() == 0u,
        "reset releases all pins");
}

void testDirectRingSlotPayloadFirstEmission() {
  Owner owner;
  alignas(64) std::array<std::byte, 65536u> ringSlot{};
  check(owner.attachDirectRingSlot(ringSlot.data(), ringSlot.size(), 3u),
        "attachDirectRingSlot succeeds on empty owner");
  check(owner.hasDirectRingSlot() && owner.directRingSlotIndex() == 3u,
        "direct ring slot index recorded");

  D9CSurface target{};
  const auto targetRef = makeRef<SurfaceRef>(target, 2001u, 2u);

  PeSemanticRecordInput clear{};
  clear.producer = PeSemanticProducerKind::Clear;
  clear.recordType = D9C_COMMAND_RECORD_CLEAR;
  clear.sourceOrdinal = 10u;
  clear.recordOrdinal = 10u;
  clear.clear =
      D9CCommandChunkWireClear{.flags = 1u, .colorARGB = 0xff445566u, .z = 1.0f, .stencil = 0u};
  check(owner.tryAppendOwnedRecord(clear, []() noexcept { return true; }),
        "append clear into direct ring slot succeeds");

  PeSemanticRecordInput present{};
  present.producer = PeSemanticProducerKind::Present;
  present.recordType = D9C_COMMAND_RECORD_PRESENT;
  present.sourceOrdinal = 11u;
  present.recordOrdinal = 11u;
  present.surface0 = targetRef;
  check(owner.tryAppendOwnedRecord(present, []() noexcept { return true; }),
        "append present into direct ring slot succeeds");
  check(owner.hasPresent() && !owner.hasReadback(), "present flag tracked");

  PeSemanticExactFixedEmission emitted{};
  check(owner.emitDirectRingSlot(emitted) && emitted.valid(),
        "emitDirectRingSlot seals payload-first blob");
  check(emitted.wire.data() == ringSlot.data(), "zero-copy in-place at ring slot base");
  check(emitted.header.payloadArenaOffset == 64u, "payload-first arena starts at 64");

  const CommandChunkEnvelope env{
      .version = D9C_COMMAND_CHUNK_VERSION,
      .recordCount = emitted.header.recordCount,
      .handleCount = emitted.header.handleCount,
      .producerIdentity = emitted.producerIdentity,
  };
  ImportedChunkView view{};
  check(validatePayloadFirstCommandChunk(emitted.wire, env, &view).valid(),
        "validatePayloadFirstCommandChunk accepts direct ring slot blob");
  check(view.records.size() == 2u && view.handles.size() == 1u,
        "payload-first view matches record and handle counts");

  owner.reset();
  check(target.refs == 1u && !owner.hasDirectRingSlot(), "reset detaches direct ring slot");
}

void testDirectRingSlotPayloadMod8Eq4() {
  Owner owner;
  alignas(64) std::array<std::byte, 65536u> ringSlot{};
  check(owner.attachDirectRingSlot(ringSlot.data(), ringSlot.size(), 4u),
        "attachDirectRingSlot succeeds for mod-8==4 test");

  D9CTexture tex{};
  const auto texRef = makeRef<TextureRef>(tex, 2002u, 1u);

  PeSemanticRecordInput genMips{};
  genMips.producer = PeSemanticProducerKind::GenerateMipmaps;
  genMips.recordType = D9C_COMMAND_RECORD_GENERATE_MIPMAPS;
  genMips.sourceOrdinal = 20u;
  genMips.recordOrdinal = 20u;
  genMips.texture0 = texRef;
  check(owner.tryAppendOwnedRecord(genMips, []() noexcept { return true; }),
        "append generateMipmaps into direct ring slot succeeds");

  PeSemanticExactFixedEmission emitted{};
  check(owner.emitDirectRingSlot(emitted) && emitted.valid(),
        "emitDirectRingSlot seals mod-8==4 payload-first blob");
  check(emitted.header.payloadArenaSize % 8u == 4u,
        "payloadArenaSize % 8 == 4 for GenerateMipmaps record");
  check(emitted.header.recordTableOffset == 64u + emitted.header.payloadArenaSize + 4u,
        "recordTableOffset is padded to 8-byte boundary");

  const CommandChunkEnvelope env{
      .version = D9C_COMMAND_CHUNK_VERSION,
      .recordCount = emitted.header.recordCount,
      .handleCount = emitted.header.handleCount,
      .producerIdentity = emitted.producerIdentity,
  };
  ImportedChunkView view{};
  check(validatePayloadFirstCommandChunk(emitted.wire, env, &view).valid(),
        "validatePayloadFirstCommandChunk accepts payloadArenaSize % 8 == 4");
  check(view.records.size() == 1u && view.handles.size() == 1u,
        "mod-8==4 view matches record and handle counts");

  alignas(64) std::array<std::byte, 4096u> mutated{};
  check(emitted.wire.size() <= mutated.size(), "mutated buffer fits emitted wire blob");
  std::memcpy(mutated.data(), emitted.wire.data(), emitted.wire.size());
  mutated[64u + emitted.header.payloadArenaSize] = std::byte{0x5a};
  const auto res = validatePayloadFirstCommandChunk(
      std::span<const std::byte>(mutated.data(), emitted.wire.size()), env);
  check(!res.valid() && res.status == CommandChunkValidationStatus::NonCanonicalChunkLayout,
        "non-zero padding byte rejected as NonCanonicalChunkLayout");

  owner.reset();
  check(tex.refs == 1u && !owner.hasDirectRingSlot(), "reset detaches mod-8==4 slot");
}

void testDirectDrawFastPathsAndSparsePlan() {
  Owner owner;
  D9CBuffer vb{}, ib{};
  D9CTexture tex{};
  const auto vbRef = makeRef<BufferRef>(vb, 3001u, 1u);
  const auto ibRef = makeRef<BufferRef>(ib, 3002u, 1u);
  const auto texRef = makeRef<TextureRef>(tex, 3003u, 1u);

  // 1. SparseStatePlan draw with state + bindings
  PeHotStateShadow shadow{};
  shadow.writer().pendingRenderStatesTyped().set(renderStateSlotKey(7u), 1u);
  shadow.writer().pendingStreamMask() |= 1u;
  shadow.writer().pendingTextureMask() |= 1u;
  shadow.writer().pendingIb() = true;
  PeConstShadowBlock constants{};
  PeBindingView bindings{};
  bindings.streams[0] = PeStreamBinding{.buffer = vbRef, .offset = 0u, .stride = 32u};
  bindings.textures[0] = texRef;
  bindings.indexBuffer = ibRef;

  PeDrawParams params{};
  params.recordType = D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
  params.primitiveType = 4u;
  params.primitiveCount = 2u;
  params.numVertices = 4u;

  PeChunkContext chunkCtx{};
  SparseStatePlan plan{};
  std::recursive_mutex mtx;
  dxmt9::core::ThreadOwnershipToken thread;
  std::uint64_t epoch = 1u;
  RecorderLockGuard guard(mtx, false);
  const bool appendedPlan = guard.withCapability(thread, epoch, [&](const auto& access) noexcept {
    if (!buildSparseStatePlan(access, shadow, constants, bindings, PeDrawPayloads{}, params, false,
                              plan) ||
        !finalizeSparseStatePlanChunkContext(access, chunkCtx, plan)) {
      return false;
    }
    return owner.tryAppendSparseStatePlan(
        access, plan, PeSemanticProducerKind::DrawIndexedPrimitive, params.recordType,
        D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, 1u, 1u, []() noexcept { return true; });
  });
  check(appendedPlan && owner.size() == 1u, "sparse state plan draw appends");

  // 2. Zero-delta direct draw fast path
  D9CCommandChunkWireDrawHeader zeroDeltaHdr{};
  zeroDeltaHdr.primitiveType = 4u;
  zeroDeltaHdr.primitiveCount = 1u;
  zeroDeltaHdr.numVertices = 3u;
  check(owner.tryAppendZeroDeltaDrawRecord(PeSemanticProducerKind::DrawIndexedPrimitive,
                                           D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, zeroDeltaHdr,
                                           2u, 2u),
        "zero-delta draw fast path appends");

  // 3. Direct constant record
  std::array<float, 4> constVals{1.0f, 2.0f, 3.0f, 4.0f};
  constants.vsConstF.values.resize(16u);
  std::memcpy(constants.vsConstF.values.data(), constVals.data(), 16u);
  constants.vsConstF.dirtyWords = {1ull, 0ull, 0ull, 0ull};
  constants.vsConstF.dirtyStart = 0u;
  constants.vsConstF.dirtyEnd = 1u;
  PeSemanticConstantRecordInput constInput{};
  constInput.producer = PeSemanticProducerKind::VsFloatConstant;
  constInput.recordType = D9C_COMMAND_RECORD_SET_VS_CONST_F;
  constInput.sourceOrdinal = 3u;
  constInput.recordOrdinal = 3u;
  constInput.setConst = D9CCommandChunkWireSetConst{0u, 1u};
  constInput.constantBytes = std::as_bytes(std::span(constVals));
  PeSemanticConstantSettlement constSettlement(constants, shadow, shadow.pendingTicket());
  check(owner.tryAppendConstantRecord(constInput, constSettlement), "constant record appends");

  PeSemanticExactFixedEmission emitted{};
  check(owner.emitExactFixed(emitted), "emitExactFixed succeeds for mixed draw+const chunk");
  ImportedChunkView view{};
  validateExactEmission(emitted, &view);
  check(view.records.size() == 3u && view.handles.size() == 3u,
        "mixed chunk emits 3 records and 3 unique resource handles");

  owner.reset();
  check(vb.refs == 1u && ib.refs == 1u && tex.refs == 1u, "all draw resource pins released");
}

void testCapacityOverflowIsPreEffect() {
  using TinyOwner = PeSemanticBatchOwner<2u, 4u, 4096u, 4u, 64u>;
  TinyOwner owner;
  PeSemanticRecordInput clear{};
  clear.producer = PeSemanticProducerKind::Clear;
  clear.recordType = D9C_COMMAND_RECORD_CLEAR;
  clear.clear.flags = 1u;

  clear.sourceOrdinal = clear.recordOrdinal = 1u;
  check(owner.tryAppendOwnedRecord(clear, []() noexcept { return true; }), "record 1 fits");
  clear.sourceOrdinal = clear.recordOrdinal = 2u;
  check(owner.tryAppendOwnedRecord(clear, []() noexcept { return true; }), "record 2 fits");

  bool settlementCalled = false;
  clear.sourceOrdinal = clear.recordOrdinal = 3u;
  check(!owner.tryAppendOwnedRecord(clear,
                                    [&]() noexcept {
                                      settlementCalled = true;
                                      return true;
                                    }),
        "record 3 rejected on capacity");
  check(!settlementCalled && owner.size() == 2u, "capacity overflow is pre-effect");

  PeSemanticExactFixedEmission emitted{};
  check(owner.emitExactFixed(emitted), "prior 2 records still seal cleanly");
  validateExactEmission(emitted);
  owner.reset();
}

}  // namespace

int main() {
  try {
    testSizeBudgetsAndUnavailableOwner();
    testPinDeduplicationRetentionAndRollback();
    testDirectRingSlotPayloadFirstEmission();
    testDirectRingSlotPayloadMod8Eq4();
    testDirectDrawFastPathsAndSparsePlan();
    testCapacityOverflowIsPreEffect();
  } catch (const Failure& failure) {
    std::cerr << "pe_semantic_owner_spec failed: " << failure.what() << '\n';
    return EXIT_FAILURE;
  }
  std::cout << "pe_semantic_owner_spec passed\n";
  return EXIT_SUCCESS;
}
