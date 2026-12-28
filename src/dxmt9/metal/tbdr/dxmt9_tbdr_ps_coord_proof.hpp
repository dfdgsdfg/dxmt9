#pragma once

// @formal-binding: domain=pass_lowering lean=Dxmt9TbdrValidator.PsCoordValidator

// Pure static PS 1:1 pixel-aligned coordinate proof lattice for Metal 4 TBDR Subpass Fusion.
//
// Proves whether EVERY sample instruction on fragment sampler `s` evaluates at a
// deterministic 2D affine function of either:
//   - `TEXCOORD[tc].xy` (`TexcoordXY`) or packed `TEXCOORD[tc].zw` (`TexcoordZW`), OR
//   - `VPOS.xy` (`VPos`, D3D9 integer pixel center `(px, py)`).
//
// Soundness / fail-closed invariants:
//   1. Tracks `r0..r31` per-channel affine origins across `def`, `mov`, `add`, `sub`,
//      `mul`, and `mad` (no relative addressing, no unsupported src/dst modifiers, no predication).
//   2. Conservatively invalidates ALL temp registers at any control-flow boundary
//      (`if`/`ifc`/`else`/`endif`/`loop`/`endloop`/`rep`/`endrep`/`call`/`callnz`/`label`/`break*`),
//      and invalidates written temp lanes on any unsupported/predicated/non-affine write.
//   3. Supports `texld` (`controls == 0`), `texldl`, `texldd` (identical on 1-mip RTs),
//      and `texldp` (`controls == 1` only when `coord.w` resolves to a constant evaluated `== 1.0`).
//   4. When a sampler is sampled multiple times, ALL sample sites must match the EXACT same
//      `PsSamplerTileCoordProof`; any multi-tap or offset read disqualifies the sampler.

#include "shader/abi/dxmt9_d3d9_bytecode.hpp"
#include "shader/d3dbc/dxmt9_shader_decoder.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>

namespace dxmt9::direct_wire {

struct PsAffineConst {
  enum class Kind : std::uint8_t { Invalid = 0, Literal = 1, HostConst = 2 };

  Kind kind = Kind::Invalid;
  std::uint8_t constReg = 0u;   // 0..223 (PS float const register)
  std::uint8_t constLane = 0u;  // 0..3
  // For Literal: exact float value.
  // For HostConst: multiplier applied to `psConstF[constReg * 4 + constLane]` (1.0, -1.0, 0.5, ...).
  float literal = 0.0f;

  static constexpr PsAffineConst invalid() noexcept { return {}; }
  static constexpr PsAffineConst makeLiteral(float v) noexcept {
    return PsAffineConst{Kind::Literal, 0u, 0u, v};
  }
  static constexpr PsAffineConst makeHostConst(std::uint8_t reg, std::uint8_t lane,
                                               float mult = 1.0f) noexcept {
    return PsAffineConst{Kind::HostConst, reg, lane, mult};
  }

  bool isValid() const noexcept { return kind != Kind::Invalid && std::isfinite(literal); }
  bool isZeroLiteral() const noexcept { return kind == Kind::Literal && literal == 0.0f; }
  bool isOneLiteral() const noexcept { return kind == Kind::Literal && literal == 1.0f; }

  PsAffineConst negated() const noexcept {
    if (!isValid()) return invalid();
    PsAffineConst out = *this;
    out.literal = -out.literal;
    return out;
  }

  bool eval(std::span<const float> psConstF, float& out) const noexcept {
    if (!isValid()) return false;
    if (kind == Kind::Literal) {
      out = literal;
      return std::isfinite(out);
    }
    const std::size_t idx =
        static_cast<std::size_t>(constReg) * 4u + static_cast<std::size_t>(constLane);
    if (idx >= psConstF.size()) return false;
    out = psConstF[idx] * literal;
    return std::isfinite(out);
  }

  friend bool operator==(const PsAffineConst& a, const PsAffineConst& b) noexcept {
    if (a.kind != b.kind) return false;
    if (a.kind == Kind::Invalid) return true;
    if (a.kind == Kind::Literal) return a.literal == b.literal;
    return a.constReg == b.constReg && a.constLane == b.constLane && a.literal == b.literal;
  }
};

inline PsAffineConst addPsAffineConst(const PsAffineConst& a, const PsAffineConst& b) noexcept {
  if (!a.isValid() || !b.isValid()) return PsAffineConst::invalid();
  if (a.isZeroLiteral()) return b;
  if (b.isZeroLiteral()) return a;
  if (a.kind == PsAffineConst::Kind::Literal && b.kind == PsAffineConst::Kind::Literal) {
    const float sum = a.literal + b.literal;
    return std::isfinite(sum) ? PsAffineConst::makeLiteral(sum) : PsAffineConst::invalid();
  }
  if (a.kind == PsAffineConst::Kind::HostConst && b.kind == PsAffineConst::Kind::HostConst &&
      a.constReg == b.constReg && a.constLane == b.constLane) {
    const float mult = a.literal + b.literal;
    if (!std::isfinite(mult)) return PsAffineConst::invalid();
    return (mult == 0.0f) ? PsAffineConst::makeLiteral(0.0f)
                          : PsAffineConst::makeHostConst(a.constReg, a.constLane, mult);
  }
  return PsAffineConst::invalid();
}

inline PsAffineConst mulPsAffineConst(const PsAffineConst& a, const PsAffineConst& b) noexcept {
  if (!a.isValid() || !b.isValid()) return PsAffineConst::invalid();
  if (a.isZeroLiteral() || b.isZeroLiteral()) return PsAffineConst::makeLiteral(0.0f);
  if (a.isOneLiteral()) return b;
  if (b.isOneLiteral()) return a;
  if (a.kind == PsAffineConst::Kind::Literal && b.kind == PsAffineConst::Kind::Literal) {
    const float prod = a.literal * b.literal;
    return std::isfinite(prod) ? PsAffineConst::makeLiteral(prod) : PsAffineConst::invalid();
  }
  if (a.kind == PsAffineConst::Kind::Literal && b.kind == PsAffineConst::Kind::HostConst) {
    const float mult = a.literal * b.literal;
    return std::isfinite(mult) ? PsAffineConst::makeHostConst(b.constReg, b.constLane, mult)
                               : PsAffineConst::invalid();
  }
  if (b.kind == PsAffineConst::Kind::Literal && a.kind == PsAffineConst::Kind::HostConst) {
    const float mult = a.literal * b.literal;
    return std::isfinite(mult) ? PsAffineConst::makeHostConst(a.constReg, a.constLane, mult)
                               : PsAffineConst::invalid();
  }
  return PsAffineConst::invalid();
}

struct PsSamplerTileCoordProof {
  enum class Kind : std::uint8_t {
    Disqualified = 0,
    TexcoordXY = 1,
    TexcoordZW = 2,
    VPos = 3,
  };

  Kind kind = Kind::Disqualified;
  std::uint8_t tcIndex = 0u;  // 0..7 for TexcoordXY / TexcoordZW
  bool requiresProjWOne = false;
  PsAffineConst scaleU = PsAffineConst::makeLiteral(1.0f);
  PsAffineConst biasU = PsAffineConst::makeLiteral(0.0f);
  PsAffineConst scaleV = PsAffineConst::makeLiteral(1.0f);
  PsAffineConst biasV = PsAffineConst::makeLiteral(0.0f);
  PsAffineConst projW = PsAffineConst::makeLiteral(1.0f);

  bool isValid() const noexcept { return kind != Kind::Disqualified; }
  bool isVPos() const noexcept { return kind == Kind::VPos; }
  bool isTexcoord() const noexcept { return kind == Kind::TexcoordXY || kind == Kind::TexcoordZW; }

  friend bool operator==(const PsSamplerTileCoordProof& a,
                         const PsSamplerTileCoordProof& b) noexcept = default;
};

namespace detail {

struct PsAffineLane {
  enum class Origin : std::uint8_t { Unknown = 0, Const = 1, Texcoord = 2, VPos = 3 };

  Origin origin = Origin::Unknown;
  std::uint8_t tcIndex = 0u;
  std::uint8_t baseLane = 0u;
  PsAffineConst scale = PsAffineConst::makeLiteral(1.0f);
  PsAffineConst bias = PsAffineConst::makeLiteral(0.0f);

  static constexpr PsAffineLane unknown() noexcept { return {}; }
  static constexpr PsAffineLane makeConst(PsAffineConst c) noexcept {
    if (!c.isValid()) return unknown();
    return PsAffineLane{Origin::Const, 0u, 0u, PsAffineConst::makeLiteral(0.0f), c};
  }
  static constexpr PsAffineLane makeTexcoord(std::uint8_t tc, std::uint8_t lane) noexcept {
    return PsAffineLane{Origin::Texcoord, tc, lane, PsAffineConst::makeLiteral(1.0f),
                        PsAffineConst::makeLiteral(0.0f)};
  }
  static constexpr PsAffineLane makeVPos(std::uint8_t lane) noexcept {
    return PsAffineLane{Origin::VPos, 0u, lane, PsAffineConst::makeLiteral(1.0f),
                        PsAffineConst::makeLiteral(0.0f)};
  }

  PsAffineLane negated() const noexcept {
    if (origin == Origin::Unknown) return unknown();
    PsAffineLane out = *this;
    out.scale = out.scale.negated();
    out.bias = out.bias.negated();
    return (out.scale.isValid() && out.bias.isValid()) ? out : unknown();
  }
};

inline PsAffineLane addPsAffineLane(const PsAffineLane& a, const PsAffineLane& b) noexcept {
  if (a.origin == PsAffineLane::Origin::Unknown || b.origin == PsAffineLane::Origin::Unknown) {
    return PsAffineLane::unknown();
  }
  if (a.origin == PsAffineLane::Origin::Const && b.origin == PsAffineLane::Origin::Const) {
    return PsAffineLane::makeConst(addPsAffineConst(a.bias, b.bias));
  }
  if (a.origin != PsAffineLane::Origin::Const && b.origin == PsAffineLane::Origin::Const) {
    const PsAffineConst nb = addPsAffineConst(a.bias, b.bias);
    if (!nb.isValid()) return PsAffineLane::unknown();
    PsAffineLane out = a;
    out.bias = nb;
    return out;
  }
  if (a.origin == PsAffineLane::Origin::Const && b.origin != PsAffineLane::Origin::Const) {
    const PsAffineConst nb = addPsAffineConst(a.bias, b.bias);
    if (!nb.isValid()) return PsAffineLane::unknown();
    PsAffineLane out = b;
    out.bias = nb;
    return out;
  }
  return PsAffineLane::unknown();
}

inline PsAffineLane mulPsAffineLane(const PsAffineLane& a, const PsAffineLane& b) noexcept {
  if (a.origin == PsAffineLane::Origin::Unknown || b.origin == PsAffineLane::Origin::Unknown) {
    return PsAffineLane::unknown();
  }
  if (a.origin == PsAffineLane::Origin::Const && b.origin == PsAffineLane::Origin::Const) {
    return PsAffineLane::makeConst(mulPsAffineConst(a.bias, b.bias));
  }
  auto scaleAffine = [](const PsAffineLane& aff, const PsAffineConst& c) noexcept -> PsAffineLane {
    if (c.isZeroLiteral()) return PsAffineLane::makeConst(PsAffineConst::makeLiteral(0.0f));
    const PsAffineConst ns = mulPsAffineConst(aff.scale, c);
    const PsAffineConst nb = mulPsAffineConst(aff.bias, c);
    if (!ns.isValid() || !nb.isValid()) return PsAffineLane::unknown();
    PsAffineLane out = aff;
    out.scale = ns;
    out.bias = nb;
    return out;
  };
  if (a.origin != PsAffineLane::Origin::Const && b.origin == PsAffineLane::Origin::Const) {
    return scaleAffine(a, b.bias);
  }
  if (a.origin == PsAffineLane::Origin::Const && b.origin != PsAffineLane::Origin::Const) {
    return scaleAffine(b, a.bias);
  }
  return PsAffineLane::unknown();
}

inline bool isPsControlFlowOpcode(std::uint32_t op) noexcept {
  using namespace dxmt9::d3d9bc;
  switch (op) {
    case kD3DSIO_IF:
    case kD3DSIO_IFC:
    case kD3DSIO_ELSE:
    case kD3DSIO_ENDIF:
    case kD3DSIO_LOOP:
    case kD3DSIO_ENDLOOP:
    case kD3DSIO_REP:
    case kD3DSIO_ENDREP:
    case kD3DSIO_CALL:
    case kD3DSIO_CALLNZ:
    case kD3DSIO_LABEL:
    case kD3DSIO_RET:
    case kD3DSIO_BREAK:
    case kD3DSIO_BREAKC:
    case kD3DSIO_BREAKP:
      return true;
    default:
      return false;
  }
}

}  // namespace detail

inline std::array<PsSamplerTileCoordProof, 16> analyzePixelShaderTileCoords(
    const dxmt9::d3d9bc::ShaderIR& module) noexcept {
  using namespace dxmt9::d3d9bc;
  using namespace dxmt9::translator::detail_;
  using detail::PsAffineLane;

  std::array<PsSamplerTileCoordProof, 16> proofs{};
  if (module.stage != D3DShaderStage::Pixel || module.major < 2u) {
    return proofs;
  }

  std::array<bool, 16> samplerIs2D{};
  samplerIs2D.fill(true);
  std::array<std::int8_t, 16> psInputTexcoord{};
  psInputTexcoord.fill(-1);

  std::array<std::uint8_t, 16> samplerState{};  // 0 = unseen, 1 = proven, 2 = disqualified
  std::array<bool, 224> hasDef{};
  std::array<std::array<float, 4>, 224> defValues{};
  std::array<std::array<PsAffineLane, 4>, 32> temps{};

  auto invalidateAllTemps = [&]() noexcept {
    for (auto& reg : temps) {
      reg.fill(PsAffineLane::unknown());
    }
  };

  auto hasRelAddr = [](const D3DDecodedInstruction& inst, std::size_t opIdx) noexcept -> bool {
    return opIdx < inst.relAddrTokens.size() && inst.relAddrTokens[opIdx] != 0u;
  };

  auto readSrcLane = [&](const D3DDecodedInstruction& inst, std::size_t opIdx,
                         std::uint32_t outLane) noexcept -> PsAffineLane {
    if (opIdx >= inst.operands.size() || hasRelAddr(inst, opIdx)) {
      return PsAffineLane::unknown();
    }
    const u32 tok = inst.operands[opIdx];
    const u32 srcMod = decodeSourceModifier(tok);
    if (srcMod != 0u && srcMod != 1u /* negate */) {
      return PsAffineLane::unknown();
    }
    const auto swiz = decodeSwizzle(tok);
    const std::uint8_t lane = static_cast<std::uint8_t>(swiz[outLane & 3u]);
    const u32 regType = decodeRegisterType(tok);
    const u32 regIdx = decodeRegisterIndex(tok);

    PsAffineLane val = PsAffineLane::unknown();
    if (regType == kD3DSPR_TEMP && regIdx < temps.size()) {
      val = temps[regIdx][lane];
    } else if (module.major == 2u && regType == kD3DSPR_ADDR && regIdx < 8u) {
      val = PsAffineLane::makeTexcoord(static_cast<std::uint8_t>(regIdx), lane);
    } else if (module.major >= 3u && regType == kD3DSPR_INPUT && regIdx < 16u &&
               psInputTexcoord[regIdx] >= 0) {
      val = PsAffineLane::makeTexcoord(static_cast<std::uint8_t>(psInputTexcoord[regIdx]), lane);
    } else if (module.major >= 3u && regType == kD3DSPR_MISCTYPE && regIdx == 0u && lane < 2u) {
      val = PsAffineLane::makeVPos(lane);
    } else if ((regType == kD3DSPR_CONST || regType == kD3DSPR_CONST2 ||
                regType == kD3DSPR_CONST3 || regType == kD3DSPR_CONST4) &&
               regIdx < 224u) {
      if (hasDef[regIdx]) {
        val = PsAffineLane::makeConst(PsAffineConst::makeLiteral(defValues[regIdx][lane]));
      } else {
        val = PsAffineLane::makeConst(
            PsAffineConst::makeHostConst(static_cast<std::uint8_t>(regIdx), lane, 1.0f));
      }
    }
    if (srcMod == 1u) {
      val = val.negated();
    }
    return val;
  };

  for (const auto& inst : module.instructions) {
    if (inst.opcode == kD3DSIO_DCL && inst.operands.size() >= 2u) {
      const u32 semTok = inst.operands[0];
      const u32 regTok = inst.operands[1];
      const auto dst = decodeRegisterRef(regTok, module.stage);
      if (dst.kind == D3DRegisterKind::Sampler && dst.index < 16u) {
        const u32 texType = (semTok & 0x78000000u) >> 27u;
        samplerIs2D[dst.index] = (texType == 0u || texType == 2u);
      } else if (module.major >= 3u && decodeRegisterType(regTok) == kD3DSPR_INPUT &&
                 dst.index < 16u) {
        const u32 usage = (semTok & kD3DSP_DCL_USAGE_MASK) >> kD3DSP_DCL_USAGE_SHIFT;
        const u32 usageIdx = (semTok & kD3DSP_DCL_USAGEINDEX_MASK) >> kD3DSP_DCL_USAGEINDEX_SHIFT;
        constexpr u32 kDeclUsageTexcoord = 5u;  // D3DDECLUSAGE_TEXCOORD
        if (usage == kDeclUsageTexcoord && usageIdx < 8u) {
          psInputTexcoord[dst.index] = static_cast<std::int8_t>(usageIdx);
        }
      }
      continue;
    }

    if (inst.opcode == kD3DSIO_DEF && inst.operands.size() >= 5u) {
      const auto dst = decodeRegisterRef(inst.operands[0], module.stage);
      if (dst.kind == D3DRegisterKind::ConstFloat && dst.index < defValues.size()) {
        hasDef[dst.index] = true;
        for (std::size_t c = 0u; c < 4u; ++c) {
          float fv = 0.0f;
          std::memcpy(&fv, &inst.operands[1u + c], sizeof(float));
          defValues[dst.index][c] = fv;
        }
      }
      continue;
    }

    if (detail::isPsControlFlowOpcode(inst.opcode)) {
      invalidateAllTemps();
      continue;
    }

    if (isTextureSampleOpcode(inst.opcode)) {
      const u32 s = textureSamplerIndex(inst, module.stage);
      if (s < 16u) {
        PsSamplerTileCoordProof site{};
        const bool isStandardTex = (inst.opcode == kD3DSIO_TEX && inst.controls == 0u);
        const bool isProjTex =
            (inst.opcode == kD3DSIO_TEX && inst.controls == kD3DSI_TEXLD_PROJECT);
        const bool isLodOrGradTex =
            (inst.opcode == kD3DSIO_TEXLDL || inst.opcode == kD3DSIO_TEXLDD);
        if ((isStandardTex || isProjTex || isLodOrGradTex) && inst.operands.size() >= 3u &&
            samplerIs2D[s] && !hasRelAddr(inst, 1u) &&
            decodeSourceModifier(inst.operands[1]) == 0u) {
          const PsAffineLane laneU = readSrcLane(inst, 1u, 0u);
          const PsAffineLane laneV = readSrcLane(inst, 1u, 1u);
          bool projOk = true;
          PsAffineConst projW = PsAffineConst::makeLiteral(1.0f);
          if (isProjTex) {
            const PsAffineLane laneW = readSrcLane(inst, 1u, 3u);
            if (laneW.origin == PsAffineLane::Origin::Const && laneW.bias.isValid()) {
              projW = laneW.bias;
            } else {
              projOk = false;
            }
          }
          if (projOk) {
            if (laneU.origin == PsAffineLane::Origin::Texcoord &&
                laneV.origin == PsAffineLane::Origin::Texcoord && laneU.tcIndex == laneV.tcIndex &&
                laneU.tcIndex < 8u &&
                ((laneU.baseLane == 0u && laneV.baseLane == 1u) ||
                 (laneU.baseLane == 2u && laneV.baseLane == 3u))) {
              site.kind = (laneU.baseLane == 0u) ? PsSamplerTileCoordProof::Kind::TexcoordXY
                                                 : PsSamplerTileCoordProof::Kind::TexcoordZW;
              site.tcIndex = laneU.tcIndex;
              site.scaleU = laneU.scale;
              site.biasU = laneU.bias;
              site.scaleV = laneV.scale;
              site.biasV = laneV.bias;
              site.requiresProjWOne = isProjTex;
              site.projW = projW;
            } else if (laneU.origin == PsAffineLane::Origin::VPos &&
                       laneV.origin == PsAffineLane::Origin::VPos && laneU.baseLane == 0u &&
                       laneV.baseLane == 1u) {
              site.kind = PsSamplerTileCoordProof::Kind::VPos;
              site.scaleU = laneU.scale;
              site.biasU = laneU.bias;
              site.scaleV = laneV.scale;
              site.biasV = laneV.bias;
              site.requiresProjWOne = isProjTex;
              site.projW = projW;
            }
          }
        }
        if (!site.isValid()) {
          samplerState[s] = 2u;
          proofs[s] = {};
        } else if (samplerState[s] == 0u) {
          samplerState[s] = 1u;
          proofs[s] = site;
        } else if (samplerState[s] == 1u && !(proofs[s] == site)) {
          samplerState[s] = 2u;
          proofs[s] = {};
        }
      }
    }

    // Update temp register affine lattice for any instruction writing a temp destination.
    if (opcodeWritesFirstOperand(inst.opcode) && !inst.operands.empty()) {
      const u32 dstTok = inst.operands[0];
      const u32 dstType = decodeRegisterType(dstTok);
      const u32 dstIdx = decodeRegisterIndex(dstTok);
      if (dstType == kD3DSPR_TEMP && dstIdx < temps.size()) {
        const u32 wmask = decodeWriteMask(dstTok) & 0xfu;
        const bool cleanDst =
            !inst.predicated && !hasRelAddr(inst, 0u) && decodeDestModifier(dstTok) == 0u;
        std::array<PsAffineLane, 4> next = temps[dstIdx];
        if (!cleanDst) {
          for (std::uint32_t c = 0u; c < 4u; ++c) {
            if ((wmask & (1u << c)) != 0u) next[c] = PsAffineLane::unknown();
          }
        } else if (inst.opcode == kD3DSIO_MOV && inst.operands.size() >= 2u) {
          for (std::uint32_t c = 0u; c < 4u; ++c) {
            if ((wmask & (1u << c)) != 0u) next[c] = readSrcLane(inst, 1u, c);
          }
        } else if (inst.opcode == kD3DSIO_ADD && inst.operands.size() >= 3u) {
          for (std::uint32_t c = 0u; c < 4u; ++c) {
            if ((wmask & (1u << c)) != 0u) {
              next[c] = detail::addPsAffineLane(readSrcLane(inst, 1u, c), readSrcLane(inst, 2u, c));
            }
          }
        } else if (inst.opcode == kD3DSIO_SUB && inst.operands.size() >= 3u) {
          for (std::uint32_t c = 0u; c < 4u; ++c) {
            if ((wmask & (1u << c)) != 0u) {
              next[c] = detail::addPsAffineLane(readSrcLane(inst, 1u, c),
                                                readSrcLane(inst, 2u, c).negated());
            }
          }
        } else if (inst.opcode == kD3DSIO_MUL && inst.operands.size() >= 3u) {
          for (std::uint32_t c = 0u; c < 4u; ++c) {
            if ((wmask & (1u << c)) != 0u) {
              next[c] = detail::mulPsAffineLane(readSrcLane(inst, 1u, c), readSrcLane(inst, 2u, c));
            }
          }
        } else if (inst.opcode == kD3DSIO_MAD && inst.operands.size() >= 4u) {
          for (std::uint32_t c = 0u; c < 4u; ++c) {
            if ((wmask & (1u << c)) != 0u) {
              const PsAffineLane prod =
                  detail::mulPsAffineLane(readSrcLane(inst, 1u, c), readSrcLane(inst, 2u, c));
              next[c] = detail::addPsAffineLane(prod, readSrcLane(inst, 3u, c));
            }
          }
        } else {
          for (std::uint32_t c = 0u; c < 4u; ++c) {
            if ((wmask & (1u << c)) != 0u) next[c] = PsAffineLane::unknown();
          }
        }
        temps[dstIdx] = next;
      }
    }
  }

  return proofs;
}

inline bool evaluatePsTexcoordAffine(const PsSamplerTileCoordProof& proof,
                                     std::span<const float> psConstF, float& scaleU, float& biasU,
                                     float& scaleV, float& biasV) noexcept {
  if (!proof.isTexcoord()) return false;
  if (proof.requiresProjWOne) {
    float w = 0.0f;
    if (!proof.projW.eval(psConstF, w) || std::fabs(w - 1.0f) > 1.0e-5f) {
      return false;
    }
  }
  return proof.scaleU.eval(psConstF, scaleU) && proof.biasU.eval(psConstF, biasU) &&
         proof.scaleV.eval(psConstF, scaleV) && proof.biasV.eval(psConstF, biasV);
}

// Evaluates whether a VPOS-based PS coordinate `vPos.xy * scale + bias` hits the exact
// Metal texel center `((px + 0.5) / W, (py + 0.5) / H)` for every rasterized pixel `(px, py)`.
// Under D3D9 POINT filtering (`minFilter == POINT && magFilter == POINT`), any bias strictly
// inside the interior `[0.05/W, 0.95/W]` of texel `px` is guaranteed identical without rounding
// ambiguity. Under LINEAR filtering, bias must be within `0.01/W` of `0.5/W`.
inline bool evaluatePsVPosPixelAligned1To1(const PsSamplerTileCoordProof& proof,
                                           std::span<const float> psConstF, std::uint32_t rtWidth,
                                           std::uint32_t rtHeight, bool pointFilter) noexcept {
  if (!proof.isVPos() || rtWidth == 0u || rtHeight == 0u) return false;
  if (proof.requiresProjWOne) {
    float w = 0.0f;
    if (!proof.projW.eval(psConstF, w) || std::fabs(w - 1.0f) > 1.0e-5f) {
      return false;
    }
  }
  float su = 0.0f, bu = 0.0f, sv = 0.0f, bv = 0.0f;
  if (!proof.scaleU.eval(psConstF, su) || !proof.biasU.eval(psConstF, bu) ||
      !proof.scaleV.eval(psConstF, sv) || !proof.biasV.eval(psConstF, bv)) {
    return false;
  }
  const float invW = 1.0f / static_cast<float>(rtWidth);
  const float invH = 1.0f / static_cast<float>(rtHeight);
  if (std::fabs(su - invW) > 1.0e-5f * invW || std::fabs(sv - invH) > 1.0e-5f * invH) {
    return false;
  }
  if (pointFilter) {
    return bu >= 0.05f * invW && bu <= 0.95f * invW && bv >= 0.05f * invH && bv <= 0.95f * invH;
  }
  return std::fabs(bu - 0.5f * invW) <= 0.01f * invW && std::fabs(bv - 0.5f * invH) <= 0.01f * invH;
}

}  // namespace dxmt9::direct_wire
