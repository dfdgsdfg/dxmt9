// @formal-binding: domain=shader lean=Dxmt9D3dbcValidator.LowerValidator
#include "shader/ir/dxmt9_shader_d3dbc_trace.hpp"

#include "shader/ir/dxmt9_shader_ir_trace.hpp"

#include <bit>
#include <sstream>

namespace dxmt9::ir {
namespace {

void appendOptU32(std::ostringstream& os, std::optional<u32> v) {
  if (v.has_value()) {
    os << *v;
  } else {
    os << '-';
  }
}

void appendRegMapLine(std::ostringstream& os, const char* tag,
                      const std::vector<std::array<u32, 3>>& entries) {
  os << tag << ' ' << entries.size();
  for (const auto& e : entries) {
    os << ' ' << e[0] << ' ' << e[1] << ' ' << e[2];
  }
  os << '\n';
}

void serializeNodes(std::ostringstream& os, const std::vector<LowerTraceNodeRec>& nodes) {
  for (const auto& n : nodes) {
    switch (n.kind) {
      case LowerTraceNodeRec::Kind::Block:
        os << "BLOCK " << n.blockId << ' ' << n.steps.size() << '\n';
        for (const auto& s : n.steps) {
          os << "STEP " << s.pc << ' ' << s.instBegin << ' ' << s.instEnd << ' ';
          if (s.dstReg.has_value()) {
            os << s.dstReg->first << ' ' << s.dstReg->second << ' ';
          } else {
            os << "- 0 ";
          }
          appendOptU32(os, s.writtenVal);
          os << ' ';
          appendOptU32(os, s.legacyTexm);
          os << ' ' << s.padCount << '\n';
        }
        os << "END_BLOCK\n";
        break;
      case LowerTraceNodeRec::Kind::If:
        os << "IF " << n.pc << ' ' << n.condBlock << ' ' << n.condVal << ' ' << n.condInstBegin
           << ' ';
        appendOptU32(os, n.optMergeBlock);
        os << ' ';
        appendOptU32(os, n.optThenExit);
        os << ' ';
        appendOptU32(os, n.optElseIncoming);
        os << ' ' << (n.thenTerm ? 1u : 0u) << ' ' << (n.elseTerm ? 1u : 0u) << ' '
           << (n.isPredGuard ? 1u : 0u) << ' ' << n.body0.size() << ' ' << n.body1.size() << '\n';
        appendRegMapLine(os, "MERGE_MAP", n.regMap0);
        serializeNodes(os, n.body0);
        serializeNodes(os, n.body1);
        os << "END_IF\n";
        break;
      case LowerTraceNodeRec::Kind::Loop:
        os << "LOOP " << n.pc << ' ' << n.preheader << ' ' << n.header << ' ' << n.exitBlock << ' '
           << n.iterPhi << ' ';
        appendOptU32(os, n.optALPhi);
        os << ' ' << n.countVal << ' ' << n.condInstBegin << ' ' << (n.isLoop ? 1u : 0u) << ' ';
        appendOptU32(os, n.optLatch);
        os << ' ' << n.body0.size() << '\n';
        appendRegMapLine(os, "DIRTY_PHIS", n.regMap0);
        appendRegMapLine(os, "EXIT_MAP", n.regMap1);
        serializeNodes(os, n.body0);
        os << "END_LOOP\n";
        break;
      case LowerTraceNodeRec::Kind::Break:
        os << "BREAK " << n.pc << ' ' << n.blockId << ' ' << n.exitBlock << ' ';
        appendOptU32(os, n.optCondVal);
        os << ' ';
        appendOptU32(os, n.optCondBlock);
        os << ' ' << n.condInstBegin << '\n';
        break;
      case LowerTraceNodeRec::Kind::Call:
        os << "CALL " << n.callId << ' ' << n.entry << ' ' << n.callBody << ' ';
        appendOptU32(os, n.optCallExit);
        os << ' ' << n.body0.size() << '\n';
        appendRegMapLine(os, "EXIT_MAP", n.regMap0);
        serializeNodes(os, n.body0);
        os << "END_CALL\n";
        break;
      case LowerTraceNodeRec::Kind::CallRet:
        os << "CALL_RET " << n.pc << ' ' << n.blockId << ' ' << n.exitBlock << '\n';
        break;
      case LowerTraceNodeRec::Kind::Ret:
        os << "RET " << n.pc << ' ' << n.blockId << ' ' << (n.isEpilogue ? 1u : 0u) << ' '
           << n.epilogueInstBegin << '\n';
        break;
      case LowerTraceNodeRec::Kind::DeadSkip:
        os << "DEAD_SKIP " << n.pc << ' ' << n.pcEnd << '\n';
        break;
    }
  }
}

}  // namespace

std::string serializeLowerTraceV1(const LowerTraceCollector& collector,
                                  const d3d9bc::ShaderIR& decoded, const IrModule& ir) {
  std::ostringstream os;
  os << "LOWER_TRACE_V1\n";
  os << "MODE " << (collector.strictFloat ? "strict" : "relaxed") << '\n';
  os << "RAW_WORDS " << collector.rawWords.size();
  for (u32 w : collector.rawWords) {
    os << ' ' << w;
  }
  os << '\n';

  const bool isVs = (decoded.stage == d3d9bc::D3DShaderStage::Vertex);
  os << "DECODED_SHADER_IR " << (isVs ? 1u : 0u) << ' ' << decoded.major << ' ' << decoded.minor
     << ' ' << (decoded.usesTexture ? 1u : 0u);
  for (size_t s = 0u; s < 16u; ++s) {
    const u32 tt = (s < decoded.samplerTextureTypes.size())
                       ? static_cast<u32>(decoded.samplerTextureTypes[s])
                       : 0u;
    os << ' ' << tt;
  }
  os << ' ' << decoded.instructions.size() << '\n';
  for (const auto& inst : decoded.instructions) {
    os << "DINST " << inst.opcode << ' ' << inst.controls << ' ' << (inst.predicated ? 1u : 0u)
       << ' ' << (inst.coissue ? 1u : 0u) << ' ' << inst.predicateToken << ' '
       << inst.operands.size();
    for (u32 opTok : inst.operands) {
      os << ' ' << opTok;
    }
    os << ' ' << inst.operands.size();
    for (size_t i = 0u; i < inst.operands.size(); ++i) {
      const u32 rel = (i < inst.relAddrTokens.size()) ? inst.relAddrTokens[i] : 0u;
      os << ' ' << rel;
    }
    os << '\n';
  }
  os << "END_DECODED_SHADER_IR\n";

  os << "LOWER_DECLS\n";
  for (const auto& [idx, vals] : ir.defInts) {
    os << "DEF_I " << idx << ' ' << std::bit_cast<u32>(vals[0]) << ' '
       << std::bit_cast<u32>(vals[1]) << ' ' << std::bit_cast<u32>(vals[2]) << ' '
       << std::bit_cast<u32>(vals[3]) << '\n';
  }
  for (const auto& [idx, bval] : ir.defBools) {
    os << "DEF_B " << idx << ' ' << (bval ? 1u : 0u) << '\n';
  }
  for (const auto& sc : ir.scratches) {
    os << "SCRATCH_KIND " << sc.id.id << ' ' << static_cast<u32>(sc.originKind) << ' ' << sc.count
       << '\n';
  }
  for (const auto& in : ir.inputs) {
    os << "IN_META " << in.id.id << ' ' << in.registerIndex << ' ' << static_cast<u32>(in.semantic)
       << ' ' << in.usage << ' ' << in.usageIndex << ' ' << in.locationIndex << ' '
       << (in.centroid ? 1u : 0u) << '\n';
  }
  for (const auto& out : ir.outputs) {
    os << "OUT_META " << out.id.id << ' ' << out.registerIndex << ' '
       << static_cast<u32>(out.semantic) << ' ' << out.usage << ' ' << out.usageIndex << ' '
       << out.locationIndex << ' ' << static_cast<u32>(out.originKind) << ' '
       << static_cast<u32>(out.type.lanes) << '\n';
  }
  for (const auto& sd : ir.samplers) {
    os << "SMP_META " << sd.id.id << ' ' << sd.index << ' ' << static_cast<u32>(sd.textureType)
       << '\n';
  }
  os << "END_LOWER_DECLS\n";

  os << "IR\n";
  serializeIrModuleToTrace(os, ir, /*postAbi=*/false);

  os << "LOWER_BODY " << collector.body.size() << '\n';
  serializeNodes(os, collector.body);
  os << "END_LOWER_BODY\n";
  return os.str();
}

}  // namespace dxmt9::ir
