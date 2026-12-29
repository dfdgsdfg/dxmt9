// SPDX-License-Identifier: LGPL-2.1-or-later
// Production-bound Ephyra fuzzer for Area 1:
//   - PE shader bytecode scanner (`scanShaderBytecodeForEnd`)
//   - D3DBC bytecode decoder (`translateD3DBytecodeToShaderIR`)
//   - FFP Vertex & Pixel lowering to SSA IR (`lowerFfp{Vertex,Pixel}ToSsaIr`)
//   - SSA optimizer (`optimizeSsaIr`) + Clean-room Direct AIR `.metallib` emitter
//     (`emitSsaIrToMetallib` / `emitSsaIrToMetallibWithTrace`)

#include "shader_air_ffp_abi.h"

#include "dxmt9/core.hpp"
#include "pe/abi/d3d9_pe_shader_bytecode_scan.hpp"
#include "shader/service/dxmt9_draw_shader.hpp"
#include "shader/ir/dxmt9_ffp_ir_lower.hpp"
#include "shader/air/dxmt9_shader_air_emitter.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"
#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

uint64_t xorshift64(uint64_t& state) noexcept {
  uint64_t x = state ? state : 0x9e3779b97f4a7c15ull;
  x ^= x << 13u;
  x ^= x >> 7u;
  x ^= x << 17u;
  state = x;
  return x;
}

dxmt9::drawshader::ShaderSourceContext makeBaseContext(uint64_t& rng) {
  dxmt9::drawshader::ShaderSourceContext ctx{};
  ctx.vertexDecl.elements = {
      dxmt9::core::VertexElement{.stream = 0, .offset = 0, .type = 2, .usage = 0, .usageIndex = 0},
      dxmt9::core::VertexElement{.stream = 0, .offset = 12, .type = 2, .usage = 3, .usageIndex = 0},
      dxmt9::core::VertexElement{
          .stream = 0, .offset = 24, .type = 4, .usage = 10, .usageIndex = 0},
      dxmt9::core::VertexElement{.stream = 0, .offset = 28, .type = 1, .usage = 5, .usageIndex = 0},
      dxmt9::core::VertexElement{.stream = 0, .offset = 36, .type = 1, .usage = 5, .usageIndex = 1},
  };
  ctx.sampleCount = 1u;
  ctx.fogActive = (xorshift64(rng) & 1u) != 0u;
  ctx.alphaTestActive = (xorshift64(rng) & 1u) != 0u;
  for (size_t i = 0u; i < 4u; ++i) {
    ctx.textures[i] = true;
    ctx.textureTypes[i] = ((xorshift64(rng) % 5u) == 0u) ? dxmt9::core::TextureType::Cube
                                                         : dxmt9::core::TextureType::TwoD;
  }
  return ctx;
}

bool checkValidMetallibBytes(const std::vector<uint8_t>& bytes) noexcept {
  return bytes.size() >= 16u && bytes[0] == 'M' && bytes[1] == 'T' && bytes[2] == 'L' &&
         bytes[3] == 'B';
}

}  // namespace

extern "C" Dxmt9ShaderAirFfpResult dxmt9_ephyra_shader_air_ffp(
    const Dxmt9ShaderAirFfpCommand* commands, size_t count) {
  Dxmt9ShaderAirFfpResult res{};
  if (!commands && count != 0u) {
    res.error = 1u;
    return res;
  }

  auto fail = [&](uint32_t code, size_t step) {
    res.error = code;
    res.failed_step = static_cast<uint32_t>(step);
    return res;
  };

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    uint64_t rng = cmd.seed ^ (static_cast<uint64_t>(i + 1u) * 0x9e3779b97f4a7c15ull);

    switch (cmd.op) {
      case 0u: {  // Adversarial PE bytecode scanner + D3DBC decoder
        const uint32_t shape = cmd.a % 4u;
        const bool isVertex = (cmd.b & 1u) == 0u;
        std::vector<uint32_t> words;
        const uint32_t version = isVertex ? 0xfffe0300u : 0xffff0300u;

        if (shape == 0u) {
          // Valid shader carrying a comment block whose payload intentionally
          // contains 0x0000FFFF and 0xFFFFFFFF (CoP regression shape).
          words.push_back(version);
          const uint32_t commentLen = 2u + static_cast<uint32_t>(xorshift64(rng) % 6u);
          words.push_back(0x0000fffeu | (commentLen << 16u));
          words.push_back(0x0000ffffu);
          words.push_back(0xffffffffu);
          for (uint32_t k = 2u; k < commentLen; ++k) {
            words.push_back(static_cast<uint32_t>(xorshift64(rng)));
          }
          // Minimal legal body: mov o0/oC0, c0
          words.push_back(0x02000001u);  // MOV len=2
          words.push_back(isVertex ? 0x800f0000u | (3u << 28u) : 0x800f0800u);
          words.push_back(0xa0e40000u);  // c0
          words.push_back(0x0000ffffu);  // END
          size_t endWords = 0u;
          const auto scan =
              dxmt9::d3d9::scanShaderBytecodeForEnd(words.data(), words.size(), &endWords);
          if (scan != dxmt9::d3d9::ShaderBytecodeScanResult::EndFound || endWords != words.size()) {
            return fail(10u, i);
          }
          ++res.scan_valid;
        } else if (shape == 1u) {
          // Runaway sentinel outside comment block -> MUST report RunawaySentinel.
          words = {version, 0xffffffffu, 0x0000ffffu};
          const auto scan = dxmt9::d3d9::scanShaderBytecodeForEnd(words.data(), words.size());
          if (scan != dxmt9::d3d9::ShaderBytecodeScanResult::RunawaySentinel) {
            return fail(11u, i);
          }
          ++res.scan_rejected;
        } else if (shape == 2u) {
          // Truncated comment whose declared length overshoots buffer -> MissingEnd.
          words = {version, 0x0000fffeu | (100u << 16u), 0x0000ffffu};
          const auto scan = dxmt9::d3d9::scanShaderBytecodeForEnd(words.data(), words.size());
          if (scan != dxmt9::d3d9::ShaderBytecodeScanResult::MissingEnd) {
            return fail(12u, i);
          }
          ++res.scan_rejected;
        } else {
          // Fully adversarial random token stream fed to BOTH scanner and decoder.
          const size_t len = 1u + static_cast<size_t>(xorshift64(rng) % 48u);
          words.resize(len);
          words[0] =
              ((xorshift64(rng) & 3u) == 0u) ? static_cast<uint32_t>(xorshift64(rng)) : version;
          for (size_t k = 1u; k < len; ++k) {
            words[k] = static_cast<uint32_t>(xorshift64(rng));
          }
          if ((xorshift64(rng) & 1u) != 0u && len >= 2u) {
            words.back() = 0x0000ffffu;
          }
          size_t endWords = 0u;
          const auto scan =
              dxmt9::d3d9::scanShaderBytecodeForEnd(words.data(), words.size(), &endWords);
          if (scan == dxmt9::d3d9::ShaderBytecodeScanResult::EndFound) {
            if (endWords == 0u || endWords > words.size()) return fail(13u, i);
            ++res.scan_valid;
          } else {
            ++res.scan_rejected;
          }
        }

        // Feed the stream into the production D3DBC decoder (must never crash/OOB/UB).
        dxmt9::core::ShaderBytecode bc{};
        std::vector<uint8_t> rawBytes(words.size() * sizeof(uint32_t));
        std::memcpy(rawBytes.data(), words.data(), rawBytes.size());
        bc.bytes = std::move(rawBytes);
        bc.hash = cmd.seed ^ 0x55aaull;
        const auto ref = dxmt9::core::ShaderRef::makeBytecode(bc.hash, std::move(bc));
        const auto ctx = makeBaseContext(rng);
        const auto ir =
            dxmt9::translator::detail_::translateD3DBytecodeToShaderIR(ref, isVertex, ctx);
        if (!ir.instructions.empty()) {
          ++res.decode_ok;
        } else {
          ++res.decode_rejected;
        }
        break;
      }

      case 1u: {  // FFP Vertex -> SSA IR -> optimizeSsaIr -> Direct AIR .metallib
        dxmt9::core::FfpVertexKey key{};
        key.lightingEnabled = (cmd.a & 1u) != 0u;
        key.specularEnabled = (cmd.a & 2u) != 0u;
        key.normalizeNormals = (cmd.a & 4u) != 0u;
        key.localViewer = (cmd.a & 8u) != 0u;
        key.colorVertexEnabled = (cmd.b & 1u) != 0u;
        const uint32_t activeLights = cmd.b % 4u;
        for (uint32_t l = 0u; l < activeLights; ++l) {
          key.lightEnabled[l] = true;
          key.lightType[l] = 1u + static_cast<uint32_t>(xorshift64(rng) % 3u);  // Point/Spot/Dir
        }
        static constexpr std::array<dxmt9::core::FogMode, 4> kFogs = {
            dxmt9::core::FogMode::None, dxmt9::core::FogMode::Exp, dxmt9::core::FogMode::Exp2,
            dxmt9::core::FogMode::Linear};
        key.fogMode = kFogs[cmd.c % kFogs.size()];
        key.fogFromVertex = (xorshift64(rng) & 1u) != 0u;
        key.rangeFog = (xorshift64(rng) & 1u) != 0u;
        key.clipPlaneMask = static_cast<uint32_t>(xorshift64(rng) & 0x3u);
        key.pointSpriteEnable = (xorshift64(rng) & 7u) == 0u;
        key.pointScaleEnable = key.pointSpriteEnable && ((xorshift64(rng) & 1u) != 0u);
        const uint32_t stageCount = 1u + static_cast<uint32_t>(xorshift64(rng) % 2u);
        for (uint32_t s = 0u; s < stageCount; ++s) {
          key.texCoordGen[s] = static_cast<uint32_t>(xorshift64(rng) % 4u) << 16u;
        }
        key.hash = cmd.seed ^ 0x1111ull;

        const auto ctx = makeBaseContext(rng);
        auto modOpt = dxmt9::ir::lowerFfpVertexToSsaIr(key, ctx);
        if (modOpt.has_value()) {
          ++res.ffp_vs_lowered;
          dxmt9::ir::optimizeSsaIr(*modOpt);
          dxmt9::air::AirEmitOptions opts{};
          opts.abiMode = dxmt9::air::AirAbiMode::RuntimeDirect;
          auto emit1 = dxmt9::air::emitSsaIrToMetallib(*modOpt, opts);
          if (std::popcount(key.clipPlaneMask) > 1) {
            if (emit1.has_value()) return fail(25u, i);
            break;
          }
          if (!emit1.has_value()) return fail(24u, i);
          if (!checkValidMetallibBytes(emit1->metallibBytes)) return fail(20u, i);
          // Determinism check on every 4th emitted VS + trace certificate check.
          if ((res.ffp_vs_air_emitted & 3u) == 0u) {
            auto emitTrace = dxmt9::air::emitSsaIrToMetallibWithTrace(*modOpt, opts);
            if (!emitTrace.has_value()) return fail(21u, i);
            if (emitTrace->emit.hash != emit1->hash ||
                emitTrace->emit.metallibBytes != emit1->metallibBytes) {
              return fail(22u, i);
            }
            if (emitTrace->trace.traceV1Text.empty()) return fail(23u, i);
            ++res.air_traces_emitted;
          }
          ++res.ffp_vs_air_emitted;
        }
        break;
      }

      case 2u: {  // FFP Pixel -> SSA IR -> optimizeSsaIr -> Direct AIR .metallib
        dxmt9::core::FfpPixelKey key{};
        const uint32_t stages = 1u + (cmd.a % 4u);
        // D3DTEXTUREOP values: 1=DISABLE, 2=SELECTARG1, 3=SELECTARG2, 4=MODULATE,
        // 5=MODULATE2X, 7=ADD, 8=ADDSIGNED, 13=BLENDDIFFUSEALPHA, 24=DOTPRODUCT3,
        // 25=MULTIPLYADD, 26=LERP
        static constexpr std::array<uint32_t, 10> kOps = {2u, 3u,  4u,  5u,  7u,
                                                          8u, 13u, 24u, 25u, 26u};
        static constexpr std::array<uint32_t, 5> kArgs = {0u, 1u, 2u, 3u,
                                                          4u};  // DIFF/CUR/TEX/TFAC/SPEC
        for (uint32_t s = 0u; s < stages; ++s) {
          auto& st = key.stages[s];
          st.colorOp = kOps[xorshift64(rng) % kOps.size()];
          st.colorArg1 = kArgs[xorshift64(rng) % kArgs.size()];
          st.colorArg2 = kArgs[xorshift64(rng) % kArgs.size()];
          st.colorArg0 = kArgs[xorshift64(rng) % kArgs.size()];
          st.alphaOp = kOps[xorshift64(rng) % 7u];
          st.alphaArg1 = kArgs[xorshift64(rng) % kArgs.size()];
          st.alphaArg2 = kArgs[xorshift64(rng) % kArgs.size()];
          st.alphaArg0 = kArgs[xorshift64(rng) % kArgs.size()];
          st.texType = 1u;  // 2D
          st.texCoordIndex = s & 1u;
        }
        if (stages < dxmt9::core::kMaxTextureStages) {
          key.stages[stages].colorOp = 1u;  // D3DTOP_DISABLE
          key.stages[stages].alphaOp = 1u;
        }
        static constexpr std::array<dxmt9::core::FogMode, 4> kFogs = {
            dxmt9::core::FogMode::None, dxmt9::core::FogMode::Exp, dxmt9::core::FogMode::Exp2,
            dxmt9::core::FogMode::Linear};
        key.fogMode = kFogs[cmd.b % kFogs.size()];
        key.alphaTestEnable = (cmd.c & 1u) != 0u;
        key.alphaTestFunc = 1u + static_cast<uint32_t>(xorshift64(rng) % 8u);
        key.specularEnabled = (cmd.c & 2u) != 0u;
        key.flatShading = (cmd.c & 4u) != 0u;
        key.pointSpriteEnable = (xorshift64(rng) & 7u) == 0u;
        key.hash = cmd.seed ^ 0x2222ull;

        auto ctx = makeBaseContext(rng);
        ctx.fogActive = (key.fogMode != dxmt9::core::FogMode::None);
        ctx.alphaTestActive = key.alphaTestEnable;
        auto modOpt = dxmt9::ir::lowerFfpPixelToSsaIr(key, ctx);
        if (modOpt.has_value()) {
          ++res.ffp_ps_lowered;
          dxmt9::ir::optimizeSsaIr(*modOpt);
          dxmt9::air::AirEmitOptions opts{};
          opts.abiMode = dxmt9::air::AirAbiMode::RuntimeDirect;
          auto emit1 = dxmt9::air::emitSsaIrToMetallib(*modOpt, opts);
          if (!emit1.has_value()) return fail(34u, i);
          if (!checkValidMetallibBytes(emit1->metallibBytes)) return fail(30u, i);
          if ((res.ffp_ps_air_emitted & 3u) == 0u) {
            auto emitTrace = dxmt9::air::emitSsaIrToMetallibWithTrace(*modOpt, opts);
            if (!emitTrace.has_value()) return fail(31u, i);
            if (emitTrace->emit.hash != emit1->hash ||
                emitTrace->emit.metallibBytes != emit1->metallibBytes) {
              return fail(32u, i);
            }
            if (emitTrace->trace.traceV1Text.empty()) return fail(33u, i);
            ++res.air_traces_emitted;
          }
          ++res.ffp_ps_air_emitted;
        }
        break;
      }

      default:
        return fail(1u, i);
    }
  }

  return res;
}
