#pragma once

#include <cstdlib>
#include <cstring>

namespace query_fixture {

enum class Probe { Off, Serial, Multithreaded, SoftwareVertexProcessing };

inline Probe probe() {
  const char* value = std::getenv("DXMT9_TEST_QUERY_SUBMISSION");
  if (value && std::strcmp(value, "1") == 0) return Probe::Serial;
  if (value && std::strcmp(value, "2") == 0) return Probe::Multithreaded;
  if (value && std::strcmp(value, "3") == 0) return Probe::SoftwareVertexProcessing;
  return Probe::Off;
}

}  // namespace query_fixture
