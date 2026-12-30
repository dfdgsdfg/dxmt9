#pragma once

#include "metal_base/dxmt9_objc_handle.hpp"
#include "shader/abi/dxmt9_vertex_descriptor.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>

namespace dxmt9::metal_async {

struct Metal4FragmentConstants {
  bool active = false;
  std::uint32_t alphaTestFunc = 0u;
  std::uint32_t fogConfig = 0u;
};

struct Metal4RenderStageFunctions {
  metal_base::MtlLibraryHandle vertexLibrary{};
  std::string vertexName{"dxmt9_vs"};
  metal_base::MtlLibraryHandle fragmentLibrary{};
  std::string fragmentName{"dxmt9_fs"};
  Metal4FragmentConstants fragmentConstants{};
  bool colorAttachmentMappingInherited = false;
  bool isMeshPipeline = false;
};

bool useDirectAsyncMetalCompile() noexcept;

metal_base::MtlLibraryHandle compileLibrarySync(metal_base::MtlDeviceRef device,
                                                const std::string& source);

void compileLibraryAsync(metal_base::MtlDeviceHandle device, std::string source,
                         std::function<void(metal_base::MtlLibraryHandle)> onDone);

struct ArchiveLoadError {
  enum class Kind : std::uint8_t {
    NotFound = 0,
    Unavailable = 1,
    MetalError = 2,
  };
  Kind kind = Kind::Unavailable;
  std::int64_t code = 0;
};

// Loads a read-only Metal 4 MTL4Archive from `path` (plus rolling `.delta.0..3`
// companion archives if present), wrapped in the opaque metal_base::MtlArchiveRef handle.
// Returns `ArchiveLoadError` when the file does not exist, Metal 4 is unavailable,
// or validation fails.
std::expected<metal_base::MtlArchiveHandle, ArchiveLoadError> loadMetal4Archive(
    metal_base::MtlDeviceRef device, const std::string& path);

// Releases companion delta archives retained for `base` before `base` is dropped.
void releaseMetal4ArchiveDeltas(metal_base::MtlArchiveRef base) noexcept;

// True when `base` was loaded with compaction active (e.g. all 4 rolling delta
// slots populated or delta bytes >= base bytes), routing PSOs through
// MTL4Compiler+lookupArchives so the serializer builds a compacted base archive.
bool isMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef base) noexcept;

// Clears the compaction-active flag on `base` once a compacted base has been
// promoted mid-session so subsequent lookups resume direct MTL4Archive fast
// hits and late misses append cleanly to a fresh rolling delta slot.
void clearMetal4ArchiveCompactionActive(metal_base::MtlArchiveRef base) noexcept;

// Returns the cumulative number of render PSOs captured by the device's
// MTL4PipelineDataSetSerializer in the current process.
std::uint64_t metal4SerializerCapturedCount(metal_base::MtlDeviceRef device) noexcept;

// Returns the number of un-flushed render PSOs currently buffered in the
// device's MTL4PipelineDataSetSerializer since the last flush.
std::uint64_t metal4SerializerPendingCount(metal_base::MtlDeviceRef device) noexcept;

metal_base::MtlRenderPipelineHandle compileRenderPipelineSync(
    metal_base::MtlDeviceRef device, const Metal4RenderStageFunctions& stages,
    const metal_base::RenderPipelineDesc& info, metal_base::MtlArchiveRef archive,
    bool& outArchiveHit, const shaders::VertexDescriptorSpec* vertexDescriptor = nullptr);

// Validates minimum size, Metal 4 archive magic (0xCBFEBABE), and optional
// `.meta` size + FNV-1a64 sidecar without mutating files.
bool validateArchiveFileIntegrity(const std::string& archiveFilePath) noexcept;

// Reads the optional 3rd PSO-count field from the `.meta` integrity sidecar
// (returns 0 when absent or using legacy 2-field `v1`).
std::uint64_t readArchiveMetaPsoCount(const std::string& archiveFilePath) noexcept;

// Serializes the per-device MTL4PipelineDataSetSerializer binaries atomically
// via a sibling `.tmp.<pid>` file + rename to `path` (or a rolling
// `path + ".delta.N"` slot when `writeDelta` is true so existing base entries
// are preserved). When `writeDelta` is false, unlinks superseded `.delta.0..3`.
std::expected<void, std::string> serializeMetal4Archive(metal_base::MtlDeviceRef device,
                                                        const std::string& path, bool writeDelta);

}  // namespace dxmt9::metal_async
