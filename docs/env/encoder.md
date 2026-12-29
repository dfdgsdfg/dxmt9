# dxmt9 Environment Variables — Encoder / state debug

Part of the [`index.md`](index.md)
index (force-state knobs for triaging and shader/argbuf routing). A flag is
"set" when its value is a non-empty string that is not `0`, unless documented
otherwise. See the index for global notes, and
[GT1 probe workflow](../../agents/skills/gputrace/references/gt1-probes.md) for the
probe-class → flag → `docs/performance/` mapping.

## Encoder / state debug

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_DEBUG_FORCE_VISIBLE` | Force draw visible | `0` |
| `DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX` | Force fullscreen-quad vertices | `0` |
| `DXMT9_DEBUG_FORCE_FRAGMENT_COLOR` | Force fragment output color | unset |
| `DXMT9_DEBUG_FORCE_PIXEL_V_FLIP` | Flip v-coordinate in pixel shader | `0` |
| `DXMT9_DEBUG_FLIP_VERTEX_Y` | Flip y-coordinate in vertex shader | `0` |
| `DXMT9_DEBUG_FRAGMENT_MODE` | Override fragment shader mode. `sanitize_nonfinite` preserves finite outputs and replaces only a non-finite final fragment color with magenta, making NaN/Inf contamination visible without short-circuiting the shader body | unset |
| `DXMT9_DEBUG_DISABLE_SHADER_ARCHIVE` | Skip shader archive load/save | `0` |
| `DXMT9_SHADER_AIR_BACKEND` | Clean-room direct AIR `.metallib` shader backend (`R-CORE-SHADER-10.5`, default ON; set `0` to force MSL). Supports programmable SM1–SM3 & FFP VS/PS, function-constant specialization, direct VS/PS constant banks, Subpass Fusion `[[color(k)]]` tile inputs, `RawBufferPull` (`LoadVertexStream`), `StageIn` `UDEC3`, `depth2d`, `Fetch4`, `fragmentlessDepthOnly`, and `air.fma`/`air.invariant`, with automatic fail-closed MSL fallback for debug overrides, unsupported IR, or `MTL4Compiler` PSO creation failure after `newLibraryWithData:` succeeds | `1` |
| `DXMT9_DISABLE_ALPHA_TEST` | Disable alpha-test state and strip generated alpha-test `discard_fragment()` from FFP/translated fragment source; participates in the shader debug-env key. Correctness-invalid diagnostic for paired probes | `0` |
| `DXMT9_FORCE_WINDOWED` | Force windowed mode | `0` |
| `DXMT9_SUPPRESS_RT_PIXEL_FORMAT_VIEW` | Omit `PixelFormatView` usage and swizzled shader-read views on float render targets (`R32F`, `R16F`, `G16R16F`, `G32R32F`) to preserve Apple Silicon lossless framebuffer compression; shaders fill missing G/B channels with `1.0` to preserve exact D3D9 read semantics (default ON; set `0` to opt out) | `1` |
| `DXMT9_SUPPRESS_X8_RT_PIXEL_FORMAT_VIEW` | Opt-in experiment: for X8R8G8B8/X8B8G8R8 render targets only, omit `PixelFormatView` usage and the swizzled shader-read texture view | `0` |
| `DXMT9_TRIM_UNUSED_VARYINGS` | Pair-local VSOut liveness trim (default enabled; set `0` to opt out). The fragment shader's actual stage-in reads (plus `fogFactor` only when fog is active) select the shared VS/FS `VSOut` layout | `1` |
| `DXMT9_PP_FP16` | Certified `_pp` (`D3DSPDM_PARTIALPRECISION`) selective FP16 ALU cluster lowering validated by `Dxmt9MslValidator.PpNarrowValidator` with transitive backward SFU and forward unbounded-magnitude hazard closures (default enabled; set `0` to disable; disabled in `strict` float emulation mode). Participates in the shader debug-env key and `MTL4Archive` isolation | `1` |
| `DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES` / `DXMT9_TRIM_UNUSED_VARYINGS_PS_HASHES` | Optional comma-separated VS/PS shader hash allowlists scoping `DXMT9_TRIM_UNUSED_VARYINGS` for visual bisection | unset |
| `DXMT9_DISABLE_FOG` | Global fog-disable classifier: strips generated fog blend from FFP/translated fragment source and participates in the shader debug-env key | `0` |
| `DXMT9_FORCE_TEXTURE_WHITE` | Global texture classifier: replace fragment texture samples with white | `0` |
| `DXMT9_LAYER_FRAMEBUFFER_ONLY` | Set `CAMetalLayer.framebufferOnly=true` (enabled by default). Set `0` to fall back to general drawable storage for non-D3D9 frameworks that read the presented drawable | `1` |
