#include <metal_stdlib>
using namespace metal;

struct VsConsts {
  float4 vsFloatConst[256];
};

struct PsConsts {
  float4 psFloatConst[32];
};

struct VSOut {
  float4 pos [[position]];
  float4 uv0;
  float4 color;
};

vertex VSOut vs_main(uint vid [[vertex_id]],
                     constant VsConsts& vsConsts [[buffer(0)]]) {
  VSOut out;
  float4 c0 = vsConsts.vsFloatConst[0];
  float4 c1 = vsConsts.vsFloatConst[1];
  float4 c2 = vsConsts.vsFloatConst[2];
  float4 c3 = vsConsts.vsFloatConst[3];
  float c = 0.0f;
  float s = sincos(c0.x + float(vid) * c1.x, c);
  out.pos = float4(c * c2.x - s * c2.y, s * c2.x + c * c2.y, c3.z, 1.0f);
  out.uv0 = saturate(c1 + c2);
  out.color = saturate(c0 * c3);
  return out;
}

fragment float4 fs_main(VSOut in [[stage_in]],
                        constant PsConsts& psConsts [[buffer(0)]]) {
  if (in.color.a < psConsts.psFloatConst[0].x) {
    discard_fragment();
  }
  return saturate(in.color * psConsts.psFloatConst[0] + in.uv0);
}
