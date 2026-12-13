#pragma once

#include "wire/d3d9_wire_trace.hpp"

bool dxmt9PeTraceRawSample(const Dxmt9PeRawSample& sample) noexcept;
bool dxmt9PeTraceRawPopulation(const Dxmt9PeRawSample& sample) noexcept;
bool dxmt9PeTraceChunkBegin(D9CDevice* device) noexcept;
void dxmt9PeTraceChunkEnd(D9CDevice* device) noexcept;

// Bounded nested diagnostic scopes for the PE ring waits. The token is zero
// when tracing is inactive or the fixed per-thread scope stack is full.
std::uint64_t dxmt9PeTraceWaitBegin(D9CDevice* device, std::uint32_t eventKind) noexcept;
void dxmt9PeTraceWaitEnd(D9CDevice* device, std::uint64_t token) noexcept;
