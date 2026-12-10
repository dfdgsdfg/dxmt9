#pragma once
#include "../winemetal/Metal.hpp"
#include "dxmt9/core.hpp"
#include <cstdint>
#include <string>
namespace dxmt9::core::metalqueue {
using u32 = std::uint32_t;
using u64 = std::uint64_t;
enum class RenderEncoderGpuPassType : u32 {
  Unknown = 0,
  Draw,
  Clear,
  SurfaceCopy,
  StretchRect,
  ColorFill,
  DepthResolve,
  Present,
};

struct CommandBufferDiagnostics {
  u64 seqId = 0;
  size_t slotIndex = 0;
  bool hasDraw = false;
  bool hasPresent = false;
  bool hasBlit = false;
  bool hasStretchRect = false;
  u32 frame = 0;
  u32 compatFlags = 0;
  u64 vertexShaderHash = 0;
  u64 pixelShaderHash = 0;
  u64 shaderVariantHash = 0;
};

inline Handle selectPresentSourceHandle(const SwapDesc& desc, Handle current) noexcept {
  return desc.sourceSurface ? desc.sourceSurface : current;
}
bool queueTraceEnabled();
u64 queueTraceFromSeq();
void emitQueueTraceLine(const std::string& line);
void emitTextureTraceLine(const std::string& line);
class CompletionTracker {
public:
  bool inspect(obj_handle_t commandBuffer, const CommandBufferDiagnostics& diagnostics,
               const char* context);
  const std::string& lastErrorSummary() const noexcept { return lastErrorSummary_; }

private:
  std::string commandBufferStatusName(WMTCommandBufferStatus status) const;

  std::string lastErrorSummary_;
};

}  // namespace dxmt9::core::metalqueue
