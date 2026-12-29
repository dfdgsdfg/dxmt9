// P1-1 regression guard for D3DRS_BLENDOP / D3DRS_BLENDOPALPHA /
// D3DRS_SEPARATEALPHABLENDENABLE / D3DRS_SRCBLENDALPHA / D3DRS_DESTBLENDALPHA
// → MTLBlendOperation + separate-alpha lane wiring.
//
// The W site lives in `dxmt9_pipeline_cache.cpp::makeBlendAttachmentKeys`
// (descriptor build) + `dxmt9_format_convert.cpp::toBlendOperation`
// (D3D9 BlendOp → Metal enum). The flat blend-attachment key is hashed
// into the pipeline-cache key (see `ShaderVariantKeyHash`), so divergent
// blend ops/factors land in distinct cache entries — the per-RT key
// derivation covered here is what guarantees that.

#include <array>
#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "core_state_fixture.hpp"
#include "dxmt9/core.hpp"
#include "metal_base/dxmt9_format_convert.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache_internal.hpp"
#include "shader/runtime_abi/dxmt9_shader_pp_narrow.hpp"

using namespace dxmt9::core;
using namespace dxmt9::core::fixture;

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(std::string message) {
  throw TestFailure(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

template <typename A, typename B>
void checkEq(const A& left, const B& right, std::string_view message) {
  if (!(left == right)) {
    std::ostringstream out;
    out << message << " (left != right)";
    fail(out.str());
  }
}

struct FlatDrawFixture {
  FlatDrawStateRecord hot{};

  FlatDrawStateView view() const { return FlatDrawStateView{.hot = &hot}; }
};

FlatDrawFixture makeFixture(const DrawDesc& desc) {
  return FlatDrawFixture{.hot = makeFlatDrawStateRecord(desc)};
}

auto makeBlend(const FlatDrawStateRecord& hot) {
  return dxmt9::pipeline::detail::makeBlendAttachmentKeys(FlatDrawStateView{.hot = &hot});
}

void testDefaultBlendDescriptor() {
  DrawDesc desc{};
  const auto keys = makeBlend(makeFixture(desc).hot);

  checkEq(keys[0].rgbBlendOperation, static_cast<u32>(BlendOp::Add), "default RGB blend op is Add");
  checkEq(keys[0].alphaBlendOperation, static_cast<u32>(BlendOp::Add),
          "default alpha blend op mirrors RGB (Add)");
  checkEq(keys[0].sourceRGBBlendFactor, static_cast<u32>(BlendFactor::One),
          "default source RGB blend factor is One");
  checkEq(keys[0].destinationRGBBlendFactor, static_cast<u32>(BlendFactor::Zero),
          "default destination RGB blend factor is Zero");
  checkEq(keys[0].sourceAlphaBlendFactor, static_cast<u32>(BlendFactor::One),
          "default source alpha blend factor mirrors RGB (One)");
  checkEq(keys[0].destinationAlphaBlendFactor, static_cast<u32>(BlendFactor::Zero),
          "default destination alpha blend factor mirrors RGB (Zero)");
}

void testBlendOpSubtractAppliesToRgb() {
  DrawDesc desc{};
  desc.rs.values[RS_ALPHABLEND_ENABLE] = 1u;
  desc.rs.values[RS_BLEND_OP] = static_cast<u32>(BlendOp::Subtract);

  const auto keys = makeBlend(makeFixture(desc).hot);
  checkEq(keys[0].rgbBlendOperation, static_cast<u32>(BlendOp::Subtract),
          "RS_BLEND_OP=Subtract sets RGB lane to Subtract");
  // Without RS_SEPARATE_ALPHA_BLEND_ENABLE the alpha lane mirrors RGB.
  checkEq(keys[0].alphaBlendOperation, static_cast<u32>(BlendOp::Subtract),
          "alpha lane mirrors RGB when separate alpha is disabled");
}

void testSeparateAlphaLaneFullyOverrides() {
  DrawDesc desc{};
  desc.rs.values[RS_ALPHABLEND_ENABLE] = 1u;
  desc.rs.values[RS_SEPARATE_ALPHA_BLEND_ENABLE] = 1u;
  desc.rs.values[RS_BLEND_OP] = static_cast<u32>(BlendOp::Add);
  desc.rs.values[RS_BLEND_OP_ALPHA] = static_cast<u32>(BlendOp::Max);
  desc.rs.values[RS_SRC_BLEND] = static_cast<u32>(BlendFactor::SrcAlpha);
  desc.rs.values[RS_DEST_BLEND] = static_cast<u32>(BlendFactor::InvSrcAlpha);
  desc.rs.values[RS_SRC_BLEND_ALPHA] = static_cast<u32>(BlendFactor::One);
  desc.rs.values[RS_DEST_BLEND_ALPHA] = static_cast<u32>(BlendFactor::One);

  const auto keys = makeBlend(makeFixture(desc).hot);
  checkEq(keys[0].rgbBlendOperation, static_cast<u32>(BlendOp::Add),
          "RGB lane retains Add when separate alpha overrides only alpha");
  checkEq(keys[0].sourceRGBBlendFactor, static_cast<u32>(BlendFactor::SrcAlpha),
          "RGB source factor unchanged by separate alpha");
  checkEq(keys[0].destinationRGBBlendFactor, static_cast<u32>(BlendFactor::InvSrcAlpha),
          "RGB destination factor unchanged by separate alpha");
  checkEq(keys[0].alphaBlendOperation, static_cast<u32>(BlendOp::Max),
          "alpha lane uses RS_BLEND_OP_ALPHA (Max) under separate alpha");
  checkEq(keys[0].sourceAlphaBlendFactor, static_cast<u32>(BlendFactor::One),
          "alpha lane uses RS_SRC_BLEND_ALPHA (One) under separate alpha");
  checkEq(keys[0].destinationAlphaBlendFactor, static_cast<u32>(BlendFactor::One),
          "alpha lane uses RS_DEST_BLEND_ALPHA (One) under separate alpha");
}

void testSeparateAlphaGateHonored() {
  DrawDesc desc{};
  // Alpha-family states set but the gate is off — they must be ignored.
  desc.rs.values[RS_ALPHABLEND_ENABLE] = 1u;
  desc.rs.values[RS_SEPARATE_ALPHA_BLEND_ENABLE] = 0u;
  desc.rs.values[RS_BLEND_OP] = static_cast<u32>(BlendOp::RevSubtract);
  desc.rs.values[RS_BLEND_OP_ALPHA] = static_cast<u32>(BlendOp::Max);
  desc.rs.values[RS_SRC_BLEND] = static_cast<u32>(BlendFactor::SrcColor);
  desc.rs.values[RS_DEST_BLEND] = static_cast<u32>(BlendFactor::InvSrcColor);
  desc.rs.values[RS_SRC_BLEND_ALPHA] = static_cast<u32>(BlendFactor::One);
  desc.rs.values[RS_DEST_BLEND_ALPHA] = static_cast<u32>(BlendFactor::Zero);

  const auto keys = makeBlend(makeFixture(desc).hot);
  checkEq(keys[0].alphaBlendOperation, static_cast<u32>(BlendOp::RevSubtract),
          "alpha lane mirrors RGB blend op when separate gate is off");
  checkEq(keys[0].sourceAlphaBlendFactor, static_cast<u32>(BlendFactor::SrcColor),
          "alpha source factor mirrors RGB when separate gate is off");
  checkEq(keys[0].destinationAlphaBlendFactor, static_cast<u32>(BlendFactor::InvSrcColor),
          "alpha destination factor mirrors RGB when separate gate is off");
}

void testBlendOpMetalMapping() {
  // Every D3D9 BlendOp must round-trip to its Metal enum equivalent.
  // Out-of-range values fall back to Add (mirrors the existing
  // fall-through in `toBlendOperation`).
  checkEq(static_cast<int>(dxmt9::convert::toBlendOperation(static_cast<u32>(BlendOp::Add))),
          static_cast<int>(dxmt9::metal_base::BlendOperation::Add),
          "BlendOp::Add → dxmt9::metal_base::BlendOperation::Add");
  checkEq(static_cast<int>(dxmt9::convert::toBlendOperation(static_cast<u32>(BlendOp::Subtract))),
          static_cast<int>(dxmt9::metal_base::BlendOperation::Subtract),
          "BlendOp::Subtract → dxmt9::metal_base::BlendOperation::Subtract");
  checkEq(
      static_cast<int>(dxmt9::convert::toBlendOperation(static_cast<u32>(BlendOp::RevSubtract))),
      static_cast<int>(dxmt9::metal_base::BlendOperation::ReverseSubtract),
      "BlendOp::RevSubtract → dxmt9::metal_base::BlendOperation::ReverseSubtract");
  checkEq(static_cast<int>(dxmt9::convert::toBlendOperation(static_cast<u32>(BlendOp::Min))),
          static_cast<int>(dxmt9::metal_base::BlendOperation::Min),
          "BlendOp::Min → dxmt9::metal_base::BlendOperation::Min");
  checkEq(static_cast<int>(dxmt9::convert::toBlendOperation(static_cast<u32>(BlendOp::Max))),
          static_cast<int>(dxmt9::metal_base::BlendOperation::Max),
          "BlendOp::Max → dxmt9::metal_base::BlendOperation::Max");
  checkEq(static_cast<int>(dxmt9::convert::toBlendOperation(0u)),
          static_cast<int>(dxmt9::metal_base::BlendOperation::Add),
          "out-of-range BlendOp falls back to Add");
  checkEq(static_cast<int>(dxmt9::convert::toBlendOperation(0xffffu)),
          static_cast<int>(dxmt9::metal_base::BlendOperation::Add),
          "out-of-range BlendOp falls back to Add (high value)");
}

void testPipelineKeyDifferentiatesBlendOps() {
  // Distinct blend ops must land on distinct keys so the pipeline-cache
  // does not alias different blend semantics into one PSO.
  DrawDesc baseDesc{};
  baseDesc.rs.values[RS_ALPHABLEND_ENABLE] = 1u;
  baseDesc.rs.values[RS_BLEND_OP] = static_cast<u32>(BlendOp::Add);
  DrawDesc subDesc = baseDesc;
  subDesc.rs.values[RS_BLEND_OP] = static_cast<u32>(BlendOp::Subtract);

  const auto baseKeys = makeBlend(makeFixture(baseDesc).hot);
  const auto subKeys = makeBlend(makeFixture(subDesc).hot);
  check(!(baseKeys[0] == subKeys[0]), "different RS_BLEND_OP yields different BlendAttachmentKey");
  check(dxmt9::pipeline::BlendAttachmentKeyHash{}(baseKeys[0]) !=
            dxmt9::pipeline::BlendAttachmentKeyHash{}(subKeys[0]),
        "different RS_BLEND_OP yields different BlendAttachmentKey hash");

  DrawDesc alphaDesc = baseDesc;
  alphaDesc.rs.values[RS_SEPARATE_ALPHA_BLEND_ENABLE] = 1u;
  alphaDesc.rs.values[RS_BLEND_OP_ALPHA] = static_cast<u32>(BlendOp::Max);
  const auto alphaKeys = makeBlend(makeFixture(alphaDesc).hot);
  check(!(baseKeys[0] == alphaKeys[0]),
        "separate alpha lane override yields different BlendAttachmentKey");
  check(dxmt9::pipeline::BlendAttachmentKeyHash{}(baseKeys[0]) !=
            dxmt9::pipeline::BlendAttachmentKeyHash{}(alphaKeys[0]),
        "separate alpha lane override yields different BlendAttachmentKey hash");
}

void testShaderSourceDebugEnvDefaultMatchesDefaultVsOutTrim() {
  check(dxmt9::ir::partialPrecisionFp16Enabled(),
        "partialPrecisionFp16Enabled must be true by default");
  check(dxmt9::pipeline::shaderSourceDebugEnvIsDefault(),
        "shaderSourceDebugEnvIsDefault must be true with default-on VSOut trimming and "
        "DXMT9_PP_FP16");
  const auto keyTrimOn = dxmt9::pipeline::makeShaderSourceDebugEnvKey(
      true, false, false, false, false, false, false, false, {}, false, false, false, false);
  const auto keyTrimOff = dxmt9::pipeline::makeShaderSourceDebugEnvKey(
      false, false, false, false, false, false, false, false, {}, false, false, false, false);
  check(keyTrimOn != keyTrimOff,
        "makeShaderSourceDebugEnvKey distinguishes trimUnusedVaryings on vs off");
  const auto keyPpOff = dxmt9::pipeline::makeShaderSourceDebugEnvKey(
      true, false, false, false, false, false, false, false, {}, false, false, false, false, true,
      false);
  const auto keyPpOn = dxmt9::pipeline::makeShaderSourceDebugEnvKey(
      true, false, false, false, false, false, false, false, {}, false, false, false, false, true,
      true);
  check(keyPpOff != keyPpOn,
        "makeShaderSourceDebugEnvKey distinguishes partialPrecisionFp16 off vs on");
}

void testDisabledBlendCanonicalizesOpsAndFactors() {
  DrawDesc desc{};
  desc.rs.values[RS_ALPHABLEND_ENABLE] = 0u;
  desc.rs.values[RS_SEPARATE_ALPHA_BLEND_ENABLE] = 1u;
  desc.rs.values[RS_BLEND_OP] = static_cast<u32>(BlendOp::Subtract);
  desc.rs.values[RS_BLEND_OP_ALPHA] = static_cast<u32>(BlendOp::Max);
  desc.rs.values[RS_SRC_BLEND] = static_cast<u32>(BlendFactor::SrcAlpha);
  desc.rs.values[RS_DEST_BLEND] = static_cast<u32>(BlendFactor::InvSrcAlpha);
  desc.rs.values[RS_SRC_BLEND_ALPHA] = static_cast<u32>(BlendFactor::One);
  desc.rs.values[RS_DEST_BLEND_ALPHA] = static_cast<u32>(BlendFactor::One);

  const auto keys = makeBlend(makeFixture(desc).hot);
  check(!keys[0].blendingEnabled, "disabled blend clears blendingEnabled");
  checkEq(keys[0].rgbBlendOperation, static_cast<u32>(BlendOp::Add),
          "disabled blend canonicalizes RGB op to Add");
  checkEq(keys[0].alphaBlendOperation, static_cast<u32>(BlendOp::Add),
          "disabled blend canonicalizes alpha op to Add");
  checkEq(keys[0].sourceRGBBlendFactor, static_cast<u32>(BlendFactor::One),
          "disabled blend canonicalizes src RGB factor to One");
  checkEq(keys[0].destinationRGBBlendFactor, static_cast<u32>(BlendFactor::Zero),
          "disabled blend canonicalizes dst RGB factor to Zero");
  checkEq(keys[0].sourceAlphaBlendFactor, static_cast<u32>(BlendFactor::One),
          "disabled blend canonicalizes src alpha factor to One");
  checkEq(keys[0].destinationAlphaBlendFactor, static_cast<u32>(BlendFactor::Zero),
          "disabled blend canonicalizes dst alpha factor to Zero");
}

void testFfpPixelBackendIdentityIncludesTexTransformFlags() {
  FfpPixelKey pkA{};
  FfpPixelKey pkB{};
  pkA.stages[0].texTransformFlags = 0u;
  pkB.stages[0].texTransformFlags = 2u;
  ShaderRef psA{.payload = ShaderRef::FfpPixelPayload{pkA}};
  ShaderRef psB{.payload = ShaderRef::FfpPixelPayload{pkB}};
  check(dxmt9::pipeline::detail::makeBackendShaderIdentityHash(psA) !=
            dxmt9::pipeline::detail::makeBackendShaderIdentityHash(psB),
        "hashFfpPixelBackendIdentity must distinguish texTransformFlags");
}

void testDirectShaderVariantKeyDoesNotXorCancel() {
  FfpPixelKey pkA{};
  ShaderRef psA{.payload = ShaderRef::FfpPixelPayload{pkA}};
  dxmt9::pipeline::DirectShaderVariantKeyInput inA{};
  inA.pixelShader = psA;
  inA.clipPlaneMask = 0u;
  inA.fvf = 0u;
  dxmt9::pipeline::DirectShaderVariantKeyInput inB = inA;
  inB.clipPlaneMask = 1u;
  inB.fvf = 1u;
  check(dxmt9::pipeline::makeDirectShaderVariantKey(inA).hash !=
            dxmt9::pipeline::makeDirectShaderVariantKey(inB).hash,
        "DirectShaderVariantKey hash must not collide on XOR-canceling fields");
}

}  // namespace

int main() {
  try {
    testDefaultBlendDescriptor();
    testBlendOpSubtractAppliesToRgb();
    testSeparateAlphaLaneFullyOverrides();
    testSeparateAlphaGateHonored();
    testBlendOpMetalMapping();
    testPipelineKeyDifferentiatesBlendOps();
    testShaderSourceDebugEnvDefaultMatchesDefaultVsOutTrim();
    testDisabledBlendCanonicalizesOpsAndFactors();
    testFfpPixelBackendIdentityIncludesTexTransformFlags();
    testDirectShaderVariantKeyDoesNotXorCancel();
  } catch (const TestFailure& failure) {
    std::cerr << "blend_op_family_spec failed: " << failure.what() << '\n';
    return 1;
  } catch (const std::exception& ex) {
    std::cerr << "blend_op_family_spec unexpected exception: " << ex.what() << '\n';
    return 1;
  }

  std::cout << "blend_op_family_spec passed\n";
  return 0;
}
