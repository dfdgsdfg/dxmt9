// @formal-binding: domain=shader lean=Dxmt9D3dbcValidator.LowerValidator
#include "shader/ir/dxmt9_shader_d3dbc_validator_client.hpp"

#include "config/config.hpp"

#include <atomic>
#include <mutex>

namespace dxmt9::d3dbc {
namespace {

constexpr const char* kDefaultValidatorPath =
    "formal/lean/.lake/build/bin/dxmt9-shader-d3dbc-validator";

std::mutex& runtimeValidatorMutex() {
  static std::mutex mu;
  return mu;
}

D3dbcValidatorClient& runtimeValidatorClient() {
  static D3dbcValidatorClient client;
  return client;
}

std::atomic<std::uint64_t>& validatedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& rejectedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& errorCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

}  // namespace

bool D3dbcValidatorClient::start(const std::string& validatorPath, std::string* outError) {
  return process_.start(validatorPath, outError);
}

D3dbcValidatorVerdict D3dbcValidatorClient::validateLowerTrace(std::string_view lowerTraceV1Text) {
  const auto reply = process_.sendBlock("BEGIN_LOWER_TRACE", "END_LOWER_TRACE", lowerTraceV1Text);
  return {reply.valid, reply.reason};
}

void D3dbcValidatorClient::close() noexcept {
  process_.close();
}

RuntimeD3dbcCertifyMode runtimeD3dbcCertifyMode() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_D3DBC");
  if (!val || val->empty() || *val == "0") {
    return RuntimeD3dbcCertifyMode::Off;
  }
  if (*val == "strict" || *val == "abort") {
    return RuntimeD3dbcCertifyMode::Strict;
  }
  return RuntimeD3dbcCertifyMode::Log;
}

std::string resolveRuntimeD3dbcValidatorPath() {
  if (const auto val = util::getenvOptionalString("DXMT9_CERTIFY_D3DBC_VALIDATOR");
      val && !val->empty()) {
    return *val;
  }
  return std::string(kDefaultValidatorPath);
}

D3dbcValidatorVerdict certifyRuntimeLowerTrace(std::string_view lowerTraceV1Text) {
  std::lock_guard<std::mutex> lock(runtimeValidatorMutex());
  auto& client = runtimeValidatorClient();
  const std::string path = resolveRuntimeD3dbcValidatorPath();
  if (!client.isRunning() || client.binaryPath() != path) {
    std::string err;
    if (!client.start(path, &err)) {
      errorCounter().fetch_add(1u, std::memory_order_relaxed);
      return {false, "validator launch failed (" + path + "): " + err};
    }
  }
  const auto verdict = client.validateLowerTrace(lowerTraceV1Text);
  if (verdict.valid) {
    validatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (!client.isRunning()) {
    errorCounter().fetch_add(1u, std::memory_order_relaxed);
  } else {
    rejectedCounter().fetch_add(1u, std::memory_order_relaxed);
  }
  return verdict;
}

RuntimeD3dbcCertifyStats runtimeD3dbcCertifyStats() noexcept {
  return RuntimeD3dbcCertifyStats{
      .validated = validatedCounter().load(std::memory_order_relaxed),
      .rejected = rejectedCounter().load(std::memory_order_relaxed),
      .validatorErrors = errorCounter().load(std::memory_order_relaxed),
  };
}

void resetRuntimeD3dbcCertifyStatsForTest() noexcept {
  validatedCounter().store(0u, std::memory_order_relaxed);
  rejectedCounter().store(0u, std::memory_order_relaxed);
  errorCounter().store(0u, std::memory_order_relaxed);
}

}  // namespace dxmt9::d3dbc
