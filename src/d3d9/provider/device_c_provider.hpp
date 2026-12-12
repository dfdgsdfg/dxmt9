#pragma once

#include "device_c_common.hpp"
#include "device_c_direct_queue.hpp"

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
