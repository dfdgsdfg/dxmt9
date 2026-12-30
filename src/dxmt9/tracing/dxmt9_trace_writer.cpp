#include "dxmt9_trace_internal.hpp"

namespace dxmt9::tracing::detail {

uint64_t gpu_loss_total(const Session& s) noexcept {
  return s.gpu_lost_capacity.load(std::memory_order_relaxed) +
         s.gpu_invalid.load(std::memory_order_relaxed) +
         s.gpu_stale.load(std::memory_order_relaxed) +
         s.gpu_stage_lost_capacity.load(std::memory_order_relaxed) +
         s.gpu_stage_invalid.load(std::memory_order_relaxed) +
         s.gpu_stage_stale.load(std::memory_order_relaxed);
}

uint64_t native_tid() noexcept {
  uint64_t value = 0;
  (void)pthread_threadid_np(nullptr, &value);
  return value;
}

std::string escape_json(const std::string& value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (unsigned char c : value) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(static_cast<char>(c));
    } else if (c < 0x20) {
      static constexpr char hex[] = "0123456789abcdef";
      out += "\\u00";
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 15]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

[[maybe_unused]] std::string json_array(const std::vector<std::string>& values) {
  std::string result = "[";
  for (size_t i = 0; i < values.size(); ++i) {
    if (i) result.push_back(',');
    result.push_back('"');
    result += escape_json(values[i]);
    result.push_back('"');
  }
  result.push_back(']');
  return result;
}

std::string sha256_file(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  CC_SHA256_CTX context;
  CC_SHA256_Init(&context);
  std::array<char, 65536> bytes{};
  while (input) {
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const auto count = input.gcount();
    if (count > 0) CC_SHA256_Update(&context, bytes.data(), static_cast<CC_LONG>(count));
  }
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256_Final(digest, &context);
  static constexpr char hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(CC_SHA256_DIGEST_LENGTH * 2);
  for (unsigned char c : digest) {
    out.push_back(hex[c >> 4]);
    out.push_back(hex[c & 15]);
  }
  return out;
}

const char* category_name(uint8_t category) {
  static constexpr const char* names[] = {"import", "replay",     "queue", "encode", "wait",
                                          "submit", "completion", "pe",    "gpu",    "detail"};
  return category < std::size(names) ? names[category] : "unknown";
}

const char* phase_name(uint8_t phase) {
  switch (static_cast<Phase>(phase)) {
    case Phase::Instant:
      return "instant";
    case Phase::Begin:
      return "begin";
    case Phase::End:
      return "end";
    case Phase::Counter:
      return "counter";
  }
  return "instant";
}

const char* event_name(uint16_t event) {
  switch (static_cast<EventId>(event)) {
    case EventId::ImportBegin:
      return "import_begin";
    case EventId::ImportEnd:
      return "import_end";
    case EventId::ReplayBegin:
      return "replay_begin";
    case EventId::ReplayEnd:
      return "replay_end";
    case EventId::QueuePublish:
      return "queue_publish";
    case EventId::EncodeBegin:
      return "encode_begin";
    case EventId::EncodeEnd:
      return "encode_end";
    case EventId::WaitBegin:
      return "wait_begin";
    case EventId::WaitEnd:
      return "wait_end";
    case EventId::Submit:
      return "submit";
    case EventId::SubmitBegin:
      return "submit_begin";
    case EventId::Completion:
      return "completion";
    case EventId::ReplayPublish:
      return "replay_publish";
    case EventId::SubmitMember:
      return "submit_member";
    case EventId::CompletionDequeue:
      return "completion_dequeue";
    case EventId::Retire:
      return "retire";
    case EventId::RawReady:
      return "raw_ready";
    case EventId::DetailDraw:
      return "draw";
    case EventId::GpuCommandBufferBegin:
      return "gpu_command_buffer_begin";
    case EventId::GpuCommandBufferEnd:
      return "gpu_command_buffer_end";
    case EventId::QueryPollBegin:
      return "query_poll_begin";
    case EventId::QueryPollEnd:
      return "query_poll_end";
    case EventId::GpuStageBegin:
      return "gpu_stage_begin";
    case EventId::GpuStageEnd:
      return "gpu_stage_end";
    case EventId::ReplayDispatchBegin:
      return "replay_dispatch_begin";
    case EventId::ReplayDispatchEnd:
      return "replay_dispatch_end";
    case EventId::PeChunkCommitBegin:
      return "pe_chunk_commit_begin";
    case EventId::PeChunkCommitEnd:
      return "pe_chunk_commit_end";
    case EventId::PeClockCalibration:
      return "pe_clock_calibration";
    case EventId::Metric:
      return "metric";
    case EventId::Diagnostic:
      return "diagnostic";
    case EventId::DiagnosticEndpoint:
      return "diagnostic.endpoint";
    case EventId::RingWaitBegin:
      return "ring_wait_begin";
    case EventId::RingWaitEnd:
      return "ring_wait_end";
    case EventId::UploadWaitBegin:
      return "upload_wait_begin";
    case EventId::UploadWaitEnd:
      return "upload_wait_end";
    case EventId::PresentWaitBegin:
      return "present_wait_begin";
    case EventId::PresentWaitEnd:
      return "present_wait_end";
    case EventId::WorkerWaitBegin:
      return "worker_wait_begin";
    case EventId::WorkerWaitEnd:
      return "worker_wait_end";
    case EventId::ResourceWaitBegin:
      return "resource_wait_begin";
    case EventId::ResourceWaitEnd:
      return "resource_wait_end";
    case EventId::DrainWaitBegin:
      return "drain_wait_begin";
    case EventId::DrainWaitEnd:
      return "drain_wait_end";
    case EventId::DrawableWaitBegin:
      return "drawable_wait_begin";
    case EventId::DrawableWaitEnd:
      return "drawable_wait_end";
    case EventId::PresentPreAcquireWaitBegin:
      return "present_pre_acquire_wait_begin";
    case EventId::PresentPreAcquireWaitEnd:
      return "present_pre_acquire_wait_end";
    case EventId::PresentTokenWaitBegin:
      return "present_token_wait_begin";
    case EventId::PresentTokenWaitEnd:
      return "present_token_wait_end";
    case EventId::OffscreenAcquireWaitBegin:
      return "offscreen_acquire_wait_begin";
    case EventId::OffscreenAcquireWaitEnd:
      return "offscreen_acquire_wait_end";
    case EventId::PresentHitch:
      return "present_hitch";
    default:
      return "unknown";
  }
}

bool assign_gpu_tracks(std::vector<TraceEvent>& events, uint64_t generation,
                       std::chrono::steady_clock::time_point deadline) {
  using GroupKey = std::tuple<uint64_t, uint64_t, uint8_t>;
  using ScopeKey = std::tuple<uint64_t, uint64_t, uint8_t, uint64_t, uint64_t>;
  struct Interval {
    GroupKey group{};
    uint64_t begin = 0;
    uint64_t end = 0;
    uint64_t scope = 0;
    uint64_t work = 0;
    size_t color = 0;
    std::vector<size_t> members;
  };
  std::map<ScopeKey, Interval> intervals;
  std::set<uint64_t> occupied;
  for (const TraceEvent& event : events) {
    if (event.category != static_cast<uint8_t>(Category::Gpu) && event.track_id)
      occupied.insert(event.track_id);
  }
  const auto group_key = [](const TraceEvent& event) {
    const uint8_t kind = event.event_id == static_cast<uint16_t>(EventId::GpuStageBegin) ||
                                 event.event_id == static_cast<uint16_t>(EventId::GpuStageEnd)
                             ? 1u
                             : 0u;
    const uint64_t queue = event.lane_id ? event.lane_id : event.related_owner_id;
    return GroupKey{event.device_generation, queue, kind};
  };
  for (size_t i = 0; i < events.size(); ++i) {
    if ((i & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    TraceEvent& event = events[i];
    if (event.category != static_cast<uint8_t>(Category::Gpu)) continue;
    const GroupKey group = group_key(event);
    const auto [device, queue, kind] = group;
    const ScopeKey key{device, queue, kind, event.scope_id, event.work_id};
    const bool is_begin = event.phase == static_cast<uint8_t>(Phase::Begin);
    auto [it, inserted] = intervals.try_emplace(key);
    Interval& interval = it->second;
    if (inserted) {
      interval.group = group;
      interval.scope = event.scope_id;
      interval.work = event.work_id;
      interval.begin = event.timestamp_ns;
      interval.end = event.timestamp_ns;
    }
    if (is_begin) {
      interval.begin = event.timestamp_ns;
    } else {
      interval.end = event.timestamp_ns;
    }
    interval.members.push_back(i);
  }

  std::map<GroupKey, std::vector<Interval*>> by_group;
  for (auto& [key, interval] : intervals) {
    (void)key;
    by_group[interval.group].push_back(&interval);
  }
  std::map<std::pair<GroupKey, size_t>, uint64_t> track_by_lane;
  uint64_t serial = 1;
  for (auto& [group, lane_intervals] : by_group) {
    std::sort(lane_intervals.begin(), lane_intervals.end(),
              [](const Interval* left, const Interval* right) {
                return std::tie(left->begin, left->end, left->scope, left->work) <
                       std::tie(right->begin, right->end, right->scope, right->work);
              });
    std::vector<uint64_t> color_ends;
    size_t colored = 0;
    for (Interval* interval : lane_intervals) {
      if (((colored++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
      size_t color = 0;
      while (color < color_ends.size() && color_ends[color] > interval->begin)
        ++color;
      if (color == color_ends.size())
        color_ends.push_back(interval->end);
      else
        color_ends[color] = interval->end;
      interval->color = color;
      auto [track, inserted] = track_by_lane.try_emplace(std::make_pair(group, color), 0);
      if (inserted) {
        uint64_t candidate = (uint64_t{0xd9f9} << 48) | ((generation & 0xffffu) << 32) | serial++;
        while (!candidate || occupied.contains(candidate))
          ++candidate;
        occupied.insert(candidate);
        track->second = candidate;
      }
      for (size_t member : interval->members)
        events[member].track_id = track->second;
    }
  }
  return std::chrono::steady_clock::now() < deadline;
}

bool write_raw(Session& s, std::chrono::steady_clock::time_point deadline) {
  struct GuestIdentity {
    uint64_t process_id;
    uint64_t thread_id;
    uint64_t process_created;
    uint64_t thread_created;
  };
  std::ostringstream out;
  out << std::setprecision(17);
  const uint32_t pid = s.process_id;
  const uint32_t count = std::min(s.next_thread.load(), s.max_threads);
  const uint64_t generation = s.generation.load();
  std::vector<GuestIdentity> guestIdentities;
  std::vector<std::pair<uint64_t, uint64_t>> guestProcesses;
  std::vector<std::pair<uint64_t, uint64_t>> peHostThreads;
  std::set<std::tuple<uint64_t, uint64_t, uint64_t, uint64_t>> seenGuests;
  std::set<std::pair<uint64_t, uint64_t>> seenGuestProcesses;
  std::set<std::pair<uint64_t, uint64_t>> seenPeHostThreads;
  // PE batches use the admitted writer's native track. Do not redeclare that
  // track with a second, incompatible incarnation in the raw registry.
  for (uint32_t i = 0; i < count; ++i)
    seenPeHostThreads.emplace(s.threads[i].track_id, s.threads[i].native_tid);
  std::vector<TraceEvent> rawEvents;
  size_t rawEventCount = s.diagnostic_count.load();
  size_t scan = 0;
  for (uint32_t i = 0; i < count; ++i)
    rawEventCount += s.threads[i].count;
  rawEvents.reserve(rawEventCount);
  for (uint32_t i = 0; i < count; ++i) {
    const ThreadBuffer& t = s.threads[i];
    rawEvents.insert(rawEvents.end(), t.events, t.events + t.count);
  }
  rawEvents.insert(rawEvents.end(), s.diagnostic_events,
                   s.diagnostic_events + s.diagnostic_count.load());
  for (const auto& e : rawEvents) {
    if (((scan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    if (e.category != static_cast<uint8_t>(Category::Pe) &&
        !(e.guest_process_id && e.clock_frequency && e.source_timestamp))
      continue;
    const std::pair<uint64_t, uint64_t> hostThread{e.track_id, e.thread_id};
    if (seenPeHostThreads.insert(hostThread).second) peHostThreads.push_back(hostThread);
    if (!e.guest_process_id || !e.guest_thread_id || !e.process_create_time100ns ||
        !e.thread_create_time100ns)
      continue;
    const GuestIdentity identity{e.guest_process_id, e.guest_thread_id, e.process_create_time100ns,
                                 e.thread_create_time100ns};
    if (seenGuests
            .emplace(identity.process_id, identity.thread_id, identity.process_created,
                     identity.thread_created)
            .second)
      guestIdentities.push_back(identity);
    const std::pair<uint64_t, uint64_t> guestProcess{identity.process_id, identity.process_created};
    if (seenGuestProcesses.insert(guestProcess).second) guestProcesses.push_back(guestProcess);
  }
  if (!assign_gpu_tracks(rawEvents, generation, deadline)) return false;
  const detail::RelationBuildResult relationBuild = detail::build_relations(rawEvents);
  out << "{\"schema\":\"dxmt9.trace.raw.v1\",\"run_id\":\"" << escape_json(s.run_id)
      << "\",\"attempt_id\":\"" << escape_json(s.attempt_id) << "\",\"profile_id\":\""
      << escape_json(s.profile_id) << "\",\"question\":\"" << escape_json(s.question)
      << "\",\"collector\":\"engine-perfetto\","
      << "\"acquisition_contract\":\"dxmt9.observation.v1\","
      << "\"config_sha256\":\"" << s.config_sha256 << "\",\"processes\":[{\"process_id\":\"" << pid
      << "\",\"pid\":" << pid << ",\"incarnation\":\"" << generation
      << "\",\"identity_quality\":\"qualified\"}";
  for (const auto& [guestPid, created] : guestProcesses) {
    out << ",{\"process_id\":\"guest:" << guestPid << ':' << created << "\",\"pid\":\"" << guestPid
        << "\",\"incarnation\":\"" << created
        << "\",\"identity_quality\":\"qualified\",\"pid_namespace\":\"guest\",\"guest_process_id\":"
           "\""
        << guestPid << "\",\"creation_time100ns\":\"" << created << "\"}";
  }
  out << "],\"threads\":[";
  bool firstTrackDescriptor = true;
  const auto startTrackDescriptor = [&] {
    if (!firstTrackDescriptor) out << ',';
    firstTrackDescriptor = false;
  };
  for (uint32_t i = 0; i < count; ++i) {
    startTrackDescriptor();
    const ThreadBuffer& t = s.threads[i];
    out << "{\"thread_id\":\"" << t.track_id << "\",\"native_tid\":\"" << t.native_tid
        << "\",\"track_id\":\"" << t.track_id << "\",\"incarnation\":\"" << t.incarnation
        << "\",\"process_id\":\"" << pid
        << "\",\"identity_quality\":\"qualified\",\"track_kind\":\"thread\"}";
  }
  std::set<uint64_t> gpuTracks;
  std::map<uint64_t, const TraceEvent*> gpuTrackEvents;
  for (const TraceEvent& event : rawEvents)
    if (event.category == static_cast<uint8_t>(Category::Gpu) && event.track_id) {
      gpuTracks.insert(event.track_id);
      gpuTrackEvents.try_emplace(event.track_id, &event);
    }
  for (uint64_t track : gpuTracks) {
    startTrackDescriptor();
    const TraceEvent& event = *gpuTrackEvents.at(track);
    const bool stage = event.event_id == static_cast<uint16_t>(EventId::GpuStageBegin) ||
                       event.event_id == static_cast<uint16_t>(EventId::GpuStageEnd);
    out << "{\"thread_id\":\"" << track << "\",\"native_tid\":null"
        << ",\"track_id\":\"" << track << "\",\"incarnation\":\"" << generation
        << "\",\"process_id\":\"" << pid
        << "\",\"identity_quality\":\"qualified\",\"track_kind\":\"gpu\""
        << ",\"device_generation\":\"" << event.device_generation << "\",\"queue_id\":\""
        << event.lane_id << "\",\"gpu_lane_kind\":\"" << (stage ? "stage" : "command_buffer")
        << "\"}";
  }
  for (const auto& [track, nativeTid] : peHostThreads) {
    startTrackDescriptor();
    out << "{\"thread_id\":\"" << track << "\",\"native_tid\":\"" << nativeTid
        << "\",\"track_id\":\"" << track << "\",\"incarnation\":\"host-thread:" << nativeTid
        << "\",\"process_id\":\"" << pid
        << "\",\"identity_quality\":\"qualified\",\"track_kind\":\"thread\"}";
  }
  for (const GuestIdentity& identity : guestIdentities) {
    startTrackDescriptor();
    const std::string guestProcess = "guest:" + std::to_string(identity.process_id) + ':' +
                                     std::to_string(identity.process_created);
    const std::string guestThread = "guest:" + std::to_string(identity.process_id) + ':' +
                                    std::to_string(identity.process_created) + ':' +
                                    std::to_string(identity.thread_id) + ':' +
                                    std::to_string(identity.thread_created);
    out << "{\"thread_id\":\"" << guestThread << "\",\"native_tid\":null,\"track_id\":\""
        << guestThread << "\",\"incarnation\":\"" << identity.thread_created
        << "\",\"process_id\":\"" << guestProcess
        << "\",\"identity_quality\":\"qualified\",\"tid_namespace\":\"guest\",\"guest_tid\":\""
        << identity.thread_id << "\"}";
  }
  uint64_t nativeCount = 0;
  uint64_t peCount = 0;
  uint64_t gpuCount = 0;
  size_t countScan = 0;
  for (const auto& e : rawEvents) {
    if (((countScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    switch (static_cast<Category>(e.category)) {
      case Category::Pe:
        ++peCount;
        break;
      case Category::Gpu:
        ++gpuCount;
        break;
      default:
        ++nativeCount;
        break;
    }
  }
  const mach_timebase_info_data_t timebase = [] {
    mach_timebase_info_data_t value{};
    mach_timebase_info(&value);
    return value;
  }();
  const uint64_t resolutionNs =
      timebase.denom ? std::max<uint64_t>(1, (timebase.numer + timebase.denom - 1) / timebase.denom)
                     : 1;
  out << "],\"clocks\":[{\"clock_id\":\"3\",\"unit\":\"ns\","
         "\"kind\":\"monotonic\",\"api\":\"mach_absolute_time\","
         "\"source\":\"mach_absolute_time\",\"domain\":\"native-monotonic\","
         "\"resolution_ns\":\""
      << resolutionNs << "\",\"uncertainty_ns\":\"" << resolutionNs
      << "\",\"alignment\":\"qualified\"}";
  std::set<uint32_t> seenClockIds{0, 3};
  size_t clockScan = 0;
  for (const TraceEvent& e : rawEvents) {
    if (((clockScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    if (!seenClockIds.insert(e.clock_id).second) continue;
    out << ",{\"clock_id\":\"" << e.clock_id << "\",\"unit\":\"ticks\","
        << "\"kind\":\"external_counter\",\"api\":\"external\","
        << "\"source\":\"external\",\"domain\":\"external-counter\","
        << "\"resolution_ns\":\"unknown\",\"uncertainty_ns\":\"" << e.uncertainty_ns
        << "\",\"frequency\":\"" << e.clock_frequency << "\",\"alignment\":\"unqualified\"}";
  }
  out << "],\"clock_calibrations\":[";
  bool firstCalibration = true;
  std::set<std::pair<uint64_t, uint64_t>> seenGpuCalibrations;
  size_t calibrationScan = 0;
  for (const TraceEvent& e : rawEvents) {
    if (((calibrationScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline)
      return false;
    const bool peCalibration = e.event_id == static_cast<uint16_t>(EventId::PeClockCalibration);
    const bool pePointCalibration = e.calibration_id != 0 && e.guest_process_id &&
                                    e.clock_frequency && e.source_timestamp && !peCalibration;
    const bool gpuCalibration = e.event_id == static_cast<uint16_t>(EventId::GpuStageBegin) ||
                                e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferBegin);
    if (gpuCalibration && !e.calibration_id && e.calibration_scale == 0.0 &&
        e.calibration_offset == 0.0)
      continue;
    if (!peCalibration && !pePointCalibration && !gpuCalibration) continue;
    if (gpuCalibration) {
      if (!seenGpuCalibrations.emplace(e.source_clock_id, e.calibration_id).second) continue;
    }
    if (!firstCalibration) out << ',';
    firstCalibration = false;
    out << "{\"kind\":\"" << ((peCalibration || pePointCalibration) ? "qpc" : "gpu")
        << "\",\"mapping_kind\":\""
        << (pePointCalibration ? "point_bracket"
            : peCalibration ? "bracket"
                            : (e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferBegin)
                                   ? "host_api_identity"
                                   : "two_anchor"))
        << "\",\"calibration_id\":\"" << e.calibration_id << "\",\"source_order\":\"" << e.work_id
        << "\",\"source_clock_id\":\"" << e.source_clock_id << "\",\"source_ticks\":\""
        << e.source_timestamp << "\",\"source_before\":\""
        << (peCalibration ? e.arg0 : e.calibration_source_first) << "\",\"source_after\":\""
        << (peCalibration ? e.arg1 : e.calibration_source_second) << "\",\"host_ns\":\""
        << e.timestamp_ns << "\",\"host_clock_id\":\"" << e.clock_id << "\",\"host_before_ns\":\""
        << (peCalibration ? e.timestamp_ns : e.calibration_host_first_ns)
        << "\",\"host_after_ns\":\""
        << (peCalibration ? e.timestamp_ns : e.calibration_host_second_ns) << "\",\"frequency\":\""
        << e.clock_frequency << "\",\"scale\":\"" << e.calibration_scale << "\",\"offset_ns\":\""
        << e.calibration_offset << "\",\"valid_begin\":\""
        << (peCalibration ? e.arg0 : e.calibration_valid_begin) << "\",\"valid_end\":\""
        << (peCalibration ? e.arg1 : e.calibration_valid_end) << "\",\"error_ns\":\""
        << e.uncertainty_ns << '"';
    if (pePointCalibration) out << ",\"resolution_ns\":\"" << e.calibration_resolution_ns << '"';
    out << '}';
  }
  out << "],\"qualification_policy\":{\"max_clock_error_ns\":\"" << s.max_clock_error_ns << "\"},"
      << "\"window\":{\"start_ns\":\"" << s.started_ns << "\",\"end_ns\":\"" << s.stopped_ns
      << "\",\"clock_id\":\"3\""
      << ",\"closed\":true},\"loss\":{\"total\":\"" << (s.total_dropped.load() + gpu_loss_total(s))
      << "\"},\"coverage\":{"
         "\"native_engine\":{\"observed\":\""
      << nativeCount << "\",\"population\":\"" << nativeCount << "\"},"
      << "\"pe\":{\"observed\":\"" << peCount << "\",\"population\":\"" << peCount << "\"},"
      << "\"gpu\":{\"observed\":\"" << gpuCount << "\",\"population\":\"" << gpuCount
      << "\"}},\"relations\":[";
  for (size_t i = 0; i < relationBuild.relations.size(); ++i) {
    const detail::TraceRelation& relation = relationBuild.relations[i];
    if (i) out << ',';
    out << "{\"relation_id\":\"" << relation.relation_id << "\",\"source_event\":\""
        << relation.source_record << "\",\"target_event\":\"" << relation.target_record << '"';
    if (relation.evidence_record)
      out << ",\"evidence_record\":\"" << relation.evidence_record << '"';
    out << ",\"type\":\"" << detail::relation_type_name(relation.type)
        << "\",\"evidence\":\"observed_binding\",\"flow\":true}";
  }
  const detail::RelationDiagnostics& diagnostics = relationBuild.diagnostics;
  out << "],\"relation_requirements\":[";
  bool firstRelationRequirement = true;
  const auto addRelationRequirement = [&](bool applicable, const char* name) {
    if (!applicable) return;
    if (!firstRelationRequirement) out << ',';
    firstRelationRequirement = false;
    out << '"' << name << '"';
  };
  const auto categorySelected = [&](Category category) {
    return (s.category_mask & (uint32_t{1} << static_cast<uint8_t>(category))) != 0;
  };
  addRelationRequirement(categorySelected(Category::Replay) && categorySelected(Category::Queue),
                         "replay_queue");
  addRelationRequirement(categorySelected(Category::Queue) && categorySelected(Category::Encode),
                         "queue_encode");
  addRelationRequirement(categorySelected(Category::Encode) && categorySelected(Category::Submit),
                         "encode_submit");
  addRelationRequirement(
      categorySelected(Category::Submit) && categorySelected(Category::Completion),
      "submit_completion");
  addRelationRequirement(s.gpu_requested && s.gpu_initialized, "submit_gpu");
  out << "],\"relation_diagnostics\":{\"unmatched_replay_publish\":\""
      << diagnostics.unmatched_replay_publish << "\",\"ambiguous_replay_publish\":\""
      << diagnostics.ambiguous_replay_publish << "\",\"unmatched_queue_publish\":\""
      << diagnostics.unmatched_queue_publish << "\",\"ambiguous_queue_publish\":\""
      << diagnostics.ambiguous_queue_publish << "\",\"unmatched_encode_begin\":\""
      << diagnostics.unmatched_encode_begin << "\",\"unmatched_submit_begin\":\""
      << diagnostics.unmatched_submit_begin << "\",\"ambiguous_submit_begin\":\""
      << diagnostics.ambiguous_submit_begin << "\",\"unmatched_submit_member\":\""
      << diagnostics.unmatched_submit_member << "\",\"ambiguous_submit_member\":\""
      << diagnostics.ambiguous_submit_member << "\",\"unmatched_gpu_command_buffer\":\""
      << diagnostics.unmatched_gpu_command_buffer << "\",\"ambiguous_gpu_command_buffer\":\""
      << diagnostics.ambiguous_gpu_command_buffer << "\",\"unmatched_completion_dequeue\":\""
      << diagnostics.unmatched_completion_dequeue << "\",\"ambiguous_completion_dequeue\":\""
      << diagnostics.ambiguous_completion_dequeue << "\",\"duplicate_source_records\":\""
      << diagnostics.duplicate_source_records << "\"}}\n";
  size_t eventScan = 0;
  for (const TraceEvent& e : rawEvents) {
    if (((eventScan++) & 0xffu) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
    out << "{\"event_id\":\"" << e.source_record
        << "\",\"collector\":\"engine-perfetto\",\"track_kind\":\""
        << (e.category == static_cast<uint8_t>(Category::Gpu) ? "gpu" : "thread") << "\","
        << "\"source_record\":\"" << e.source_record << "\",\"source_order\":\"" << e.source_record
        << "\",\"generation\":\"" << generation << "\",\"process_id\":\""
        << (e.process_id ? e.process_id : pid) << "\",\"thread_id\":\""
        << (e.track_id ? e.track_id : e.thread_id) << "\",\"native_tid\":";
    if (e.category == static_cast<uint8_t>(Category::Gpu))
      out << "null";
    else
      out << '"' << e.thread_id << '"';
    out << ",\"clock_id\":\"" << e.clock_id << "\",\"timestamp_ns\":\"" << e.timestamp_ns
        << "\",\"event_type\":" << e.event_id << ",\"category\":\"" << category_name(e.category)
        << "\",\"name\":\""
        << escape_json(e.diagnostic_schema[0] ? e.diagnostic_schema : event_name(e.event_id))
        << "\",\"phase\":\"" << phase_name(e.phase) << "\",\"scope_id\":\"" << e.scope_id
        << "\",\"work_ids\":[";
    if (e.work_id) out << '"' << e.work_id << '"';
    out << "],\"track_id\":\"" << (e.track_id ? e.track_id : e.thread_id) << "\",\"timestamp\":\""
        << e.timestamp_ns << "\",\"kind\":\"" << phase_name(e.phase) << "\",\"attrs\":{\"name\":\""
        << escape_json(e.diagnostic_schema[0] ? e.diagnostic_schema : event_name(e.event_id))
        << "\",\"category\":\"" << category_name(e.category) << "\",\"native_tid\":";
    if (e.category == static_cast<uint8_t>(Category::Gpu))
      out << "null";
    else
      out << '"' << e.thread_id << '"';
    out << ",\"observation_store\":\"observations.sqlite\""
        << ",\"arg0\":\"" << e.arg0 << "\",\"arg1\":\"" << e.arg1 << "\"";
    if (e.observation_kind)
      out << ",\"acquisition_version\":\"1\",\"observation_source\":\""
          << observations::source_name(e.observation_kind) << "\",\"observation_record\":\""
          << e.observation_record << "\",\"observation_timestamp_kind\":\""
          << observations::timestamp_kind(e.observation_kind, e.observation_mode) << "\"";
    if (e.observation_kind >= 3 && e.observation_kind <= 6) {
      const auto field = observations::field(e.observation_kind, e.observation_field);
      out << ",\"observation_field\":\"" << field.name << "\",\"observation_value\":\""
          << e.metric_value << "\",\"observation_unit\":\"" << field.unit
          << "\",\"observation_aggregation\":\"" << field.aggregation << "\",\"observer_mode\":\""
          << e.observation_mode << "\",\"timing_stride\":\"" << e.observation_stride << "\"";
    }
    if (e.diagnostic_parts) {
      out << ",\"diagnostic_schema\":\"" << escape_json(e.diagnostic_schema)
          << "\",\"diagnostic_display\":\""
          << escape_json(e.observation_mode >= 4
                             ? "typed-u64-le"
                             : observations::diagnostic_display(e.diagnostic_payload))
          << "\",\"diagnostic_payload\":\""
          << observations::diagnostic_hex(std::string_view(
                 e.diagnostic_payload,
                 e.observation_mode >= 4 ? e.diagnostic_size : std::strlen(e.diagnostic_payload)))
          << "\",\"diagnostic_part\":\"" << e.diagnostic_part << "\",\"diagnostic_parts\":\""
          << e.diagnostic_parts << "\",\"diagnostic_encoding\":\"" << e.observation_mode
          << "\",\"diagnostic_value\":\"" << e.metric_value << "\"";
      observations::expand_typed_fields(e, [&](const std::string& key, const std::string& value) {
        out << ",\"" << key << "\":\"" << value << "\"";
      });
    }
    if (e.phase == static_cast<uint8_t>(Phase::Counter))
      out << ",\"counter_value\":\"" << e.metric_value << "\",\"metric_id\":\"" << e.metric_id
          << "\",\"unit\":\"" << escape_json(metric_unit(e)) << "\",\"track_name\":\""
          << escape_json(metric_track_name(e)) << "\"";
    out << "},\"owner_id\":\"" << e.arg0 << "\",\"related_id\":\"" << e.arg1
        << "\",\"uncertainty_ns\":\"" << e.uncertainty_ns << "\",\"clock_frequency\":\""
        << e.clock_frequency << "\",\"source_clock_id\":\"" << e.source_clock_id
        << "\",\"calibration_id\":\"" << e.calibration_id << "\"";
    if (e.related_owner_id) out << ",\"relation_queue_identity\":\"" << e.related_owner_id << '"';
    uint64_t queueId = e.related_owner_id;
    switch (static_cast<EventId>(e.event_id)) {
      case EventId::QueuePublish:
      case EventId::EncodeBegin:
      case EventId::EncodeEnd:
      case EventId::SubmitBegin:
      case EventId::Submit:
      case EventId::SubmitMember:
      case EventId::Retire:
        if (!queueId) queueId = e.arg0;
        break;
      default:
        break;
    }
    if (queueId) out << ",\"queue_id\":\"" << queueId << '"';
    if (e.device_generation) out << ",\"device_generation\":\"" << e.device_generation << '"';
    if (e.lane_id) out << ",\"lane_id\":\"" << e.lane_id << '"';
    if (e.guest_process_id) out << ",\"guest_process_id\":\"" << e.guest_process_id << '"';
    if (e.guest_thread_id) out << ",\"guest_thread_id\":\"" << e.guest_thread_id << '"';
    if (e.process_create_time100ns)
      out << ",\"process_create_time100ns\":\"" << e.process_create_time100ns << '"';
    if (e.thread_create_time100ns)
      out << ",\"thread_create_time100ns\":\"" << e.thread_create_time100ns << '"';
    if (e.source_timestamp) out << ",\"source_timestamp\":\"" << e.source_timestamp << '"';
    if (e.calibration_scale != 0.0)
      out << ",\"calibration_scale\":\"" << e.calibration_scale << '"';
    if (e.calibration_offset != 0.0)
      out << ",\"calibration_offset\":\"" << e.calibration_offset << '"';
    if (e.calibration_resolution_ns)
      out << ",\"calibration_resolution_ns\":\"" << e.calibration_resolution_ns << '"';
    if (e.calibration_source_first || e.calibration_source_second || e.calibration_scale != 0.0 ||
        e.calibration_offset != 0.0) {
      out << ",\"calibration_source_first\":\"" << e.calibration_source_first
          << "\",\"calibration_host_first_ns\":\"" << e.calibration_host_first_ns
          << "\",\"calibration_source_second\":\"" << e.calibration_source_second
          << "\",\"calibration_host_second_ns\":\"" << e.calibration_host_second_ns
          << "\",\"calibration_valid_begin\":\"" << e.calibration_valid_begin
          << "\",\"calibration_valid_end\":\"" << e.calibration_valid_end << '"';
    }
    if (e.category == static_cast<uint8_t>(Category::Gpu)) {
      const bool commandBuffer =
          e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferBegin) ||
          e.event_id == static_cast<uint16_t>(EventId::GpuCommandBufferEnd);
      out << ",\"source_timestamp_unit\":\"" << (commandBuffer ? "ns" : "ticks") << '"';
      if (commandBuffer) {
        out << ",\"source_api\":\"MTL4CommitFeedback::"
            << (e.phase == static_cast<uint8_t>(Phase::Begin) ? "GPUStartTime" : "GPUEndTime")
            << "\"";
      } else {
        const bool isBegin = (e.phase == static_cast<uint8_t>(Phase::Begin));
        const char* stageEndpoint = isBegin ? "startOfVertex" : "endOfFragment";
        switch (static_cast<GpuStageKind>(e.arg1)) {
          case GpuStageKind::BlitCompute:
            stageEndpoint = isBegin ? "computeBlitBegin" : "computeBlitEnd";
            break;
          case GpuStageKind::AuxRenderPass:
            stageEndpoint = isBegin ? "auxStartOfVertex" : "auxEndOfFragment";
            break;
          case GpuStageKind::FusedSubpass:
            stageEndpoint = isBegin ? "subpassStartOfVertex" : "subpassEndOfFragment";
            break;
          case GpuStageKind::RenderPass:
          default:
            break;
        }
        out << ",\"source_api\":\"MTL4CounterHeap::timestamp " << stageEndpoint << "\"";
      }
    }
    if (e.category == static_cast<uint8_t>(Category::Pe) ||
        (e.guest_process_id && e.clock_frequency && e.source_timestamp)) {
      out << ",\"source_timestamp_unit\":\"ticks\","
          << "\"source_api\":\"QueryPerformanceCounter\","
          << "\"native_observation\":{\"source_order\":\"" << e.work_id
          << "\",\"host_process_id\":\"" << (e.process_id ? e.process_id : pid)
          << "\",\"host_thread_id\":\"" << e.thread_id << "\"}";
    }
    const char* bindingKind = e.event_id == static_cast<uint16_t>(EventId::ReplayPublish)
                                  ? "raw_publication"
                                  : (e.event_id == static_cast<uint16_t>(EventId::SubmitMember)
                                         ? "completion_source_membership"
                                         : nullptr);
    if (bindingKind) {
      out << ",\"binding_kind\":\"" << bindingKind << '"';
    }
    out << "}\n";
  }
  const std::string text = out.str();
  if (std::chrono::steady_clock::now() >= deadline) return false;
  detail::AtomicArtifact artifact(s.raw_path);
  return artifact.open() && artifact.write(text) && artifact.commit();
}

bool publish_receipt(Session& s, const char* status, const char* flush_status,
                     uint64_t sdk_lost_packets, uint64_t sdk_overwritten_bytes,
                     uint64_t sdk_discarded_chunks, bool include_buffer_counts) noexcept {
  try {
    struct stat artifact_stat{};
    struct stat raw_stat{};
    const bool artifact_exists = stat(s.pftrace_path.c_str(), &artifact_stat) == 0;
    const bool raw_exists = stat(s.raw_path.c_str(), &raw_stat) == 0;
    const uint32_t thread_count =
        include_buffer_counts ? std::min(s.next_thread.load(), s.max_threads) : 0;
    std::array<uint64_t, static_cast<size_t>(Category::Count)> category_counts{};
    uint64_t event_count = 0;
    uint64_t event_drops = 0;
    if (include_buffer_counts) {
      for (uint32_t i = 0; i < thread_count; ++i) {
        const ThreadBuffer& t = s.threads[i];
        event_count += t.count;
        event_drops += t.dropped;
        for (uint32_t j = 0; j < t.count; ++j) {
          const uint8_t category = t.events[j].category;
          if (category < category_counts.size()) ++category_counts[category];
        }
      }
    }
    if (include_buffer_counts) {
      event_count += s.diagnostic_count.load();
      for (uint32_t i = 0; i < s.diagnostic_count.load(); ++i) {
        const auto category = s.diagnostic_events[i].category;
        if (category < category_counts.size()) ++category_counts[category];
      }
    }
    const trace::gpu::Counters gpuCounters{
        .selected = s.gpu_valid_samples.load(std::memory_order_relaxed),
        .completed = s.gpu_calibrated_samples.load(std::memory_order_relaxed),
        .lostCapacity = s.gpu_lost_capacity.load(std::memory_order_relaxed),
        .invalid = s.gpu_invalid.load(std::memory_order_relaxed),
        .stale = s.gpu_stale.load(std::memory_order_relaxed)};
    const trace::gpu::StageCounters stage{.selected = s.gpu_stage_samples.load(),
                                          .resolved = s.gpu_stage_resolved.load(),
                                          .lostCapacity = s.gpu_stage_lost_capacity.load(),
                                          .invalid = s.gpu_stage_invalid.load(),
                                          .stale = s.gpu_stage_stale.load()};
    const uint64_t gpu_valid_samples = s.gpu_valid_samples.load(std::memory_order_relaxed);
    const uint64_t gpu_calibrated_samples =
        s.gpu_calibrated_samples.load(std::memory_order_relaxed);
    const uint64_t gpu_loss = gpuCounters.lostCapacity + gpuCounters.invalid + gpuCounters.stale +
                              stage.lostCapacity + stage.invalid + stage.stale;
    const bool encoder_stage_requested =
        s.gpu_level.load(std::memory_order_acquire) == trace::gpu::Level::EncoderStage;
    const bool timing_samples_resolved =
        encoder_stage_requested ? stage.selected != 0 && stage.resolved != 0 && gpu_loss == 0
                                : gpu_calibrated_samples != 0 && gpu_loss == 0;
    const char* metal_timing_status =
        s.gpu_initialized && timing_samples_resolved
            ? "complete"
            : ((gpu_valid_samples != 0 || stage.selected != 0 || gpu_loss != 0) ? "failed"
                                                                                : "unavailable");
    const uint64_t loss_total = s.total_dropped.load() + gpu_loss + sdk_lost_packets +
                                sdk_overwritten_bytes + sdk_discarded_chunks;
    std::vector<std::string> resolved;
    bool requiredCategoriesPresent = true;
    std::ostringstream applicability;
    applicability << '{';
    for (size_t i = 0; i < s.categories.size(); ++i) {
      const std::string& category = s.categories[i];
      uint64_t count = 0;
      if (category == "gpu")
        count = category_counts[static_cast<size_t>(Category::Gpu)];
      else if (category == "pe")
        count = category_counts[static_cast<size_t>(Category::Pe)];
      else if (category == "import")
        count = category_counts[static_cast<size_t>(Category::Import)];
      else if (category == "replay")
        count = category_counts[static_cast<size_t>(Category::Replay)];
      else if (category == "queue")
        count = category_counts[static_cast<size_t>(Category::Queue)];
      else if (category == "encode")
        count = category_counts[static_cast<size_t>(Category::Encode)];
      else if (category == "wait")
        count = category_counts[static_cast<size_t>(Category::Wait)];
      else if (category == "submit")
        count = category_counts[static_cast<size_t>(Category::Submit)];
      else if (category == "completion")
        count = category_counts[static_cast<size_t>(Category::Completion)];
      else if (category == "detail")
        count = category_counts[static_cast<size_t>(Category::Detail)];
      const bool required = std::find(s.required_categories.begin(), s.required_categories.end(),
                                      category) != s.required_categories.end();
      const bool required_missing = required && count == 0;
      requiredCategoriesPresent &= !required_missing;
      if (!required_missing) resolved.push_back(category);
      if (i) applicability << ',';
      applicability << '"' << escape_json(category) << "\":{\"status\":\""
                    << (required_missing ? "failed" : (count ? "observed" : "not_applicable"))
                    << "\",\"count\":" << count << '}';
    }
    applicability << '}';
    std::ostringstream optional;
    optional << '{';
    for (size_t i = 0; i < s.optional_collectors.size(); ++i) {
      if (i) optional << ',';
      const auto& collector = s.optional_collectors[i];
      const bool observed =
          collector == "metal-timing"
              ? timing_samples_resolved
              : (collector == "pe-events" ? category_counts[static_cast<size_t>(Category::Pe)] != 0
                                          : false);
      const char* collector_status = collector == "metal-timing"
                                         ? metal_timing_status
                                         : (observed ? "complete" : "unavailable");
      optional << '"' << escape_json(collector) << "\":{\"status\":\"" << collector_status << "\"}";
    }
    optional << '}';
    std::ostringstream out;
    out << "{\"schema\":\"dxmt9.trace.receipt.v1\",\"run_id\":\"" << escape_json(s.run_id)
        << "\",\"attempt_id\":\"" << escape_json(s.attempt_id) << "\",\"profile_id\":\""
        << escape_json(s.profile_id) << "\",\"config_sha256\":\"" << s.config_sha256
        << "\",\"status\":\"" << status << "\",\"started\":\"" << s.started_ns
        << "\",\"stopped\":\"" << s.stopped_ns
        << "\",\"acquisition_contract\":\"dxmt9.observation.v1\""
        << ",\"proof_required\":true,\"generation\":\"" << s.generation.load()
        << "\",\"completion_proof\":{\"path\":\""
        << escape_json(s.receipt_path + ".completion.json")
        << "\",\"required\":true,\"publication\":\"after-decision-outside-budget\"}"
        << ",\"window\":{\"closed\":true,\"mode\":\"duration\"}"
        << ",\"counts\":{\"engine_events\":";
    if (include_buffer_counts)
      out << '"' << event_count << '"';
    else
      out << "null";
    out << ",\"threads\":\"" << s.next_thread.load() << "\",\"pe_events\":";
    if (include_buffer_counts)
      out << '"' << category_counts[static_cast<size_t>(Category::Pe)] << '"';
    else
      out << "null";
    out << ",\"gpu_events\":";
    if (include_buffer_counts)
      out << '"' << category_counts[static_cast<size_t>(Category::Gpu)] << '"';
    else
      out << "null";
    struct stat spool_stat{};
    const bool spool_closed = s.asynchronous && s.drain_done.load(std::memory_order_acquire);
    const bool spool_exists = spool_closed && stat(s.spool_path.c_str(), &spool_stat) == 0;
    out << "},\"transport\":{\"mode\":\"" << (s.asynchronous ? "async" : "deferred")
        << "\",\"batch_events\":" << s.batch_events
        << ",\"service_interval_ms\":" << s.service_interval_ms
        << ",\"transport_events\":" << s.requested_transport_events
        << "},\"raw_spool_artifact\":{\"path\":\""
        << escape_json(s.asynchronous ? s.spool_path : "")
        << "\",\"bytes\":" << (spool_exists ? static_cast<uint64_t>(spool_stat.st_size) : 0)
        << ",\"sha256\":\"" << (spool_exists ? sha256_file(s.spool_path) : "")
        << "\"},\"drain\":{\"mode\":\"" << (s.asynchronous ? "async" : "deferred")
        << "\",\"topology\":\""
        << (s.asynchronous ? "producer-blocks-worker-binary-spool-canonical-export-after-close"
                           : "retained-events-canonical-export-after-close")
        << "\",\"batch_events\":" << s.batch_events
        << ",\"service_interval_ms\":" << s.service_interval_ms
        << ",\"transport_events\":" << s.transport_events << ",\"report_batch_capacity\":"
        << (s.asynchronous ? (s.transport_events - s.max_threads * 2 * s.batch_events) / 2
                           : s.diagnostic_capacity)
        << ",\"producer_notifications\":0,\"worker_done\":"
        << (s.drain_done.load(std::memory_order_acquire) ? "true" : "false") << ",\"spool_path\":\""
        << escape_json(s.asynchronous ? s.spool_path : "")
        << "\",\"spool_events\":" << s.spool_events.load(std::memory_order_relaxed)
        << ",\"spool_failed\":"
        << (s.drain_failed.load(std::memory_order_acquire) ? "true" : "false")
        << "},\"resource_bounds\":{\"report_scratch_bytes\":\""
        << uint64_t(kReportScratchEvents) * sizeof(TraceEvent)
        << "\",\"transport_storage_bytes\":\"" << uint64_t(s.transport_events) * sizeof(TraceEvent)
        << "\",\"event_storage_bytes\":\""
        << static_cast<uint64_t>(s.max_events) * sizeof(TraceEvent) << "\",\"sdk_buffer_bytes\":\""
        << s.max_bytes << "\",\"cold_event_copy_count\":\"2\",\"events_per_copy_max\":\""
        << s.max_events << "\",\"diagnostic_event_slots_max\":\"" << s.diagnostic_capacity
        << "\",\"thread_slots_max\":\"" << s.max_threads << "\",\"cold_auxiliary_items_max\":\""
        << s.max_events << "\"},\"loss\":{\"total\":\"" << loss_total << "\",\"event_overflow\":";
    if (include_buffer_counts)
      out << '"' << event_drops << '"';
    else
      out << "null";
    out << ",\"thread_overflow\":\"" << (s.next_thread.load() > s.max_threads ? 1 : 0)
        << "\",\"sdk_lost_packets\":";
    if (include_buffer_counts)
      out << '"' << sdk_lost_packets << '"';
    else
      out << "null";
    out << ",\"sdk_overwritten_bytes\":";
    if (include_buffer_counts)
      out << '"' << sdk_overwritten_bytes << '"';
    else
      out << "null";
    out << ",\"sdk_discarded_chunks\":";
    if (include_buffer_counts)
      out << '"' << sdk_discarded_chunks << '"';
    else
      out << "null";
    out << ",\"gpu_capacity\":\"" << (gpuCounters.lostCapacity + stage.lostCapacity)
        << "\",\"gpu_invalid\":\"" << (gpuCounters.invalid + stage.invalid) << "\",\"gpu_stale\":\""
        << (gpuCounters.stale + stage.stale)
        << "\"},\"categories_requested\":" << json_array(s.categories)
        << ",\"categories_resolved\":" << json_array(resolved)
        << ",\"applicability\":" << applicability.str()
        << ",\"collector_status\":{\"engine-perfetto\":{\"status\":\""
        << ((std::strcmp(status, "complete") == 0 && requiredCategoriesPresent) ? "complete"
                                                                                : "failed")
        << "\"},\"metal-timing\":{\"status\":\"" << metal_timing_status
        << "\"}},\"optional_collectors\":" << optional.str()
        << ",\"sdk\":{\"enabled\":" << (DXMT9_HAS_PERFETTO ? "true" : "false") << ",\"revision\":\""
        << kSdkRevision << "\",\"digest\":\"" << kSdkDigest << "\",\"license\":\"Apache-2.0\"}"
        << ",\"gpu\":{\"requested\":" << (s.gpu_requested ? "true" : "false")
        << ",\"required\":" << (s.gpu_required ? "true" : "false")
        << ",\"attached\":" << (s.gpu_initialized ? "true" : "false") << ",\"status\":\""
        << (!s.gpu_requested
                ? "not_requested"
                : (s.gpu_initialized ? "attached"
                                     : (s.gpu_attach_attempted ? "unavailable" : "not_attached")))
        << "\"},\"flush\":{\"status\":\"" << flush_status << "\"}"
        << ",\"artifact\":{\"path\":\"" << escape_json(s.pftrace_path)
        << "\",\"bytes\":" << (artifact_exists ? static_cast<uint64_t>(artifact_stat.st_size) : 0)
        << ",\"sha256\":\"" << (artifact_exists ? sha256_file(s.pftrace_path) : "")
        << "\"},\"raw_artifact\":{\"path\":\"" << escape_json(s.raw_path)
        << "\",\"bytes\":" << (raw_exists ? static_cast<uint64_t>(raw_stat.st_size) : 0)
        << ",\"sha256\":\"" << (raw_exists ? sha256_file(s.raw_path) : "") << "\"}";
    if (s.trigger_wait.load(std::memory_order_relaxed) || s.fired_trigger_seq != 0u) {
      const bool fired =
          s.trigger_fired.load(std::memory_order_relaxed) || s.fired_trigger_seq != 0u;
      out << ",\"trigger_fired\":" << (fired ? "true" : "false");
      if (fired) {
        out << ",\"fired_trigger\":{\"fire_seq\":\"" << s.fired_trigger_seq
            << "\",\"rule_id\":" << s.fired_trigger_rule_id
            << ",\"kind\":" << static_cast<uint32_t>(s.fired_trigger_kind) << '}';
      }
    }
    out << "}\n";
    const std::string text = out.str();
    detail::AtomicArtifact artifact(s.receipt_path);
    return artifact.open() && artifact.write(text) && artifact.commit();
  } catch (...) {
    return false;
  }
}

}  // namespace dxmt9::tracing::detail
