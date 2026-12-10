#pragma once

#include "dxmt9_d3d9_bytecode.hpp"

#include <cstdint>

namespace dxmt9::translator::detail_ {

struct ShaderIrOptStats {
  std::uint32_t foldedInstructions = 0;
  std::uint32_t identityMovesRemoved = 0;
  std::uint32_t deadInstructionsRemoved = 0;
  std::uint32_t writeMasksNarrowed = 0;
};

struct ShaderIrOptOptions {
  bool enableConstantFolding = true;
  bool enableIdentityMoveElimination = true;
  bool enableDeadCodeElimination = true;
  bool enableWriteMaskNarrowing = true;
  // Optional VS->PS inter-stage liveness for SM1/SM2 vertex shaders. When set,
  // outputs not read by the paired fragment shader are not seeded live-out so
  // Pass 2 eliminates dead output writes and all upstream VS ALU feeding them.
  bool hasVsOutLayout = false;
  std::uint32_t vsOutTexcoordMask = 0xffu;
  bool vsOutColor = true;
  bool vsOutSecondaryColor = true;
  bool vsOutFogFactor = true;
  bool vsOutPointSize = true;
};

// Lightweight SSA/dataflow optimization pass over decoded D3D9 SM2/SM3 IR:
//   Pass 1 (Forward propagation & constant folding):
//     - Tracks compile-time known component values from `DEF` literals and
//       pure ALU ops (`MOV`, `ADD`, `SUB`, `MUL`, `MAD`, `MIN`, `MAX`, `DP3`,
//       `DP4`, `DP2ADD`, `RCP`, `RSQ`, `FRC`, `ABS`, `SGN`, `LRP`, `SLT`,
//       `SGE`, `CMP`, `CND`, `EXP`/`EXPP`, `LOG`/`LOGP`).
//     - Annotates fully folded instructions with `foldedLiteral`.
//     - Eliminates redundant identity `MOV rN.<mask>, rN.xyzw`.
//   Pass 2 (Backward component-granular liveness):
//     - Runs on SM2+ straight-line or structured `IF/ELSE/ENDIF` shaders
//       without relative register indexing, loops, or subroutines.
//     - Eliminates dead pure ALU instructions whose active channels are never read.
//     - Narrows over-wide destination write masks to live-only components.
ShaderIrOptStats optimizeShaderIr(d3d9bc::SpirvModule& module,
                                  const ShaderIrOptOptions& options = {});

}  // namespace dxmt9::translator::detail_
