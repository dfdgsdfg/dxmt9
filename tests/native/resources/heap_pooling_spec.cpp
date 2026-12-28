// R-BACK-5.9 / R-BACK-5.10 / R-BACK-14.* — MTLHeap small-resource pooling.
//
// This is a pure-CPU classification + lifetime spec for HeapManager. It
// does NOT require a Metal device — allocBuffer/allocTexture and the
// makeBuffer/makeTexture path live behind an unrealized dxmt9::metal_base::MtlDeviceRef,
// so the spec exercises:
//
//   * HeapManager::classifyTexture / classifyBuffer (R-BACK-14.1 / 14.2)
//     — footprint threshold, usage flag rejection, family selection.
//   * Default-state queries (instanceCount, totalInstanceCount,
//     retireFreedHeaps) so the runtime can call them safely before
//     init() lands or after a teardown.
//   * retainHeapMember / releaseHeapMember on a no-instance manager
//     (silent no-op; matches the Pool path where a stale handle must
//     not crash).
//
// Live-allocation behavior (heap.makeBuffer / heap.makeTexture, the
// fragmentation walk, geometric grow) is covered by the runtime
// integration tests once a Metal device or sim backend is wired up —
// this spec stays deterministic and runs everywhere the rest of the
// `dxmt9-*-spec` family runs.

#include <cstdlib>
#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "dxmt9/core.hpp"
#include "metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp"
#include "resources/heap/dxmt9_heap_manager.hpp"
#include "wire/generated/d3d9_resource_copy_tables.generated.hpp"

namespace {

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(std::string message) {
  throw TestFailure(std::move(message));
}

void check(bool condition, std::string_view message) {
  if (!condition) {
    fail(std::string(message));
  }
}

// A test-only shim: HeapManager::init takes a dxmt9::metal_base::MtlDeviceRef. We can
// fabricate one with a non-zero handle so init() flips the
// `initialized_` flag — none of the classify*() entry points touch
// the device past that flag. The manager is non-movable (it owns
// SharedObjC<Heap> instances internally) so we configure it
// in-place.
void initManager(dxmt9::resources::HeapManager& m) {
  // Synthetic device handle (1 == non-null in metal_base::ObjCRef's bool conv).
  // classify* never dereferences the handle; it only consults initialized_.
  dxmt9::metal_base::MtlDeviceRef dev{1};
  m.init(dev);
}

void testClassifyRejectsTooLargeFootprint() {
  using namespace dxmt9::resources;
  using namespace dxmt9::core;
  HeapManager m;
  initManager(m);
  // 64 KB exact is eligible; 64 KB + 1 byte is not.
  const auto eligibleAtThreshold =
      m.classifyTexture(kHeapEligibilityFootprintBytes, Pool::Default, 0u);
  check(eligibleAtThreshold.has_value(),
        "classifyTexture: footprint at threshold should be eligible");
  check(*eligibleAtThreshold == HeapFamily::PrivateTexture,
        "classifyTexture: DEFAULT pool maps to PrivateTexture family");

  const auto rejectedOverThreshold =
      m.classifyTexture(kHeapEligibilityFootprintBytes + 1u, Pool::Default, 0u);
  check(!rejectedOverThreshold.has_value(),
        "classifyTexture: footprint over threshold must be rejected");

  const auto bufBelow = m.classifyBuffer(2048u, Pool::Default, 0u);
  check(bufBelow.has_value() && *bufBelow == HeapFamily::SharedBuffer,
        "classifyBuffer: small static DEFAULT buffer maps to SharedBuffer family");

  const auto bufManagedSmall = m.classifyBuffer(2048u, Pool::Managed, 0u);
  check(bufManagedSmall.has_value() && *bufManagedSmall == HeapFamily::SharedBuffer,
        "classifyBuffer: small static MANAGED buffer (<= 16 KiB) on UMA maps to SharedBuffer");

  const auto bufManagedAtCap = m.classifyBuffer(kManagedHeapBufferMaxBytes, Pool::Managed, 0u);
  check(bufManagedAtCap.has_value() && *bufManagedAtCap == HeapFamily::SharedBuffer,
        "classifyBuffer: 16 KiB static MANAGED buffer on UMA maps to SharedBuffer");

  const auto bufManagedOverCap =
      m.classifyBuffer(kManagedHeapBufferMaxBytes + 1u, Pool::Managed, 0u);
  check(!bufManagedOverCap.has_value(),
        "classifyBuffer: MANAGED buffer over 16 KiB stays on direct page-aligned UMA");

  const auto bufManagedDyn = m.classifyBuffer(2048u, Pool::Managed, UsageDynamic);
  check(!bufManagedDyn.has_value(), "classifyBuffer: dynamic MANAGED buffer must stay off heaps");

  const auto bufRejected = m.classifyBuffer(kHeapEligibilityFootprintBytes + 1u, Pool::Default, 0u);
  check(!bufRejected.has_value(), "classifyBuffer: footprint over threshold must be rejected");
}

void testClassifyRejectsRenderTargetAndDepthStencil() {
  using namespace dxmt9::resources;
  using namespace dxmt9::core;
  HeapManager m;
  initManager(m);
  const auto rt = m.classifyTexture(1024u, Pool::Default, UsageRenderTarget);
  check(!rt.has_value(), "classifyTexture: UsageRenderTarget must always allocate direct");

  const auto ds = m.classifyTexture(1024u, Pool::Default, UsageDepthStencil);
  check(!ds.has_value(), "classifyTexture: UsageDepthStencil must always allocate direct");

  const auto dynTex = m.classifyTexture(1024u, Pool::Default, UsageDynamic);
  check(!dynTex.has_value(),
        "classifyTexture: UsageDynamic (Shared storage) must never land in PrivateTexture heap");

  const auto plainTex = m.classifyTexture(1024u, Pool::Default, UsageTexture);
  check(plainTex.has_value() && *plainTex == HeapFamily::PrivateTexture,
        "classifyTexture: UsageTexture on DEFAULT maps to PrivateTexture family");

  const auto dynBuf = m.classifyBuffer(1024u, Pool::Default, UsageDynamic);
  check(!dynBuf.has_value(),
        "classifyBuffer: UsageDynamic (rename ring) must always allocate direct");
}

void testClassifyManagedTargetsSharedHeap() {
  using namespace dxmt9::resources;
  using namespace dxmt9::core;

  HeapManager unified;
  initManager(unified);
  const auto unifiedManaged = unified.classifyTexture(1024u, Pool::Managed, 0u);
  check(unifiedManaged.has_value() && *unifiedManaged == HeapFamily::SharedTextureUm,
        "classifyTexture: MANAGED on Metal 4 targets SharedTextureUm");
}

void testClassifyRejectsSystemMemAndScratchPools() {
  using namespace dxmt9::resources;
  using namespace dxmt9::core;
  HeapManager m;
  initManager(m);
  check(!m.classifyTexture(512u, Pool::SystemMem, 0u).has_value(),
        "classifyTexture: SystemMem pool never allocates a Metal texture");
  check(!m.classifyTexture(512u, Pool::Scratch, 0u).has_value(),
        "classifyTexture: Scratch pool never allocates a Metal texture");
  check(!m.classifyBuffer(512u, Pool::SystemMem, 0u).has_value(),
        "classifyBuffer: SystemMem pool stays on the shadow path");
  check(!m.classifyBuffer(512u, Pool::Scratch, 0u).has_value(),
        "classifyBuffer: Scratch pool stays on the shadow path");
}

void testUninitializedManagerNeverEligible() {
  using namespace dxmt9::resources;
  using namespace dxmt9::core;
  HeapManager m;  // not init'd
  check(!m.classifyTexture(1024u, Pool::Default, 0u).has_value(),
        "uninitialized HeapManager rejects all classify requests");
  check(!m.classifyBuffer(1024u, Pool::Default, 0u).has_value(),
        "uninitialized HeapManager rejects all buffer requests too");
  check(m.totalInstanceCount() == 0u, "uninitialized HeapManager reports zero instances");
  // retireFreedHeaps is a no-op on an empty manager.
  check(m.retireFreedHeaps(/*completedSeqId=*/123u) == 0u,
        "retireFreedHeaps on empty HeapManager retires nothing");
  // retain/release with a stale (unknown) handle must not crash.
  m.retainHeapMember(/*heapHandle=*/0xdeadbeefu, /*seqId=*/1u);
  m.releaseHeapMember(/*heapHandle=*/0xdeadbeefu, /*seqId=*/2u);
}

void testInitializedManagerStartsEmpty() {
  using namespace dxmt9::resources;
  HeapManager m;
  initManager(m);
  check(m.totalInstanceCount() == 0u,
        "freshly initialized HeapManager has no heaps until first alloc");
  check(m.instanceCount(HeapFamily::PrivateTexture) == 0u, "PrivateTexture family starts empty");
  check(m.instanceCount(HeapFamily::SharedTextureUm) == 0u, "SharedTextureUm family starts empty");
  check(m.instanceCount(HeapFamily::SharedBuffer) == 0u, "SharedBuffer family starts empty");
  m.purgeAll();  // teardown safe before any alloc
  check(m.totalInstanceCount() == 0u, "purgeAll on empty manager keeps the count at zero");
}

void testEligibilityThresholdConstants() {
  using namespace dxmt9::resources;
  // R-BACK-14.2 — the threshold default is the documented 64 KB.
  check(kHeapEligibilityFootprintBytes == 64u * 1024u,
        "kHeapEligibilityFootprintBytes default must match R-BACK-14.2 (64 KB)");
  // R-BACK-5.10 — geometric growth bounds.
  check(kHeapInitialBytes == 4ull * 1024ull * 1024ull, "kHeapInitialBytes default must be 4 MB");
  check(kHeapMaxBytesPerFamily == 256ull * 1024ull * 1024ull,
        "kHeapMaxBytesPerFamily default must be 256 MB");
  check(kHeapMaxBytesPerFamily > kHeapInitialBytes,
        "max-per-family must exceed initial size for geometric growth");
  check(kManagedHeapBufferMaxBytes == 16u * 1024u, "kManagedHeapBufferMaxBytes must be 16 KiB");
}

void testRetireGateStartsMaxAndSkipsLock() {
  using namespace dxmt9::resources;
  HeapManager m;
  initManager(m);
  check(m.earliestEmptyHeapSeqForTest() == std::numeric_limits<u64>::max(),
        "empty HeapManager retire gate must start at UINT64_MAX");
  check(m.retireFreedHeaps(0u) == 0u, "fast-path retireFreedHeaps returns 0 when gate is MAX");
  check(m.retireFreedHeaps(1000000u) == 0u,
        "fast-path retireFreedHeaps returns 0 for any seq when no empty heap exists");
}

void testClassifyRejectsSharedTextureAndResourcePolicyLockstep() {
  using namespace dxmt9::resources;
  using namespace dxmt9::core;
  using dxmt9::d3d9::generated::canReleaseManagedCpuMirror;
  using dxmt9::d3d9::generated::d3d9BufferMayHaveVersionedBacking;
  using dxmt9::pipeline::generated::coreBufferHasVersionedBacking;
  using dxmt9::pipeline::generated::heapStorageModeCompatible;

  HeapManager m;
  initManager(m);
  check(!m.classifyTexture(1024u, Pool::Default, 0u, /*isShared=*/true).has_value(),
        "classifyTexture: shared textures must never allocate from an MTLHeap");
  check(m.classifyTexture(1024u, Pool::Default, 0u, /*isShared=*/false).has_value(),
        "classifyTexture: non-shared small Default texture remains heap eligible");

  check(heapStorageModeCompatible(0u, 0u), "matching Shared storage modes are compatible");
  check(heapStorageModeCompatible(2u, 2u), "matching Private storage modes are compatible");
  check(!heapStorageModeCompatible(0u, 2u), "mismatched storage modes must be rejected");

  // Lockstep between raw D3D9 buffer flags and translated core buffer flags.
  for (u32 rawPool : {0u, 1u, 2u, 3u}) {
    for (u32 rawUsage : {0u, 0x8u, 0x200u, 0x208u}) {
      u32 coreUsage = 0u;
      if ((rawUsage & 0x200u) != 0u) coreUsage |= UsageDynamic;
      if ((rawUsage & 0x8u) != 0u) coreUsage |= UsageWriteOnly;
      check(coreBufferHasVersionedBacking(rawPool, coreUsage) ==
                d3d9BufferMayHaveVersionedBacking(rawPool, rawUsage),
            "core and raw buffer versioned-backing predicates must agree");
    }
  }

  check(canReleaseManagedCpuMirror(true, true, false, true, false, 1u, false, 16384u),
        "eligible write-once 16 KiB managed mirror may release");
  check(!canReleaseManagedCpuMirror(true, true, false, true, false, 2u, false, 16384u),
        "repeatedly locked managed mirror must stay resident");
  check(!canReleaseManagedCpuMirror(true, true, false, true, false, 1u, false, 16383u),
        "managed mirror below 16 KiB must stay resident");
  check(!canReleaseManagedCpuMirror(true, true, true, true, false, 1u, false, 32768u),
        "shared managed mirror must stay resident");
  check(!canReleaseManagedCpuMirror(true, true, false, true, false, 1u, true, 32768u),
        "Low4GB-promoted managed mirror must stay resident");
}

}  // namespace

int main() {
  try {
    testEligibilityThresholdConstants();
    testUninitializedManagerNeverEligible();
    testInitializedManagerStartsEmpty();
    testClassifyRejectsTooLargeFootprint();
    testClassifyRejectsRenderTargetAndDepthStencil();
    testClassifyManagedTargetsSharedHeap();
    testClassifyRejectsSystemMemAndScratchPools();
    testRetireGateStartsMaxAndSkipsLock();
    testClassifyRejectsSharedTextureAndResourcePolicyLockstep();
  } catch (const TestFailure& e) {
    std::cerr << "heap_pooling_spec failed: " << e.what() << '\n';
    return EXIT_FAILURE;
  } catch (const std::exception& e) {
    std::cerr << "heap_pooling_spec unexpected exception: " << e.what() << '\n';
    return EXIT_FAILURE;
  }
  std::cout << "heap_pooling_spec passed\n";
  return EXIT_SUCCESS;
}
