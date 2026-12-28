// Pure-data spec for the present-drawable acquire policy resolver
// declared in dxmt9_presenter.hpp (`DXMT9_PRESENT_PREACQUIRE` -> PreAcquire,
// otherwise Sync default).

#include "present/wsi/dxmt9_presenter.hpp"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

using dxmt9::AcquirePolicy;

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

void testUnsetEmptyAndZeroResolveToSync() {
  check(dxmt9::resolveAcquirePolicy(nullptr) == AcquirePolicy::Sync,
        "unset DXMT9_PRESENT_PREACQUIRE resolves to Sync");
  check(dxmt9::resolveAcquirePolicy("") == AcquirePolicy::Sync,
        "empty DXMT9_PRESENT_PREACQUIRE resolves to Sync");
  check(dxmt9::resolveAcquirePolicy("0") == AcquirePolicy::Sync, "literal \"0\" resolves to Sync");
}

void testNonZeroStringsResolveToPreAcquire() {
  for (const char* value : {"1", "yes", "true", "on"}) {
    check(dxmt9::resolveAcquirePolicy(value) == AcquirePolicy::PreAcquire,
          "non-zero DXMT9_PRESENT_PREACQUIRE resolves to PreAcquire");
  }
}

}  // namespace

int main() {
  try {
    testUnsetEmptyAndZeroResolveToSync();
    testNonZeroStringsResolveToPreAcquire();
  } catch (const TestFailure& failure) {
    std::cerr << "present_acquire_policy_spec failed: " << failure.what() << '\n';
    return 1;
  } catch (const std::exception& ex) {
    std::cerr << "present_acquire_policy_spec unexpected exception: " << ex.what() << '\n';
    return 1;
  }
  std::cout << "present_acquire_policy_spec passed\n";
  return 0;
}
