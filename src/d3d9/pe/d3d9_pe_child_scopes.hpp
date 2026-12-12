#pragma once

#include "d3d9_pe_child_context.hpp"

template <typename Context>
class D3D9PeChildOperationGuard final {
public:
  explicit D3D9PeChildOperationGuard(Context* context) noexcept : context_(context) {
    if (context_) context_->LockStateBlockOperationForChild();
  }
  ~D3D9PeChildOperationGuard() noexcept {
    if (context_) context_->UnlockStateBlockOperationForChild();
  }
  D3D9PeChildOperationGuard(const D3D9PeChildOperationGuard&) = delete;
  D3D9PeChildOperationGuard& operator=(const D3D9PeChildOperationGuard&) = delete;

private:
  Context* context_ = nullptr;
};
