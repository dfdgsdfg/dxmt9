#include "dxmt9/core_low4gb_backing.hpp"

#include "config/config.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>

namespace dxmt9::core {
namespace {

using AcquireFn = bool (*)(std::size_t, Low4GBBackingBlock&) noexcept;
using ReleaseFn = void (*)(Low4GBBackingBlock&) noexcept;

std::atomic<AcquireFn> low4gbAcquireFn{nullptr};
std::atomic<ReleaseFn> low4gbReleaseFn{nullptr};
Low4GBBackingBudget textureBackingBudget{};

}  // namespace

void setLow4GBBackingOps(const Low4GBBackingOps& ops) noexcept {
  low4gbAcquireFn.store(ops.acquire, std::memory_order_release);
  low4gbReleaseFn.store(ops.release, std::memory_order_release);
}

Low4GBBackingOps getLow4GBBackingOps() noexcept {
  return Low4GBBackingOps{
      .acquire = low4gbAcquireFn.load(std::memory_order_acquire),
      .release = low4gbReleaseFn.load(std::memory_order_acquire),
  };
}

bool low4GBTextureBackingEnabled() noexcept {
  static const bool enabled = []() noexcept {
    return dxmt9::util::getenvFlag("DXMT9_WOW64_LOW4GB_TEXTURE_BACKING");
  }();
  return enabled;
}

std::size_t low4GBTextureBackingBudgetBytes() noexcept {
  static const std::size_t bytes = []() noexcept {
    constexpr std::size_t kDefaultMb = 96u;
    constexpr std::size_t kMaxMb = 512u;
    const char* env = std::getenv("DXMT9_WOW64_LOW4GB_TEXTURE_BACKING_MAX_MB");
    std::size_t mb = kDefaultMb;
    if (env && *env) {
      char* end = nullptr;
      const unsigned long parsed = std::strtoul(env, &end, 10);
      if (end != env && *end == '\0') {
        mb = std::min<std::size_t>(static_cast<std::size_t>(parsed), kMaxMb);
      }
    }
    return mb * (1024u * 1024u);
  }();
  return bytes;
}

Low4GBBackingBudget& low4GBTextureBackingBudget() noexcept {
  return textureBackingBudget;
}

}  // namespace dxmt9::core
