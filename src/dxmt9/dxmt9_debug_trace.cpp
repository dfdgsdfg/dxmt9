#include "dxmt9_debug_trace.hpp"
#include "../util/config/config.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <string>

namespace dxmt9::debug {

namespace {

bool isSpace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool isListSeparator(char ch) noexcept {
  return ch == ',' || ch == ';' || isSpace(ch);
}

bool isClassListSeparator(char ch) noexcept {
  return isListSeparator(ch) || ch == '+' || ch == '&';
}

void skipSpaces(std::string_view spec, std::size_t& pos) noexcept {
  while (pos < spec.size() && isSpace(spec[pos])) {
    ++pos;
  }
}

void skipListSeparators(std::string_view spec, std::size_t& pos) noexcept {
  while (pos < spec.size() && isListSeparator(spec[pos])) {
    ++pos;
  }
}

void skipClassListSeparators(std::string_view spec, std::size_t& pos) noexcept {
  while (pos < spec.size() && isClassListSeparator(spec[pos])) {
    ++pos;
  }
}

bool parseU64(std::string_view spec, std::size_t& pos, u64& value) noexcept {
  skipSpaces(spec, pos);
  if (pos >= spec.size() || spec[pos] < '0' || spec[pos] > '9') {
    return false;
  }

  u64 parsed = 0;
  while (pos < spec.size() && spec[pos] >= '0' && spec[pos] <= '9') {
    const auto digit = static_cast<u64>(spec[pos] - '0');
    if (parsed > (std::numeric_limits<u64>::max() - digit) / 10u) {
      return false;
    }
    parsed = parsed * 10u + digit;
    ++pos;
  }

  value = parsed;
  return true;
}

bool parseI32(std::string_view spec, std::size_t& pos, std::int32_t& value) noexcept {
  skipSpaces(spec, pos);
  if (pos >= spec.size()) {
    return false;
  }

  bool negative = false;
  if (spec[pos] == '-' || spec[pos] == '+') {
    negative = spec[pos] == '-';
    ++pos;
  }
  if (pos >= spec.size() || spec[pos] < '0' || spec[pos] > '9') {
    return false;
  }

  std::uint64_t parsed = 0;
  const auto limit = negative
      ? static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + 1ull
      : static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
  while (pos < spec.size() && spec[pos] >= '0' && spec[pos] <= '9') {
    const auto digit = static_cast<std::uint64_t>(spec[pos] - '0');
    if (parsed > (limit - digit) / 10u) {
      return false;
    }
    parsed = parsed * 10u + digit;
    ++pos;
  }

  if (negative && parsed == limit) {
    value = std::numeric_limits<std::int32_t>::min();
  } else {
    value = static_cast<std::int32_t>(parsed);
    if (negative) {
      value = -value;
    }
  }
  return true;
}

bool parseScissorRectSeparator(std::string_view spec, std::size_t& pos) noexcept {
  skipSpaces(spec, pos);
  if (pos >= spec.size()) {
    return false;
  }
  const char separator = spec[pos];
  if (separator != ',' && separator != ';' && separator != ':' &&
      separator != '/' && separator != 'x' && separator != 'X') {
    return false;
  }
  ++pos;
  return true;
}

bool parseRenderEncoderSelectorAt(std::string_view spec,
                                  std::size_t& pos,
                                  bool allowCommaPairSeparator,
                                  RenderEncoderSelector& selector) noexcept {
  u64 seq = 0;
  u64 encoder = 0;
  if (!parseU64(spec, pos, seq)) {
    return false;
  }

  skipSpaces(spec, pos);
  if (pos >= spec.size()) {
    return false;
  }

  const char separator = spec[pos];
  if (separator != '/' && separator != ':' &&
      !(allowCommaPairSeparator && separator == ',')) {
    return false;
  }
  ++pos;

  if (!parseU64(spec, pos, encoder)) {
    return false;
  }

  selector = RenderEncoderSelector{
      .enabled = true,
      .seqId = seq,
      .encoderIndex = encoder,
  };
  return true;
}

char normalizedTokenChar(char ch) noexcept {
  if (ch == '_') {
    return '-';
  }
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<char>(ch - 'A' + 'a');
  }
  return ch;
}

std::string_view trimToken(std::string_view token) noexcept {
  while (!token.empty() && isSpace(token.front())) {
    token.remove_prefix(1);
  }
  while (!token.empty() && isSpace(token.back())) {
    token.remove_suffix(1);
  }
  return token;
}

bool tokenEquals(std::string_view token, std::string_view expected) noexcept {
  token = trimToken(token);
  if (token.size() != expected.size()) {
    return false;
  }
  for (std::size_t i = 0; i < token.size(); ++i) {
    if (normalizedTokenChar(token[i]) != expected[i]) {
      return false;
    }
  }
  return true;
}

IndexedTriangleClassFilter parseIndexedTriangleClassFilter(
    std::string_view spec) noexcept {
  if (spec.empty() || tokenEquals(spec, "any")) {
    return IndexedTriangleClassFilter::Any;
  }
  if (tokenEquals(spec, "opaque") ||
      tokenEquals(spec, "opaque-depth-write")) {
    return IndexedTriangleClassFilter::OpaqueDepthWrite;
  }
  if (tokenEquals(spec, "nonopaque") ||
      tokenEquals(spec, "non-opaque")) {
    return IndexedTriangleClassFilter::NonOpaque;
  }
  if (tokenEquals(spec, "depth-read")) {
    return IndexedTriangleClassFilter::DepthRead;
  }
  if (tokenEquals(spec, "alpha-blend") ||
      tokenEquals(spec, "blend")) {
    return IndexedTriangleClassFilter::AlphaBlend;
  }
  if (tokenEquals(spec, "no-alpha-blend") ||
      tokenEquals(spec, "non-alpha-blend") ||
      tokenEquals(spec, "blend-off") ||
      tokenEquals(spec, "no-blend")) {
    return IndexedTriangleClassFilter::NoAlphaBlend;
  }
  if (tokenEquals(spec, "screen-blend") ||
      tokenEquals(spec, "screen")) {
    return IndexedTriangleClassFilter::ScreenBlend;
  }
  if (tokenEquals(spec, "standard-alpha") ||
      tokenEquals(spec, "standard-alpha-blend")) {
    return IndexedTriangleClassFilter::StandardAlphaBlend;
  }
  if (tokenEquals(spec, "additive-alpha") ||
      tokenEquals(spec, "additive-alpha-blend")) {
    return IndexedTriangleClassFilter::AdditiveAlphaBlend;
  }
  if (tokenEquals(spec, "scissor")) {
    return IndexedTriangleClassFilter::Scissor;
  }
  if (tokenEquals(spec, "no-scissor") ||
      tokenEquals(spec, "non-scissor")) {
    return IndexedTriangleClassFilter::NoScissor;
  }
  if (tokenEquals(spec, "textured") ||
      tokenEquals(spec, "texture")) {
    return IndexedTriangleClassFilter::Textured;
  }
  if (tokenEquals(spec, "large4096") ||
      tokenEquals(spec, "large-4096")) {
    return IndexedTriangleClassFilter::Large4096;
  }
  return IndexedTriangleClassFilter::Any;
}

IndexedTriangleClassFilterList parseIndexedTriangleClassFilterList(
    std::string_view spec) noexcept {
  IndexedTriangleClassFilterList result = {};
  std::size_t pos = 0;

  while (pos < spec.size() &&
         result.count < IndexedTriangleClassFilterList::MaxFilters) {
    skipClassListSeparators(spec, pos);
    if (pos >= spec.size()) {
      break;
    }

    const std::size_t tokenBegin = pos;
    while (pos < spec.size() && !isClassListSeparator(spec[pos])) {
      ++pos;
    }
    const auto filter =
        parseIndexedTriangleClassFilter(spec.substr(tokenBegin, pos - tokenBegin));
    if (filter != IndexedTriangleClassFilter::Any) {
      result.filters[result.count++] = filter;
    }
  }

  return result;
}

RenderEncoderSelector parseRenderEncoderSelector(const char* envName) {
  return makeRenderEncoderSelector(util::getenvString(envName));
}

std::optional<u64> probeDepthFuncAlwaysTexture0Handle() {
  static const std::optional<u64> value =
      util::getenvU64Auto("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_TEXTURE0");
  return value;
}

std::optional<u64> probeDepthFuncAlwaysTexture0Width() {
  static const std::optional<u64> value =
      util::getenvU64Auto("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_TEXTURE0_WIDTH");
  return value;
}

std::optional<u64> probeDepthFuncAlwaysTexture0Height() {
  static const std::optional<u64> value =
      util::getenvU64Auto("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_TEXTURE0_HEIGHT");
  return value;
}

std::optional<u64> probeDepthFuncAlwaysTexture0Format() {
  static const std::optional<u64> value =
      util::getenvU64Auto("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_TEXTURE0_FORMAT");
  return value;
}

u64 traceTextureHandle() {
  static const u64 handle = [] {
    const char* env = std::getenv("DXMT_TRACE_TEXTURE_HANDLE");
    if (!env || env[0] == '\0') {
      return 0ull;
    }
    return static_cast<u64>(std::strtoull(env, nullptr, 0));
  }();
  return handle;
}

}  // namespace

RenderEncoderSelector makeRenderEncoderSelector(std::string_view spec) noexcept {
  if (spec.empty()) {
    return {};
  }

  std::size_t pos = 0;
  RenderEncoderSelector selector = {};
  if (!parseRenderEncoderSelectorAt(spec, pos, true, selector)) {
    return {};
  }
  return selector;
}

RenderEncoderSelectorList makeRenderEncoderSelectorList(std::string_view spec) noexcept {
  RenderEncoderSelectorList result = {};
  std::size_t pos = 0;

  while (pos < spec.size() && result.count < RenderEncoderSelectorList::MaxSelectors) {
    skipListSeparators(spec, pos);
    if (pos >= spec.size()) {
      break;
    }

    RenderEncoderSelector selector = {};
    if (parseRenderEncoderSelectorAt(spec, pos, false, selector)) {
      result.selectors[result.count++] = selector;
      continue;
    }

    while (pos < spec.size() && !isListSeparator(spec[pos])) {
      ++pos;
    }
  }

  result.enabled = result.count != 0;
  return result;
}

IndexedTriangleClassFilter makeIndexedTriangleClassFilter(
    std::string_view spec) noexcept {
  return parseIndexedTriangleClassFilter(spec);
}

IndexedTriangleClassFilterList makeIndexedTriangleClassFilterList(
    std::string_view spec) noexcept {
  return parseIndexedTriangleClassFilterList(spec);
}

ScissorRectOverride makeScissorRectOverride(std::string_view spec) noexcept {
  if (spec.empty()) {
    return {};
  }

  std::size_t pos = 0;
  std::int32_t left = 0;
  std::int32_t top = 0;
  std::int32_t right = 0;
  std::int32_t bottom = 0;
  if (!parseI32(spec, pos, left) ||
      !parseScissorRectSeparator(spec, pos) ||
      !parseI32(spec, pos, top) ||
      !parseScissorRectSeparator(spec, pos) ||
      !parseI32(spec, pos, right) ||
      !parseScissorRectSeparator(spec, pos) ||
      !parseI32(spec, pos, bottom)) {
    return {};
  }

  skipSpaces(spec, pos);
  if (pos != spec.size() || right < left || bottom < top) {
    return {};
  }

  return ScissorRectOverride{
      .enabled = true,
      .rect = core::Rect{left, top, right, bottom},
  };
}

CullModeOverride makeCullModeOverride(std::string_view spec) noexcept {
  std::size_t pos = 0;
  skipSpaces(spec, pos);
  spec = spec.substr(pos);
  if (spec == "none") {
    return CullModeOverride::None;
  }
  if (spec == "front") {
    return CullModeOverride::Front;
  }
  if (spec == "back") {
    return CullModeOverride::Back;
  }
  return CullModeOverride::Disabled;
}

bool renderEncoderSelectorMatches(RenderEncoderSelector selector,
                                  u64 seqId,
                                  u64 encoderIndex) noexcept {
  return selector.enabled &&
         selector.seqId == seqId &&
         selector.encoderIndex == encoderIndex;
}

bool renderEncoderSelectorListMatches(const RenderEncoderSelectorList& selectors,
                                      u64 seqId,
                                      u64 encoderIndex) noexcept {
  if (!selectors.enabled) {
    return false;
  }
  for (std::size_t i = 0; i < selectors.count; ++i) {
    if (renderEncoderSelectorMatches(selectors.selectors[i], seqId, encoderIndex)) {
      return true;
    }
  }
  return false;
}

DrawSeqRange makeDrawSeqRange(std::optional<u64> min, std::optional<u64> max) noexcept {
  return DrawSeqRange{
      .hasMin = min.has_value(),
      .hasMax = max.has_value(),
      .min = min.value_or(0),
      .max = max.value_or(0),
  };
}

bool drawSeqRangeEnabled(DrawSeqRange range) noexcept {
  return range.hasMin || range.hasMax;
}

bool shouldSkipDrawSeq(u64 seqId, DrawSeqRange range) noexcept {
  if (range.hasMin && seqId < range.min) {
    return true;
  }
  if (range.hasMax && seqId > range.max) {
    return true;
  }
  return false;
}

DrawOrdinalRange makeDrawOrdinalRange(std::optional<u64> min, std::optional<u64> max) noexcept {
  return DrawOrdinalRange{
      .hasMin = min.has_value(),
      .hasMax = max.has_value(),
      .min = min.value_or(0),
      .max = max.value_or(0),
  };
}

bool drawOrdinalRangeEnabled(DrawOrdinalRange range) noexcept {
  return range.hasMin || range.hasMax;
}

bool shouldSkipDrawOrdinal(u64 ordinal, DrawOrdinalRange range) noexcept {
  if (range.hasMin && ordinal < range.min) {
    return true;
  }
  if (range.hasMax && ordinal > range.max) {
    return true;
  }
  return false;
}

DrawOrdinalList makeDrawOrdinalList(std::string_view spec) noexcept {
  DrawOrdinalList result = {};
  std::size_t pos = 0;

  while (pos < spec.size() &&
         result.count < DrawOrdinalList::MaxOrdinals) {
    skipListSeparators(spec, pos);
    if (pos >= spec.size()) {
      break;
    }
    u64 ordinal = 0;
    if (!parseU64(spec, pos, ordinal)) {
      break;
    }
    result.ordinals[result.count++] = ordinal;
  }
  result.enabled = result.count != 0u;
  return result;
}

bool drawOrdinalListContains(const DrawOrdinalList& list, u64 ordinal) noexcept {
  if (!list.enabled) {
    return false;
  }
  for (std::size_t i = 0; i < list.count; ++i) {
    if (list.ordinals[i] == ordinal) {
      return true;
    }
  }
  return false;
}

bool forceVisibleDraw() {
  static const bool v = util::getenvFlag("DXMT_DEBUG_FORCE_VISIBLE");
  return v;
}

bool forceFullscreenVertexShader() {
  static const bool v = util::getenvFlag("DXMT_DEBUG_FORCE_FULLSCREEN_VERTEX");
  return v;
}

bool forceFragmentShaderColor() {
  static const bool v = util::getenvFlag("DXMT_DEBUG_FORCE_FRAGMENT_COLOR");
  return v;
}

bool flipTranslatedVertexY() {
  static const bool v = util::getenvFlag("DXMT_DEBUG_FLIP_VERTEX_Y");
  return v;
}

bool forcePixelVFlip() {
  static const bool v = util::getenvFlag("DXMT_DEBUG_FORCE_PIXEL_V_FLIP");
  return v;
}

bool disableAlphaTest() {
  static const bool v = util::getenvFlag("DXMT_DISABLE_ALPHA_TEST");
  return v;
}

bool disableFog() {
  static const bool v = util::getenvFlag("DXMT_DISABLE_FOG");
  return v;
}

bool forceTextureWhite() {
  static const bool v = util::getenvFlag("DXMT_FORCE_TEXTURE_WHITE");
  return v;
}

std::uint32_t forceTextureWhiteSamplerMask() {
  static const std::uint32_t mask = static_cast<std::uint32_t>(
      util::getenvU64Auto("DXMT9_PROBE_FORCE_TEXTURE_WHITE_SAMPLER_MASK")
          .value_or(0u));
  return mask;
}

std::optional<u64> probeForceSamplerMipNonePixelShaderHash() {
  static const auto value =
      util::getenvU64Auto("DXMT9_PROBE_FORCE_SAMPLER_MIP_NONE_PS");
  return value;
}

std::optional<u64> probeForceSamplerMipNoneStage() {
  static const auto value =
      util::getenvU64Auto("DXMT9_PROBE_FORCE_SAMPLER_MIP_NONE_STAGE");
  return value;
}

std::optional<std::int32_t> probeForceSamplerLodBias() {
  static const std::optional<std::int32_t> value = [] {
    const char* raw = std::getenv("DXMT9_PROBE_FORCE_SAMPLER_LOD_BIAS");
    if (!raw || !*raw) {
      return std::optional<std::int32_t>{};
    }
    char* end = nullptr;
    const long parsed = std::strtol(raw, &end, 0);
    if (!end || *end != '\0' || parsed < -16 || parsed > 16) {
      return std::optional<std::int32_t>{};
    }
    return std::optional<std::int32_t>{static_cast<std::int32_t>(parsed)};
  }();
  return value;
}

bool forceSampledDepthWhite() {
  static const bool v =
      util::getenvFlag("DXMT_FORCE_SAMPLED_DEPTH_WHITE");
  return v;
}

bool probeDisableDepthWrite() {
  static const bool v = util::getenvFlag("DXMT9_PROBE_DISABLE_DEPTH_WRITE");
  return v;
}

IndexedTriangleClassFilter probeDisableDepthWriteClassFilter() {
  static const IndexedTriangleClassFilter filter =
      makeIndexedTriangleClassFilter(
          util::getenvString("DXMT9_PROBE_DISABLE_DEPTH_WRITE_CLASS"));
  return filter;
}

IndexedTriangleClassFilterList probeDisableDepthWriteClassFilters() {
  static const IndexedTriangleClassFilterList filters =
      makeIndexedTriangleClassFilterList(
          util::getenvString("DXMT9_PROBE_DISABLE_DEPTH_WRITE_CLASSES"));
  return filters;
}

RenderEncoderSelector probeDisableDepthWriteRow() {
  static const RenderEncoderSelector selector =
      parseRenderEncoderSelector("DXMT9_PROBE_DISABLE_DEPTH_WRITE_ROW");
  return selector;
}

RenderEncoderSelectorList probeDisableDepthWriteRows() {
  static const RenderEncoderSelectorList selectors =
      makeRenderEncoderSelectorList(
          util::getenvString("DXMT9_PROBE_DISABLE_DEPTH_WRITE_ROWS"));
  return selectors;
}

bool probeDepthFuncAlways() {
  static const bool v =
      util::getenvFlag("DXMT9_PROBE_DEPTH_FUNC_ALWAYS") ||
      probeDepthFuncAlwaysTexture0Handle().has_value() ||
      probeDepthFuncAlwaysTexture0Width().has_value() ||
      probeDepthFuncAlwaysTexture0Height().has_value() ||
      probeDepthFuncAlwaysTexture0Format().has_value();
  return v;
}

IndexedTriangleClassFilter probeDepthFuncAlwaysClassFilter() {
  static const IndexedTriangleClassFilter filter =
      makeIndexedTriangleClassFilter(
          util::getenvString("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_CLASS"));
  return filter;
}

IndexedTriangleClassFilterList probeDepthFuncAlwaysClassFilters() {
  static const IndexedTriangleClassFilterList filters =
      makeIndexedTriangleClassFilterList(
          util::getenvString("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_CLASSES"));
  return filters;
}

RenderEncoderSelector probeDepthFuncAlwaysRow() {
  static const RenderEncoderSelector selector =
      parseRenderEncoderSelector("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_ROW");
  return selector;
}

RenderEncoderSelectorList probeDepthFuncAlwaysRows() {
  static const RenderEncoderSelectorList selectors =
      makeRenderEncoderSelectorList(
          util::getenvString("DXMT9_PROBE_DEPTH_FUNC_ALWAYS_ROWS"));
  return selectors;
}

bool probeFragmentlessDepthOnlyKeepVSOut() {
  static const bool v =
      util::getenvFlag("DXMT9_PROBE_FRAGMENTLESS_DEPTH_ONLY_KEEP_VSOUT");
  return v;
}

bool shouldTraceTexture(core::Handle handle) {
  const u64 wanted = traceTextureHandle();
  return wanted != 0ull && handle.value == wanted;
}

}  // namespace dxmt9::debug
