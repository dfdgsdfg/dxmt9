// @formal-binding: domain=shader lean=Dxmt9AirValidator.Validator
#include "shader/air/dxmt9_shader_air_validator_client.hpp"

#include "config/config.hpp"

#include <atomic>

namespace dxmt9::air {
namespace {

constexpr const char* kDefaultValidatorPath =
    "formal/lean/.lake/build/bin/dxmt9-shader-air-validator";

AirValidatorClient& threadLocalValidatorClient() {
  thread_local AirValidatorClient client;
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

bool AirValidatorClient::start(const std::string& validatorPath, std::string* outError) {
  return process_.start(validatorPath, outError);
}

AirValidatorVerdict AirValidatorClient::validateTrace(std::string_view traceV1Text) {
  const auto reply = process_.sendBlock("BEGIN_TRACE", "END_TRACE", traceV1Text);
  return {reply.valid, reply.reason};
}

void AirValidatorClient::close() noexcept {
  process_.close();
}

RuntimeAirCertifyMode runtimeAirCertifyMode() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_AIR");
  if (!val || val->empty() || *val == "0") {
    return RuntimeAirCertifyMode::Off;
  }
  if (*val == "strict" || *val == "abort") {
    return RuntimeAirCertifyMode::Strict;
  }
  return RuntimeAirCertifyMode::Fallback;
}

std::string resolveRuntimeAirValidatorPath() {
  if (const auto val = util::getenvOptionalString("DXMT9_CERTIFY_AIR_VALIDATOR");
      val && !val->empty()) {
    return *val;
  }
  return std::string(kDefaultValidatorPath);
}

AirValidatorVerdict certifyRuntimeAirTrace(std::string_view traceV1Text) {
  auto& client = threadLocalValidatorClient();
  const std::string path = resolveRuntimeAirValidatorPath();
  if (!client.isRunning() || client.binaryPath() != path) {
    std::string err;
    if (!client.start(path, &err)) {
      errorCounter().fetch_add(1u, std::memory_order_relaxed);
      return {false, "validator launch failed (" + path + "): " + err};
    }
  }
  AirValidatorVerdict verdict = client.validateTrace(traceV1Text);
  if (verdict.valid) {
    validatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (!client.isRunning()) {
    errorCounter().fetch_add(1u, std::memory_order_relaxed);
  } else {
    rejectedCounter().fetch_add(1u, std::memory_order_relaxed);
  }
  return verdict;
}

RuntimeAirCertifyStats runtimeAirCertifyStats() noexcept {
  return RuntimeAirCertifyStats{
      .validated = validatedCounter().load(std::memory_order_relaxed),
      .rejected = rejectedCounter().load(std::memory_order_relaxed),
      .validatorErrors = errorCounter().load(std::memory_order_relaxed),
  };
}

void resetRuntimeAirCertifyStatsForTest() noexcept {
  validatedCounter().store(0u, std::memory_order_relaxed);
  rejectedCounter().store(0u, std::memory_order_relaxed);
  errorCounter().store(0u, std::memory_order_relaxed);
}

}  // namespace dxmt9::air
