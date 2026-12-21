#pragma once

// Pure C++20 trace structures and serializer for certified translation
// validation of `translateD3DBytecodeToShaderIR` + `lowerD3dbcToSsaIr`
// (`LOWER_TRACE_V1`). Zero Metal or Objective-C++ dependencies.

#include "dxmt9_shader_ssa_ir.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dxmt9::ir {

struct LowerTranslationTrace {
  std::string lowerTraceV1Text;
  bool strictFloat = false;
};

struct LowerStepRec {
  u32 pc = 0u;
  u32 instBegin = 0u;
  u32 instEnd = 0u;
  std::optional<std::pair<u32, u32>> dstReg;
  std::optional<u32> writtenVal;
  std::optional<u32> legacyTexm;
  u32 padCount = 0u;
};

struct LowerTraceNodeRec {
  enum class Kind : u8 {
    Block,
    If,
    Loop,
    Break,
    Call,
    CallRet,
    Ret,
    DeadSkip,
  };

  Kind kind = Kind::Block;
  u32 pc = 0u;
  u32 pcEnd = 0u;
  u32 blockId = 0u;
  u32 condBlock = 0u;
  u32 condVal = 0u;
  u32 condInstBegin = 0u;
  u32 preheader = 0u;
  u32 header = 0u;
  u32 exitBlock = 0u;
  u32 iterPhi = 0u;
  u32 countVal = 0u;
  u32 callId = 0u;
  u32 entry = 0u;
  u32 callBody = 0u;
  u32 epilogueInstBegin = 0u;
  std::optional<u32> optMergeBlock;
  std::optional<u32> optThenExit;
  std::optional<u32> optElseIncoming;
  std::optional<u32> optALPhi;
  std::optional<u32> optLatch;
  std::optional<u32> optCondVal;
  std::optional<u32> optCondBlock;
  std::optional<u32> optCallExit;
  bool thenTerm = false;
  bool elseTerm = false;
  bool isPredGuard = false;
  bool isLoop = false;
  bool isEpilogue = false;
  std::vector<LowerStepRec> steps;
  std::vector<std::array<u32, 3>> regMap0;  // MERGE_MAP / DIRTY_PHIS / CALL EXIT_MAP
  std::vector<std::array<u32, 3>> regMap1;  // LOOP EXIT_MAP
  std::vector<LowerTraceNodeRec> body0;
  std::vector<LowerTraceNodeRec> body1;
};

struct LowerTraceCollector {
  bool strictFloat = false;
  std::vector<u32> rawWords;
  std::vector<LowerTraceNodeRec> body;
};

// Serializes `LOWER_TRACE_V1` reusing `serializeIrModuleToTrace(..., false)`.
std::string serializeLowerTraceV1(const LowerTraceCollector& collector,
                                  const d3d9bc::ShaderIR& decoded, const IrModule& ir);

// Public trace-producing companion to `lowerD3dbcToSsaIr` (zero overhead on
// the default `lowerD3dbcToSsaIr` path).
IrModule lowerD3dbcToSsaIrWithTrace(std::span<const u32> rawWords,
                                    const d3d9bc::ShaderIR& decoded,
                                    LowerTranslationTrace& outTrace,
                                    bool strictFloatEmulation = false);

}  // namespace dxmt9::ir
