// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_FORMAT_SWVP_PIPELINE_ABI_H
#define DXMT9_EPHYRA_FORMAT_SWVP_PIPELINE_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9FormatSwvpPipelineCommand {
  uint32_t
      op;  // 0=SWVP codec, 1=format fill/copy/stretch/depth, 2=shadow bounds, 3=PipelineKey+Varying+VDesc
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint64_t seed;
} Dxmt9FormatSwvpPipelineCommand;

typedef struct Dxmt9FormatSwvpPipelineResult {
  uint64_t steps;
  uint64_t swvp_codec_roundtrips;
  uint64_t swvp_special_floats;
  uint64_t format_fill_canary_ok;
  uint64_t format_copy_stretch_ok;
  uint64_t format_depth_fill_ok;
  uint64_t shadow_bounds_checked;
  uint64_t pipeline_key_perturbations;
  uint64_t varying_linkage_checked;
  uint64_t vertex_desc_checked;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9FormatSwvpPipelineResult;

Dxmt9FormatSwvpPipelineResult dxmt9_ephyra_format_swvp_pipeline(
    const Dxmt9FormatSwvpPipelineCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9FormatSwvpPipelineCommand commands[] = {
      {0u, 0u, 0u, 0u, 101ull},   // SWVP codec normal + NaN/Inf/LLP64 overflow
      {0u, 14u, 1u, 0u, 202ull},  // DEC3N / FLOAT16_4
      {1u, 0u, 0u, 0u, 303ull},   // fillBuffer canary + partial rect
      {1u, 1u, 1u, 0u, 404ull},   // copyPixels + stretchPixels
      {1u, 2u, 2u, 0u, 505ull},   // fillDepthStencil canary
      {2u, 0u, 0u, 0u, 606ull},   // WoW64 shadow bounds
      {3u, 0u, 0u, 0u, 707ull},   // PipelineKey + VaryingLinkage + VertexDescriptor
  };
  const Dxmt9FormatSwvpPipelineResult res =
      dxmt9_ephyra_format_swvp_pipeline(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.swvp_codec_roundtrips >= 1u && res.swvp_special_floats >= 1u &&
          res.format_fill_canary_ok >= 1u && res.format_copy_stretch_ok >= 1u &&
          res.format_depth_fill_ok >= 1u && res.shadow_bounds_checked >= 1u &&
          res.pipeline_key_perturbations >= 1u && res.varying_linkage_checked >= 1u &&
          res.vertex_desc_checked >= 1u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_FORMAT_SWVP_PIPELINE_ABI_H
