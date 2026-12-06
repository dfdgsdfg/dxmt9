#include "device_c_direct_queue.hpp"
#include "dxmt9/dxmt9_device.hpp"
#include "../dxmt9/dxmt9_mutation_offload_predicates.hpp"

namespace dxmt9::d3d9 {

bool drainDirectQueue(D9CDevice* device) {
  if (!device) return true;
  const auto upper = device->dev().upperDevice();
  return upper && upper->directEncodeQueue() && upper->drainDirectEncodeQueue();
}

bool directQueueTerminal(D9CDevice* device) noexcept {
  if (!device) return false;
  const auto upper = device->dev().upperDevice();
  if (!upper || !upper->directEncodeQueue()) return true;
  const auto progress = upper->directEncodeQueue()->progress();
  return progress.stopped || progress.failStop;
}

bool drainDirectQueueForBufferUnlock(D9CBuffer* b) {
  if (!b || !b->device) return true;
  const auto upper = b->obj ? b->obj->backend() : nullptr;
  b->mutationOffloadPlanned = upper && !directQueueTerminal(b->device) &&
      b->lastLockSucceeded && b->obj->locked() &&
      resources::mutation_offload::admitsManagedMutationOffload(
          true, true, b->desc.pool, b->lastLockFlags,
          upper->bufferHasVersionedBacking(b->obj->handle()));
  return b->mutationOffloadPlanned || drainDirectQueue(b->device);
}

DirectMutationResult enqueueDirectManagedMutation(D9CBuffer* b) {
  if (!b || !b->obj || !b->device) return DirectMutationResult::NotAdmitted;
  const auto upper = b->obj->backend();
  if (!upper || !upper->directEncodeQueue()) return DirectMutationResult::NotAdmitted;
  struct MutationOwner {
    std::shared_ptr<core::Buffer> buffer;
    resources::ManagedBufferMutationLease lease;
    std::size_t offset = 0;
  };
  try {
    auto owner = std::make_unique<MutationOwner>();
    owner->buffer = b->obj;
    const auto bytes = b->obj->bytes();
    const auto offset = std::min<std::size_t>(b->obj->lockedOffset(), bytes.size());
    const auto length = std::min<std::size_t>(b->obj->lockedSize(), bytes.size() - offset);
    if (!length || length > direct_wire::DirectEncodeQueue::kDefaultMaxBytes)
      return DirectMutationResult::NotAdmitted;
    owner->offset = offset;
    direct_wire::DirectManagedMutationTask task;
    task.buffer = b->obj->handle();
    task.offset = offset;
    task.size = length;
    task.stagedBytes.resize(length);
    std::memcpy(task.stagedBytes.data(), bytes.data() + offset, length);
    task.applyCtx = owner.get();
    task.applyFn = [](void* ctx, const direct_wire::DirectManagedMutationTask& direct) noexcept {
      auto* mutation = static_cast<MutationOwner*>(ctx);
      const auto runtime = mutation->buffer->backend();
      return runtime && runtime->applyManagedBufferMutation(
          mutation->buffer->handle(), mutation->lease, mutation->offset,
          std::span<const std::uint8_t>(
              reinterpret_cast<const std::uint8_t*>(direct.stagedBytes.data()),
              direct.stagedBytes.size())).applied;
    };
    owner->lease = upper->rotateManagedBufferForMutation(b->obj->handle());
    if (!owner->lease.valid) return DirectMutationResult::RejectedPreEffect;
    task.residencyLease = direct_wire::DirectWireOwner(owner.release(),
        [](void* ctx) noexcept { delete static_cast<MutationOwner*>(ctx); });
    if (!upper->directEncodeQueue()->enqueueManagedMutation(std::move(task), true)) {
      upper->directEncodeQueue()->enterFailStop();
      return DirectMutationResult::NotAdmitted;
    }
    return DirectMutationResult::Committed;
  } catch (...) { return DirectMutationResult::RejectedPreEffect; }
}

} // namespace dxmt9::d3d9
