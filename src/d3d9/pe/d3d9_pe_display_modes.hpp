#pragma once

#include "config/generated/dxmt9_config_policy_tables.generated.hpp"
#include "config/runtime_config.hpp"
#include "wire/d3d9_format_pairs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dxmt9::d3d9::pe {

// R-CORE-1.8.2: only the Win32 reader handles DEVMODEW. The selection and
// projection rules also run against injected display records on the host.
struct DisplayRow {
  std::uint32_t width, height, refresh, format, scan;
  bool operator==(const DisplayRow&) const = default;
};

struct DisplayLimits {
  std::uint32_t width = 0, height = 0;
  bool xrgb = false, rgb565 = false;

  std::optional<DisplayRow> normalize(std::uint32_t w, std::uint32_t h, std::uint32_t bits,
                                      std::uint32_t hz, bool interlaced) const noexcept {
    if (!w || !h || w > width || h > height) return std::nullopt;
    std::uint32_t format;
    if (bits == 32 && xrgb)
      format = core::detail::kD3DFMT_X8R8G8B8;
    else if (bits == 16 && rgb565)
      format = core::detail::kD3DFMT_R5G6B5;
    else
      return std::nullopt;
    return DisplayRow{w, h, hz > 1 ? hz : 0, format, interlaced ? 2u : 1u};
  }
};

class DisplayModes {
  // Each view stores the XRGB prefix followed by the RGB565 suffix. Wildcard
  // queries can return the entire view without another allocation or copy.
  struct View {
    std::vector<DisplayRow> rows;
    std::size_t xrgbCount = 0;

    std::span<const DisplayRow> select(std::uint32_t format) const noexcept {
      const std::span<const DisplayRow> all(rows);
      switch (format) {
        case core::detail::kD3DFMT_X8R8G8B8:
          return all.first(xrgbCount);
        case core::detail::kD3DFMT_R5G6B5:
          return all.subspan(xrgbCount);
        case 0:
          return all;
        default:
          return {};
      }
    }
  };

  View base_;
  // D3DSCANLINEORDERING_UNKNOWN, PROGRESSIVE, INTERLACED.
  std::array<View, 3> ex_;

public:
  DisplayModes() = default;
  DisplayModes(std::span<const DisplayRow> rows, const std::optional<DisplayRow>& desktop,
               std::optional<util::AspectRatio> ratio, std::uint32_t maxResolutions = 0u) {
    const auto matches = [ratio](const DisplayRow& row) {
      return !ratio || !ratio->valid() ||
             std::abs(static_cast<double>(row.width) / row.height -
                      static_cast<double>(ratio->width) / ratio->height) <= 0.025;
    };
    const bool filter = ratio && std::any_of(rows.begin(), rows.end(), matches);
    if (desktop && (rows.empty() || (ratio && !filter))) rows = {&*desktop, 1};
    const auto capFormatBucket = [maxResolutions, &desktop](std::vector<DisplayRow>& bucket) {
      if (maxResolutions == 0u || bucket.size() <= maxResolutions) return;
      const auto isDesktop = [&desktop](const DisplayRow& row) {
        return desktop && row.width == desktop->width && row.height == desktop->height &&
               row.format == desktop->format &&
               (row.scan == 0u || row.scan == desktop->scan) && row.refresh == desktop->refresh;
      };
      // Deduplicate by (width, height), keeping the desktop mode if matching,
      // otherwise the highest refresh rate.
      std::vector<DisplayRow> dedup;
      dedup.reserve(bucket.size());
      for (const auto& row : bucket) {
        auto existing = std::ranges::find_if(dedup, [&](const DisplayRow& d) {
          return d.width == row.width && d.height == row.height;
        });
        if (existing == dedup.end()) {
          dedup.push_back(row);
        } else if (isDesktop(row) || (!isDesktop(*existing) && row.refresh > existing->refresh)) {
          *existing = row;
        }
      }
      if (dedup.size() > maxResolutions) {
        std::ranges::stable_sort(dedup, [&](const DisplayRow& a, const DisplayRow& b) {
          const bool aDesk = isDesktop(a);
          const bool bDesk = isDesktop(b);
          if (aDesk != bDesk) return aDesk;
          const std::uint64_t aArea = static_cast<std::uint64_t>(a.width) * a.height;
          const std::uint64_t bArea = static_cast<std::uint64_t>(b.width) * b.height;
          if (aArea != bArea) return aArea > bArea;
          if (a.width != b.width) return a.width > b.width;
          return a.refresh > b.refresh;
        });
        const auto limit = util::generated::effectiveDisplayModeLimit(
            static_cast<std::uint32_t>(dedup.size()), maxResolutions);
        dedup.resize(limit);
      }
      bucket = std::move(dedup);
    };
    for (const auto format : {core::detail::kD3DFMT_X8R8G8B8, core::detail::kD3DFMT_R5G6B5}) {
      std::vector<DisplayRow> formatEx;
      std::vector<DisplayRow> formatBase;
      for (auto row : rows) {
        if (row.format != format || !row.scan || row.scan >= ex_.size() ||
            (filter && !matches(row)))
          continue;
        if (std::ranges::find(formatEx, row) != formatEx.end()) continue;
        formatEx.push_back(row);
        row.scan = 0;
        if (std::ranges::find(formatBase, row) == formatBase.end()) formatBase.push_back(row);
      }
      capFormatBucket(formatEx);
      capFormatBucket(formatBase);
      for (const auto& row : formatEx) {
        ex_[0].rows.push_back(row);
        ex_[row.scan].rows.push_back(row);
      }
      for (const auto& row : formatBase) {
        base_.rows.push_back(row);
      }
      if (format == core::detail::kD3DFMT_X8R8G8B8) {
        base_.xrgbCount = base_.rows.size();
        for (auto& view : ex_)
          view.xrgbCount = view.rows.size();
      }
    }
  }

  std::span<const DisplayRow> view(std::uint32_t format, bool ex,
                                   std::uint32_t scan = 0) const noexcept {
    if ((!ex && !format) || scan >= ex_.size()) return {};
    return (ex ? ex_[scan] : base_).select(format);
  }

  bool supports(std::uint32_t width, std::uint32_t height, std::uint32_t format,
                std::uint32_t refresh, std::uint32_t scan) const noexcept {
    if (!format) return false;
    return std::ranges::any_of(view(format, true, scan), [=](const DisplayRow& row) {
      return row.width == width && row.height == height && (!refresh || row.refresh == refresh);
    });
  }
};

}  // namespace dxmt9::d3d9::pe
