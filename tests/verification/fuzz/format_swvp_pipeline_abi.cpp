// SPDX-License-Identifier: LGPL-2.1-or-later
// Production-bound Ephyra fuzzer covering Areas 2, 3, and 4:
//   - Area 2: SWVP vertex declaration codec (`d3d9_vertex_decl_codec.hpp`)
//   - Area 3: Format fill/copy/stretch/depth canary OOB (`core_format_utils.cpp`)
//             & WoW64 shadow bounds (`computeShadowBytesUpperBound`)
//   - Area 4: PipelineKey injectivity, SM3 varying linkage injectivity/budget,
//             and VertexDescriptorSpec hashing/format invariants.

#include "format_swvp_pipeline_abi.h"

#include "core/core_format_utils.hpp"
#include "d3d9_vertex_decl_codec.hpp"
#include "dxmt9/core.hpp"
#include "pipeline/cache/dxmt9_pipeline_cache.hpp"
#include "provider/wire/device_c_common.hpp"
#include "shader/abi/dxmt9_shader_varying_linkage.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace {

uint64_t xorshift64(uint64_t& state) noexcept {
  uint64_t x = state ? state : 0x517cc1b727220a95ull;
  x ^= x << 13u;
  x ^= x >> 7u;
  x ^= x << 17u;
  state = x;
  return x;
}

float pickFloat(uint64_t& rng, bool special) noexcept {
  if (special) {
    static constexpr float kSpecials[] = {
        0.0f,
        -0.0f,
        1.0f,
        -1.0f,
        0.5f,
        -0.5f,
        1e20f,
        -1e20f,
        3.0e9f,
        -3.0e9f,
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::denorm_min(),
    };
    return kSpecials[xorshift64(rng) % (sizeof(kSpecials) / sizeof(kSpecials[0]))];
  }
  const int32_t raw = static_cast<int32_t>(xorshift64(rng) % 2001u) - 1000;
  return static_cast<float>(raw) / 500.0f;
}

}  // namespace

extern "C" Dxmt9FormatSwvpPipelineResult dxmt9_ephyra_format_swvp_pipeline(
    const Dxmt9FormatSwvpPipelineCommand* commands, size_t count) {
  Dxmt9FormatSwvpPipelineResult res{};
  if (!commands && count != 0u) {
    res.error = 1u;
    return res;
  }

  auto fail = [&](uint32_t code, size_t step) {
    res.error = code;
    res.failed_step = static_cast<uint32_t>(step);
    return res;
  };

  using dxmt9::core::ColorRGBA;
  using dxmt9::core::Format;
  using dxmt9::core::Rect;

  static constexpr std::array<Format, 12> kColorFormats = {
      Format::A8R8G8B8,      Format::X8R8G8B8, Format::R5G6B5,
      Format::A1R5G5B5,      Format::A4R4G4B4, Format::L8,
      Format::A8L8,          Format::R16F,     Format::G16R16F,
      Format::A16B16G16R16F, Format::R32F,     Format::A32B32G32R32F,
  };
  static constexpr std::array<Format, 5> kDepthFormats = {
      Format::D16, Format::D24S8, Format::D24X8, Format::D32, Format::D32F_LOCKABLE,
  };

  for (size_t i = 0u; i < count; ++i) {
    const auto& cmd = commands[i];
    ++res.steps;
    uint64_t rng = cmd.seed ^ (static_cast<uint64_t>(i + 1u) * 0xbf58476d1ce4e5b9ull);

    switch (cmd.op) {
      // =====================================================================
      // Area 2: SWVP Vertex Declaration Codec (NaN/Inf/LLP64/Canary/Bounds)
      // =====================================================================
      case 0u: {
        const uint32_t declType = cmd.a % 18u;  // 0..16 valid + 17 invalid
        const uint32_t reqBytes = dxmt9::d3d9::vertexDeclTypeByteSize(declType);
        const bool special = (cmd.b & 1u) != 0u || declType == 0u;
        float in[4] = {pickFloat(rng, special), pickFloat(rng, special), pickFloat(rng, special),
                       pickFloat(rng, special)};

        // Canary-guarded destination buffer [16B guard][16B payload][16B guard].
        constexpr uint8_t kGuard = 0x5au;
        std::array<uint8_t, 48> guarded{};
        guarded.fill(kGuard);

        const bool encOk =
            dxmt9::d3d9::encodeVertexDeclVector(in, declType, guarded.data() + 16u, reqBytes);
        if (declType <= 16u) {
          if (!encOk) return fail(10u, i);
        } else {
          if (encOk) return fail(11u, i);
          break;
        }
        // Verify guard bands and bytes beyond reqBytes are completely untouched!
        for (size_t k = 0u; k < 16u; ++k) {
          if (guarded[k] != kGuard || guarded[32u + k] != kGuard) return fail(12u, i);
        }
        for (size_t k = reqBytes; k < 16u; ++k) {
          if (guarded[16u + k] != kGuard) return fail(13u, i);
        }

        // Undersized encode & decode MUST fail closed.
        if (reqBytes > 0u) {
          if (dxmt9::d3d9::encodeVertexDeclVector(in, declType, guarded.data() + 16u,
                                                  reqBytes - 1u)) {
            return fail(14u, i);
          }
          std::array<float, 4> shortOut{};
          if (dxmt9::d3d9::decodeVertexDeclVector(guarded.data() + 16u, declType, reqBytes - 1u,
                                                  shortOut)) {
            return fail(15u, i);
          }
        }

        // Valid decode MUST succeed and produce valid output (no NaN for integer/norm formats).
        std::array<float, 4> decoded{};
        if (!dxmt9::d3d9::decodeVertexDeclVector(guarded.data() + 16u, declType, reqBytes,
                                                 decoded)) {
          return fail(16u, i);
        }
        const bool isFloatType = (declType <= 3u || declType == 15u || declType == 16u);
        if (!isFloatType) {
          for (float v : decoded) {
            if (!std::isfinite(v)) return fail(17u, i);
          }
        }
        if (special) ++res.swvp_special_floats;
        ++res.swvp_codec_roundtrips;
        break;
      }

      // =====================================================================
      // Area 3a: Format fillBuffer / copyPixels / stretchPixels / fillDepthStencil
      //          with strict canary guard bands & outside-rect invariance
      // =====================================================================
      case 1u: {
        const uint32_t sub = cmd.a % 3u;
        const uint32_t w = 2u + static_cast<uint32_t>(xorshift64(rng) % 15u);
        const uint32_t h = 2u + static_cast<uint32_t>(xorshift64(rng) % 15u);

        if (sub == 0u) {
          // fillBuffer canary + partial rect invariance check!
          const Format fmt = kColorFormats[cmd.b % kColorFormats.size()];
          const uint32_t minPitch = dxmt9::core::pitchForFormat(fmt, w);
          const uint32_t extraPitch = static_cast<uint32_t>((xorshift64(rng) % 4u) * 4u);
          const uint32_t pitch = minPitch + extraPitch;
          const uint32_t bpp = minPitch / w;
          constexpr uint8_t kPreFill = 0xa5u;
          constexpr uint8_t kGuard = 0x5au;
          const size_t bodyBytes = static_cast<size_t>(pitch) * h;
          std::vector<uint8_t> buf(64u + bodyBytes + 64u, kGuard);
          std::fill(buf.begin() + 64, buf.begin() + 64 + static_cast<ptrdiff_t>(bodyBytes),
                    kPreFill);

          // Construct adversarial rect (interior, partial, negative, out-of-bounds, or inverted).
          int32_t l = static_cast<int32_t>(xorshift64(rng) % (w + 4u)) - 2;
          int32_t t = static_cast<int32_t>(xorshift64(rng) % (h + 4u)) - 2;
          int32_t r = static_cast<int32_t>(xorshift64(rng) % (w + 4u)) - 1;
          int32_t b = static_cast<int32_t>(xorshift64(rng) % (h + 4u)) - 1;
          Rect rect{l, t, r, b};
          const ColorRGBA color{0.25f, 0.5f, 0.75f, 1.0f};
          dxmt9::core::fillBuffer(std::span<uint8_t>(buf.data() + 64u, bodyBytes), pitch, w, h, fmt,
                                  &rect, color);

          // 1. Guard bands MUST be completely untouched.
          for (size_t k = 0u; k < 64u; ++k) {
            if (buf[k] != kGuard || buf[64u + bodyBytes + k] != kGuard) return fail(20u, i);
          }
          // 2. Every pixel OUTSIDE the clamped [cl..cr) x [ct..cb) rect AND
          //    every trailing pitch padding byte MUST remain kPreFill!
          const int32_t cl = std::clamp<int32_t>(l, 0, static_cast<int32_t>(w));
          const int32_t ct = std::clamp<int32_t>(t, 0, static_cast<int32_t>(h));
          const int32_t cr = std::clamp<int32_t>(r, 0, static_cast<int32_t>(w));
          const int32_t cb = std::clamp<int32_t>(b, 0, static_cast<int32_t>(h));
          const bool nonEmpty = (cl < cr && ct < cb);
          for (uint32_t y = 0u; y < h; ++y) {
            const uint8_t* row = buf.data() + 64u + static_cast<size_t>(y) * pitch;
            for (uint32_t x = 0u; x < w; ++x) {
              const bool inside = nonEmpty && static_cast<int32_t>(x) >= cl &&
                                  static_cast<int32_t>(x) < cr && static_cast<int32_t>(y) >= ct &&
                                  static_cast<int32_t>(y) < cb;
              if (!inside && bpp > 0u) {
                for (uint32_t byte = 0u; byte < bpp; ++byte) {
                  if (row[x * bpp + byte] != kPreFill) return fail(21u, i);
                }
              }
            }
            for (uint32_t pad = minPitch; pad < pitch; ++pad) {
              if (row[pad] != kPreFill) return fail(22u, i);
            }
          }
          ++res.format_fill_canary_ok;
        } else if (sub == 1u) {
          // copyPixels & stretchPixels across randomized formats and sizes.
          const Format srcFmt = kColorFormats[cmd.b % kColorFormats.size()];
          const Format dstFmt = kColorFormats[(cmd.b + 1u + (cmd.c % 5u)) % kColorFormats.size()];
          const uint32_t dw = 2u + static_cast<uint32_t>(xorshift64(rng) % 13u);
          const uint32_t dh = 2u + static_cast<uint32_t>(xorshift64(rng) % 13u);
          const uint32_t sp = dxmt9::core::pitchForFormat(srcFmt, w);
          const uint32_t dp = dxmt9::core::pitchForFormat(dstFmt, dw);
          std::vector<uint8_t> src(static_cast<size_t>(sp) * h, 0x3cu);
          std::vector<uint8_t> dst(static_cast<size_t>(dp) * dh, 0x00u);
          (void)dxmt9::core::copyPixels(dst, dp, dw, dh, dstFmt, src, sp, w, h, srcFmt);
          (void)dxmt9::core::stretchPixels(dst, dp, dw, dh, dstFmt, src, sp, w, h, srcFmt);
          ++res.format_copy_stretch_ok;
        } else {
          // fillDepthStencil partial rect check
          const Format dfmt = kDepthFormats[cmd.b % kDepthFormats.size()];
          const uint32_t pitch = dxmt9::core::pitchForFormat(dfmt, w);
          const uint32_t bpp = pitch / w;
          constexpr uint8_t kPreFill = 0xa5u;
          std::vector<uint8_t> dst(static_cast<size_t>(pitch) * h, kPreFill);
          Rect rect{1, 1, static_cast<int32_t>(w) - 1, static_cast<int32_t>(h) - 1};
          dxmt9::core::fillDepthStencil(dst, pitch, w, h, dfmt, &rect, true, 0.5f, true, 0x5au);
          // Pixel (0, 0) is strictly outside [1..w-1) x [1..h-1) -> MUST stay kPreFill!
          if (bpp > 0u) {
            for (uint32_t byte = 0u; byte < bpp; ++byte) {
              if (dst[byte] != kPreFill) return fail(23u, i);
            }
          }
          ++res.format_depth_fill_ok;
        }
        break;
      }

      // =====================================================================
      // Area 3b: WoW64 Shadow Bounds & Volume Overflow Checks
      // =====================================================================
      case 2u: {
        using dxmt9::d3d9::devicec::computeShadowBytesUpperBound;
        using dxmt9::d3d9::devicec::computeShadowVolumeBytesUpperBound;
        const uint32_t pitch = 16u + (cmd.a % 4096u);
        const uint32_t rectH = 1u + (cmd.b % 512u);
        const uint32_t bh = ((cmd.c & 1u) != 0u) ? 4u : 1u;
        const size_t bound = computeShadowBytesUpperBound(pitch, rectH, bh);
        const uint64_t minReq =
            static_cast<uint64_t>(pitch) * (((static_cast<uint64_t>(rectH) + bh - 1u) / bh) * bh);
        if (bound < minReq) return fail(30u, i);
        // Zero inputs must return 0.
        if (computeShadowBytesUpperBound(0u, rectH, bh) != 0u ||
            computeShadowBytesUpperBound(pitch, 0u, bh) != 0u) {
          return fail(31u, i);
        }
        // Volume overflow must fail closed (return 0) rather than wrap!
        if (computeShadowVolumeBytesUpperBound(4096u, std::numeric_limits<size_t>::max() / 2u,
                                               8u) != 0u) {
          return fail(32u, i);
        }
        const uint32_t slices = 1u + (cmd.c % 16u);
        const size_t volBound = computeShadowVolumeBytesUpperBound(bound, bound, slices);
        if (volBound != bound * slices) return fail(33u, i);
        ++res.shadow_bounds_checked;
        break;
      }

      // =====================================================================
      // Area 4: PipelineKey Injectivity + SM3 Varying Linkage + VertexDescriptor
      // =====================================================================
      case 3u: {
        // 4a. PipelineKey / ShaderVariantKey single-bit perturbation check
        dxmt9::pipeline::ShaderVariantKey base{};
        base.vertexSourceHash = xorshift64(rng);
        base.fragmentSourceHash = xorshift64(rng);
        base.debugEnvKey = dxmt9::pipeline::makeShaderSourceDebugEnvKey(
            true, false, false, false, false, false, false, false, "", false, false, false, false,
            (cmd.a & 1u) != 0u);
        base.sampleCount = ((cmd.a & 2u) != 0u) ? 4u : 1u;
        base.colorFormats[0] = 80u;  // BGRA8Unorm
        base.blend[0].pixelFormat = 80u;
        base.blend[0].blendingEnabled = (cmd.b & 1u) != 0u;
        base.depthFormat = 260u;

        dxmt9::pipeline::ShaderVariantKeyHash hasher{};
        const size_t baseHash = hasher(base);
        // Equal keys MUST hash identically.
        const auto copy = base;
        if (!(copy == base) || hasher(copy) != baseHash) return fail(40u, i);

        // Single-field perturbations MUST produce unequal keys AND distinct hashes.
        auto perturb = base;
        const uint32_t axis = cmd.c % 10u;
        switch (axis) {
          case 0u:
            perturb.airBackend = !base.airBackend;
            break;
          case 1u:
            perturb.flatShading = !base.flatShading;
            break;
          case 2u:
            perturb.fogActive = !base.fogActive;
            break;
          case 3u:
            perturb.alphaTestActive = !base.alphaTestActive;
            break;
          case 4u:
            perturb.pointSpriteActive = !base.pointSpriteActive;
            break;
          case 5u:
            perturb.blend[0].blendingEnabled = !base.blend[0].blendingEnabled;
            break;
          case 6u:
            perturb.blend[0].colorWriteMask ^= 0x1u;
            break;
          case 7u:
            perturb.x8AlphaOneTextureMask ^= 0x1u;
            break;
          case 8u:
            perturb.fetch4SamplerMask ^= 0x1u;
            break;
          default:
            perturb.sampleCount = (base.sampleCount == 1u) ? 4u : 1u;
            break;
        }
        if (perturb == base) return fail(41u, i);
        // Note: 64-bit hash collision probability on 1-bit flip is ~2^-64;
        // verify hash actually mixes every one of these axes!
        if (hasher(perturb) == baseHash) return fail(42u, i);
        ++res.pipeline_key_perturbations;

        // 4b. SM3 Varying Linkage: injectivity, <30 hardware budget, round-trip liveness!
        dxmt9::shaders::VSOutLayout layout{};
        std::array<std::pair<uint8_t, uint8_t>, 12> recorded{};
        size_t recCount = 0u;
        for (size_t k = 0u; k < 10u; ++k) {
          const uint8_t usage = static_cast<uint8_t>(xorshift64(rng) % 14u);
          const uint8_t uIdx = static_cast<uint8_t>(xorshift64(rng) % 16u);
          if (!dxmt9::shaders::isSm3Interpolator(usage, uIdx)) continue;
          const uint8_t prevExtra = layout.extraVaryingCount;
          dxmt9::shaders::recordLiveSm3Varying(layout, usage, uIdx, 4u);
          // Only track if not overflowed beyond extra capacity (10 extra slots).
          const auto slot = dxmt9::shaders::resolveSm3VaryingSlot(layout, usage, uIdx);
          if (slot.kind == dxmt9::shaders::ResolvedVaryingKind::LocnFloat4 ||
              slot.kind == dxmt9::shaders::ResolvedVaryingKind::LocnScalarF32) {
            if (slot.locn >= 30u || slot.locn == dxmt9::shaders::kPointSize0LocationIndex) {
              return fail(43u, i);
            }
            if (recCount < recorded.size()) {
              recorded[recCount++] = {usage, uIdx};
            }
          } else if (layout.extraVaryingCount == prevExtra && prevExtra < 10u &&
                     dxmt9::shaders::classifySm3Varying(usage, uIdx) ==
                         dxmt9::shaders::Sm3VaryingKind::Extra) {
            return fail(44u, i);
          }
        }
        // Check pairwise injectivity across all recorded distinct semantics.
        for (size_t a = 0u; a < recCount; ++a) {
          const auto sa =
              dxmt9::shaders::resolveSm3VaryingSlot(layout, recorded[a].first, recorded[a].second);
          for (size_t b = a + 1u; b < recCount; ++b) {
            if (recorded[a] == recorded[b]) continue;
            const auto sb = dxmt9::shaders::resolveSm3VaryingSlot(layout, recorded[b].first,
                                                                  recorded[b].second);
            if (sa.locn == sb.locn) return fail(45u, i);
          }
        }
        // Untrimmed merge MUST preserve all high TEXCOORD8..15 and extra varyings.
        const auto untrimmed = dxmt9::shaders::mergeUntrimmedVsOutLayout(layout);
        for (size_t a = 0u; a < recCount; ++a) {
          const auto su = dxmt9::shaders::resolveSm3VaryingSlot(untrimmed, recorded[a].first,
                                                                recorded[a].second);
          if (su.kind != dxmt9::shaders::ResolvedVaryingKind::LocnFloat4 &&
              su.kind != dxmt9::shaders::ResolvedVaryingKind::LocnScalarF32) {
            return fail(46u, i);
          }
        }
        ++res.varying_linkage_checked;

        // 4c. VertexDescriptorSpec hash & stream step predicate
        dxmt9::shaders::VertexDescriptorSpec vdesc{};
        vdesc.attributeCount = 2u;
        vdesc.layoutCount = 2u;
        const uint8_t d3dType = static_cast<uint8_t>(xorshift64(rng) % 17u);
        const auto info = dxmt9::shaders::vertexFormatInfo(d3dType);
        if (!info.supported || info.byteSize == 0u) return fail(47u, i);
        vdesc.attributes[0] = {0u, 0u, info.metalFormat, d3dType, 0u};
        vdesc.attributes[1] = {1u, 1u, info.metalFormat, d3dType, 16u};
        vdesc.layouts[0] = {0u, dxmt9::shaders::kVertexStepPerVertex, 32u, 1u};
        vdesc.layouts[1] = {1u, dxmt9::shaders::kVertexStepPerInstance, 32u, 1u};
        // Stream 0 MUST always be per-vertex regardless of D3DSTREAMSOURCE_INSTANCEDATA!
        if (!dxmt9::shaders::streamIsPerVertexStep(0u, 0x80000001u)) return fail(48u, i);
        if (dxmt9::shaders::streamIsPerVertexStep(1u, 0x80000001u)) return fail(49u, i);
        auto vdesc2 = vdesc;
        if (!(vdesc == vdesc2) || vdesc.hash() != vdesc2.hash()) return fail(50u, i);
        vdesc2.attributes[1].offset = 20u;
        if (vdesc == vdesc2 || vdesc.hash() == vdesc2.hash()) return fail(51u, i);
        ++res.vertex_desc_checked;
        break;
      }

      default:
        return fail(1u, i);
    }
  }

  return res;
}
