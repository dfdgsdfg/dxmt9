#include <metal_stdlib>
using namespace metal;

struct VsConsts {
  float4 vsFloatConst[256];
};

struct VSOut {
  float4 pos [[position]];
  float4 color;
};

vertex VSOut vs_main(uint vid [[vertex_id]],
                     constant VsConsts& vsConsts [[buffer(0)]]) {
  float4 cFloat[256];
  for (uint i = 0; i < 256u; ++i) {
    cFloat[i] = vsConsts.vsFloatConst[i];
  }
  cFloat[199] = float4(3.0f, 0.0f, 0.0f, 1.0f);
  uint idx = min(vid & 255u, 255u);
  VSOut out;
  out.pos = cFloat[idx];
  out.color = cFloat[(idx + 1u) & 255u];
  return out;
}

fragment float4 fs_main(VSOut in [[stage_in]]) {
  return in.color;
}
