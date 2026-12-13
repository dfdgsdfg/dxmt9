#pragma once

// Zero-copy UMA D3DPOOL_MANAGED lock acquisition result shared between the
// Metal resource pool and the non-Metal provider layer.

#include <cstdint>

namespace dxmt9::resources {

struct DirectManagedUmaLockResult {
  bool ok = false;
  void* contents = nullptr;
  std::uint64_t metalHandle = 0u;
  std::uint64_t allocatedBytes = 0u;
  std::uint64_t contentRevision = 0u;
  bool rotated = false;
  // True when an active GPU-busy large MANAGED buffer takes the partial GPU
  // patch path instead of full-buffer rotation + memcpy.
  bool partialPatch = false;
  // True when a prior partial GPU patch blit into `active` is still pending on
  // the GPU; caller must drain the queue and retry so CPU reads observe it.
  bool needsPendingPatchDrain = false;
};

}  // namespace dxmt9::resources
