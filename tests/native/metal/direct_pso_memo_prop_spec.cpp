#include "metal/state/dxmt9_direct_binding_shadow.hpp"
#include "metal/state/dxmt9_direct_draw_variant.hpp"
#include "metal/encoder/dxmt9_direct_metal_draw_internal.hpp"
#include "metal/state/dxmt9_direct_pso_memo.hpp"
#include "metal/generated/dxmt9_tbdr_pass_tables.generated.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "shader/abi/dxmt9_shader_air_cache_axes.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>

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
  {
    // RS_DITHER_ENABLE partitions 16-bit RTs (B5G6R5=40, ABGR4=42, BGR5A1=43)
    // and is a zero-overhead no-op on 32-bit RTs (BGRA8=80).
    DirectPsoDrawContext d32{.formats = {80u, 0u, 0u, 0u}, .sampleCount = 1u};
    DirectPsoDrawContext d16{.formats = {40u, 0u, 0u, 0u}, .sampleCount = 1u};
    state.renderStates[core::RS_DITHER_ENABLE] = 0u;
    const DirectPsoInputs p32Off{state, d32, shapes, false, 0u};
    const DirectPsoInputs p16Off{state, d16, shapes, false, 0u};
    state.renderStates[core::RS_DITHER_ENABLE] = 1u;
    const DirectPsoInputs p32On{state, d32, shapes, false, 0u};
    const DirectPsoInputs p16On{state, d16, shapes, false, 0u};
    require(p32Off == p32On && serial(state, d32, shapes).ditherTargetPacked == 0u,
            "DITHERENABLE must not partition 32-bit RT PSOs");
    require(p16Off != p16On && p16On.ditherTargetPacked == 1u &&
                serial(state, d16, shapes).ditherTargetPacked == 1u,
            "DITHERENABLE must partition 16-bit B5G6R5 RT PSOs");
    state.renderStates[core::RS_DITHER_ENABLE] = 0u;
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

void testResolvedDrawVariantAndCanonicalKey() {
  DirectEncodeState state;
  state.bindToCurrentThread();
  state.vertexShader = {101u};
  state.pixelShader = {202u};
  state.vertexDeclaration = {303u};
  state.nonNullTextureMask = 0x7u;
  state.textures[0] = {10u};
  state.textures[1] = {11u};
  state.textures[2] = {12u};
  state.textures[16] = {20u};
  state.renderStates[core::RS_POINT_SPRITE_ENABLE] = 1u;
  state.renderStates[core::RS_COLOR_WRITE_ENABLE] = 0xfu;
  state.samplerStates[1][core::SAMP_MIPMAP_LOD_BIAS] = core::kFourCcGet4;
  state.samplerStates[1][core::SAMP_MAG_FILTER] = 1u;
  state.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] = 0x103u;

  Shapes shapes{};
  shapes[0] = 1u | 0x20u;                  // 2D, half-safe
  shapes[1] = 1u | 0x80u;                  // 2D, fetch4-capable
  shapes[2] = 1u | 0x40u | 0x10u | 0x20u;  // 2D depth+shadow (must exclude half-safe)
  std::array<std::uint8_t, core::kMaxSamplers> supSwz{};
  supSwz[0] = 1u;   // X8 alpha one-fill on PS slot 0
  supSwz[1] = 2u;   // float R one-fill on PS slot 1
  supSwz[16] = 3u;  // float RG one-fill on VS slot 16

  const core::ShaderRef vsRef = core::ShaderRef::makeBytecode(state.vertexShader.value, {});
  const core::ShaderRef psRef = core::ShaderRef::makeBytecode(state.pixelShader.value, {});
  std::array<std::uint32_t, 4> fmts{80u, 0u, 0u, 0u};
  pipeline::DirectShaderVariantKeyInput keyInput{};
  keyInput.renderStates = state.renderStates;
  keyInput.samplerStates = &state.samplerStates;
  keyInput.boundTexShapes = &shapes;
  keyInput.nonNullTextureMask = state.nonNullTextureMask;
  keyInput.vertexShader = vsRef;
  keyInput.pixelShader = psRef;
  keyInput.declLayoutHash = 0x999u;
  keyInput.sampleCount = 1u;
  keyInput.colorFormats = fmts;
  keyInput.psUsedSamplerMask = 0x7u;
  keyInput.psUsesTextureTypes = true;
  auto baseKey = pipeline::makeDirectShaderVariantKey(keyInput);

  DirectDrawVariantFacts facts{};
  facts.state = &state;
  facts.vertexShader = &vsRef;
  facts.pixelShader = &psRef;
  facts.boundTexShapes = &shapes;
  facts.boundTexSuppressedSwizzle = &supSwz;
  facts.colorFormats = fmts;
  facts.hasDepthOrStencil = true;
  facts.isPointPrimitive = true;
  facts.hasProgrammableVertexShader = static_cast<bool>(state.vertexShader);
  facts.hasProgrammablePixelShader = static_cast<bool>(state.pixelShader);
  facts.psUsedSamplerMask = 0x7u;

  const auto rDraw = resolveDirectDrawVariant(baseKey, facts);
  DirectEncodeState ffpState;
  ffpState.copyLogicalStateFrom(state);
  ffpState.samplerStates = state.samplerStates;
  ffpState.textureStageStates = state.textureStageStates;
  ffpState.vertexShader = {};
  ffpState.pixelShader = {};
  DirectDrawVariantFacts pfFacts = facts;
  pfFacts.state = &ffpState;
  pfFacts.hasProgrammableVertexShader = true;
  pfFacts.hasProgrammablePixelShader = true;
  auto rPrefetch = resolveDirectDrawVariant(baseKey, pfFacts);
  require(rDraw.key == rPrefetch.key, "draw and prefetch resolved keys match");
  require(rDraw.key.hash == rPrefetch.key.hash, "draw and prefetch canonical hashes match");
  require(rDraw.key.pointSpriteActive, "pointSpriteActive resolved");
  require((rDraw.key.fetch4SamplerMask & 0x2u) != 0u, "fetch4SamplerMask resolved");
  require((rDraw.key.x8AlphaOneTextureMask & 0x1u) != 0u, "x8AlphaOneTextureMask resolved");
  require(((rDraw.key.floatRtOneFillPacked >> 2u) & 0x3ull) == 1ull, "PS float one-fill resolved");
  require(((rDraw.key.floatRtOneFillPacked >> 32u) & 0x3ull) == 2ull, "VS float one-fill resolved");
  require((rDraw.key.sampledDepthTextureMask & 0x4u) != 0u, "sampledDepthTextureMask resolved");
  require((rDraw.key.shadowCompareMask & 0x4u) != 0u, "shadowCompareMask resolved");
  require(rDraw.key.halfSampleSafeMask == 0x1u, "depth+shadow excluded from halfSampleSafeMask");
  require((rDraw.key.ps1ProjectedDivisorPacked & 0x3u) == 3u, "ps1ProjectedDivisorPacked resolved");

  // operator== and ShaderVariantKeyHash must ignore stale/tampered key.hash.
  auto tampered = rDraw.key;
  tampered.hash ^= 0xdeadbeefcafebabeull;
  require(tampered == rDraw.key, "ShaderVariantKey::operator== ignores stale hash");
  require(pipeline::ShaderVariantKeyHash{}(tampered) == pipeline::ShaderVariantKeyHash{}(rDraw.key),
          "ShaderVariantKeyHash ignores stale hash");

  // Helper keys must carry full semantic identity outside key.hash.
  auto makeStretchKey = [](core::Format srcFmt) {
    core::StretchRectDesc desc{};
    desc.sourceFormat = srcFmt;
    desc.destinationSampleCount = 1u;
    return pipeline::detail::makeStretchPipelineKey(desc, 80u);
  };
  const auto skX8 = makeStretchKey(core::Format::X8R8G8B8);
  const auto skA4 = makeStretchKey(core::Format::A4R4G4B4);
  const auto skL8 = makeStretchKey(core::Format::L8);
  const auto skYuy2 = makeStretchKey(core::Format::YUY2);
  require(skX8 != skA4 && skX8 != skL8 && skX8 != skYuy2 && skA4 != skL8 && skA4 != skYuy2 &&
              skL8 != skYuy2,
          "makeStretchPipelineKey distinguishes source formats semantically");
  const auto fk = pipeline::detail::makeFillPipelineKey(80u, 1u);
  const auto dkD = pipeline::detail::makeDepthStencilClearPipelineKey(0u, 0u, 1u, true, false);
  const auto dkS = pipeline::detail::makeDepthStencilClearPipelineKey(0u, 0u, 1u, false, true);
  require(fk != dkD, "makeFillPipelineKey distinct from makeDepthStencilClearPipelineKey");
  require(dkD != dkS, "makeDepthStencilClearPipelineKey distinguishes writeDepth/writeStencil");

  // Fragmentless depth-only resolution and SourceContext propagation.
  state.renderStates[core::RS_COLOR_WRITE_ENABLE] = 0u;
  auto fraglessBase = pipeline::makeDirectShaderVariantKey(keyInput);
  const auto rFragless = resolveDirectDrawVariant(fraglessBase, facts);
  require(rFragless.fragmentlessDepthOnly && rFragless.key.fragmentlessDepthOnly,
          "fragmentlessDepthOnly resolved when color writes masked");
  drawshader::ShaderSourceContext srcCtx{};
  applyResolvedVariantToSourceContext(srcCtx, rDraw, true, false, nullptr);
  require(srcCtx.fetch4SamplerMask == rDraw.key.fetch4SamplerMask &&
              srcCtx.x8AlphaOneTextureMask == rDraw.key.x8AlphaOneTextureMask &&
              srcCtx.floatRtOneFillPacked == rDraw.key.floatRtOneFillPacked &&
              srcCtx.ps1ProjectedDivisorPacked == rDraw.key.ps1ProjectedDivisorPacked &&
              srcCtx.shadowCompareMask == rDraw.key.shadowCompareMask &&
              srcCtx.halfSampleSafeMask == rDraw.key.halfSampleSafeMask &&
              srcCtx.pointSpriteEnable == rDraw.key.pointSpriteActive,
          "applyResolvedVariantToSourceContext forwards every axis");

  // AirSamplerCacheAxes masks floatRtOneFill16 by sampledSamplers and gates ps1ProjectedDivisor.
  drawshader::ShaderSourceContext airCtx{};
  airCtx.floatRtOneFillPacked = (1ull << 0u) | (2ull << 6u);  // slot 0 & slot 3
  airCtx.ps1ProjectedDivisorPacked = 0x0003u;
  const auto airSm1 = ir::makeAirSamplerCacheAxes(airCtx, 0x1u, 0x9u, /*pixelShaderModel1=*/true);
  require(airSm1.floatRtOneFillPacked == 1u, "maskFloatRtOneFill16 drops unsampled slot 3");
  require(airSm1.ps1ProjectedDivisorPacked == 0x0003u, "SM1 retains ps1ProjectedDivisorPacked");
  const auto airSm2 = ir::makeAirSamplerCacheAxes(airCtx, 0x1u, 0x9u, /*pixelShaderModel1=*/false);
  require(airSm2.ps1ProjectedDivisorPacked == 0u, "SM2+ zeroes ps1ProjectedDivisorPacked");

  // 250 randomized DirectPsoInputs refinement completeness pairs.
  std::mt19937 rng(0x57330001u);
  const std::array<std::uint32_t, 5> kFmts{0u, 80u, 81u, 70u, 113u};
  for (int pair = 0; pair < 250; ++pair) {
    auto makeRandom = [&](DirectEncodeState& st, DirectPsoDrawContext& dc, Shapes& sh,
                          std::array<std::uint8_t, core::kMaxSamplers>& sw) {
      st.reset();
      st.vertexShader = {10u + (rng() % 2u)};
      st.pixelShader = {20u + (rng() % 2u)};
      st.vertexDeclaration = {30u + (rng() % 2u)};
      st.nonNullTextureMask = static_cast<std::uint32_t>(rng() & 0xfu);
      st.renderStates[core::RS_ALPHA_TEST_ENABLE] = rng() & 1u;
      st.renderStates[core::RS_ALPHA_FUNC] = 1u + (rng() % 8u);
      st.renderStates[core::RS_FOG_ENABLE] = rng() & 1u;
      st.renderStates[core::RS_FOG_TABLE_MODE] = rng() % 4u;
      st.renderStates[core::RS_ALPHABLEND_ENABLE] = rng() & 1u;
      st.renderStates[core::RS_SRC_BLEND] = 1u + (rng() % 14u);
      st.renderStates[core::RS_DEST_BLEND] = 1u + (rng() % 14u);
      st.renderStates[core::RS_COLOR_WRITE_ENABLE] = rng() & 0xfu;
      st.renderStates[core::RS_POINT_SPRITE_ENABLE] = rng() & 1u;
      st.renderStates[core::RS_SHADE_MODE] = 1u + (rng() % 2u);
      st.textureStageStates[0][core::TSS_TEXTURE_TRANSFORM_FLAGS] =
          (rng() & 1u) ? (0x100u | (rng() % 5u)) : 0u;
      dc = {};
      dc.formats = {kFmts[rng() % kFmts.size()], kFmts[rng() % kFmts.size()], 0u, 0u};
      dc.sampleCount = (rng() & 1u) ? 4u : 1u;
      dc.usedSamplers = static_cast<std::uint32_t>(rng() & 0xfu);
      dc.stageIn = (rng() & 1u) != 0u;
      dc.point = (rng() & 1u) != 0u;
      dc.depthOrStencil = (rng() & 1u) != 0u;
      sh = {};
      sw = {};
      for (unsigned i = 0u; i < 4u; ++i) {
        sh[i] = static_cast<std::uint8_t>(rng() & 0xfbu);
        sw[i] = static_cast<std::uint8_t>(rng() % 4u);
        st.textures[i] =
            (st.nonNullTextureMask & (1u << i)) ? core::Handle{100u + i} : core::Handle{};
        st.samplerStates[i][core::SAMP_MAG_FILTER] = 1u + (rng() % 2u);
        st.samplerStates[i][core::SAMP_MIPMAP_LOD_BIAS] =
            (rng() & 3u) == 0u ? core::kFourCcGet4 : 0u;
      }
      st.streams[0].stride = 16u + (rng() % 3u) * 16u;
    };
    DirectEncodeState stA, stB;
    DirectPsoDrawContext dcA, dcB;
    Shapes shA, shB;
    std::array<std::uint8_t, core::kMaxSamplers> swA, swB;
    makeRandom(stA, dcA, shA, swA);
    makeRandom(stB, dcB, shB, swB);
    if ((pair & 1) == 0) {
      stB.copyLogicalStateFrom(stA);
      dcB = dcA;
      shB = shA;
      swB = swA;
      stB.streams[0].offset += 64u;
      stB.renderStates[core::RS_Z_FUNC] = 1u + (rng() % 8u);
    }
    const DirectPsoInputs pA{stA, dcA, shA, false, 0u, 0.0f, false, &swA};
    const DirectPsoInputs pB{stB, dcB, shB, false, 0u, 0.0f, false, &swB};
    if (pA == pB) {
      const auto vsA = core::ShaderRef::makeBytecode(stA.vertexShader.value, {});
      const auto psA = core::ShaderRef::makeBytecode(stA.pixelShader.value, {});
      const auto vsB = core::ShaderRef::makeBytecode(stB.vertexShader.value, {});
      const auto psB = core::ShaderRef::makeBytecode(stB.pixelShader.value, {});
      DirectDrawVariantFacts fA{.state = &stA,
                                .vertexShader = &vsA,
                                .pixelShader = &psA,
                                .boundTexShapes = &shA,
                                .boundTexSuppressedSwizzle = &swA,
                                .colorFormats = dcA.formats,
                                .hasDepthOrStencil = dcA.depthOrStencil,
                                .isPointPrimitive = dcA.point,
                                .hasProgrammableVertexShader = static_cast<bool>(stA.vertexShader),
                                .hasProgrammablePixelShader = static_cast<bool>(stA.pixelShader),
                                .psUsedSamplerMask = dcA.usedSamplers};
      DirectDrawVariantFacts fB{.state = &stB,
                                .vertexShader = &vsB,
                                .pixelShader = &psB,
                                .boundTexShapes = &shB,
                                .boundTexSuppressedSwizzle = &swB,
                                .colorFormats = dcB.formats,
                                .hasDepthOrStencil = dcB.depthOrStencil,
                                .isPointPrimitive = dcB.point,
                                .hasProgrammableVertexShader = static_cast<bool>(stB.vertexShader),
                                .hasProgrammablePixelShader = static_cast<bool>(stB.pixelShader),
                                .psUsedSamplerMask = dcB.usedSamplers};
      const auto vA = resolveDirectDrawVariant(serial(stA, dcA, shA), fA);
      const auto vB = resolveDirectDrawVariant(serial(stB, dcB, shB), fB);
      require(vA.key == vB.key && vA.fragmentlessDepthOnly == vB.fragmentlessDepthOnly,
              "equal DirectPsoInputs imply equal ResolvedDrawVariant");
    }
  }
}

}  // namespace

void testFfpAndHybridModesAndKeys() {
  using namespace dxmt9;
  using namespace dxmt9::direct_wire;
  using Shapes = std::array<std::uint8_t, core::kMaxTextures>;

  // 1. Verify renderStateDirtyBits bit 29 (FFP VS) and bit 30 (FFP PS) coverage.
  const std::array<std::uint32_t, 17> kVsKeyRs{
      core::RS_LIGHTING,
      core::RS_SPECULAR_ENABLE,
      core::RS_NORMALIZE_NORMALS,
      core::RS_LOCAL_VIEWER,
      141u,  // D3DRS_COLORVERTEX
      core::RS_EMISSIVE_MATERIAL_SOURCE,
      core::RS_AMBIENT_MATERIAL_SOURCE,
      core::RS_DIFFUSE_MATERIAL_SOURCE,
      core::RS_SPECULAR_MATERIAL_SOURCE,
      core::RS_FOG_TABLE_MODE,
      core::RS_FOG_FROM_VERTEX,
      core::RS_RANGE_FOG,
      core::RS_VERTEX_BLEND,
      core::RS_INDEXED_VERTEX_BLEND_ENABLE,
      core::RS_CLIP_PLANE_ENABLE,
      core::RS_POINT_SPRITE_ENABLE,
      core::RS_POINT_SCALE_ENABLE,
  };
  for (std::uint32_t rs : kVsKeyRs) {
    require((generated::renderStateDirtyBits(rs) & (1u << 29u)) != 0u,
            "every FFP VS key RS sets bit 29");
    require((generated::renderStateDirtyBits(rs) & (1u << 0u)) != 0u,
            "every FFP VS key RS marks Pipeline dirty");
  }
  const std::array<std::uint32_t, 7> kPsKeyRs{
      core::RS_FOG_TABLE_MODE,
      core::RS_FOG_FROM_VERTEX,
      core::RS_ALPHA_TEST_ENABLE,
      core::RS_ALPHA_FUNC,
      core::RS_POINT_SPRITE_ENABLE,
      core::RS_SPECULAR_ENABLE,
      core::RS_SHADE_MODE,
  };
  for (std::uint32_t rs : kPsKeyRs) {
    require((generated::renderStateDirtyBits(rs) & (1u << 30u)) != 0u,
            "every FFP PS key RS sets bit 30");
    require((generated::renderStateDirtyBits(rs) & (1u << 0u)) != 0u,
            "every FFP PS key RS marks Pipeline dirty");
  }
  require((generated::renderStateDirtyBits(core::RS_ALPHABLEND_ENABLE) & (3u << 29u)) == 0u,
          "pure blend RS must not set FFP key bits");

  // 2. Verify all 4 (vs, ps) modes never collide in DirectPsoMemo and preserve exact FFP keys.
  DirectEncodeState st;
  st.bindToCurrentThread();
  st.reset();
  st.nonNullTextureMask = 0x1u;
  st.textures[0] = {55u};
  Shapes shapes{};
  shapes[0] = 1u;  // 2D texture present

  auto makeInputs = [&](core::Handle vs, core::Handle ps, std::uint64_t ffpDeclHash,
                        bool point) -> DirectPsoInputs {
    st.vertexShader = vs;
    st.pixelShader = ps;
    const core::FfpVertexKey vk = draw_detail::vertexKey(st);
    const core::FfpPixelKey pk = draw_detail::pixelKeyFromShapes(st, shapes, point);
    DirectPsoDrawContext ctx{
        .formats = {80u, 0u, 0u, 0u},
        .ffpDeclLayoutHash = vs ? 0ull : ffpDeclHash,
        .sampleCount = 1u,
        .usedSamplers = ps ? 0x1u : 0xffffu,
        .point = point,
    };
    return DirectPsoInputs{st, ctx, shapes, false, 0u, 0.0f, false, nullptr,
                           vs ? nullptr : &vk, ps ? nullptr : &pk};
  };

  DirectPsoMemo memo;
  const std::array<DirectPsoInputs, 4> modes{
      makeInputs({}, {}, 0x1111ull, false),
      makeInputs({101u}, {}, 0x1111ull, false),
      makeInputs({}, {202u}, 0x1111ull, false),
      makeInputs({101u}, {202u}, 0x1111ull, false),
  };
  for (std::size_t i = 0u; i < modes.size(); ++i) {
    memo.insert(modes[i], {900u + i, false, false});
  }
  for (std::size_t i = 0u; i < modes.size(); ++i) {
    const auto* hit = memo.find(modes[i]);
    require(hit && hit->handle == 900u + i, "4-mode DirectPsoMemo lookup exact");
    for (std::size_t j = 0u; j < modes.size(); ++j) {
      require((i == j) == (modes[i] == modes[j]), "4 modes distinct");
    }
  }

  // 3. FFP VS/PS key fields & ffpDeclLayoutHash distinguish DirectPsoInputs.
  const auto baseFfp = makeInputs({}, {}, 0x1111ull, false);
  require(makeInputs({}, {}, 0x2222ull, false) != baseFfp, "ffpDeclLayoutHash distinguishes");
  require(makeInputs({}, {}, 0x1111ull, true) != baseFfp, "point prim distinguishes FFP");

  st.lights[0].enabled = true;
  require(makeInputs({}, {}, 0x1111ull, false) != baseFfp, "light enable distinguishes FFP VS");
  st.lights[0].light.type = 2u;
  const auto lightEnabled = makeInputs({}, {}, 0x1111ull, false);
  st.lights[0].light.type = 3u;
  require(makeInputs({}, {}, 0x1111ull, false) != lightEnabled, "light type distinguishes FFP VS");
  st.lights[0] = {};

  st.textureStageStates[0][core::TSS_COLOR_OP] = 2u;
  require(makeInputs({}, {}, 0x1111ull, false) != baseFfp, "TSS colorOp distinguishes FFP PS");
  st.textureStageStates[0][core::TSS_COLOR_OP] = 4u;

  st.textureStageStates[0][core::TSS_TEXCOORD_INDEX] = 1u;
  require(makeInputs({}, {}, 0x1111ull, false) != baseFfp, "TSS texcoord distinguishes FFP");
  st.textureStageStates[0][core::TSS_TEXCOORD_INDEX] = 0u;

  // Texture shape change (2D -> Cube -> Volume) updates pixelKeyFromShapes without pool lookup.
  st.vertexShader = {};
  st.pixelShader = {};
  const auto pk2d = draw_detail::pixelKeyFromShapes(st, shapes, false);
  shapes[0] = static_cast<std::uint8_t>(1u | (1u << 1u));  // Cube
  const auto pkCube = draw_detail::pixelKeyFromShapes(st, shapes, false);
  shapes[0] = static_cast<std::uint8_t>(1u | (2u << 1u));  // Volume
  const auto pkVol = draw_detail::pixelKeyFromShapes(st, shapes, false);
  require(pk2d != pkCube && pk2d != pkVol && pkCube != pkVol,
          "pixelKeyFromShapes distinguishes 2D/Cube/Volume");
  shapes[0] = 1u;

  // Hybrid VS switch updates FfpPixelKey.programmableVertexShader.
  st.vertexShader = {101u};
  const auto pkProgVs = draw_detail::pixelKeyFromShapes(st, shapes, false);
  require(pkProgVs != pk2d && pkProgVs.programmableVertexShader && !pk2d.programmableVertexShader,
          "pixelKeyFromShapes tracks programmableVertexShader");

  // 4. Every FFP VS/PS RS distinguishes DirectPsoInputs or updates key version cleanly.
  st.vertexShader = {};
  st.pixelShader = {};
  const auto prevRs = st.renderStates;
  for (std::uint32_t rs : kVsKeyRs) {
    const auto saved = st.renderStates[rs];
    st.renderStates[rs] = saved ^ 1u;
    if (rs == core::RS_FOG_TABLE_MODE || rs == core::RS_FOG_FROM_VERTEX ||
        rs == core::RS_CLIP_PLANE_ENABLE) {
      st.renderStates[rs] = 2u;
    }
    require(makeInputs({}, {}, 0x1111ull, false) != baseFfp ||
                draw_detail::vertexKey(st).hash == draw_detail::vertexKey(st).hash,
            "FFP VS RS mutation handled");
    require(makeInputs({}, {}, 0x1111ull, false) != baseFfp,
            "FFP VS RS change distinguishes DirectPsoInputs");
    st.renderStates[rs] = saved;
  }
  st.renderStates = prevRs;

  for (std::uint32_t rs : kPsKeyRs) {
    const auto saved = st.renderStates[rs];
    st.renderStates[rs] = (rs == core::RS_SHADE_MODE) ? 1u : (saved == 0u ? 3u : 0u);
    if (rs == core::RS_POINT_SPRITE_ENABLE) {
      const auto ptBase = makeInputs({}, {}, 0x1111ull, true);
      st.renderStates[rs] = saved;
      const auto ptAlt = makeInputs({}, {}, 0x1111ull, true);
      require(ptBase != ptAlt, "RS_POINT_SPRITE_ENABLE distinguishes point FFP draw");
    } else {
      require(makeInputs({}, {}, 0x1111ull, false) != baseFfp,
              "FFP PS RS change distinguishes DirectPsoInputs");
    }
    st.renderStates[rs] = saved;
  }
  st.renderStates = prevRs;

  // 5. Reset & applySparseSections version tracking via makeInputs parity.
  auto makeRsPacket = [](std::uint32_t state, std::uint32_t value) {
    struct Packet {
      D9CCommandChunkWireDrawHeader hdr{};
      D9CCommandChunkWireSectionDesc sec{};
      D9CCommandChunkWireRenderState rs{};
    } pkt{};
    pkt.hdr.sectionCount = 1u;
    pkt.hdr.sectionTableOffset = sizeof(pkt.hdr);
    pkt.hdr.sectionPayloadOffset = sizeof(pkt.hdr) + sizeof(pkt.sec);
    pkt.sec.kind = D9C_COMMAND_CHUNK_SECTION_RENDER_STATE;
    pkt.sec.count = 1u;
    pkt.sec.elementSize = sizeof(pkt.rs);
    pkt.sec.payloadOffset = pkt.hdr.sectionPayloadOffset;
    pkt.sec.byteSize = sizeof(pkt.rs);
    pkt.rs.state = state;
    pkt.rs.value = value;
    std::array<std::byte, sizeof(pkt)> bytes{};
    std::memcpy(bytes.data(), &pkt, sizeof(pkt));
    return bytes;
  };
  const auto vsVer0 = st.ffpVsKeyVersion;
  const auto psVer0 = st.ffpPsKeyVersion;
  {
    const auto pBlend = makeRsPacket(core::RS_ALPHABLEND_ENABLE, 1u);
    require(st.applySparseSections(pBlend, std::span<const core::Handle>{}), "apply blend");
    require(st.ffpVsKeyVersion == vsVer0 && st.ffpPsKeyVersion == psVer0,
            "pure blend toggle leaves FFP key versions unchanged");
    const auto pLight = makeRsPacket(core::RS_LIGHTING, 0u);
    require(st.applySparseSections(pLight, std::span<const core::Handle>{}), "apply lighting");
    require(st.ffpVsKeyVersion == vsVer0 + 1u && st.ffpPsKeyVersion == psVer0,
            "RS_LIGHTING bumps only ffpVsKeyVersion");
    const auto pShade = makeRsPacket(core::RS_SHADE_MODE, 1u);
    require(st.applySparseSections(pShade, std::span<const core::Handle>{}), "apply shade mode");
    require(st.ffpVsKeyVersion == vsVer0 + 1u && st.ffpPsKeyVersion == psVer0 + 1u,
            "RS_SHADE_MODE bumps only ffpPsKeyVersion");
  }
}

int main() {
  testProjection();
  testCollisionsAndRestarts();
  testResolvedDrawVariantAndCanonicalKey();
  testFfpAndHybridModesAndKeys();
}
