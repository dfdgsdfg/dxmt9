#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "dxmt9_queue.hpp"
#include "dxmt9_metal_direct.hpp"
#include "dxmt9_perf_counters.hpp"
#include "observations/gpu_source.hpp"
#include "util/log/log.hpp"
#include <sstream>
namespace dxmt9::core::metalqueue {
std::string CompletionTracker::commandBufferStatusName(WMTCommandBufferStatus status) const {
  switch (status) {
    case WMTCommandBufferStatusNotEnqueued:
      return "not-enqueued";
    case WMTCommandBufferStatusEnqueued:
      return "enqueued";
    case WMTCommandBufferStatusCommitted:
      return "committed";
    case WMTCommandBufferStatusScheduled:
      return "scheduled";
    case WMTCommandBufferStatusCompleted:
      return "completed";
    case WMTCommandBufferStatusError:
      return "error";
  }
  return "unknown";
}

bool CompletionTracker::inspect(obj_handle_t commandBuffer,
                                const CommandBufferDiagnostics& diagnostics,
                                const char* context) {
  if (!commandBuffer) {
    return false;
  }

  id<MTLCommandBuffer> mtlCb = (__bridge id<MTLCommandBuffer>)(void*)commandBuffer;
  const WMTCommandBufferStatus status =
      static_cast<WMTCommandBufferStatus>([mtlCb status]);
  if (queueTraceEnabled()) {
    dxmt9::util::logf(dxmt9::util::LogLevel::Debug, "dxmt9-metal",
                      "%s seq=%llu slot=%zu frame=%u status=%s draw=%d present=%d blit=%d stretch=%d",
                      context,
                      static_cast<unsigned long long>(diagnostics.seqId),
                      diagnostics.slotIndex,
                      diagnostics.frame,
                      commandBufferStatusName(status).c_str(),
                      diagnostics.hasDraw ? 1 : 0,
                      diagnostics.hasPresent ? 1 : 0,
                      diagnostics.hasBlit ? 1 : 0,
                      diagnostics.hasStretchRect ? 1 : 0);
  }

  @autoreleasepool {
    if (status == WMTCommandBufferStatusError) {
      std::ostringstream summary;
      summary << context << " seq=" << diagnostics.seqId << " status=error";
      if (NSError* error = [mtlCb error]) {
        if (NSString* errDesc = [error description]) {
          summary << " error=" << [errDesc UTF8String];
        }
      }
      lastErrorSummary_ = summary.str();
      dxmt9::util::logLine(dxmt9::util::LogLevel::Error, "dxmt9-metal", lastErrorSummary_);
      // M5 — increment the GPU fault sentinel. Failures are rare so a
      // single counter increment per faulted command buffer is fine and
      // pairs with expected_counters{max=0} on perf probes (L3 gate).
      dxmt9::perf::countGpuCommandBufferError();
    } else if (status == WMTCommandBufferStatusCompleted) {
      // M4 — sample MTLCommandBuffer GPU wall time. Apple Silicon
      // returns nanosecond timestamps directly on id<MTLCommandBuffer>.
      const auto endpoints = observations::commandBufferEndpoints(commandBuffer);
      const std::uint64_t gpuStart = endpoints.begin;
      const std::uint64_t gpuEnd = endpoints.end;
      if (gpuStart > 0 && gpuEnd > gpuStart) {
        dxmt9::perf::countGpuCommandBufferTime(gpuEnd - gpuStart);
      }
      if (diagnostics.hasPresent) {
        lastErrorSummary_.clear();
      }
    } else if (diagnostics.hasPresent) {
      lastErrorSummary_.clear();
    }

    if ([mtlCb respondsToSelector:@selector(logs)]) {
      for (id logEntry in [mtlCb logs]) {
        NSString* description = [logEntry description];
        if (!description) {
          continue;
        }
        dxmt9::util::logf(dxmt9::util::LogLevel::Warn,
                          "dxmt9-metal",
                          "%s seq=%llu metal-log=%s",
                          context,
                          static_cast<unsigned long long>(diagnostics.seqId),
                          [description UTF8String]);
      }
    }
  }

  return diagnostics.hasPresent || status == WMTCommandBufferStatusError;
}

}  // namespace dxmt9::core::metalqueue
