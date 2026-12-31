// Differential property test comparing all five production C++ ring families
// step-by-step against the formally proven Lean 4 oracle (`dxmt9-ring-lean-oracle`).
// Requirements: R-VERIF-10.3 through R-VERIF-10.8.

#include "d3d9_shared_command_ring_policy.hpp"
#include "d3d9_shared_upload_ring.hpp"
#include "d3d9_uma_const_ring.hpp"
#include "dxmt9/core.hpp"
#include "dxmt9/device_c.h"
#include "metal/abi/dxmt9_bump_ring_policy.hpp"
#include "metal/abi/dxmt9_deferred_cb_policy.hpp"
#include "metal/hal/dxmt9_command_queue.hpp"
#include "metal/runtime/dxmt9_device.hpp"
#include "pe/recorder/d3d9_pe_command_prefix.hpp"
#include "provider/wire/device_c_common.hpp"
#include "provider/ingress/device_c_direct_wire_ingress.hpp"
#include "resources/policy/dxmt9_buffer_rename_ring.hpp"
#include "resources/policy/dxmt9_managed_mutation_lease.hpp"
#include "wire/device_c_chunk_schema.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace dxmt9::d3d9;
using namespace dxmt9::direct_wire;
using namespace dxmt9::resources;

[[noreturn]] void failMsg(const char* expr, int line, const std::string& detail) noexcept {
  std::fprintf(stderr, "ring_lean_differential_prop_spec failed at line %d: %s (%s)\n", line, expr,
               detail.c_str());
  std::abort();
}

#define CHECK(expr)                                 \
  do {                                              \
    if (!(expr)) {                                  \
      failMsg(#expr, __LINE__, "assertion failed"); \
    }                                               \
  } while (0)

#define CHECK_EQ(lhs, rhs)                             \
  do {                                                 \
    const auto lhsVal_ = (lhs);                        \
    const auto rhsVal_ = (rhs);                        \
    if (!(lhsVal_ == rhsVal_)) {                       \
      std::ostringstream oss_;                         \
      oss_ << "lhs=" << lhsVal_ << " rhs=" << rhsVal_; \
      failMsg(#lhs " == " #rhs, __LINE__, oss_.str()); \
    }                                                  \
  } while (0)

class LeanOracleClient {
public:
  LeanOracleClient() = default;
  ~LeanOracleClient() { close(); }

  LeanOracleClient(const LeanOracleClient&) = delete;
  LeanOracleClient& operator=(const LeanOracleClient&) = delete;

  bool start(const std::string& path) {
    if (::access(path.c_str(), X_OK) != 0) {
      return false;
    }
    int toChild[2]{-1, -1};
    int fromChild[2]{-1, -1};
    if (::pipe(toChild) != 0) return false;
    if (::pipe(fromChild) != 0) {
      ::close(toChild[0]);
      ::close(toChild[1]);
      return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(toChild[0]);
      ::close(toChild[1]);
      ::close(fromChild[0]);
      ::close(fromChild[1]);
      return false;
    }
    if (pid == 0) {
      ::dup2(toChild[0], STDIN_FILENO);
      ::dup2(fromChild[1], STDOUT_FILENO);
      ::close(toChild[0]);
      ::close(toChild[1]);
      ::close(fromChild[0]);
      ::close(fromChild[1]);
      std::vector<char> argv0(path.begin(), path.end());
      argv0.push_back('\0');
      char* argv[] = {argv0.data(), nullptr};
      ::execv(path.c_str(), argv);
      ::_exit(127);
    }
    ::close(toChild[0]);
    ::close(fromChild[1]);
    pid_ = pid;
    writeFp_ = ::fdopen(toChild[1], "w");
    readFp_ = ::fdopen(fromChild[0], "r");
    if (!writeFp_ || !readFp_) {
      if (!writeFp_) ::close(toChild[1]);
      if (!readFp_) ::close(fromChild[0]);
      close();
      return false;
    }
    return query("ping") == "pong";
  }

  std::string query(const std::string& line) {
    CHECK(writeFp_ != nullptr && readFp_ != nullptr);
    const int wr = std::fprintf(writeFp_, "%s\n", line.c_str());
    CHECK(wr >= 0);
    CHECK(std::fflush(writeFp_) == 0);
    std::string out;
    char buf[1024];
    while (std::fgets(buf, sizeof(buf), readFp_) != nullptr) {
      out.append(buf);
      if (!out.empty() && out.back() == '\n') {
        out.pop_back();
        break;
      }
    }
    if (!out.empty() && out.back() == '\r') out.pop_back();
    ++queryCount_;
    return out;
  }

  void close() {
    if (writeFp_) {
      std::fprintf(writeFp_, "quit\n");
      std::fflush(writeFp_);
      std::fclose(writeFp_);
      writeFp_ = nullptr;
    }
    if (readFp_) {
      std::fclose(readFp_);
      readFp_ = nullptr;
    }
    if (pid_ > 0) {
      int status = 0;
      (void)::waitpid(pid_, &status, 0);
      pid_ = -1;
    }
  }

  std::uint64_t queryCount() const noexcept { return queryCount_; }

private:
  pid_t pid_ = -1;
  std::FILE* writeFp_ = nullptr;
  std::FILE* readFp_ = nullptr;
  std::uint64_t queryCount_ = 0u;
};

std::string bool01(bool b) {
  return b ? "1" : "0";
}

// ---------------------------------------------------------------------------
// 1. Shared Command Ring (R-VERIF-10.3)
//    Drives real production D9CSharedCommandRingStorage,
//    ingestPendingSharedCommandSlots, DirectEncodeQueue, and
//    advanceWaterlineAndRetire step-by-step against Dxmt9Rings.CommandRing.
// ---------------------------------------------------------------------------
class CpuDirectRingDevice final : public dxmt9::Device {
public:
  CpuDirectRingDevice() : queue_(limits_) {}
  dxmt9::CommandQueue& queue() override { return queue_; }
  dxmt9::direct_wire::DirectEncodeQueue* directEncodeQueue() noexcept override {
    return &queue_.directEncodeQueue();
  }
  const dxmt9::core::BackendLimits& limits() const override { return limits_; }

private:
  dxmt9::core::BackendLimits limits_{};
  dxmt9::CommandQueue queue_;
};

std::vector<std::byte> makeValidClearWireChunk() {
  const D9CCommandChunkWireClear clear{1u, 0xff112233u, 1.0f,
                                       0u, 0u,          sizeof(D9CCommandChunkWireClear)};
  const D9CCommandChunkWireRecordHeader rec{
      D9C_COMMAND_RECORD_CLEAR, 0u, 0u, sizeof(clear), 0u, 0u, 0u, 0u};
  const D9CCommandChunkWireHeader hdr{D9C_COMMAND_CHUNK_VERSION,
                                      sizeof(D9CCommandChunkWireHeader),
                                      sizeof(D9CCommandChunkWireRecordHeader),
                                      sizeof(D9CCommandChunkWireHandleEntry),
                                      sizeof(D9CCommandChunkWireHeader),
                                      1u,
                                      sizeof(D9CCommandChunkWireHeader) + sizeof(rec),
                                      0u,
                                      sizeof(D9CCommandChunkWireHeader) + sizeof(rec),
                                      sizeof(clear),
                                      0u,
                                      0u};
  std::vector<std::byte> blob(hdr.payloadArenaOffset + hdr.payloadArenaSize);
  std::memcpy(blob.data(), &hdr, sizeof(hdr));
  std::memcpy(blob.data() + hdr.recordTableOffset, &rec, sizeof(rec));
  std::memcpy(blob.data() + hdr.payloadArenaOffset, &clear, sizeof(clear));
  return blob;
}

std::vector<std::byte> makeMalformedWireChunk() {
  auto blob = makeValidClearWireChunk();
  std::uint32_t badVersion = 999u;
  std::memcpy(blob.data(), &badVersion, sizeof(badVersion));
  return blob;
}

void testSharedCommandRingDifferential(LeanOracleClient& oracle) {
  constexpr std::uint32_t kSlotCapacity = 4096u;
  const auto validBlob = makeValidClearWireChunk();
  const auto malformedBlob = makeMalformedWireChunk();
  std::mt19937_64 rng(0xC0DE1003ULL);
  const std::array<std::uint32_t, 4> slotCounts = {2u, 4u, 8u, D9C_SHARED_COMMAND_RING_SLOTS};

  for (const std::uint32_t sc : slotCounts) {
    auto upper = std::make_shared<CpuDirectRingDevice>();
    auto& queue = upper->queue().directEncodeQueue();
    dxmt9::core::AdapterInfo adapter{};
    dxmt9::core::BackendLimits limits{};
    dxmt9::core::PresentParameters pp{};
    pp.backBufferWidth = 4u;
    pp.backBufferHeight = 4u;
    pp.backBufferFormat = dxmt9::core::Format::A8R8G8B8;
    pp.backBufferCount = 1u;
    pp.windowed = true;
    auto coreDev = std::make_shared<dxmt9::core::Device>(adapter, limits, pp, 0u, upper, false);

    D9CDevice device(coreDev);
    device.directWireEnabled = true;

    D9CSharedCommandRingHeader hdr{};
    hdr.slotCount = sc;
    hdr.slotCapacity = kSlotCapacity;
    std::vector<std::uint8_t> arena(static_cast<std::size_t>(sc) * kSlotCapacity);
    auto ringStorage = std::make_shared<D9CSharedCommandRingStorage>();
    ringStorage->header = &hdr;
    ringStorage->data = arena.data();
    ringStorage->slotCount = sc;
    ringStorage->slotCapacity = kSlotCapacity;
    device.sharedCommandRing = ringStorage;

    queue.setSharedCommandIngestCallback(&dxmt9::d3d9::ingestSharedCommandRingFromWorker, &device,
                                         &hdr);

    const auto formatLocal = [&](const char* tag) {
      std::ostringstream oss;
      oss << tag << " " << __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE) << " "
          << __atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE) << " "
          << __atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE) << " "
          << __atomic_load_n(&hdr.requestedFlushProducerSeq, __ATOMIC_ACQUIRE) << " "
          << queue.acknowledgedSharedFlushSeqFast() << " "
          << (__atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE) != 0u ? 1 : 0);
      return oss.str();
    };

    CHECK_EQ(oracle.query("cmd_init " + std::to_string(sc)), formatLocal("ok"));

    std::size_t inFlightQueueItems = 0u;
    constexpr std::size_t kQueueItemCap = DirectEncodeQueue::kDefaultMaxItems;

    for (int step = 0; step < 180; ++step) {
      const std::uint32_t op = static_cast<std::uint32_t>(rng() % 100u);
      if (op < 35u) {
        // PE publish into real shared ring slot + header (uses shared
        // canPublishSharedCommandSlot predicate without GPU-retirement gate; F3).
        bool ok = false;
        const std::uint64_t prod = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
        const std::uint32_t failStop = __atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE);
        if (hdr.slotCount >= 2u) {
          const std::uint32_t idx = static_cast<std::uint32_t>(prod % hdr.slotCount);
          auto& meta = hdr.slots[idx];
          const std::uint32_t slotState = __atomic_load_n(&meta.state, __ATOMIC_ACQUIRE);
          if (dxmt9::d3d9::canPublishSharedCommandSlot(failStop, hdr.slotCount, slotState)) {
            std::memcpy(ringStorage->data + static_cast<std::size_t>(idx) * kSlotCapacity,
                        validBlob.data(), validBlob.size());
            const std::uint64_t nextSeq = prod + 1u;
            meta.byteSize = static_cast<std::uint32_t>(validBlob.size());
            meta.recordCount = 1u;
            meta.handleCount = 0u;
            meta.seqToken = nextSeq;
            meta.flags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY;
            meta.producerIdentity = {};
            __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&hdr.producerSeq, nextSeq, __ATOMIC_SEQ_CST);
            ok = true;
          }
        }
        CHECK_EQ(oracle.query("cmd_pub"), formatLocal(ok ? "ok" : "err"));
      } else if (op < 65u) {
        // Real unix ingest via ingestPendingSharedCommandSlots
        const std::uint64_t cons = __atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE);
        const std::uint64_t prod = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
        const bool failed = __atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE) != 0u;
        if (failed || cons >= prod) {
          std::size_t ingested = 99u;
          const auto hr =
              dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested);
          CHECK_EQ(ingested, 0u);
          if (failed) CHECK_EQ(hr, dxmt9::core::D3DERR_DEVICELOST);
          CHECK_EQ(oracle.query("cmd_adopt"), formatLocal("err"));
        } else {
          const std::size_t pending = static_cast<std::size_t>(prod - cons);
          if (pending <= (kQueueItemCap - inFlightQueueItems)) {
            std::size_t ingested = 0u;
            const auto hr =
                dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested);
            CHECK_EQ(hr, dxmt9::core::D3D_OK);
            CHECK_EQ(ingested, pending);
            inFlightQueueItems += ingested;
            for (std::size_t k = 0u; k < ingested; ++k) {
              const std::uint32_t sIdx = static_cast<std::uint32_t>((cons + k) % hdr.slotCount);
              CHECK_EQ(__atomic_load_n(&hdr.slots[sIdx].state, __ATOMIC_ACQUIRE), 0u);
              const std::string reply = oracle.query("cmd_adopt");
              if (k + 1u == ingested) {
                CHECK_EQ(reply, formatLocal("ok"));
              } else {
                CHECK(reply.rfind("ok ", 0) == 0);
              }
            }
          }
        }
      } else if (op < 88u) {
        // Real worker dequeue + splitForCompletion + markItemEncoded + advanceWaterlineAndRetire
        const bool failed = __atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE) != 0u;
        DirectQueueItem item;
        if (failed) {
          // DirectEncodeQueue fails closed once enterFailStop() has fired.
          CHECK(!queue.dequeueNext(item, false));
        } else if (!queue.dequeueNext(item, false)) {
          CHECK_EQ(__atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE),
                   __atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE));
          CHECK_EQ(oracle.query("cmd_finish"), formatLocal("err"));
        } else {
          auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload);
          CHECK(chunk != nullptr);
          const std::uint64_t expectedProdSeq =
              __atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE) + 1u;
          CHECK_EQ(chunk->producerSeq, expectedProdSeq);
          DirectWireCompletionRecord rec;
          CHECK(chunk->splitForCompletion(rec));
          const std::uint64_t seqId = rec.chunkSeqId;
          CHECK(queue.recordPendingCompletion(std::move(rec)));
          CHECK(queue.markItemEncoded(item.fifoOrdinal));
          CHECK(queue.advanceWaterlineAndRetire(seqId, 0u));
          CHECK(inFlightQueueItems > 0u);
          --inFlightQueueItems;
          CHECK_EQ(oracle.query("cmd_finish"), formatLocal("ok"));
        }
      } else if (op < 90u) {
        // PE full flush request
        if (__atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE) == 0u) {
          const std::uint64_t target = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
          std::uint64_t prev = __atomic_load_n(&hdr.requestedFlushProducerSeq, __ATOMIC_RELAXED);
          while (target > prev) {
            if (__atomic_compare_exchange_n(&hdr.requestedFlushProducerSeq, &prev, target, false,
                                            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
              break;
            }
          }
        }
        CHECK_EQ(oracle.query("cmd_flush"), formatLocal("ok"));
      } else if (op < 93u) {
        // PE partial flush request (uniform 0..prod)
        const std::uint64_t prod = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
        const std::uint64_t target = static_cast<std::uint64_t>(rng() % (prod + 1u));
        if (__atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE) == 0u) {
          const std::uint64_t clamped = std::min(target, prod);
          std::uint64_t prev = __atomic_load_n(&hdr.requestedFlushProducerSeq, __ATOMIC_RELAXED);
          while (clamped > prev) {
            if (__atomic_compare_exchange_n(&hdr.requestedFlushProducerSeq, &prev, clamped, false,
                                            __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
              break;
            }
          }
        }
        CHECK_EQ(oracle.query("cmd_flush_to " + std::to_string(target)), formatLocal("ok"));
      } else if (op < 98u) {
        // Real worker flush ack
        queue.syncSharedFlushRequestNow();
        CHECK_EQ(oracle.query("cmd_ack"), formatLocal("ok"));
      } else {
        // Fail-stop (only in last 30 steps so we exercise healthy traffic deeply)
        if (step >= 150) {
          queue.enterFailStop();
          __atomic_store_n(&hdr.failStop, 1u, __ATOMIC_RELEASE);
          std::size_t ingested = 99u;
          CHECK_EQ(dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested),
                   dxmt9::core::D3DERR_DEVICELOST);
          CHECK_EQ(ingested, 0u);
          CHECK_EQ(oracle.query("cmd_fail"), formatLocal("ok"));
        }
      }
    }

    queue.clearSharedCommandIngestCallback();
    queue.requestShutdown();
  }

  // Deterministic F3 regression: 2-slot ring reuses slots freed by ingest BEFORE GPU retirement.
  {
    auto upper = std::make_shared<CpuDirectRingDevice>();
    auto& queue = upper->queue().directEncodeQueue();
    dxmt9::core::AdapterInfo adapter{};
    dxmt9::core::BackendLimits limits{};
    dxmt9::core::PresentParameters pp{};
    pp.backBufferWidth = 4u;
    pp.backBufferHeight = 4u;
    pp.backBufferFormat = dxmt9::core::Format::A8R8G8B8;
    pp.backBufferCount = 1u;
    pp.windowed = true;
    auto coreDev = std::make_shared<dxmt9::core::Device>(adapter, limits, pp, 0u, upper, false);

    D9CDevice device(coreDev);
    device.directWireEnabled = true;

    D9CSharedCommandRingHeader hdr{};
    hdr.slotCount = 2u;
    hdr.slotCapacity = kSlotCapacity;
    std::vector<std::uint8_t> arena(2u * kSlotCapacity);
    auto ringStorage = std::make_shared<D9CSharedCommandRingStorage>();
    ringStorage->header = &hdr;
    ringStorage->data = arena.data();
    ringStorage->slotCount = 2u;
    ringStorage->slotCapacity = kSlotCapacity;
    device.sharedCommandRing = ringStorage;
    queue.setSharedCommandIngestCallback(&dxmt9::d3d9::ingestSharedCommandRingFromWorker, &device,
                                         &hdr);

    const auto formatLocal = [&](const char* tag) {
      std::ostringstream oss;
      oss << tag << " " << __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE) << " "
          << __atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE) << " "
          << __atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE) << " "
          << __atomic_load_n(&hdr.requestedFlushProducerSeq, __ATOMIC_ACQUIRE) << " "
          << queue.acknowledgedSharedFlushSeqFast() << " "
          << (__atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE) != 0u ? 1 : 0);
      return oss.str();
    };
    const auto tryPub = [&]() {
      const std::uint64_t prod = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
      const std::uint32_t idx = static_cast<std::uint32_t>(prod % hdr.slotCount);
      auto& meta = hdr.slots[idx];
      if (!dxmt9::d3d9::canPublishSharedCommandSlot(
              __atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE), hdr.slotCount,
              __atomic_load_n(&meta.state, __ATOMIC_ACQUIRE))) {
        return false;
      }
      std::memcpy(ringStorage->data + static_cast<std::size_t>(idx) * kSlotCapacity,
                  validBlob.data(), validBlob.size());
      const std::uint64_t nextSeq = prod + 1u;
      meta.byteSize = static_cast<std::uint32_t>(validBlob.size());
      meta.recordCount = 1u;
      meta.handleCount = 0u;
      meta.seqToken = nextSeq;
      meta.flags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY;
      meta.producerIdentity = {};
      __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
      __atomic_store_n(&hdr.producerSeq, nextSeq, __ATOMIC_SEQ_CST);
      return true;
    };

    CHECK_EQ(oracle.query("cmd_init 2"), formatLocal("ok"));
    CHECK(tryPub());
    CHECK_EQ(oracle.query("cmd_pub"), formatLocal("ok"));
    CHECK(tryPub());
    CHECK_EQ(oracle.query("cmd_pub"), formatLocal("ok"));
    CHECK(!tryPub());
    CHECK_EQ(oracle.query("cmd_pub"), formatLocal("err"));
    std::size_t ingested = 0u;
    CHECK_EQ(dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested),
             dxmt9::core::D3D_OK);
    CHECK_EQ(ingested, 2u);
    CHECK(oracle.query("cmd_adopt").rfind("ok ", 0) == 0);
    CHECK_EQ(oracle.query("cmd_adopt"), formatLocal("ok"));
    // Both ring slots are now Free while completedProducerSeq is still 0: 3rd publish MUST succeed!
    CHECK_EQ(__atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE), 0u);
    CHECK(tryPub());
    CHECK_EQ(oracle.query("cmd_pub"), formatLocal("ok"));
    CHECK_EQ(__atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE), 3u);
    CHECK_EQ(__atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE), 2u);
    CHECK_EQ(__atomic_load_n(&hdr.completedProducerSeq, __ATOMIC_ACQUIRE), 0u);
    CHECK_EQ(dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested),
             dxmt9::core::D3D_OK);
    CHECK_EQ(ingested, 1u);
    CHECK_EQ(oracle.query("cmd_adopt"), formatLocal("ok"));
    for (int k = 0; k < 3; ++k) {
      DirectQueueItem item;
      CHECK(queue.dequeueNext(item, false));
      auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload);
      CHECK(chunk != nullptr);
      CHECK_EQ(chunk->producerSeq, static_cast<std::uint64_t>(k + 1));
      DirectWireCompletionRecord rec;
      CHECK(chunk->splitForCompletion(rec));
      const std::uint64_t seqId = rec.chunkSeqId;
      CHECK(queue.recordPendingCompletion(std::move(rec)));
      CHECK(queue.markItemEncoded(item.fifoOrdinal));
      CHECK(queue.advanceWaterlineAndRetire(seqId, 0u));
      CHECK_EQ(oracle.query("cmd_finish"), formatLocal("ok"));
    }
    queue.clearSharedCommandIngestCallback();
    queue.requestShutdown();
  }

  // Dedicated real malformed-chunk fail-stop subtest against ingestPendingSharedCommandSlots.
  {
    auto upper = std::make_shared<CpuDirectRingDevice>();
    auto& queue = upper->queue().directEncodeQueue();
    dxmt9::core::AdapterInfo adapter{};
    dxmt9::core::BackendLimits limits{};
    dxmt9::core::PresentParameters pp{};
    pp.backBufferWidth = 4u;
    pp.backBufferHeight = 4u;
    pp.backBufferFormat = dxmt9::core::Format::A8R8G8B8;
    pp.backBufferCount = 1u;
    pp.windowed = true;
    auto coreDev = std::make_shared<dxmt9::core::Device>(adapter, limits, pp, 0u, upper, false);

    D9CDevice device(coreDev);
    device.directWireEnabled = true;

    D9CSharedCommandRingHeader hdr{};
    hdr.slotCount = 4u;
    hdr.slotCapacity = kSlotCapacity;
    std::vector<std::uint8_t> arena(4u * kSlotCapacity);
    auto ringStorage = std::make_shared<D9CSharedCommandRingStorage>();
    ringStorage->header = &hdr;
    ringStorage->data = arena.data();
    ringStorage->slotCount = 4u;
    ringStorage->slotCapacity = kSlotCapacity;
    device.sharedCommandRing = ringStorage;
    queue.setSharedCommandIngestCallback(&dxmt9::d3d9::ingestSharedCommandRingFromWorker, &device,
                                         &hdr);

    std::memcpy(ringStorage->data, malformedBlob.data(), malformedBlob.size());
    hdr.slots[0].byteSize = static_cast<std::uint32_t>(malformedBlob.size());
    hdr.slots[0].recordCount = 1u;
    hdr.slots[0].handleCount = 0u;
    hdr.slots[0].seqToken = 1u;
    hdr.slots[0].flags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY;
    __atomic_store_n(&hdr.slots[0].state, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&hdr.producerSeq, 1u, __ATOMIC_SEQ_CST);

    std::size_t ingested = 99u;
    const auto hr =
        dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested);
    CHECK_EQ(hr, dxmt9::core::D3DERR_INVALIDCALL);
    CHECK_EQ(ingested, 0u);
    CHECK_EQ(__atomic_load_n(&hdr.failStop, __ATOMIC_ACQUIRE), 1u);
    CHECK_EQ(__atomic_load_n(&hdr.consumerSeq, __ATOMIC_ACQUIRE), 0u);
    CHECK(queue.isStoppedOrFailStopped());
    CHECK_EQ(dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested),
             dxmt9::core::D3DERR_DEVICELOST);

    queue.clearSharedCommandIngestCallback();
    queue.requestShutdown();
  }
}

// ---------------------------------------------------------------------------
// 2. Shared Upload Ring (R-VERIF-10.4)
//    Exercises SharedUploadRingAllocator & SharedUploadRingConsumerTracker.
// ---------------------------------------------------------------------------
void testSharedUploadRingDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0xC0DE1004ULL);

  // Boundary invalid/valid capacities and sizes
  const std::array<std::uint32_t, 6> caps = {0u, 32768u, 65536u, 98304u, 131072u, 262144u};
  for (std::uint32_t cap : caps) {
    const std::array<std::uint32_t, 5> sizes = {0u, 1u, 4096u, cap, cap + 1u};
    for (std::uint32_t sz : sizes) {
      SharedUploadRingAllocator alloc{};
      alloc.capacity = cap;
      alloc.writeCursor = (cap > 0u) ? (cap - 1024u) : 0u;
      alloc.cachedConsumer = 0u;
      const std::uint64_t cons = (alloc.writeCursor >= 2048u) ? (alloc.writeCursor - 2048u) : 0u;

      const std::string cmd = "upl_alloc " + std::to_string(alloc.writeCursor) + " " +
                              std::to_string(alloc.cachedConsumer) + " " +
                              std::to_string(alloc.capacity) + " " + std::to_string(sz) + " " +
                              std::to_string(cons);
      const auto res = alloc.tryAllocate(sz, cons);
      const std::string local =
          bool01(res.ok) + " " + std::to_string(res.cursor) + " " + std::to_string(res.physOffset) +
          " " + std::to_string(alloc.writeCursor) + " " + std::to_string(alloc.cachedConsumer);
      CHECK_EQ(oracle.query(cmd), local);
    }
  }

  // Stateful randomized allocator + consumer tracker differential stream
  SharedUploadRingAllocator alloc{};
  alloc.capacity = 65536u;
  SharedUploadRingConsumerTracker tracker{};
  D9CSharedUploadRingHeader hdr{};
  std::uint64_t trkNoted = 0u;
  std::uint64_t trkPending = 0u;
  std::uint64_t trkDone = 0u;
  std::uint64_t trkPub = 0u;
  std::vector<std::uint64_t> deferredQueue;
  std::vector<std::uint64_t> nonDeferredQueue;

  for (int step = 0; step < 300; ++step) {
    const std::uint32_t action = static_cast<std::uint32_t>(rng() % 100u);
    if (action < 55u) {
      const std::uint32_t sz = static_cast<std::uint32_t>(1u + (rng() % 24576u));
      const std::uint64_t liveConsumer = hdr.consumerCursor;
      const std::string cmd = "upl_alloc_cached " + std::to_string(alloc.writeCursor) + " " +
                              std::to_string(alloc.cachedConsumer) + " " +
                              std::to_string(alloc.capacity) + " " + std::to_string(sz) + " " +
                              std::to_string(liveConsumer);
      const auto res = alloc.tryAllocateCached(sz, [&]() noexcept { return liveConsumer; });
      const std::string local =
          bool01(res.ok) + " " + std::to_string(res.cursor) + " " + std::to_string(res.physOffset) +
          " " + std::to_string(alloc.writeCursor) + " " + std::to_string(alloc.cachedConsumer);
      CHECK_EQ(oracle.query(cmd), local);
      if (res.ok) {
        if ((rng() & 1u) != 0u) {
          // Deferred upload
          const std::string tcmd = "trk_note " + std::to_string(trkNoted) + " " +
                                   std::to_string(trkPending) + " " + std::to_string(trkDone) +
                                   " " + std::to_string(trkPub) + " " +
                                   std::to_string(res.nextCursor);
          tracker.noteDeferredUpload(res.nextCursor);
          const std::string tres = oracle.query(tcmd);
          std::istringstream iss(tres);
          CHECK(static_cast<bool>(iss >> trkNoted >> trkPending >> trkDone >> trkPub));
          CHECK_EQ(tracker.publishedCursor(), trkPub);
          deferredQueue.push_back(res.nextCursor);
        } else {
          nonDeferredQueue.push_back(res.nextCursor);
        }
      }
    } else if (action < 78u && !nonDeferredQueue.empty()) {
      const std::size_t idx = static_cast<std::size_t>(rng() % nonDeferredQueue.size());
      const std::uint64_t cur = nonDeferredQueue[idx];
      nonDeferredQueue.erase(nonDeferredQueue.begin() + static_cast<std::ptrdiff_t>(idx));
      const std::string tcmd = "trk_nondef " + std::to_string(trkNoted) + " " +
                               std::to_string(trkPending) + " " + std::to_string(trkDone) + " " +
                               std::to_string(trkPub) + " " + std::to_string(cur);
      const std::uint64_t pub = tracker.completeNonDeferredUpload(cur, &hdr);
      const std::string tres = oracle.query(tcmd);
      std::istringstream iss(tres);
      CHECK(static_cast<bool>(iss >> trkNoted >> trkPending >> trkDone >> trkPub));
      CHECK_EQ(pub, trkPub);
      CHECK_EQ(hdr.consumerCursor, trkPub);
    } else if (!deferredQueue.empty()) {
      const std::size_t idx = static_cast<std::size_t>(rng() % deferredQueue.size());
      const std::uint64_t cur = deferredQueue[idx];
      deferredQueue.erase(deferredQueue.begin() + static_cast<std::ptrdiff_t>(idx));
      const std::string tcmd = "trk_def " + std::to_string(trkNoted) + " " +
                               std::to_string(trkPending) + " " + std::to_string(trkDone) + " " +
                               std::to_string(trkPub) + " " + std::to_string(cur);
      const std::uint64_t pub = tracker.completeDeferredUpload(cur, &hdr);
      const std::string tres = oracle.query(tcmd);
      std::istringstream iss(tres);
      CHECK(static_cast<bool>(iss >> trkNoted >> trkPending >> trkDone >> trkPub));
      CHECK_EQ(pub, trkPub);
      CHECK_EQ(hdr.consumerCursor, trkPub);
    }
  }

  // F10: idempotent re-note of already-noted cursors (same cursor and earlier in-flight cursor)
  {
    SharedUploadRingConsumerTracker tracker;
    D9CSharedUploadRingHeader hdr{};
    std::uint64_t noted = 0u, pending = 0u, done = 0u, pub = 0u;
    auto doNote = [&](std::uint64_t c) {
      tracker.noteDeferredUpload(c);
      const std::string res =
          oracle.query("trk_note " + std::to_string(noted) + " " + std::to_string(pending) + " " +
                       std::to_string(done) + " " + std::to_string(pub) + " " + std::to_string(c));
      std::istringstream iss(res);
      CHECK(static_cast<bool>(iss >> noted >> pending >> done >> pub));
      CHECK_EQ(tracker.publishedCursor(), pub);
    };
    doNote(10u);
    doNote(20u);
    doNote(20u);  // duplicate max cursor (completion-record handoff)
    doNote(10u);  // earlier in-flight cursor
    tracker.completeDeferredUpload(10u, &hdr);
    {
      const std::string res =
          oracle.query("trk_def " + std::to_string(noted) + " " + std::to_string(pending) + " " +
                       std::to_string(done) + " " + std::to_string(pub) + " 10");
      std::istringstream iss(res);
      CHECK(static_cast<bool>(iss >> noted >> pending >> done >> pub));
      CHECK_EQ(hdr.consumerCursor, pub);
      CHECK_EQ(pub, 10u);
    }
    doNote(10u);  // already-retired cursor (<= publishedCursor)
    tracker.completeDeferredUpload(20u, &hdr);
    CHECK_EQ(hdr.consumerCursor, 20u);
  }
}

// ---------------------------------------------------------------------------
// 3. UMA Constant & UP Ring (R-VERIF-10.5)
//    Exercises UmaConstRingAllocator, umaUpLayout/fits/live, bank partitioning,
//    and shouldPromoteStaticUmaBank.
// ---------------------------------------------------------------------------
void testUmaConstRingDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0xC0DE1005ULL);

  // Exhaustive register-to-bank partition across all VS (0..255) and PS (0..223) registers
  for (std::uint32_t reg = 0u; reg < 256u; ++reg) {
    const std::uint32_t b = umaBankForReg(0u, reg);
    const std::uint32_t sr = umaBankStartReg(0u, b);
    const std::uint32_t rc = umaBankRegCount(0u, b);
    const bool valid = umaBankValid(0u, b, rc);
    const std::string local = std::to_string(b) + " " + std::to_string(sr) + " " +
                              std::to_string(rc) + " " + bool01(valid);
    CHECK_EQ(oracle.query("uma_bank 0 " + std::to_string(reg)), local);
  }
  for (std::uint32_t reg = 0u; reg < 224u; ++reg) {
    const std::uint32_t b = umaBankForReg(1u, reg);
    const std::uint32_t sr = umaBankStartReg(1u, b);
    const std::uint32_t rc = umaBankRegCount(1u, b);
    const bool valid = umaBankValid(1u, b, rc);
    const std::string local = std::to_string(b) + " " + std::to_string(sr) + " " +
                              std::to_string(rc) + " " + bool01(valid);
    CHECK_EQ(oracle.query("uma_bank 1 " + std::to_string(reg)), local);
  }

  // Randomized allocator + UP layout + promotion differential tests
  UmaConstRingAllocator alloc{};
  alloc.capacity = 8192u;
  std::uint64_t gpuCompleted = 0u;
  for (int i = 0; i < 250; ++i) {
    const std::uint32_t alignedBytes =
        (i % 13 == 0) ? 128u : static_cast<std::uint32_t>(((rng() % 16u) + 1u) * 256u);
    const std::string cmd = "uma_alloc " + std::to_string(alloc.writeCursor) + " " +
                            std::to_string(alloc.capacity) + " " + std::to_string(alignedBytes) +
                            " " + std::to_string(gpuCompleted);
    const auto res = alloc.tryAllocate(alignedBytes, gpuCompleted);
    const std::string local = bool01(res.ok) + " " + std::to_string(res.cursor) + " " +
                              std::to_string(res.physOffset) + " " +
                              std::to_string(alloc.writeCursor);
    CHECK_EQ(oracle.query(cmd), local);

    if ((rng() % 3u) == 0u && gpuCompleted < alloc.writeCursor) {
      const std::uint64_t advance = static_cast<std::uint64_t>(((rng() % 8u) + 1u) * 256u);
      gpuCompleted = std::min(alloc.writeCursor, gpuCompleted + advance);
    }

    // UP layout / fits / live
    const std::uint64_t vb = (i % 17 == 0) ? 0u : (1u + (rng() % 4096u));
    const std::uint64_t ib = (rng() % 2048u);
    const std::uint64_t cursor = ((rng() % 64u) * ((i % 11 == 0) ? 128u : 256u));
    const std::uint32_t cap = (i % 19 == 0) ? 3072u : 8192u;
    const std::uint64_t comp = rng() % (cursor + 512u);
    const std::uint64_t pub = cursor + (rng() % 8192u);
    const auto layout = umaUpLayout(vb, ib);
    const bool fits = layout.fits(cursor, cap);
    const bool live = layout.live(cursor, cap, comp, pub);
    const std::string upCmd = "uma_up " + std::to_string(vb) + " " + std::to_string(ib) + " " +
                              std::to_string(cursor) + " " + std::to_string(cap) + " " +
                              std::to_string(comp) + " " + std::to_string(pub);
    const std::string upLocal = std::to_string(layout.indexOffset) + " " +
                                std::to_string(layout.span) + " " + bool01(fits) + " " +
                                bool01(live);
    CHECK_EQ(oracle.query(upCmd), upLocal);

    // Static bank promotion predicate
    const std::uint64_t hw = rng() % 65536u;
    const std::uint64_t bc = rng() % 65536u;
    const std::uint32_t pCap = (i % 23 == 0) ? 0u : 8192u;
    const bool prom = shouldPromoteStaticUmaBank(hw, bc, pCap);
    CHECK_EQ(oracle.query("uma_promote " + std::to_string(hw) + " " + std::to_string(bc) + " " +
                          std::to_string(pCap)),
             bool01(prom));
  }
}

// ---------------------------------------------------------------------------
// 4. Metal Backend Shared Bump Ring Policy (R-VERIF-10.6)
//    Exercises alignUpPow2Checked, findFreeAlignedOffset,
//    computeNextRingSegmentCapacity, shouldPoolCompletedRingSegment,
//    isPooledSegmentExpired, and noteReusedBumpRingSpan.
// ---------------------------------------------------------------------------
void testBumpRingPolicyDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0xC0DE1006ULL);

  // alignUpPow2Checked boundary cases (including near UINT64_MAX overflow)
  const std::array<std::pair<std::size_t, std::size_t>, 8> alignCases = {{
      {0u, 256u},
      {1u, 256u},
      {256u, 256u},
      {257u, 0u},
      {257u, 192u},
      {std::numeric_limits<std::size_t>::max(), 1u},
      {std::numeric_limits<std::size_t>::max(), 256u},
      {std::numeric_limits<std::size_t>::max() - 255u, 256u},
  }};
  for (const auto& [val, al] : alignCases) {
    const auto r = alignUpPow2Checked(val, al);
    const std::string local = r ? ("some " + std::to_string(*r)) : "none";
    CHECK_EQ(oracle.query("bump_align " + std::to_string(val) + " " + std::to_string(al)), local);
  }

  // findFreeAlignedOffset randomized island/wrap/tail tests
  const std::array<std::size_t, 5> aligns = {0u, 16u, 64u, 192u, 256u};
  for (int i = 0; i < 200; ++i) {
    const std::size_t cap = (i % 17 == 0) ? 0u : static_cast<std::size_t>(4096u + (rng() % 65536u));
    const std::size_t align = aligns[rng() % aligns.size()];
    const std::size_t start = rng() % (cap + 1024u);
    const std::size_t payload = (i % 19 == 0) ? 0u : static_cast<std::size_t>(1u + (rng() % 4096u));
    const std::size_t tail = (i % 23 == 0 && payload > 0u)
                                 ? (payload - 1u)
                                 : (payload + static_cast<std::size_t>(rng() % 2048u));
    const std::size_t n = static_cast<std::size_t>(rng() % 10u);
    std::vector<BumpRingSpan> spans;
    spans.reserve(n);
    std::ostringstream cmd;
    cmd << "bump_find " << start << " " << cap << " " << align << " " << payload << " " << tail
        << " " << n;
    for (std::size_t k = 0u; k < n; ++k) {
      const std::size_t lo = rng() % (cap + 512u);
      const std::size_t hi = (rng() % 5u == 0u) ? lo : (lo + (rng() % 8192u));
      spans.push_back({lo, hi});
      cmd << " " << lo << " " << hi;
    }
    const auto off = findFreeAlignedOffset(start, cap, align, payload, tail, spans);
    const std::string local = off ? ("some " + std::to_string(*off)) : "none";
    CHECK_EQ(oracle.query(cmd.str()), local);
  }

  // computeNextRingSegmentCapacity, shouldPoolCompletedRingSegment, isPooledSegmentExpired
  for (int i = 0; i < 120; ++i) {
    const std::size_t initCap = 65536u << (rng() % 6u);
    const std::size_t maxCap = 65536u << (rng() % 10u);
    const std::size_t curCap = (rng() % 4u == 0u) ? 0u : (65536u << (rng() % 10u));
    const std::size_t tail = static_cast<std::size_t>(rng() % (40u * 1024u * 1024u));
    const std::size_t nextCap = computeNextRingSegmentCapacity(curCap, initCap, maxCap, tail);
    CHECK_EQ(oracle.query("bump_nextcap " + std::to_string(curCap) + " " + std::to_string(initCap) +
                          " " + std::to_string(maxCap) + " " + std::to_string(tail)),
             std::to_string(nextCap));

    const std::size_t segCap = 65536u << (rng() % 10u);
    const std::size_t actCap = 65536u << (rng() % 10u);
    const std::size_t curPool = rng() % 4u;
    const std::size_t maxPool = rng() % 4u;
    const bool pool =
        shouldPoolCompletedRingSegment(segCap, actCap, initCap, maxCap, curPool, maxPool);
    CHECK_EQ(oracle.query("bump_pool " + std::to_string(segCap) + " " + std::to_string(actCap) +
                          " " + std::to_string(initCap) + " " + std::to_string(maxCap) + " " +
                          std::to_string(curPool) + " " + std::to_string(maxPool)),
             bool01(pool));

    const std::uint64_t comp = rng() % 1000u;
    const std::uint64_t ret = rng() % 1000u;
    const std::uint64_t ttl = rng() % 400u;
    const bool exp = isPooledSegmentExpired(comp, ret, ttl);
    CHECK_EQ(oracle.query("bump_expired " + std::to_string(comp) + " " + std::to_string(ret) + " " +
                          std::to_string(ttl)),
             bool01(exp));
  }

  // noteReusedBumpRingSpan stateful 8-bucket merge differential test
  constexpr std::size_t kRingCap = 8u * 1024u * 1024u;
  std::array<BumpRingSpan, kMaxReusedBumpRingSpans> reused{};
  std::uint32_t reusedCount = 0u;
  for (int i = 0; i < 160; ++i) {
    if (i % 32 == 0) reusedCount = 0u;
    const std::size_t off = rng() % (kRingCap + 4096u);
    const std::size_t bytes = (i % 19 == 0) ? 0u : static_cast<std::size_t>(1u + (rng() % 131072u));
    std::ostringstream cmd;
    cmd << "bump_note " << kRingCap << " " << off << " " << bytes << " " << reusedCount;
    for (std::uint32_t k = 0u; k < reusedCount; ++k) {
      cmd << " " << reused[k].begin << " " << reused[k].end;
    }
    noteReusedBumpRingSpan<BumpRingSpan>(reused, reusedCount, kRingCap, off, bytes);
    std::ostringstream local;
    local << reusedCount;
    for (std::uint32_t k = 0u; k < reusedCount; ++k) {
      local << " " << reused[k].begin << " " << reused[k].end;
    }
    CHECK_EQ(oracle.query(cmd.str()), local.str());
  }
}

// ---------------------------------------------------------------------------
// 5. Dynamic Buffer Rename & Packed Direct Ring (R-VERIF-10.7)
//    Exercises selectDiscardRenameSlot, canCoalesceStagedRange,
//    requiresChunkSealBeforeStagedLock, computePackedDirectRingLayout,
//    planDirectRing, computeRenameRingTrimCount, shouldUseManagedPartialGpuPatch.
// ---------------------------------------------------------------------------
void testBufferRenameRingDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0xC0DE1007ULL);

  for (int i = 0; i < 160; ++i) {
    const std::size_t n = static_cast<std::size_t>(rng() % 12u);
    std::vector<RenameSlotMeta> slots;
    slots.reserve(n);
    for (std::size_t k = 0u; k < n; ++k) {
      slots.push_back({rng() % 500u, (rng() % 4u) == 0u});
    }
    const std::uint32_t activeIdx = static_cast<std::uint32_t>(rng() % (n + 2u));
    const std::uint64_t completedSeq = rng() % 500u;

    // selectDiscardRenameSlot
    {
      std::ostringstream cmd;
      cmd << "ren_select " << activeIdx << " " << completedSeq << " " << n;
      for (const auto& s : slots) {
        cmd << " " << s.lastUsedSeqId << " " << (s.replayResident ? 1 : 0);
      }
      const auto ch = selectDiscardRenameSlot(slots, activeIdx, completedSeq);
      const std::string local = std::to_string(static_cast<std::uint32_t>(ch.selection)) + " " +
                                std::to_string(ch.slotIndex);
      CHECK_EQ(oracle.query(cmd.str()), local);
    }

    // computeRenameRingTrimCount
    {
      const std::uint32_t directSlabs = (rng() % 5u == 0u) ? 4u : 0u;
      const std::uint32_t minKeep = static_cast<std::uint32_t>(rng() % 6u);
      const std::uint64_t ttl = rng() % 200u;
      std::ostringstream cmd;
      cmd << "ren_trim " << activeIdx << " " << directSlabs << " " << completedSeq << " " << minKeep
          << " " << ttl << " " << n;
      for (const auto& s : slots) {
        cmd << " " << s.lastUsedSeqId << " " << (s.replayResident ? 1 : 0);
      }
      const std::uint32_t k =
          computeRenameRingTrimCount(slots, activeIdx, directSlabs, completedSeq, minKeep, ttl);
      CHECK_EQ(oracle.query(cmd.str()), std::to_string(k));
    }

    // canCoalesceStagedRange & requiresChunkSealBeforeStagedLock
    {
      const std::uint64_t pObj = rng() % 3u;
      const std::uint32_t pGen = static_cast<std::uint32_t>(rng() % 3u);
      const std::uint32_t pDst = static_cast<std::uint32_t>(rng() % 4096u);
      const std::uint32_t pSrc = static_cast<std::uint32_t>(rng() % 4096u);
      const std::uint32_t pSz = static_cast<std::uint32_t>(rng() % 1024u);
      const std::uint32_t pFl = static_cast<std::uint32_t>(rng() % 4u);
      const std::uint64_t nObj = (rng() % 2u == 0u) ? pObj : (rng() % 3u);
      const std::uint32_t nGen = (rng() % 2u == 0u) ? pGen : static_cast<std::uint32_t>(rng() % 3u);
      const std::uint32_t nDst =
          (rng() % 2u == 0u) ? (pDst + pSz) : static_cast<std::uint32_t>(rng() % 4096u);
      const std::uint32_t nSrc =
          (rng() % 2u == 0u) ? (pSrc + pSz) : static_cast<std::uint32_t>(rng() % 4096u);
      const std::uint32_t nFl = static_cast<std::uint32_t>(rng() % 4u);
      const bool coal =
          canCoalesceStagedRange(pObj, pGen, pDst, pSrc, pSz, pFl, nObj, nGen, nDst, nSrc, nFl);
      std::ostringstream cmd;
      cmd << "ren_coalesce " << pObj << " " << pGen << " " << pDst << " " << pSrc << " " << pSz
          << " " << pFl << " " << nObj << " " << nGen << " " << nDst << " " << nSrc << " " << nFl;
      CHECK_EQ(oracle.query(cmd.str()), bool01(coal));

      const bool disc = (rng() & 1u) != 0u;
      const bool ref = (rng() & 1u) != 0u;
      CHECK_EQ(oracle.query("ren_seal " + bool01(disc) + " " + bool01(ref)),
               bool01(requiresChunkSealBeforeStagedLock(disc, ref)));
    }

    // computePackedDirectRingLayout & planDirectRing & shouldUseManagedPartialGpuPatch
    {
      const std::uint64_t descSize = (i % 13 == 0) ? 0u : (rng() % 24576u);
      const std::uint32_t reqSlabs =
          static_cast<std::uint32_t>(rng() % (dxmt9::resources::kDirectRingMaxSlabs + 4u));
      const auto layout = computePackedDirectRingLayout(descSize, reqSlabs);
      const std::string lLocal = bool01(layout.packed) + " " + std::to_string(layout.subStride) +
                                 " " + std::to_string(layout.totalBackingBytes);
      CHECK_EQ(
          oracle.query("ren_packed " + std::to_string(descSize) + " " + std::to_string(reqSlabs)),
          lLocal);

      const std::uint64_t sz = (i % 11 == 0) ? 0u : (rng() % (5u * 1024u * 1024u));
      const std::uint64_t avail =
          rng() % ((std::uint64_t{dxmt9::resources::kDirectRingMaxSlabs} + 4u) * 1024u * 1024u);
      const auto plan = planDirectRing(sz, avail);
      const std::string pLocal = std::to_string(plan.slabs) + " " + std::to_string(plan.vaBytes) +
                                 " " + bool01(plan.packed.packed) + " " +
                                 std::to_string(plan.packed.subStride) + " " +
                                 std::to_string(plan.packed.totalBackingBytes);
      CHECK_EQ(oracle.query("ren_plan " + std::to_string(sz) + " " + std::to_string(avail)),
               pLocal);

      const std::uint64_t budget = (i % 7 == 0) ? 0u : (rng() % (200u * 1024u * 1024u));
      const std::uint64_t used =
          (i % 5 == 0) ? (budget + (rng() % 1024u)) : (rng() % (200u * 1024u * 1024u));
      const auto bPlan = planDirectRingWithBudget(sz, used, budget);
      const std::string bLocal = std::to_string(bPlan.slabs) + " " + std::to_string(bPlan.vaBytes) +
                                 " " + bool01(bPlan.packed.packed) + " " +
                                 std::to_string(bPlan.packed.subStride) + " " +
                                 std::to_string(bPlan.packed.totalBackingBytes);
      CHECK_EQ(oracle.query("ren_plan_budget " + std::to_string(sz) + " " + std::to_string(used) +
                            " " + std::to_string(budget)),
               bLocal);
      if (i < 3) {
        constexpr std::uint64_t kMiB = 1024ull * 1024ull;
        constexpr std::uint64_t kB = 160ull * kMiB;
        const std::array<std::pair<std::uint64_t, std::uint64_t>, 3> kCliffs{{
            {1ull * kMiB, 31ull * kMiB + 768ull * 1024ull},
            {256ull * 1024ull, 127ull * kMiB},
            {256ull * 1024ull, 143ull * kMiB},
        }};
        const auto [csz, cused] = kCliffs[i];
        const auto cp = planDirectRingWithBudget(csz, cused, kB);
        const std::string cLocal = std::to_string(cp.slabs) + " " + std::to_string(cp.vaBytes) +
                                   " " + bool01(cp.packed.packed) + " " +
                                   std::to_string(cp.packed.subStride) + " " +
                                   std::to_string(cp.packed.totalBackingBytes);
        CHECK_EQ(oracle.query("ren_plan_budget " + std::to_string(csz) + " " +
                              std::to_string(cused) + " " + std::to_string(kB)),
                 cLocal);
      }

      const std::uint64_t bufSz = rng() % (256u * 1024u);
      const std::uint64_t lockSz = rng() % (64u * 1024u);
      const bool busy = (rng() & 1u) != 0u;
      const bool patch = shouldUseManagedPartialGpuPatch(bufSz, lockSz, busy);
      CHECK_EQ(oracle.query("ren_patch " + std::to_string(bufSz) + " " + std::to_string(lockSz) +
                            " " + bool01(busy)),
               bool01(patch));

      const bool ro = (rng() & 1u) != 0u;
      const std::uint32_t pCnt =
          (i % 7 == 0) ? 0u : ((i % 19 == 0) ? 64u : static_cast<std::uint32_t>(rng() % 66u));
      const std::uint64_t pBytes =
          (i % 23 == 0) ? (8u * 1024u * 1024u)
                        : ((i % 29 == 0) ? (std::numeric_limits<std::uint64_t>::max() - 16u)
                                         : (rng() % (9u * 1024u * 1024u)));
      const bool ov = (rng() & 1u) != 0u;
      const auto umaAction =
          dxmt9::resources::planManagedUmaLockAction(bufSz, lockSz, ro, busy, pCnt, pBytes, ov);
      CHECK_EQ(oracle.query("ren_managed_uma_plan " + std::to_string(bufSz) + " " +
                            std::to_string(lockSz) + " " + bool01(ro) + " " + bool01(busy) + " " +
                            std::to_string(pCnt) + " " + std::to_string(pBytes) + " " + bool01(ov)),
               std::to_string(static_cast<std::uint32_t>(umaAction)));

      const bool adm = (rng() & 1u) != 0u;
      const bool mgr = (rng() & 1u) != 0u;
      const bool ns = (rng() & 1u) != 0u;
      const bool ncs = (rng() & 1u) != 0u;
      const bool ndtu = (rng() & 1u) != 0u;
      const bool deferIngest = dxmt9::resources::canDeferManagedLockRingIngest(
          adm, mgr, ns, ncs, ro, ndtu, bufSz, lockSz);
      CHECK_EQ(oracle.query("ren_defer_managed_ingest " + bool01(adm) + " " + bool01(mgr) + " " +
                            bool01(ns) + " " + bool01(ncs) + " " + bool01(ro) + " " + bool01(ndtu) +
                            " " + std::to_string(bufSz) + " " + std::to_string(lockSz)),
               bool01(deferIngest));

      const std::uint64_t afterSeq =
          (i % 13 == 0) ? 0u : ((i % 17 == 0) ? 100u : static_cast<std::uint64_t>(rng() % 20u));
      const std::uint64_t nextSeq =
          (i % 11 == 0)
              ? afterSeq
              : ((i % 19 == 0) ? (afterSeq + 1u) : static_cast<std::uint64_t>(rng() % 20u));
      const bool flushBefore =
          dxmt9::resources::shouldFlushOrderedManagedPatchBeforeSlot(afterSeq, nextSeq);
      CHECK_EQ(oracle.query("ren_flush_ordered_patch " + std::to_string(afterSeq) + " " +
                            std::to_string(nextSeq)),
               bool01(flushBefore));
    }
  }

  // Boundary sweeps for Pilot 1 extracted RenameRing functions (R-VERIF-22.11).
  {
    constexpr std::uint64_t kMiB = 1024ull * 1024ull;
    const std::array<std::uint64_t, 15> kSizes{
        0ull,        1ull,       255ull,      256ull,      257ull,
        16383ull,    16384ull,   16385ull,    kMiB - 1ull, kMiB,
        kMiB + 1ull, 2ull * kMiB, 4ull * kMiB, 4ull * kMiB + 1ull, 1ull << 32,
    };
    const std::array<std::uint32_t, 8> kCounts{0u, 1u, 2u, 4u, 8u, 16u, 32u, 33u};
    const std::array<std::uint64_t, 7> kBudgets{
        0ull,
        1ull,
        16ull * kMiB,
        32ull * kMiB,
        160ull * kMiB,
        std::numeric_limits<std::uint64_t>::max() - 1ull,
        std::numeric_limits<std::uint64_t>::max(),
    };

    for (const std::uint64_t sz : kSizes) {
      CHECK_EQ(oracle.query("ren_pref_slabs " + std::to_string(sz)),
               std::to_string(preferredDirectRingSlabs(sz)));
      for (const std::uint32_t cnt : kCounts) {
        const auto layout = computePackedDirectRingLayout(sz, cnt);
        CHECK_EQ(oracle.query("ren_packed " + std::to_string(sz) + " " + std::to_string(cnt)),
                 bool01(layout.packed) + " " + std::to_string(layout.subStride) + " " +
                     std::to_string(layout.totalBackingBytes));
        CHECK_EQ(oracle.query("ren_plan_bytes " + std::to_string(sz) + " " + std::to_string(cnt)),
                 std::to_string(directRingPlanBytes(sz, cnt)));
      }
      for (const std::uint64_t used : kBudgets) {
        for (const std::uint64_t budget : kBudgets) {
          CHECK_EQ(oracle.query("ren_budget_cap " + std::to_string(sz) + " " +
                                std::to_string(used) + " " + std::to_string(budget)),
                   std::to_string(directRingBudgetSlabCapForSize(sz, used, budget)));
          const auto bPlan = planDirectRingWithBudget(sz, used, budget);
          CHECK_EQ(oracle.query("ren_plan_budget " + std::to_string(sz) + " " +
                                std::to_string(used) + " " + std::to_string(budget)),
                   std::to_string(bPlan.slabs) + " " + std::to_string(bPlan.vaBytes) + " " +
                       bool01(bPlan.packed.packed) + " " +
                       std::to_string(bPlan.packed.subStride) + " " +
                       std::to_string(bPlan.packed.totalBackingBytes));
        }
      }
    }

    // Edge cases for selectDiscardRenameSlot and computeRenameRingTrimCount.
    const std::array<std::pair<std::vector<RenameSlotMeta>, std::tuple<std::uint32_t, std::uint32_t, std::uint64_t, std::uint32_t, std::uint64_t>>, 7> kTrimCases{{
        {{}, {0u, 0u, 100u, 2u, 10u}},
        {{{0u, false}, {0u, false}}, {0u, 0u, 100u, 2u, 10u}},
        {{{0u, false}, {0u, false}, {0u, false}, {0u, false}}, {0u, 4u, 100u, 1u, 0u}},
        {{{0u, false}, {0u, false}, {0u, false}, {0u, false}}, {2u, 0u, 100u, 1u, 10u}},
        {{{0u, false}, {0u, false}, {0u, true}, {0u, false}}, {0u, 0u, 100u, 1u, 10u}},
        {{{0u, false}, {0u, false}, {101u, false}, {0u, false}}, {0u, 0u, 100u, 1u, 10u}},
        {{{0u, false}, {90u, false}, {91u, false}, {89u, false}}, {0u, 0u, 100u, 1u, 10u}},
    }};
    for (const auto& [slots, args] : kTrimCases) {
      const auto [activeIdx, directSlabs, completedSeq, minKeep, ttl] = args;
      std::ostringstream dCmd;
      dCmd << "ren_select " << activeIdx << " " << completedSeq << " " << slots.size();
      std::ostringstream tCmd;
      tCmd << "ren_trim " << activeIdx << " " << directSlabs << " " << completedSeq << " "
           << minKeep << " " << ttl << " " << slots.size();
      for (const auto& s : slots) {
        dCmd << " " << s.lastUsedSeqId << " " << (s.replayResident ? 1 : 0);
        tCmd << " " << s.lastUsedSeqId << " " << (s.replayResident ? 1 : 0);
      }
      const auto ch = selectDiscardRenameSlot(slots, activeIdx, completedSeq);
      CHECK_EQ(oracle.query(dCmd.str()),
               std::to_string(static_cast<std::uint32_t>(ch.selection)) + " " +
                   std::to_string(ch.slotIndex));
      const std::uint32_t k =
          computeRenameRingTrimCount(slots, activeIdx, directSlabs, completedSeq, minKeep, ttl);
      CHECK_EQ(oracle.query(tCmd.str()), std::to_string(k));
    }
  }
}

void partialFlushAndSlotMapWraparound(LeanOracleClient& oracle) {
  constexpr std::uint32_t kSlotCapacity = 4096u;
  constexpr std::size_t kMapSize = 64u;
  const auto validBlob = makeValidClearWireChunk();

  auto formatResolveCmd =
      [](std::uint64_t reqFlush, std::uint64_t lastAdmitted,
         const std::array<std::pair<std::uint64_t, std::uint64_t>, kMapSize>& entries) {
        std::ostringstream oss;
        oss << "cmd_resolve_flush " << reqFlush << " " << lastAdmitted << " " << kMapSize << " "
            << kMapSize;
        for (const auto& [p, c] : entries) {
          oss << " " << p << " " << c;
        }
        return oss.str();
      };

  auto makeDirectChunk = [](DirectWireSlabPool& pool) {
    ValidatedWireChunk direct;
    direct.slab = std::move(*pool.tryAcquire(8u));
    return direct;
  };

  // Part A: Partial flush (reqFlush=3 < prod=10) with interleaved non-ring
  // direct chunks so chunkSeqId != producerSeq.
  {
    DirectWireSlabPool pool;
    auto upper = std::make_shared<CpuDirectRingDevice>();
    auto& queue = upper->queue().directEncodeQueue();
    dxmt9::core::AdapterInfo adapter{};
    dxmt9::core::BackendLimits limits{};
    dxmt9::core::PresentParameters pp{};
    pp.backBufferWidth = 4u;
    pp.backBufferHeight = 4u;
    pp.backBufferFormat = dxmt9::core::Format::A8R8G8B8;
    pp.backBufferCount = 1u;
    pp.windowed = true;
    auto coreDev = std::make_shared<dxmt9::core::Device>(adapter, limits, pp, 0u, upper, false);

    D9CDevice device(coreDev);
    device.directWireEnabled = true;

    D9CSharedCommandRingHeader hdr{};
    hdr.slotCount = 16u;
    hdr.slotCapacity = kSlotCapacity;
    std::vector<std::uint8_t> arena(16u * kSlotCapacity);
    auto ringStorage = std::make_shared<D9CSharedCommandRingStorage>();
    ringStorage->header = &hdr;
    ringStorage->data = arena.data();
    ringStorage->slotCount = 16u;
    ringStorage->slotCapacity = kSlotCapacity;
    device.sharedCommandRing = ringStorage;
    queue.setSharedCommandIngestCallback(&dxmt9::d3d9::ingestSharedCommandRingFromWorker, &device,
                                         &hdr);

    std::array<std::pair<std::uint64_t, std::uint64_t>, kMapSize> mapEntries{};
    std::array<std::uint64_t, 11u> prodToChunk{};

    auto pubAndIngestOne = [&](std::uint64_t expectedProd) {
      const std::uint64_t prod = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
      const std::uint32_t idx = static_cast<std::uint32_t>(prod % hdr.slotCount);
      auto& meta = hdr.slots[idx];
      std::memcpy(ringStorage->data + static_cast<std::size_t>(idx) * kSlotCapacity,
                  validBlob.data(), validBlob.size());
      const std::uint64_t nextSeq = prod + 1u;
      CHECK_EQ(nextSeq, expectedProd);
      meta.byteSize = static_cast<std::uint32_t>(validBlob.size());
      meta.recordCount = 1u;
      meta.handleCount = 0u;
      meta.seqToken = nextSeq;
      meta.flags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY;
      meta.producerIdentity = {};
      __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
      __atomic_store_n(&hdr.producerSeq, nextSeq, __ATOMIC_SEQ_CST);
      std::size_t ingested = 0u;
      CHECK_EQ(dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested),
               dxmt9::core::D3D_OK);
      CHECK_EQ(ingested, 1u);
      const std::uint64_t cseq = queue.lastAdmittedSeqFast();
      prodToChunk[expectedProd] = cseq;
      mapEntries[expectedProd % kMapSize] = {expectedProd, cseq};
    };

    // Direct non-ring chunk before slot 1 and between slots 2 and 3.
    CHECK(queue.enqueueWireChunk(makeDirectChunk(pool), false));  // chunkSeqId=1
    pubAndIngestOne(1u);                                          // chunkSeqId=2
    pubAndIngestOne(2u);                                          // chunkSeqId=3
    CHECK(queue.enqueueWireChunk(makeDirectChunk(pool), false));  // chunkSeqId=4
    for (std::uint64_t p = 3u; p <= 10u; ++p) {
      pubAndIngestOne(p);  // p=3 -> 5, p=4 -> 6, ..., p=10 -> 12
    }
    const std::uint64_t lastAdmitted = queue.lastAdmittedSeqFast();
    CHECK_EQ(lastAdmitted, 12u);
    CHECK(prodToChunk[3] != 3u);
    CHECK_EQ(prodToChunk[3], 5u);
    CHECK_EQ(prodToChunk[4], 6u);

    hdr.requestedFlushProducerSeq = 3u;
    CHECK_EQ(oracle.query(formatResolveCmd(3u, lastAdmitted, mapEntries)),
             std::to_string(prodToChunk[3]));
    queue.syncSharedFlushRequestNow();
    CHECK_EQ(queue.acknowledgedSharedFlushSeqFast(), 3u);
    CHECK_EQ(queue.flushThroughSeqFast(), prodToChunk[3]);
    CHECK(queue.isFlushRequestedForSeq(prodToChunk[3]));
    queue.markSeqCommitted(prodToChunk[3]);
    CHECK(!queue.isFlushRequestedForSeq(prodToChunk[4]));

    queue.clearSharedCommandIngestCallback();
    queue.requestShutdown();
  }

  // Part B: 70-slot wraparound overwrites slot 3 with producerSeq 67, forcing
  // conservative fallback to lastAdmittedChunkSeq.
  {
    auto upper = std::make_shared<CpuDirectRingDevice>();
    auto& queue = upper->queue().directEncodeQueue();
    dxmt9::core::AdapterInfo adapter{};
    dxmt9::core::BackendLimits limits{};
    dxmt9::core::PresentParameters pp{};
    pp.backBufferWidth = 4u;
    pp.backBufferHeight = 4u;
    pp.backBufferFormat = dxmt9::core::Format::A8R8G8B8;
    pp.backBufferCount = 1u;
    pp.windowed = true;
    auto coreDev = std::make_shared<dxmt9::core::Device>(adapter, limits, pp, 0u, upper, false);

    D9CDevice device(coreDev);
    device.directWireEnabled = true;

    D9CSharedCommandRingHeader hdr{};
    hdr.slotCount = 16u;
    hdr.slotCapacity = kSlotCapacity;
    std::vector<std::uint8_t> arena(16u * kSlotCapacity);
    auto ringStorage = std::make_shared<D9CSharedCommandRingStorage>();
    ringStorage->header = &hdr;
    ringStorage->data = arena.data();
    ringStorage->slotCount = 16u;
    ringStorage->slotCapacity = kSlotCapacity;
    device.sharedCommandRing = ringStorage;
    queue.setSharedCommandIngestCallback(&dxmt9::d3d9::ingestSharedCommandRingFromWorker, &device,
                                         &hdr);

    std::array<std::pair<std::uint64_t, std::uint64_t>, kMapSize> mapEntries{};
    for (std::uint64_t p = 1u; p <= 70u; ++p) {
      const std::uint64_t prod = __atomic_load_n(&hdr.producerSeq, __ATOMIC_ACQUIRE);
      const std::uint32_t idx = static_cast<std::uint32_t>(prod % hdr.slotCount);
      auto& meta = hdr.slots[idx];
      std::memcpy(ringStorage->data + static_cast<std::size_t>(idx) * kSlotCapacity,
                  validBlob.data(), validBlob.size());
      meta.byteSize = static_cast<std::uint32_t>(validBlob.size());
      meta.recordCount = 1u;
      meta.handleCount = 0u;
      meta.seqToken = p;
      meta.flags = D9C_SHARED_COMMAND_SLOT_FLAG_FAST_SUMMARY;
      meta.producerIdentity = {};
      __atomic_store_n(&meta.state, 1u, __ATOMIC_RELEASE);
      __atomic_store_n(&hdr.producerSeq, p, __ATOMIC_SEQ_CST);
      std::size_t ingested = 0u;
      CHECK_EQ(dxmt9::d3d9::ingestPendingSharedCommandSlots(&device, false, nullptr, &ingested),
               dxmt9::core::D3D_OK);
      CHECK_EQ(ingested, 1u);
      const std::uint64_t cseq = queue.lastAdmittedSeqFast();
      mapEntries[p % kMapSize] = {p, cseq};
      if (p < 70u) {
        DirectQueueItem item;
        CHECK(queue.dequeueNext(item, false));
        auto* chunk = std::get_if<ValidatedWireChunk>(&item.payload);
        CHECK(chunk != nullptr);
        DirectWireCompletionRecord rec;
        CHECK(chunk->splitForCompletion(rec));
        const std::uint64_t seqId = rec.chunkSeqId;
        CHECK(queue.recordPendingCompletion(std::move(rec)));
        CHECK(queue.markItemEncoded(item.fifoOrdinal));
        CHECK(queue.advanceWaterlineAndRetire(seqId, 0u));
      }
    }
    const std::uint64_t lastAdmitted = queue.lastAdmittedSeqFast();
    CHECK_EQ(lastAdmitted, 70u);
    CHECK_EQ(mapEntries[3].first, 67u);
    hdr.requestedFlushProducerSeq = 3u;
    CHECK_EQ(oracle.query(formatResolveCmd(3u, lastAdmitted, mapEntries)),
             std::to_string(lastAdmitted));
    queue.syncSharedFlushRequestNow();
    CHECK_EQ(queue.acknowledgedSharedFlushSeqFast(), 3u);
    CHECK_EQ(queue.flushThroughSeqFast(), lastAdmitted);
    CHECK(!queue.isFlushRequestedForSeq(69u));
    CHECK(queue.isFlushRequestedForSeq(70u));

    queue.clearSharedCommandIngestCallback();
    queue.requestShutdown();
  }
}

void testCommandPrefixAndDeferredCbDifferential(LeanOracleClient& oracle) {
  std::mt19937_64 rng(0xD1F00048ULL);
  for (int i = 0; i < 120; ++i) {
    const std::uint32_t streak = static_cast<std::uint32_t>(rng() % 5u);
    const std::uint64_t prevSub =
        (i % 7 == 0) ? 0u : static_cast<std::uint64_t>(1u + (rng() % 16u));
    const std::uint64_t comp = static_cast<std::uint64_t>(rng() % 20u);
    const auto localStreak = dxmt9::d3d9::pe::stepPrefixGpuIdleStreak(streak, prevSub, comp);
    CHECK_EQ(oracle.query("cmd_prefix_streak " + std::to_string(streak) + " " +
                          std::to_string(prevSub) + " " + std::to_string(comp)),
             std::to_string(localStreak));

    const bool first = (rng() & 1u) != 0u;
    const std::uint32_t recs = (i % 2 == 0) ? 512u : static_cast<std::uint32_t>(rng() % 1024u);
    const bool grouped = (rng() % 4u) == 0u;
    const bool sleeping = (rng() % 4u) != 0u;
    const bool failed = (rng() % 8u) == 0u;
    const std::uint64_t prod = rng() % 16u;
    const std::uint64_t cons = (i % 2 == 0) ? prod : (rng() % 16u);
    const std::uint64_t subPres = rng() % 16u;
    const std::uint64_t compPres = rng() % 16u;
    const bool localPub = dxmt9::d3d9::pe::shouldPublishCommandPrefix(
        first, recs, grouped, sleeping, failed, prod, cons, subPres, compPres, streak);
    CHECK_EQ(oracle.query("cmd_prefix_pub " + bool01(first) + " " + std::to_string(recs) + " " +
                          bool01(grouped) + " " + bool01(sleeping) + " " + bool01(failed) + " " +
                          std::to_string(prod) + " " + std::to_string(cons) + " " +
                          std::to_string(subPres) + " " + std::to_string(compPres) + " " +
                          std::to_string(streak)),
             bool01(localPub));
  }
  for (int hasDef = 0; hasDef < 2; ++hasDef) {
    for (int openPass = 0; openPass < 2; ++openPass) {
      const auto localMs = dxmt9::direct_wire::deferredCbWaitTimeoutMs(hasDef != 0, openPass != 0);
      CHECK_EQ(oracle.query("cmd_def_timeout " + std::to_string(hasDef) + " " +
                            std::to_string(openPass)),
               std::to_string(localMs));
    }
  }
  for (int i = 0; i < 120; ++i) {
    const bool passOpen = (rng() & 1u) != 0u;
    const std::uint32_t passes = (i % 3 == 0) ? (12u + static_cast<std::uint32_t>(rng() % 4u))
                                              : static_cast<std::uint32_t>(rng() % 20u);
    const std::uint32_t queries =
        (i % 5 == 0) ? (256u + static_cast<std::uint32_t>(rng() % 4u))
                     : ((i % 2 == 0) ? 0u : static_cast<std::uint32_t>(rng() % 300u));
    const bool hasNext = (rng() & 1u) != 0u;
    const bool hasInFlight = (rng() & 1u) != 0u;
    const auto localAct = dxmt9::direct_wire::classifyDeferredCbPostChunkAction(
        passOpen, passes, queries, hasNext, hasInFlight);
    CHECK_EQ(
        oracle.query("cmd_def_post " + bool01(passOpen) + " " + std::to_string(passes) + " " +
                     std::to_string(queries) + " " + bool01(hasNext) + " " + bool01(hasInFlight)),
        std::to_string(static_cast<std::uint32_t>(localAct)));
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string oraclePath;
  if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
    oraclePath = argv[1];
  } else if (const char* envPath = std::getenv("DXMT9_RING_LEAN_ORACLE");
             envPath && envPath[0] != '\0') {
    oraclePath = envPath;
  } else {
    oraclePath = "formal/lean/.lake/build/bin/dxmt9-ring-lean-oracle";
  }

  LeanOracleClient oracle;
  if (!oracle.start(oraclePath)) {
    std::fprintf(stderr,
                 "ring_lean_differential_prop_spec: Lean oracle not built at '%s'; skipping "
                 "(run scripts/check/verify_lean_rings.sh first)\n",
                 oraclePath.c_str());
    return 77;
  }

  testSharedCommandRingDifferential(oracle);
  partialFlushAndSlotMapWraparound(oracle);
  testSharedUploadRingDifferential(oracle);
  testUmaConstRingDifferential(oracle);
  testBumpRingPolicyDifferential(oracle);
  testBufferRenameRingDifferential(oracle);
  testCommandPrefixAndDeferredCbDifferential(oracle);

  oracle.close();
  std::printf("ring_lean_differential_prop_spec: PASS (%" PRIu64
              " differential oracle queries across all 5 ring families)\n",
              oracle.queryCount());
  return 0;
}
