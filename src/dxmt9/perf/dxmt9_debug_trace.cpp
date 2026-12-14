#include "dxmt9_debug_trace.hpp"
#include "config/config.hpp"

namespace dxmt9::debug {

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

}  // namespace dxmt9::debug
