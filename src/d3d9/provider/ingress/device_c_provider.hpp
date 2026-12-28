#pragma once

#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_queue.hpp"

#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace dxmt9::d3d9 {

// Keep the game's D3D9 render thread on Apple Silicon P-cores so brief
// Sleep(0)/yield calls do not demote FEX/Rosetta rendering onto E-cores.
inline void promoteRenderThreadQosOnce() noexcept {
#if defined(__APPLE__)
  thread_local bool promoted = false;
  if (__builtin_expect(promoted, 1)) return;
  promoted = true;
  (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

}  // namespace dxmt9::d3d9

#define DXMT9_DRAIN_OR_RETURN(...)                     \
  do {                                                 \
    if (!dxmt9::d3d9::drainDirectQueue(__VA_ARGS__)) { \
      return dxmt9::d3d9::DirectQueueFailure{};        \
    }                                                  \
  } while (false)

#define DXMT9_TERMINAL_OR_RETURN(owner)            \
  do {                                             \
    if (dxmt9::d3d9::directQueueTerminal(owner)) { \
      return dxmt9::d3d9::DirectQueueFailure{};    \
    }                                              \
  } while (false)
