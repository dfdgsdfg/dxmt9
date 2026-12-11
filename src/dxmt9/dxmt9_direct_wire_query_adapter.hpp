#pragma once

#include "dxmt9/core.hpp"
#include "dxmt9/query_occlusion.hpp"
#include "dxmt9/device_c.h"

namespace dxmt9 {
class CommandQueue;
}

namespace dxmt9::direct_wire {

// Cold Encode-thread bridges. The registration owner must unregister only
// after the direct FIFO is quiescent; userdata remains borrowed until then.
struct DirectQueryIssueOutcome {
  bool ok = false;
  bool occlusionScopeChanged = false;
  query::OcclusionScopeRef activeOcclusionScope{};
  query::TimestampResultRef timestampResult{};
};
struct DirectQueryIssueAdapter {
  DirectQueryIssueOutcome (*issue)(void* userdata, std::uint64_t queryIdentity, std::uint32_t flags,
                                   std::uint64_t chunkSeqId) noexcept = nullptr;
  bool (*isOcclusionQuery)(void* userdata, std::uint64_t queryIdentity) noexcept = nullptr;
  void* userdata = nullptr;
};
void registerDirectQueryIssueAdapter(const CommandQueue&, DirectQueryIssueAdapter);
void unregisterDirectQueryIssueAdapter(const CommandQueue&) noexcept;
DirectQueryIssueAdapter lookupDirectQueryIssueAdapter(const CommandQueue&) noexcept;
void setDirectWireActiveOcclusionScope(const CommandQueue&, query::OcclusionScopeRef);
query::OcclusionScopeRef getDirectWireActiveOcclusionScope(const CommandQueue&);
void clearDirectWireActiveOcclusionScope(const CommandQueue&) noexcept;

struct DirectPresentDescAdapter {
  bool (*buildSwapDesc)(void* userdata, const D9CCommandChunkWirePresent& wirePresent,
                        core::Handle sourceSurface, std::uint64_t chunkSeqId,
                        std::uint64_t presentOrdinal, core::SwapDesc& out) noexcept = nullptr;
  void* userdata = nullptr;
};
void registerDirectPresentDescAdapter(const CommandQueue&, DirectPresentDescAdapter);
void unregisterDirectPresentDescAdapter(const CommandQueue&) noexcept;
DirectPresentDescAdapter lookupDirectPresentDescAdapter(const CommandQueue&) noexcept;

}  // namespace dxmt9::direct_wire
