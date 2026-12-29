// @formal-binding: domain=shader lean=Dxmt9MslValidator.MslValidator
#include "shader/runtime_abi/dxmt9_shader_msl_validator_client.hpp"

#include "config/config.hpp"

#include <atomic>
#include <mutex>

namespace dxmt9::msl {
namespace {

constexpr const char* kDefaultValidatorPath =
    "formal/lean/.lake/build/bin/dxmt9-shader-msl-validator";

std::mutex& runtimeValidatorMutex() {
  static std::mutex mu;
  return mu;
}

MslValidatorClient& runtimeValidatorClient() {
  static MslValidatorClient client;
  return client;
}

std::atomic<std::uint64_t>& optValidatedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& abiValidatedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& ppValidatedCounter() {
  static std::atomic<std::uint64_t> c{0};
  return c;
}

std::atomic<std::uint64_t>& mslValidatedCounter() {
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

MslValidatorVerdict runGlobalCertify(std::string_view kind, std::string_view text) {
  std::lock_guard<std::mutex> lock(runtimeValidatorMutex());
  auto& client = runtimeValidatorClient();
  const std::string path = resolveRuntimeMslValidatorPath();
  if (!client.isRunning() || client.binaryPath() != path) {
    std::string err;
    if (!client.start(path, &err)) {
      errorCounter().fetch_add(1u, std::memory_order_relaxed);
      return {false, "validator launch failed (" + path + "): " + err};
    }
  }
  MslValidatorVerdict verdict;
  if (kind == "opt") {
    verdict = client.validateOptTrace(text);
    if (verdict.valid) optValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (kind == "abi") {
    verdict = client.validateAbiTrace(text);
    if (verdict.valid) abiValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else if (kind == "pp") {
    verdict = client.validatePpTrace(text);
    if (verdict.valid) ppValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  } else {
    verdict = client.validateMslTrace(text);
    if (verdict.valid) mslValidatedCounter().fetch_add(1u, std::memory_order_relaxed);
  }
  if (!verdict.valid) {
    if (!client.isRunning()) {
      errorCounter().fetch_add(1u, std::memory_order_relaxed);
    } else {
      rejectedCounter().fetch_add(1u, std::memory_order_relaxed);
    }
  }
  return verdict;
}

}  // namespace

bool MslValidatorClient::start(const std::string& validatorPath, std::string* outError) {
  return process_.start(validatorPath, outError);
}

MslValidatorVerdict MslValidatorClient::validateOptTrace(std::string_view optTraceV1Text) {
  const auto reply = process_.sendBlock("BEGIN_OPT_TRACE", "END_OPT_TRACE", optTraceV1Text);
  return {reply.valid, reply.reason};
}

MslValidatorVerdict MslValidatorClient::validateAbiTrace(std::string_view abiTraceV1Text) {
  const auto reply = process_.sendBlock("BEGIN_ABI_TRACE", "END_ABI_TRACE", abiTraceV1Text);
  return {reply.valid, reply.reason};
}

MslValidatorVerdict MslValidatorClient::validatePpTrace(std::string_view ppTraceV1Text) {
  const auto reply = process_.sendBlock("BEGIN_PP_TRACE", "END_PP_TRACE", ppTraceV1Text);
  return {reply.valid, reply.reason};
}

MslValidatorVerdict MslValidatorClient::validateMslTrace(std::string_view mslTraceV1Text) {
  const auto reply = process_.sendBlock("BEGIN_MSL_TRACE", "END_MSL_TRACE", mslTraceV1Text);
  return {reply.valid, reply.reason};
}

void MslValidatorClient::close() noexcept {
  process_.close();
}

RuntimeMslCertifyMode runtimeMslCertifyMode() noexcept {
  const auto val = util::getenvOptionalString("DXMT9_CERTIFY_MSL");
  if (!val || val->empty() || *val == "0") {
    return RuntimeMslCertifyMode::Off;
  }
  if (*val == "strict" || *val == "abort") {
    return RuntimeMslCertifyMode::Strict;
  }
  return RuntimeMslCertifyMode::Log;
}

std::string resolveRuntimeMslValidatorPath() {
  if (const auto val = util::getenvOptionalString("DXMT9_CERTIFY_MSL_VALIDATOR");
      val && !val->empty()) {
    return *val;
  }
  return std::string(kDefaultValidatorPath);
}

MslValidatorVerdict certifyRuntimeOptTrace(std::string_view optTraceV1Text) {
  return runGlobalCertify("opt", optTraceV1Text);
}

MslValidatorVerdict certifyRuntimeAbiTrace(std::string_view abiTraceV1Text) {
  return runGlobalCertify("abi", abiTraceV1Text);
}

MslValidatorVerdict certifyRuntimePpTrace(std::string_view ppTraceV1Text) {
  return runGlobalCertify("pp", ppTraceV1Text);
}

MslValidatorVerdict certifyRuntimeMslTrace(std::string_view mslTraceV1Text) {
  return runGlobalCertify("msl", mslTraceV1Text);
}

RuntimeMslCertifyStats runtimeMslCertifyStats() noexcept {
  return RuntimeMslCertifyStats{
      .optValidated = optValidatedCounter().load(std::memory_order_relaxed),
      .abiValidated = abiValidatedCounter().load(std::memory_order_relaxed),
      .ppValidated = ppValidatedCounter().load(std::memory_order_relaxed),
      .mslValidated = mslValidatedCounter().load(std::memory_order_relaxed),
      .rejected = rejectedCounter().load(std::memory_order_relaxed),
      .validatorErrors = errorCounter().load(std::memory_order_relaxed),
  };
}

void resetRuntimeMslCertifyStatsForTest() noexcept {
  optValidatedCounter().store(0u, std::memory_order_relaxed);
  abiValidatedCounter().store(0u, std::memory_order_relaxed);
  ppValidatedCounter().store(0u, std::memory_order_relaxed);
  mslValidatedCounter().store(0u, std::memory_order_relaxed);
  rejectedCounter().store(0u, std::memory_order_relaxed);
  errorCounter().store(0u, std::memory_order_relaxed);
}

}  // namespace dxmt9::msl
