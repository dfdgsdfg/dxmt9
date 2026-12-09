#include "dxmt9/core_low4gb_backing.hpp"

#include "util/config/config.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>

namespace dxmt9::core {
namespace {

using AcquireFn = bool (*)(std::size_t, Low4GBBackingBlock&) noexcept;
using ReleaseFn = void (*)(Low4GBBackingBlock&) noexcept;

std::atomic<AcquireFn> g_acquireFn{nullptr};
std::atomic<ReleaseFn> g_releaseFn{nullptr};
Low4GBBackingBudget g_textureBackingBudget{};

}  // namespace

void setLow4GBBackingOps(const Low4GBBackingOps& ops) noexcept {
  g_acquireFn.store(ops.acquire, std::memory_order_release);
  g_releaseFn.store(ops.release, std::memory_order_release);
}

Low4GBBackingOps getLow4GBBackingOps() noexcept {
  return Low4GBBackingOps{
      .acquire = g_acquireFn.load(std::memory_order_acquire),
      .release = g_releaseFn.load(std::memory_order_acquire),
  };
}

bool low4GBTextureBackingEnabled() noexcept {
  static const bool enabled = []() noexcept {
    const char* env = std::getenv("DXMT9_WOW64_LOW4GB_TEXTURE_BACKING");
    if (!env || !*env) return true;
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
  return g_textureBackingBudget;
}

}  // namespace dxmt9::core
