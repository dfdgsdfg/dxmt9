#include "dxmt9_perf_counters.hpp"

#include "dxmt9_perf_counters_internal.hpp"

namespace dxmt9::perf::test {

using detail::Counters;
using detail::counters;
using detail::load;

BindingCounterSnapshot snapshotBindingCounters() {
  const auto& c = counters();
  return {{load(c.bindTexture), load(c.bindSampler), load(c.bindVertexBuffer),
           load(c.bindIndexBuffer), load(c.bindUniformBuffer), load(c.bindPipeline),
           load(c.bindDepthState), load(c.bindViewport), load(c.bindScissor), load(c.bindRasterizer)},
          {load(c.bindTextureSkipped), load(c.bindSamplerSkipped)},
          {load(c.bindVertexBufferSkipped), load(c.bindIndexBufferSkipped),
           load(c.bindPipelineSkipped), load(c.bindDepthStateSkipped),
           load(c.bindViewportSkipped), load(c.bindScissorSkipped), load(c.bindRasterizerSkipped)}};
}

ShaderDecoderRejectSnapshot snapshotShaderDecoderRejects() {
  const Counters& c = counters();
  return ShaderDecoderRejectSnapshot{
      load(c.shaderDecoderRejectTruncated),
      load(c.shaderDecoderRejectUnsupportedVersion),
      load(c.shaderDecoderRejectOobRegister),
      load(c.shaderDecoderRejectMissingEnd),
      load(c.shaderDecoderRejectInvalidOpcode),
      load(c.shaderDecoderRejectTempFloat16Unsupported),
      load(c.shaderDecoderRejectLabelUnsupported),
      load(c.shaderDecoderRejectDeclUsageUnsupported),
      load(c.shaderDecoderRejectDeclMethodUnsupported),
  };
}}  // namespace dxmt9::perf::test
