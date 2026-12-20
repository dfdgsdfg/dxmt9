// R-CORE-1.8.2–1.8.5. These are the value transforms used by the PE factory.
#include "pe/d3d9_pe_display_modes.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>

namespace {

using namespace dxmt9::d3d9::pe;
using dxmt9::util::AspectRatio;
constexpr auto xrgb = dxmt9::core::detail::kD3DFMT_X8R8G8B8;
constexpr auto rgb565 = dxmt9::core::detail::kD3DFMT_R5G6B5;

void check(bool ok, const char* message) {
  if (ok) return;
  std::fprintf(stderr, "FAIL: %s\n", message);
  std::abort();
}

void testEligibility() {
  const DisplayLimits caps{4096, 2160, true, true};
  check(!caps.normalize(0, 800, 32, 60, false) && !caps.normalize(1280, 0, 32, 60, false),
        "zero dimensions");
  check(!caps.normalize(4097, 720, 32, 60, false) && !caps.normalize(1280, 2161, 32, 60, false),
        "per-axis device limits");
  check(!caps.normalize(1280, 800, 24, 60, false) &&
            !DisplayLimits{4096, 2160, true, false}.normalize(1280, 800, 16, 60, false),
        "unsupported depth or render target");
  check(caps.normalize(1280, 800, 32, 1, false) == DisplayRow{1280, 800, 0, xrgb, 1} &&
            caps.normalize(1280, 800, 16, 0, true) == DisplayRow{1280, 800, 0, rgb565, 2},
        "driver defaults and scanline");
}

void testViews() {
  const std::array rows{DisplayRow{800, 600, 60, rgb565, 1}, DisplayRow{1280, 800, 75, xrgb, 2},
                        DisplayRow{1280, 800, 60, xrgb, 1}, DisplayRow{1280, 800, 75, xrgb, 2},
                        DisplayRow{1280, 800, 75, xrgb, 1}};
  const DisplayModes modes(rows, std::nullopt, std::nullopt);
  const auto base = modes.view(xrgb, false);
  const auto ex = modes.view(0, true);
  check(base.size() == 2 && base[0].refresh == 75 && base[1].refresh == 60,
        "base projects away scanline and keeps Wine order");
  check(ex.size() == 4 && ex[0] == rows[1] && ex[1] == rows[2] && ex[2] == rows[4] &&
            ex[3] == rows[0],
        "Ex distinct rows grouped by format");
  check(modes.view(xrgb, true, 1).size() == 2 && modes.view(0, true, 2).size() == 1 &&
            modes.view(rgb565, true, 2).empty(),
        "scanline filtering");
  check(modes.view(0, false).empty() && modes.view(21, true).empty() &&
            modes.view(xrgb, true, 3).empty(),
        "unsupported filter");
  check(modes.supports(1280, 800, xrgb, 0, 0) && modes.supports(1280, 800, xrgb, 75, 2) &&
            !modes.supports(1280, 720, xrgb, 0, 0) && !modes.supports(1280, 800, xrgb, 60, 2) &&
            !modes.supports(1280, 800, xrgb, 120, 0) && !modes.supports(1280, 800, 0, 0, 0),
        "fullscreen membership, explicit and default rate");
}

void testDiscovery() {
  const DisplayRow desktop{1440, 900, 60, xrgb, 1};
  const std::array rows{DisplayRow{1280, 720, 60, xrgb, 1}, DisplayRow{1366, 768, 60, xrgb, 1},
                        DisplayRow{1024, 768, 60, rgb565, 1}};
  const DisplayModes wide(rows, desktop, AspectRatio{16, 9});
  check(wide.view(0, true).size() == 2 && wide.view(rgb565, false).empty() &&
            !wide.supports(1280, 800, xrgb, 0, 0),
        "no synthetic or cross-format modes");
  const DisplayModes other(rows, desktop, AspectRatio{4, 3});
  check(other.view(0, true).size() == 1 && other.view(0, true)[0] == rows[2] &&
            wide.view(0, true)[0] == rows[0],
        "independent snapshots");
  const DisplayModes empty({}, std::nullopt, std::nullopt);
  const DisplayModes currentOnly({}, desktop, std::nullopt);
  const DisplayModes fallback(rows, desktop, AspectRatio{5, 4});
  const DisplayModes noDesktop(rows, std::nullopt, AspectRatio{5, 4});
  check(empty.view(0, true).empty() && currentOnly.view(0, true).size() == 1 &&
            currentOnly.view(0, true)[0] == desktop && fallback.view(0, true).size() == 1 &&
            fallback.view(0, true)[0] == desktop && noDesktop.view(0, true).size() == rows.size(),
        "discovery failure and aspect-ratio fallback");
}

void testMaxDisplayResolutionsCap() {
  std::array<DisplayRow, 60> rows{};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const std::uint32_t w = static_cast<std::uint32_t>(640u + i * 32u);
    const std::uint32_t h = static_cast<std::uint32_t>(480u + i * 18u);
    rows[i] = DisplayRow{w, h, (i % 2u == 0u) ? 60u : 120u, xrgb, 1};
  }
  const DisplayRow desktop = rows[5];  // Small desktop mode must still be retained.
  const DisplayModes uncapped(rows, desktop, std::nullopt, 0u);
  check(uncapped.view(xrgb, false).size() == 60u, "cap=0 must keep all modes");

  const DisplayModes capped32(rows, desktop, std::nullopt, 32u);
  const auto view32 = capped32.view(xrgb, false);
  const auto ex32 = capped32.view(xrgb, true, 1);
  check(view32.size() == 32u && ex32.size() == 32u, "cap=32 must bound base and Ex views to 32");
  check(capped32.supports(desktop.width, desktop.height, xrgb, desktop.refresh, 1),
        "cap=32 must preserve desktop mode");

  const DisplayModes capped1(rows, desktop, std::nullopt, 1u);
  check(capped1.view(xrgb, false).size() == 1u &&
            capped1.supports(desktop.width, desktop.height, xrgb, desktop.refresh, 1),
        "cap=1 must retain desktop mode");

  // Duplicate resolutions with different refresh rates deduplicate to highest refresh.
  const std::array dupRows{
      DisplayRow{1920, 1080, 60, xrgb, 1},
      DisplayRow{1920, 1080, 120, xrgb, 1},
      DisplayRow{1280, 720, 60, xrgb, 1},
  };
  const DisplayModes dedup(dupRows, std::nullopt, std::nullopt, 2u);
  check(dedup.view(xrgb, false).size() == 2u &&
            dedup.supports(1920, 1080, xrgb, 120, 1) &&
            !dedup.supports(1920, 1080, xrgb, 60, 1),
        "dedup under cap must prefer highest refresh rate when non-desktop");
}

}  // namespace

int main() {
  testEligibility();
  testViews();
  testDiscovery();
  testMaxDisplayResolutionsCap();
}
