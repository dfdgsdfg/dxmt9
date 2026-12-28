#pragma once

#include "dxmt9/core.hpp"

namespace dxmt9::direct_wire {

// Provider callbacks resolve retained identities, never reinterpret opaque
// handles as frontend wrappers. Stored directly on CommandQueue; registration
// must outlive queued encoding and unregister only after the queue has drained.
struct DirectDrawResourceAdapter {
  bool (*resolveVertexShader)(void*, core::Handle, core::ShaderRef&) noexcept = nullptr;
  bool (*resolvePixelShader)(void*, core::Handle, core::ShaderRef&) noexcept = nullptr;
  bool (*resolveVertexDecl)(void*, core::Handle, core::VertexDeclSnapshot&) noexcept = nullptr;
  bool (*resolveIndexType)(void*, core::Handle, core::IndexType&) noexcept = nullptr;
  bool (*resolveTextureLod)(void*, core::Handle, std::uint32_t&) noexcept = nullptr;
  std::uint64_t (*metadataEpoch)(void*) noexcept = nullptr;
  void* userdata = nullptr;
};

}  // namespace dxmt9::direct_wire
