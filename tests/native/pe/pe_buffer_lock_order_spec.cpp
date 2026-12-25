#include "pe/d3d9_pe_buffer_hazard.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

enum class EventKind {
  Draw,
  Seal,
  BridgeLock,
  LockRename,
  BridgeUnlock,
  UnlockUploadRename,
};

struct Event {
  EventKind kind;
  std::uint32_t generation;

  bool operator==(const Event&) const = default;
};

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void check(bool condition, std::string_view message) {
  if (!condition) {
    throw TestFailure(std::string(message));
  }
}

struct FakePeRecorderBridge {
  std::uint32_t generation = 0u;
  std::vector<Event> events;
  std::vector<std::vector<std::uint32_t>> rawChunks{{}};

  void draw() {
    events.push_back({EventKind::Draw, generation});
    rawChunks.back().push_back(generation);
  }

  int seal() {
    events.push_back({EventKind::Seal, generation});
    if (!rawChunks.back().empty()) {
      rawChunks.emplace_back();
    }
    return 0;
  }

  int lock(std::uint32_t flags, bool renameAtLock, bool renameAtUnlock) {
    const int sealStatus =
        dxmt9::d3d9::pe::sealBufferGenerationBeforeLock(true, flags, 0, [&] { return seal(); });
    if (sealStatus != 0) {
      return sealStatus;
    }
    events.push_back({EventKind::BridgeLock, generation});
    if (renameAtLock) {
      ++generation;
      events.push_back({EventKind::LockRename, generation});
    }
    events.push_back({EventKind::BridgeUnlock, generation});
    if (renameAtUnlock) {
      ++generation;
      events.push_back({EventKind::UnlockUploadRename, generation});
    }
    return 0;
  }
};

void testDynamicDiscardSealsG0BeforeLockRename() {
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0x00002000u, true, false) == 0, "DEFAULT+DYNAMIC DISCARD lock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},       {EventKind::Seal, 0u},         {EventKind::BridgeLock, 0u},
      {EventKind::LockRename, 1u}, {EventKind::BridgeUnlock, 1u}, {EventKind::Draw, 1u},
  };
  check(sink.events == expected, "DISCARD seals G0 before bridge lock changes the backing to G1");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u}, {1u}},
        "G0 and G1 draws occupy distinct PE raw chunks");
}

void testNoOverwriteKeepsOneGenerationAndChunk() {
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0x00001000u, false, false) == 0, "NOOVERWRITE lock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},
      {EventKind::BridgeLock, 0u},
      {EventKind::BridgeUnlock, 0u},
      {EventKind::Draw, 0u},
  };
  check(sink.events == expected, "NOOVERWRITE neither seals nor rotates the backing");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u, 0u}},
        "NOOVERWRITE draws retain G0 in one PE raw chunk");
}

void testDynamicDefaultFlagsZeroSealsWithoutDiscard() {
  // A6/A18: D3DPOOL_DEFAULT | D3DUSAGE_DYNAMIC with flags=0 seals prior draws
  // (plain writable lock) without triggering a DISCARD rename/content wipe.
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0u, false, false) == 0, "DEFAULT+DYNAMIC flags=0 lock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},         {EventKind::Seal, 0u}, {EventKind::BridgeLock, 0u},
      {EventKind::BridgeUnlock, 0u}, {EventKind::Draw, 0u},
  };
  check(sink.events == expected,
        "flags=0 lock seals prior draws and preserves generation without DISCARD rename");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u}, {0u}},
        "flags=0 lock keeps prior draws and subsequent draws in G0 across separate chunks");
  // Verify the shared predicate returns non-zero (seal invoked) for flags=0.
  check(dxmt9::d3d9::pe::sealBufferGenerationBeforeLock(true, 0u, 0,
                                                        [&] {
                                                          sink.seal();
                                                          return 1;
                                                        }) == 1,
        "seal predicate must invoke seal for plain writable flags=0");
}

void testManagedWritableSealsBeforeUnlockUploadRename() {
  FakePeRecorderBridge sink;
  sink.draw();
  check(sink.lock(0u, false, true) == 0, "MANAGED writable lock/unlock succeeds");
  sink.draw();

  const std::vector<Event> expected{
      {EventKind::Draw, 0u},
      {EventKind::Seal, 0u},
      {EventKind::BridgeLock, 0u},
      {EventKind::BridgeUnlock, 0u},
      {EventKind::UnlockUploadRename, 1u},
      {EventKind::Draw, 1u},
  };
  check(sink.events == expected, "MANAGED G0 seals before unlock publishes G1");
  check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u}, {1u}},
        "MANAGED upload rotation preserves one generation per raw chunk");
}

void testDiscardPlusNoOverwriteAndReadonlyDiscardDoNotSeal() {
  for (std::uint32_t flags : {0x00003000u, 0x00002010u, 0x00003010u}) {
    FakePeRecorderBridge sink;
    sink.draw();
    check(sink.lock(flags, false, false) == 0, "combined lock flags succeed");
    sink.draw();

    const std::vector<Event> expected{
        {EventKind::Draw, 0u},
        {EventKind::BridgeLock, 0u},
        {EventKind::BridgeUnlock, 0u},
        {EventKind::Draw, 0u},
    };
    check(sink.events == expected,
          "NOOVERWRITE/READONLY dominate DISCARD so PE hazard seal is not forced");
    check(sink.rawChunks == std::vector<std::vector<std::uint32_t>>{{0u, 0u}},
          "dominated DISCARD draws retain G0 in one PE raw chunk");
  }
}

}  // namespace

int main() {
  try {
    testDynamicDiscardSealsG0BeforeLockRename();
    testNoOverwriteKeepsOneGenerationAndChunk();
    testDynamicDefaultFlagsZeroSealsWithoutDiscard();
    testManagedWritableSealsBeforeUnlockUploadRename();
    testDiscardPlusNoOverwriteAndReadonlyDiscardDoNotSeal();
  } catch (const TestFailure& error) {
    std::cerr << "pe_buffer_lock_order_spec failed: " << error.what() << '\n';
    return 1;
  }
  std::cout << "pe_buffer_lock_order_spec passed\n";
  return 0;
}
