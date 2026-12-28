#pragma once

// Internal declarations shared across the dxmt9 SSA IR translation units
// (dxmt9_shader_ssa_{ir,lower,opt,msl}.cpp).

#include "shader/ir/dxmt9_shader_ssa_ir.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace dxmt9::ir::detail {

struct CseKey {
  u32 tag = 0u;
  std::array<u32, 6> words{};
  bool operator==(const CseKey&) const = default;
};

struct CseKeyHash {
  std::size_t operator()(const CseKey& k) const noexcept;
};

struct CfgAnalysis {
  std::vector<std::vector<u32>> preds;
  std::vector<bool> reachable;
  std::vector<u32> rpo;
  std::vector<u32> idom;

  bool dominates(u32 a, u32 b) const noexcept {
    if (a >= reachable.size() || b >= reachable.size() || !reachable[a] || !reachable[b]) {
      return false;
    }
    u32 cur = b;
    while (cur != a && cur != 0u && cur != kInvalidId) {
      cur = idom[cur];
    }
    return cur == a;
  }
};

std::string formatFloatLiteral(float v);
const char* scalarTypeMslName(ScalarType s, u8 lanes);
char laneChar(u8 idx);

CfgAnalysis analyzeCfg(const IrModule& mod);
void compactDeadInstructions(IrModule& mod, std::vector<u32>* originPreId = nullptr);
void collectOperands(const InstPayload& p, std::vector<ValueId>& out);
bool isPureInstruction(const InstPayload& p);
std::optional<std::array<float, 4>> asConstFloatVec(const IrModule& mod, ValueId id);
std::optional<bool> asConstBool(const IrModule& mod, ValueId id);
CseKey makeCseKey(const IrInstruction& inst) noexcept;

}  // namespace dxmt9::ir::detail
