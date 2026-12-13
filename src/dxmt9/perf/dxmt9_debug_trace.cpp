#include "dxmt9_debug_trace.hpp"
#include "config/config.hpp"

#include <cstdlib>

namespace dxmt9::debug {

namespace {

u64 traceTextureHandle() {
  static const u64 handle = [] {
    const char* env = std::getenv("DXMT9_TRACE_TEXTURE_HANDLE");
    if (!env || env[0] == '\0') {
      return 0ull;
    }
    return static_cast<u64>(std::strtoull(env, nullptr, 0));
  }();
  return handle;
}

}  // namespace

bool forceVisibleDraw() {
  static const bool v = util::getenvFlag("DXMT9_DEBUG_FORCE_VISIBLE");
  return v;
}

bool forceFullscreenVertexShader() {
  static const bool v = util::getenvFlag("DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX");
  return v;
}

bool forceFragmentShaderColor() {
  static const bool v = util::getenvFlag("DXMT9_DEBUG_FORCE_FRAGMENT_COLOR");
  return v;
}

bool flipTranslatedVertexY() {
  static const bool v = util::getenvFlag("DXMT9_DEBUG_FLIP_VERTEX_Y");
  return v;
}

bool forcePixelVFlip() {
  static const bool v = util::getenvFlag("DXMT9_DEBUG_FORCE_PIXEL_V_FLIP");
  return v;
}

bool disableAlphaTest() {
  static const bool v = util::getenvFlag("DXMT9_DISABLE_ALPHA_TEST");
  return v;
}

bool disableFog() {
  static const bool v = util::getenvFlag("DXMT9_DISABLE_FOG");
  return v;
}

bool forceTextureWhite() {
  static const bool v = util::getenvFlag("DXMT9_FORCE_TEXTURE_WHITE");
  return v;
}

bool forceSampledDepthWhite() {
  static const bool v = util::getenvFlag("DXMT9_FORCE_SAMPLED_DEPTH_WHITE");
  return v;
}

bool shouldTraceTexture(core::Handle handle) {
  const u64 wanted = traceTextureHandle();
  return wanted != 0ull && handle.value == wanted;
}

}  // namespace dxmt9::debug
