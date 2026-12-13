#include "tracing/relations.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
[[maybe_unused]] inline void requireCheck(bool cond, const char* expr, int line) noexcept {
  if (!cond) {
    std::fprintf(stderr, "Assertion failed: %s (line %d)\n", expr, line);
    std::abort();
  }
}
}  // namespace
#define require(expr) requireCheck(static_cast<bool>(expr), #expr, __LINE__)

using dxmt9::tracing::Category;
using dxmt9::tracing::EventId;
using dxmt9::tracing::Phase;
using dxmt9::tracing::TraceEvent;
using dxmt9::tracing::detail::build_relations;
using dxmt9::tracing::detail::RelationType;

namespace {
TraceEvent event(uint64_t source, EventId id, uint64_t owner, uint64_t work, uint64_t related = 0,
                 uint64_t related_owner = 0) {
  TraceEvent result{};
  result.source_record = source;
  result.process_id = 1;
  result.event_id = static_cast<uint16_t>(id);
  result.arg0 = owner;
  result.work_id = work;
  result.arg1 = related;
  result.related_owner_id = related_owner;
  result.phase = static_cast<uint8_t>(Phase::Instant);
  result.category = static_cast<uint8_t>(Category::Queue);
  return result;
}
}  // namespace

int main() {
  std::vector<TraceEvent> events{
      event(1, EventId::ReplayBegin, 99, 700),
      event(2, EventId::ReplayPublish, 99, 700, 55, 10),
      event(3, EventId::QueuePublish, 10, 55),
      event(4, EventId::EncodeBegin, 10, 55),
      event(5, EventId::EncodeBegin, 10, 55),
      event(6, EventId::SubmitBegin, 10, 800),
      event(7, EventId::GpuCommandBufferBegin, 800, 55, 0, 10),
      // A matching sequence on another queue is not a valid join.
      event(8, EventId::QueuePublish, 11, 55),
      event(9, EventId::EncodeBegin, 12, 55),
      event(10, EventId::EncodeBegin, 12, 56),
      event(11, EventId::SubmitMember, 12, 56, 800, 10),
      event(12, EventId::CompletionDequeue, 10, 800),
  };
  auto result = build_relations(events);
  require(result.relations.size() == 6);
  require(result.relations[0].relation_id == 1);
  require(result.relations[0].type == RelationType::ReplayToQueue);
  require(result.relations[0].source_record == 1);
  require(result.relations[0].target_record == 3);
  require(result.relations[1].type == RelationType::QueueToEncode);
  require(result.relations[1].source_record == 3);
  require(result.relations[1].target_record == 4);
  require(result.relations[2].source_record == 3);
  require(result.relations[2].target_record == 5);
  require(result.relations[3].type == RelationType::EncodeToSubmit);
  require(result.relations[3].source_record == 10);
  require(result.relations[3].target_record == 6);
  require(result.relations[3].evidence_record == 11);
  require(result.relations[4].type == RelationType::SubmitToGpuCommandBuffer);
  require(result.relations[4].source_record == 6);
  require(result.relations[4].target_record == 7);
  require(result.relations[5].type == RelationType::SubmitToCompletion);
  require(result.relations[5].source_record == 6);
  require(result.relations[5].target_record == 12);
  require(result.diagnostics.unmatched_queue_publish == 1);
  require(result.diagnostics.unmatched_replay_publish == 0);
  require(result.diagnostics.unmatched_submit_begin == 0);

  // Timestamp changes do not alter exact identity joins.
  events[0].timestamp_ns = UINT64_MAX;
  events[2].timestamp_ns = 1;
  auto reordered_time = build_relations(events);
  require(reordered_time.relations.size() == result.relations.size());
  for (size_t index = 0; index < result.relations.size(); ++index) {
    require(reordered_time.relations[index].source_record == result.relations[index].source_record);
    require(reordered_time.relations[index].target_record == result.relations[index].target_record);
  }

  // Duplicate exact endpoints are diagnosed and never emitted as ambiguous
  // raw IDs or flow endpoints.
  events.push_back(event(3, EventId::QueuePublish, 10, 55));
  auto duplicate = build_relations(events);
  require(duplicate.diagnostics.duplicate_source_records == 1);
  require(duplicate.diagnostics.ambiguous_replay_publish == 1);
  require(duplicate.diagnostics.ambiguous_queue_publish == 2);
  require(duplicate.relations.size() == 3);
  require(duplicate.relations[0].type == RelationType::EncodeToSubmit);
  require(duplicate.relations[1].type == RelationType::SubmitToGpuCommandBuffer);
  require(duplicate.relations[2].type == RelationType::SubmitToCompletion);

  std::cout << "Tracing relation builder passed\n";
}
