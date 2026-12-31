// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <compare>
#include <concepts>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace dxmt9::formal {

// Zero-cost strong-typed sequence identifier preventing accidental cross-domain
// comparison or assignment (R-VERIF-22.8).
template <typename Tag, typename Underlying = std::uint64_t>
  requires std::is_unsigned_v<Underlying>
struct SeqId {
  Underlying value{0};

  constexpr SeqId() noexcept = default;
  explicit constexpr SeqId(Underlying raw) noexcept : value(raw) {}

  [[nodiscard]] constexpr Underlying raw() const noexcept { return value; }
  [[nodiscard]] constexpr SeqId next() const noexcept {
    return SeqId{static_cast<Underlying>(value + Underlying{1})};
  }

  friend constexpr bool operator==(SeqId, SeqId) noexcept = default;
  friend constexpr auto operator<=>(SeqId, SeqId) noexcept = default;
};

struct ProducerSeqTag {};
struct CompletedProducerSeqTag {};
struct SubmittedSeqTag {};
struct GpuWaterlineSeqTag {};
struct QuerySeqTag {};
struct PresentSeqTag {};
struct FrameEpochTag {};

using ProducerSeq = SeqId<ProducerSeqTag>;
using CompletedProducerSeq = SeqId<CompletedProducerSeqTag>;
using SubmittedSeq = SeqId<SubmittedSeqTag>;
using GpuWaterlineSeq = SeqId<GpuWaterlineSeqTag>;
using QuerySeq = SeqId<QuerySeqTag>;
using PresentSeq = SeqId<PresentSeqTag>;
using FrameEpoch = SeqId<FrameEpochTag>;

static_assert(sizeof(ProducerSeq) == sizeof(std::uint64_t));
static_assert(std::is_trivially_copyable_v<ProducerSeq>);
static_assert(!std::is_convertible_v<ProducerSeq, CompletedProducerSeq>);
static_assert(!std::is_convertible_v<std::uint64_t, ProducerSeq>);

static_assert(sizeof(QuerySeq) == sizeof(std::uint64_t));
static_assert(sizeof(PresentSeq) == sizeof(std::uint64_t));
static_assert(sizeof(FrameEpoch) == sizeof(std::uint64_t));
static_assert(std::is_trivially_copyable_v<QuerySeq>);
static_assert(std::is_trivially_copyable_v<PresentSeq>);
static_assert(std::is_trivially_copyable_v<FrameEpoch>);
static_assert(!std::is_convertible_v<QuerySeq, ProducerSeq>);
static_assert(!std::is_convertible_v<QuerySeq, GpuWaterlineSeq>);
static_assert(!std::is_convertible_v<QuerySeq, PresentSeq>);
static_assert(!std::is_convertible_v<QuerySeq, FrameEpoch>);
static_assert(!std::is_convertible_v<std::uint64_t, QuerySeq>);
static_assert(!std::is_convertible_v<QuerySeq, std::uint64_t>);
static_assert(!std::is_convertible_v<PresentSeq, ProducerSeq>);
static_assert(!std::is_convertible_v<PresentSeq, GpuWaterlineSeq>);
static_assert(!std::is_convertible_v<PresentSeq, FrameEpoch>);
static_assert(!std::is_convertible_v<std::uint64_t, PresentSeq>);
static_assert(!std::is_convertible_v<PresentSeq, std::uint64_t>);
static_assert(!std::is_convertible_v<FrameEpoch, ProducerSeq>);
static_assert(!std::is_convertible_v<FrameEpoch, GpuWaterlineSeq>);
static_assert(!std::is_convertible_v<std::uint64_t, FrameEpoch>);
static_assert(!std::is_convertible_v<FrameEpoch, std::uint64_t>);

// Shallow C++23 concept constraining a Lean-extracted pure FSM model (R-VERIF-22.7).
template <typename Model>
concept FormalFsmModel =
    std::is_trivially_copyable_v<typename Model::State> &&
    std::is_trivially_copyable_v<typename Model::Event> &&
    std::is_trivially_copyable_v<typename Model::Effect> &&
    requires(const typename Model::State& state, const typename Model::Event& event) {
      typename Model::StepResult;
      { Model::step(state, event) } noexcept -> std::same_as<typename Model::StepResult>;
      { Model::step(state, event).next } -> std::convertible_to<typename Model::State>;
      { Model::step(state, event).effect } -> std::convertible_to<typename Model::Effect>;
    };

// Concept requiring EffectOps to handle every effect emitted by Model exhaustively.
template <typename Ops, typename Model>
concept EffectHandlerFor = FormalFsmModel<Model> && Model::template Handles<Ops> &&
                           requires(const typename Model::Effect& effect, Ops& ops) {
                             { Model::dispatchEffect(effect, ops) } noexcept;
                           };

// 1-layer, vtable-free, noexcept state-encapsulating shell over a Lean-extracted
// pure FSM `step(State, Event) -> StepResult{next, effect}`.
template <FormalFsmModel Model, typename EffectOps>
  requires EffectHandlerFor<EffectOps, Model>
class FormalFsm {
public:
  using State = typename Model::State;
  using Event = typename Model::Event;
  using Effect = typename Model::Effect;

  constexpr FormalFsm() noexcept(std::is_nothrow_default_constructible_v<EffectOps>) = default;
  explicit constexpr FormalFsm(EffectOps ops) noexcept(
      std::is_nothrow_move_constructible_v<EffectOps>)
      : ops_(std::move(ops)) {}

  [[nodiscard]] [[gnu::always_inline]] inline constexpr const State& state() const noexcept {
    return state_;
  }

  [[nodiscard]] [[gnu::always_inline]] inline constexpr EffectOps& ops() noexcept { return ops_; }
  [[nodiscard]] [[gnu::always_inline]] inline constexpr const EffectOps& ops() const noexcept {
    return ops_;
  }

  [[gnu::always_inline]] inline constexpr decltype(auto) dispatch(const Event& event) noexcept {
    const auto res = Model::step(state_, event);
    state_ = res.next;
    return Model::dispatchEffect(res.effect, ops_);
  }

private:
  State state_{};
  EffectOps ops_{};
};

}  // namespace dxmt9::formal
