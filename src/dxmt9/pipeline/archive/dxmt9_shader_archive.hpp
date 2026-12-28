#pragma once

// Shader-cache / MTL4Archive service. Holds the metal_base::MtlArchiveRef
// reference + on-disk cache path, and persists the archive on
// destruction. Previously the persist step lived inside
// CommandQueue::~CommandQueue — moved here so the execution service
// (CommandQueue) is free of persistence responsibility.
//
// R-BACK-3.9 / R-BACK-3.10 / R-BACK-3.11 extended this class with:
//   * beginAsyncFullLoad() — the non-blocking Full-mode prewarm entry
//     point. The device-init-synchronous ctor below (Archive(device,
//     path)) is unchanged and still used verbatim for Lazy/Disabled
//     mode, per the "device init behavior with DXMT9_PREWARM=disabled|
//     lazy unchanged" constraint.
//   * notePresent() — the R-BACK-3.10 mid-session milestone save, called
//     once per Present from CommandQueue::submitPresent(). Cheap when no
//     save is due.
//   * poisonSave() — the R-BACK-3.11 diagnostic-variant pollution guard.
//
#include "dxmt9/thread_safety.hpp"
#include "pipeline/archive/dxmt9_archive_prewarm.hpp"
#include "metal_base/dxmt9_objc_handle.hpp"

#include <atomic>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <thread>

namespace dxmt9::shaders {

// Compile a source string into a metal_base::MtlLibraryRef (Metal Shading Language).
// Returns an empty reference on failure.
metal_base::MtlLibraryHandle makeLibrary(metal_base::MtlDeviceRef& device,
                                         const std::string& source);

// Load a prebuilt .metallib byte buffer (clean-room AIR backend) into a metal_base::MtlLibraryRef.
// Returns an empty reference on failure.
metal_base::MtlLibraryHandle makeLibraryFromData(metal_base::MtlDeviceRef& device,
                                                 std::span<const std::uint8_t> metallibData);

// Returns true when the clean-room Direct AIR `.metallib` backend is active
// (default true; set DXMT9_SHADER_AIR_BACKEND=0 to force MSL).
bool useAirShaderBackend();

// Returns true if the system default Metal device successfully loads metallibData.
// Used by pure-C++ corpus/verification harnesses without importing Objective-C++.
bool validateMetallibLoadOnSystemDevice(std::span<const std::uint8_t> metallibData);

// Open the on-disk shader binary archive; archiveOut is assigned the result
// (possibly empty on failure).
void initShaderArchive(metal_base::MtlDeviceRef& device, const std::string& path,
                       metal_base::MtlArchiveHandle& archiveOut);

// Value-returning overload for in-place member initialization.
metal_base::MtlArchiveHandle initShaderArchive(metal_base::MtlDeviceRef device,
                                               const std::string& path);

class Archive {
public:
  Archive() = default;
  // Opens the archive at `path` for the given device. On success,
  // reference() is non-null. On failure (null device, missing/malformed
  // archive), remains empty — valid() returns false and persist is a
  // no-op. Synchronous — unchanged behavior, used for Mode::Lazy /
  // Mode::Disabled (R-BACK-3.9 does not change those modes).
  Archive(metal_base::MtlDeviceRef device, std::string path);
  ~Archive();

  Archive(const Archive&) = delete;
  Archive& operator=(const Archive&) = delete;
  // Non-movable: mutex_/loadThread_ make a correct move nontrivial, and
  // nothing in the codebase moves an Archive (it is always a direct
  // CommandQueue member, constructed in place via the mem-init list;
  // grep confirmed no move-assignment call sites exist).
  Archive(Archive&&) = delete;
  Archive& operator=(Archive&&) = delete;

  bool valid() const noexcept { return published_.load(std::memory_order_acquire) && ref_; }
  metal_base::MtlArchiveHandle& reference() noexcept {
    return published_.load(std::memory_order_acquire) ? ref_ : empty_;
  }
  const std::string& path() const noexcept { return path_; }

  // R-BACK-3.9 — begin the async Full-mode load. Sets path() to `path`
  // (the default ctor above leaves it empty). No-op (besides setting
  // path()) when `path` is empty. Must be called at most once, and only
  // on a default-constructed Archive. The background thread this starts
  // is joined in ~Archive(), which may block briefly at shutdown if the
  // load is still in flight — an accepted trade-off since R-BACK-3.9
  // only requires device-init, not shutdown, to stay off the I/O path.
  void beginAsyncFullLoad(metal_base::MtlDeviceRef device, std::string path);

  // R-BACK-3.10 — call once per Present (CommandQueue::submitPresent()).
  // Advances the milestone tracker and performs the bounded mid-session
  // save when archive_prewarm::shouldMilestoneSave() says so. Cheap when
  // no save is due: a handful of integer compares under mutex_. Also
  // folds in R-BACK-3.11 (savePoisoned_) and skips entirely while the
  // async load is still in flight (nothing valid to save yet).
  void notePresent();

  // W0.6: true while a background milestone save is running. Present callers
  // skip scheduling another save instead of blocking on disk I/O.
  bool saveInFlight() const noexcept { return saveInFlight_.load(std::memory_order_acquire); }

  // R-BACK-3.11 — mark this session's archive saves as skipped for the
  // remainder of the process (the shader debug-env key is non-default).
  // Load still proceeds normally; only save (mid-session and shutdown)
  // is affected. Idempotent. Safe to call before or after
  // beginAsyncFullLoad()/the synchronous ctor.
  void poisonSave();
  bool savePoisoned() const noexcept { return savePoisoned_.load(std::memory_order_acquire); }

private:
  bool computeWriteDelta(bool forceCompactedBase) const noexcept;
  void triggerSave(const char* reason, bool forceCompactedBase = false) DXMT9_REQUIRES(mutex_);

  metal_base::MtlDeviceHandle device_{};
  metal_base::MtlArchiveHandle empty_{};
  metal_base::MtlArchiveHandle ref_{};
  std::atomic<bool> published_{false};
  std::string path_{};
  std::atomic<bool> baseExistedOnLoad_{false};
  std::atomic<bool> demotedBySize_{false};

  std::thread loadThread_{};
  std::thread saveThread_ DXMT9_GUARDED_BY(mutex_){};
  std::atomic<bool> saveInFlight_{false};

  std::mutex mutex_{};
  archive_prewarm::MilestoneState milestone_ DXMT9_GUARDED_BY(mutex_){};
  std::atomic<bool> savePoisoned_{false};
};

}  // namespace dxmt9::shaders
