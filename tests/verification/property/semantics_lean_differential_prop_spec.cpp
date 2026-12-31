#include "semantics_lean_diff_common.hpp"

using namespace dxmt9::semantics_diff;

int main(int argc, char** argv) {
  std::string oraclePath;
  if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
    oraclePath = argv[1];
  } else if (const char* envPath = std::getenv("DXMT9_SEMANTICS_LEAN_ORACLE");
             envPath && envPath[0] != '\0') {
    oraclePath = envPath;
  } else {
    oraclePath = "formal/lean/.lake/build/bin/dxmt9-semantics-lean-oracle";
  }

  if (::access(oraclePath.c_str(), X_OK) != 0) {
    std::fprintf(stderr,
                 "semantics_lean_differential_prop_spec: Lean oracle not built at '%s'; skipping\n",
                 oraclePath.c_str());
    return 77;
  }

  std::uint64_t totalQueries = 0;
  testCoordSemanticsDifferential(oraclePath, totalQueries);
  testShaderSemanticsDifferential(oraclePath, totalQueries);
  testStateFormatSemanticsDifferential(oraclePath, totalQueries);
  testPhaseBSemanticsDifferential(oraclePath, totalQueries);
  testOptSemanticsDifferential(oraclePath, totalQueries);
  testStateBlockSemanticsDifferential(oraclePath, totalQueries);
  testFvfTopologySemanticsDifferential(oraclePath, totalQueries);
  testAirCacheAndFfpLightingDifferential(oraclePath, totalQueries);
  testDepthStencilFormatAndControlFlowDifferential(oraclePath, totalQueries);
  testSkinningRectPresentAndTransformDifferential(oraclePath, totalQueries);
  testAluResourceBlendAndDrawBoundsDifferential(oraclePath, totalQueries);
  testTbdrPassKernelDifferential(oraclePath, totalQueries);
  testSm1FramingAndSwapChainRouteDifferential(oraclePath, totalQueries);
  testPeDirectRingLeaseDifferential(oraclePath, totalQueries);
  testTbdrClearTypedDifferential(oraclePath, totalQueries);

  std::printf("semantics_lean_differential_prop_spec: PASS (%" PRIu64
              " differential oracle queries across Priority 1-3 + Phase B + R-VERIF-28..40 + "
              "domain contracts)\n",
              totalQueries);
  return 0;
}
