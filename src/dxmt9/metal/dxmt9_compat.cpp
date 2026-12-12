#include "dxmt9_compat.hpp"

#include <sstream>

namespace dxmt9::core::metalcompat {

std::string formatCompatFlags(u32 flags) {
  std::ostringstream out;
  const auto appendFlag = [&](u32 bit, const char* text) {
    if ((flags & bit) == 0) {
      return;
    }
    if (out.tellp() > 0) {
      out << ' ';
    }
    out << text;
  };
  appendFlag(CompatFlagFp16, "F16");
  appendFlag(CompatFlagMrt, "MRT");
  appendFlag(CompatFlagSrgb, "SRG");
  appendFlag(CompatFlagProjected, "PJT");
  appendFlag(CompatFlagMsaa, "MSA");
  appendFlag(CompatFlagQuery, "QRY");
  if (out.tellp() == 0) {
    out << '-';
  }
  return out.str();
}

}  // namespace dxmt9::core::metalcompat
