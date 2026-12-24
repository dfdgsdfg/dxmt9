#include <cstdlib>
#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "dxmt9_bridge_ops.generated.h"
#include "util_unixcall_marshal.hpp"

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(std::string message) {
  throw TestFailure(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

template <typename A, typename B>
void checkEq(const A& left, const B& right, std::string_view message) {
  if (!(left == right)) {
    std::ostringstream out;
    out << message << " (" << left << " vs " << right << ")";
    fail(out.str());
  }
}

unsigned int opcode(dxmt9::bridge::BridgeOpcode value) {
  return static_cast<unsigned int>(value);
}

void testBridgeOpcodeCountMatchesEnumSpan() {
  const auto first = opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_factory_create);
  const auto last = opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_set_runtime_config);

  checkEq(first, static_cast<unsigned int>(DXMT9_WINEMETAL_BRIDGE_OP_BASE),
          "device_c bridge starts after shader unix-call slots");
  checkEq(dxmt9::bridge::kBridgeOpcodeCount, 102u, "generated bridge opcode count");
  check(last >= first, "bridge opcode enum is monotonic");
  checkEq(last - first + 1u, dxmt9::bridge::kBridgeOpcodeCount,
          "bridge opcode count matches enum span");
}

void testCommandChunkBridgeOpsAreGenerated() {
  const auto first = opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_factory_create);
  const auto count = dxmt9::bridge::kBridgeOpcodeCount;
  const auto inRange = [first](dxmt9::bridge::BridgeOpcode value) {
    const auto encoded = opcode(value);
    return encoded >= first && encoded < first + count;
  };

  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_device_get_shared_progress),
        "shared progress opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_query_get_data_wait_hint),
        "query wait hint opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_device_upload_shared_ring_ranges),
        "shared upload ring opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_device_ring_doorbell),
        "shared command ring doorbell opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_texture_get_wire_identity),
        "texture identity opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_surface_get_wire_identity),
        "surface identity opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_buffer_get_wire_identity),
        "buffer identity opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_shader_get_wire_identity),
        "shader identity opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_vdecl_get_wire_identity),
        "vertex declaration identity opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_query_get_wire_identity),
        "query identity opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_swapchain_adopt_wsi_surface),
        "cold WSI adoption opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_swapchain_teardown_wsi_surface),
        "cold WSI teardown opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_set_runtime_config),
        "cold runtime config opcode is generated");
  check(inRange(dxmt9::bridge::BridgeOpcode::dxmt9c_device_reset_transaction),
        "W2.1 reset_transaction opcode is generated");
  check(dxmt9::bridge::classifyBridgeOpcodeClass(
            opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_device_reset_transaction)) ==
            dxmt9::bridge::BridgeClass::Lifecycle,
        "W2.1 reset_transaction is classified as Lifecycle");
  check(dxmt9::bridge::classifyBridgeOpcodeDetail(
            opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_device_reset_transaction)) ==
            dxmt9::bridge::BridgeDetail::None,
        "W2.1 reset_transaction has no hot detail bucket");
}

void testDodChunkBridgeOpsStaySingleCallShape() {
  const auto first = opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_factory_create);
  const auto count = dxmt9::bridge::kBridgeOpcodeCount;

  const auto commitChunk = opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_device_commit_chunk);
  const auto presentOp = opcode(dxmt9::bridge::BridgeOpcode::dxmt9c_device_present);

  check(commitChunk >= first && commitChunk < first + count,
        "DOD commit chunk opcode is inside generated bridge range");
  check(commitChunk != presentOp, "DOD commit chunk remains distinct from present bridge op");
}

void testWow64OpaqueHandleRegistryKeepsRetainedTokensAlive() {
  int native = 42;
  const auto token = dxmt9::util::marshal::wow64::encodeHandle(&native);
  check(token != 0, "wow64 opaque handle token is allocated");
  checkEq(dxmt9::util::marshal::wow64::decodeHandle<int*>(token), &native,
          "wow64 opaque handle decodes to native pointer");

  check(dxmt9::util::marshal::wow64::retainHandle(token),
        "wow64 opaque handle token can be retained");
  check(dxmt9::util::marshal::wow64::releaseHandle(token),
        "first wow64 opaque handle release succeeds");
  checkEq(dxmt9::util::marshal::wow64::decodeHandle<int*>(token), &native,
          "retained wow64 opaque handle survives first release");

  check(dxmt9::util::marshal::wow64::releaseHandle(token),
        "final wow64 opaque handle release succeeds");
  checkEq(dxmt9::util::marshal::wow64::decodeHandle<int*>(token), static_cast<int*>(nullptr),
          "wow64 opaque handle is erased after final release");

  // Verify counter wraparound skips live tokens instead of overwriting them.
  int first = 11;
  int second = 22;
  auto& reg = dxmt9::util::marshal::wow64::registry();
  uint32_t savedNext = 0u;
  uint32_t liveToken = 0u;
  {
    std::lock_guard<std::mutex> lock(reg.mutex);
    savedNext = reg.next;
    liveToken = 0xfffffffeu;
    reg.values[liveToken] = {reinterpret_cast<uintptr_t>(&first), 1u};
    reg.next = 0xfffffffeu;
  }
  const auto wrappedToken = dxmt9::util::marshal::wow64::encodeHandle(&second);
  check(wrappedToken != liveToken && wrappedToken != 0u,
        "wow64 encodeHandle skips live token across 32-bit wraparound");
  checkEq(dxmt9::util::marshal::wow64::decodeHandle<int*>(liveToken), &first,
          "live token mapping is preserved across wraparound");
  checkEq(dxmt9::util::marshal::wow64::decodeHandle<int*>(wrappedToken), &second,
          "newly encoded token maps to new object");
  dxmt9::util::marshal::wow64::releaseHandle(wrappedToken);
  dxmt9::util::marshal::wow64::releaseHandle(liveToken);
  {
    std::lock_guard<std::mutex> lock(reg.mutex);
    reg.next = savedNext;
  }
}

void testBridgeAbiHashIsNonZeroAndStable() {
  // Codegen guarantees a non-zero hash (FNV-1a + non-empty schema). The
  // static_assert in the generated header would already fire at compile
  // time, but assert at runtime as well so a regression in the python
  // codegen that emits a literal 0 is caught by this spec target rather
  // than only by a downstream link-time error.
  check(dxmt9::bridge::kBridgeAbiHash != 0u, "kBridgeAbiHash must be non-zero");

  // Slot 0 is the reserved fixed-position ABI-hash slot; bridge ops must
  // start at slot 1. If either drifts, the PE-side DllMain handshake
  // and the unix-side dispatch table get out of sync.
  checkEq(static_cast<unsigned int>(DXMT9_WINEMETAL_CALL_ABI_HASH), 0u,
          "ABI-hash slot is reserved at fixed index 0");
  checkEq(static_cast<unsigned int>(DXMT9_WINEMETAL_BRIDGE_OP_BASE), 1u,
          "bridge ops start at slot 1 (after abi-hash)");
}

}  // namespace

int main() {
  try {
    testBridgeOpcodeCountMatchesEnumSpan();
    testDodChunkBridgeOpsStaySingleCallShape();
    testCommandChunkBridgeOpsAreGenerated();
    testWow64OpaqueHandleRegistryKeepsRetainedTokensAlive();
    testBridgeAbiHashIsNonZeroAndStable();
  } catch (const TestFailure& e) {
    std::cerr << "bridge_ops_spec failed: " << e.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& e) {
    std::cerr << "bridge_ops_spec unexpected exception: " << e.what() << '\n';
    return EXIT_FAILURE;
  }
  std::cout << "bridge_ops_spec passed\n";
  return EXIT_SUCCESS;
}
