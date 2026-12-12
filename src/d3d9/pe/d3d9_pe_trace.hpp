#pragma once

#include "d3d9_wire_trace.hpp"

bool dxmt9PeTraceRawSample(const Dxmt9PeRawSample& sample) noexcept;
bool dxmt9PeTraceRawPopulation(const Dxmt9PeRawSample& sample) noexcept;
bool dxmt9PeTraceChunkBegin(D9CDevice* device) noexcept;
void dxmt9PeTraceChunkEnd(D9CDevice* device) noexcept;
