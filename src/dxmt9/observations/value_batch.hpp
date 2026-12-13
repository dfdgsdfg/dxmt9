#pragma once

#include "diagnostic_sink.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace dxmt9::observations {

// Shutdown reports are acquired into a fixed snapshot, then projected as one
// contiguous trace batch. Contention and overflow lose the whole report.
class ValueBatch {
public:
  static constexpr std::size_t capacity = 3072;

  explicit ValueBatch(const DiagnosticContext& context) noexcept : context_(context) {
    if (!context_.generation) return;
    for (auto& slot : slots()) {
      bool expected = false;
      if (slot.busy.compare_exchange_strong(expected, true, std::memory_order_acquire)) {
        slot_ = &slot;
        slot_->count = 0;
        break;
      }
    }
    if (!slot_) diagnostic_loss(context_.generation);
  }

  ValueBatch(const ValueBatch&) = delete;
  ValueBatch& operator=(const ValueBatch&) = delete;

  ~ValueBatch() {
    if (slot_) slot_->busy.store(false, std::memory_order_release);
  }

  void value(Source source, std::string_view key, std::uint64_t value,
             const char* semantics) noexcept {
    if (!context_.generation || failed_) return;
    if (!slot_ || slot_->count == capacity || key.size() >= 128) {
      failed_ = true;
      return;
    }
    if (!semantics) {
      failed_ = true;
      return;
    }
    const auto meaning = parseSemantics(semantics);
    if (!meaning) {
      failed_ = true;
      return;
    }
    auto& record = slot_->records[slot_->count++];
    record.source = source;
    record.value = value;
    record.semantics = *meaning;
    std::memcpy(record.key, key.data(), key.size());
    record.key[key.size()] = '\0';
  }

  void commit() noexcept {
    if (!context_.generation || committed_) return;
    committed_ = true;
    if (!slot_ || failed_) {
      if (slot_) diagnostic_loss(context_.generation);
      return;
    }
    for (std::size_t i = 0; i < slot_->count; ++i) {
      const auto& record = slot_->records[i];
      auto& event = slot_->events[i];
      event = diagnostic_event(record.source, context_);
      std::memcpy(event.diagnostic_schema, record.key, std::strlen(record.key));
      const char* semantics = semanticsText(record.semantics);
      const std::size_t semanticsLen = std::strlen(semantics);
      std::memcpy(event.diagnostic_payload, semantics, semanticsLen + 1);
      event.metric_value = record.value;
      event.observation_mode = 2;
      if (record.value <= INT64_MAX && record.semantics != Semantics::LatestId) {
        event.phase = static_cast<std::uint8_t>(tracing::Phase::Counter);
        event.metric_id = static_cast<std::uint16_t>(tracing::Metric::DiagnosticValue);
      }
      event.diagnostic_parts = 1;
    }
    if (slot_->count &&
        !tracing::emit_observations({slot_->events.data(), slot_->count}, context_.generation)) {
      diagnostic_loss(context_.generation);
    }
  }

private:
  enum class Semantics : std::uint8_t {
    BytesCumulative,
    CountCumulative,
    PercentilePopulation,
    LatestId,
    IntegerSourceDefined,
    PercentileRingNs,
    SourceDefinedNs,
    LatestPixels,
  };

  struct ValueRecord {
    Source source{};
    std::uint64_t value = 0;
    Semantics semantics{};
    char key[128]{};
  };

  struct Slot {
    std::atomic<bool> busy{false};
    std::array<ValueRecord, capacity> records{};
    std::array<tracing::TraceEvent, capacity> events{};
    std::size_t count = 0;
  };

  static const char* semanticsText(Semantics semantics) noexcept {
    switch (semantics) {
      case Semantics::BytesCumulative:
        return "bytes:cumulative";
      case Semantics::CountCumulative:
        return "count:cumulative";
      case Semantics::PercentilePopulation:
        return "count:percentile-population";
      case Semantics::LatestId:
        return "id:latest";
      case Semantics::IntegerSourceDefined:
        return "integer:source-defined";
      case Semantics::PercentileRingNs:
        return "ns:percentile-ring";
      case Semantics::SourceDefinedNs:
        return "ns:source-defined";
      case Semantics::LatestPixels:
        return "pixels:latest";
    }
    return "";
  }

  static std::optional<Semantics> parseSemantics(std::string_view text) noexcept {
    if (text == "bytes:cumulative") return Semantics::BytesCumulative;
    if (text == "count:cumulative") return Semantics::CountCumulative;
    if (text == "count:percentile-population") return Semantics::PercentilePopulation;
    if (text == "id:latest") return Semantics::LatestId;
    if (text == "integer:source-defined") return Semantics::IntegerSourceDefined;
    if (text == "ns:percentile-ring") return Semantics::PercentileRingNs;
    if (text == "ns:source-defined") return Semantics::SourceDefinedNs;
    if (text == "pixels:latest") return Semantics::LatestPixels;
    return std::nullopt;
  }

  static std::array<Slot, 2>& slots() noexcept {
    static std::array<Slot, 2> value{};
    return value;
  }

  const DiagnosticContext& context_;
  Slot* slot_ = nullptr;
  bool failed_ = false;
  bool committed_ = false;
};

}  // namespace dxmt9::observations
