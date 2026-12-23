#include "metal/dxmt9_direct_binding_shadow.hpp"
#include "metal/dxmt9_direct_pso_memo.hpp"
#include "pipeline/dxmt9_pipeline_cache.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>

namespace {

using namespace dxmt9;
using namespace dxmt9::direct_wire;

void require(bool value, const char* name) {
  if (value) return;
  std::fprintf(stderr, "PSO memo property failed: %s\n", name);
  std::exit(1);
}

using Shapes = std::array<std::uint8_t, core::kMaxTextures>;

// Feed the real serial builder from the unprojected source. A memo miss is
// allowed to be conservative. A memo hit cannot hide a changed canonical key.
pipeline::ShaderVariantKey serial(const DirectEncodeState& state, const DirectPsoDrawContext& draw,
                                  const Shapes& shapes) {
  pipeline::DirectShaderVariantKeyInput input{};
  input.renderStates = state.renderStates;
  input.samplerStates = &state.samplerStates;
  input.boundTexShapes = &shapes;
  input.nonNullTextureMask = state.nonNullTextureMask;
  input.vertexShader = core::ShaderRef::makeBytecode(state.vertexShader.value, {});
  input.pixelShader = core::ShaderRef::makeBytecode(state.pixelShader.value, {});
  input.declLayoutHash = state.vertexDeclaration.value;
  input.fvf = draw.declFvf;
  input.clipPlaneMask =
      state.renderStates[core::RS_CLIPPING] ? state.renderStates[core::RS_CLIP_PLANE_ENABLE] : 0u;
  input.sampleCount = draw.sampleCount;
  input.colorFormats = draw.formats;
  input.useStageInVertexFetch = draw.stageIn;
  input.vertexDescriptorHash = draw.descriptorHash;
  input.psUsedSamplerMask = draw.usedSamplers;
  input.psUsesTextureTypes = true;
  return pipeline::makeDirectShaderVariantKey(input);
}

void testProjection() {
  DirectEncodeState state;
  state.bindToCurrentThread();
  state.vertexShader = {101u};
  state.pixelShader = {202u};
  state.vertexDeclaration = {303u};
  DirectPsoDrawContext draw{
      .formats = {80u, 80u, 80u, 80u}, .sampleCount = 4u, .usedSamplers = 0x8055u};
  Shapes shapes{};
  shapes.fill(3u);
  state.nonNullTextureMask = 0xffffu;
  for (auto slot : DirectPsoInputs::kRenderSlots)
    state.renderStates[slot] = 1u;
  const auto snapshot = [&] { return DirectPsoInputs{state, draw, shapes, false, 0u}; };
  const auto original = snapshot();
  const auto expected = serial(state, draw, shapes);
  for (auto& rs : state.renderStates) {
    const auto old = rs;
    for (const auto value :
         {0u, 2u, 7u, 15u, core::kFourCcAtoc, core::kFourCcA2M1, core::kFourCcA2M0, 0xffffffffu}) {
      rs = value;
      require(snapshot() != original || serial(state, draw, shapes) == expected,
              "equal projection preserves all raw RS dependencies");
    }
    rs = old;
  }
  {
    state.renderStates[core::RS_ADAPTIVETESS_Y] = 0u;
    state.renderStates[core::RS_POINTSIZE] = std::bit_cast<std::uint32_t>(1.0f);
    require(!serial(state, draw, shapes).alphaToCoverage, "ATOC default disabled");
    state.renderStates[core::RS_POINTSIZE] = core::kFourCcA2M1;
    require(serial(state, draw, shapes).alphaToCoverage, "AMD A2M1 on RS_POINTSIZE enables ATOC");
    require(core::isPointSizeSpecialToken(core::kFourCcA2M1), "A2M1 recognized as pointSize token");
    state.renderStates[core::RS_POINTSIZE] = core::kFourCcA2M0;
    require(!serial(state, draw, shapes).alphaToCoverage, "AMD A2M0 on RS_POINTSIZE disables ATOC");
    require(core::isPointSizeSpecialToken(core::kFourCcA2M0), "A2M0 recognized as pointSize token");
    require(core::isPointSizeSpecialToken(core::kFourCcInst), "INST recognized as pointSize token");
    require(core::isPointSizeSpecialToken(core::kFourCcCent), "CENT recognized as pointSize token");
    require(!core::isPointSizeSpecialToken(std::bit_cast<std::uint32_t>(4.0f)),
            "ordinary float pointSize is not a special token");
    state.renderStates[core::RS_ADAPTIVETESS_Y] = 1u;
    state.renderStates[core::RS_POINTSIZE] = 1u;
  }
  for (unsigned i = 0u; i < core::kMaxTextures; ++i) {
    const bool used = (draw.usedSamplers & (1u << i)) != 0u;
    state.nonNullTextureMask ^= 1u << i;
    require((snapshot() != original) == used, "sampler binding visibility");
    state.nonNullTextureMask ^= 1u << i;
    for (unsigned shape = 0u; shape < 256u; ++shape) {
      shapes[i] = static_cast<std::uint8_t>(shape);
      require((snapshot() != original) == (used && shape != 3u),
              "texture type, depth, half, shadow and FETCH4 flags");
    }
    shapes[i] = 3u;
    for (auto& item : state.samplerStates[i]) {
      const auto old = item;
      for (auto value : {1u, core::kFourCcGet4, core::kFourCcGet1, 0x80000000u, 0x7fc00000u}) {
        item = value;
        require(snapshot() != original || serial(state, draw, shapes) == expected,
                "raw sampler projection agrees with the serial builder");
      }
      item = old;
    }
    auto& filter = state.samplerStates[i][core::SAMP_MAG_FILTER];
    const auto old = filter;
    filter = old == 1u ? 2u : 1u;
    require((snapshot() != original) == used, "GET4 point-filter gate");
    filter = old;
  }
  for (auto& stream : state.streams) {
    ++stream.offset;
    require(snapshot() == original, "buffer offsets remain dynamic");
    ++stream.stride;
    require(snapshot() != original, "pulling stride");
    --stream.stride;
  }
  state.streams[0].stride = 48u;
  require(DirectPsoInputs(state, draw, shapes, true, 12u) != snapshot(), "UP overrides stride");
  require(DirectPsoInputs(state, draw, shapes, true, 48u) == snapshot(), "effective stride");
  draw.stageIn = true;
  require(DirectPsoInputs(state, draw, shapes, true, 12u) == snapshot(),
          "stage-in descriptor owns the stride");
  const auto stageIn = snapshot();
  ++draw.descriptorHash;
  require(snapshot() != stageIn, "stage-in descriptor identity");
  const auto change = [&](auto& axis) {
    const auto old = axis;
    const auto saved = snapshot();
    axis = !old;
    require(snapshot() != saved, "all draw-only axes retained");
    axis = old;
  };
  change(draw.point);
  change(draw.stageIn);
  change(draw.depthOrStencil);
  change(draw.vsBanks);
  change(draw.psBanks);
  change(draw.formats[3]);
  change(draw.sampleCount);
  change(draw.declFvf);
  change(draw.usedSamplers);
  change(state.vertexShader.value);
  change(state.pixelShader.value);
  change(state.vertexDeclaration.value);
  change(state.resetGeneration);
  // R11/R13: D3DTTFF_PROJECTED toggles DirectPsoInputs equality for active 2D
  // stages (stage 0 is in usedSamplers=0x8055u); programmable VS ignores
  // D3DTTFF_COUNT* and divides by .w, FFP VS tracks COUNT, and Cube skips proj.
  {
    shapes[0] = 1u;  // 2D texture
    const auto savedProg = snapshot();
    state.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] = 0x103u;
    require(snapshot() != savedProg, "R11 programmable VS D3DTTFF_PROJECTED invalidates memo");
    const auto projCount3 = snapshot();
    state.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] = 0x104u;
    require(snapshot() == projCount3, "R13 programmable VS uses .w regardless of COUNT3/COUNT4");
    state.vertexShader = {};
    const auto ffpCount4 = snapshot();
    state.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] = 0x103u;
    require(snapshot() != ffpCount4, "R13 FFP VS distinguishes COUNT3 vs COUNT4 divisor");
    shapes[0] = 3u;  // Cube texture
    const auto cubeProj = snapshot();
    state.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] = 0u;
    require(snapshot() == cubeProj, "cube texture ignores D3DTTFF_PROJECTED");
    state.vertexShader = {101u};
    state.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] = 0u;
  }
}

void testCollisionsAndRestarts() {
  // Same tag, three different states. Six possible actions at each step
  // cover failed publication, eviction, A-B-A, reset and encoder restart.
  std::array<DirectPsoInputs, 3> keys{};
  keys[1].context.point = true;
  keys[2].context.depthOrStencil = true;
  for (const auto& key : keys)
    require(DirectPsoMemo::setIndex(key) == DirectPsoMemo::setIndex(keys[0]), "forced collision");
  unsigned hits = 0u, rebinds = 0u;
  for (unsigned trace = 0u; trace < 46656u; ++trace) {
    DirectPsoMemo memo;
    DirectBindingShadow binding;
    unsigned encoded = trace;
    std::uint64_t serialEpoch = 0u;
    for (unsigned step = 0u; step < 6u; ++step, encoded /= 6u) {
      const unsigned op = encoded % 6u;
      if (op == 3u) {
        binding.resetPassPreserveMetal4Tables();
        continue;
      }
      if (op == 4u) {
        memo.clear();
        serialEpoch += 3u;
        continue;
      }
      if (op == 5u) {
        const auto* before = memo.find(keys[0]);
        memo.insert(keys[0], {});
        require(before == memo.find(keys[0]), "failed pipeline cannot replace a ready way");
        continue;
      }
      const auto handle = serialEpoch + 1u + op;
      const bool bias = op == 1u;
      const auto* hit = memo.find(keys[op]);
      if (hit) {
        ++hits;
        require(hit->handle == handle && hit->samplerLodBias == bias, "serial PSO and bias");
      } else {
        memo.insert(keys[op], {handle, bias});
      }
      const bool needsBind = binding.lastBoundPsoHandle != handle;
      const bool bound = binding.decidePsoBind(hit ? hit->handle : handle);
      require(bound == needsBind && binding.lastBoundPsoHandle == handle, "encoder generation");
      if (hit && bound) ++rebinds;
    }
  }
  require(hits && rebinds, "hit and required rebind both reached");
  std::printf("46656 PSO histories, %u hits, %u required rebinds\n", hits, rebinds);
}

}  // namespace

int main() {
  testProjection();
  testCollisionsAndRestarts();
}
