# dxmt9 Environment Variables — Encoder / state debug

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (force-state knobs for triaging, shader/argbuf routing, and deferred CB
batching bounds). A flag is "set" when its value is a non-empty string that is
not `0`, unless documented otherwise. See the index for global notes, and
[GT1 probe workflow](../skills/gputrace/references/gt1-probes.md) for the
probe-class → flag → `docs/perfomance/` mapping.

## Encoder / state debug

| Var | Purpose | Default |
|---|---|---|
| `DXMT_DEBUG_FORCE_TRANSIENT_DEDICATED` | Force dedicated transient buffer | `0` |
| `DXMT_DEBUG_FORCE_VISIBLE` | Force draw visible | `0` |
| `DXMT_DEBUG_FORCE_FULLSCREEN_VERTEX` | Force fullscreen-quad vertices | `0` |
| `DXMT_DEBUG_FORCE_FRAGMENT_COLOR` | Force fragment output color | unset |
| `DXMT_DEBUG_FORCE_PIXEL_V_FLIP` | Flip v-coordinate in pixel shader | `0` |
| `DXMT_DEBUG_FLIP_VERTEX_Y` | Flip y-coordinate in vertex shader | `0` |
| `DXMT_DEBUG_FRAGMENT_MODE` | Override fragment shader mode. `sanitize_nonfinite` preserves finite outputs and replaces only a non-finite final fragment color with magenta, making NaN/Inf contamination visible without short-circuiting the shader body | unset |
| `DXMT_DEBUG_FFP_ALPHA` / `DXMT_DEBUG_FFP_TEXTURE` / `DXMT_DEBUG_FFP_UV` | FFP pipeline debug toggles | `0` |
| `DXMT_DEBUG_DISABLE_SHADER_ARCHIVE` | Skip shader archive load/save | `0` |
| `DXMT_DISABLE_SHADER_IR_OPT` | Disable DXBC→MSL IR optimization passes during shader translation (diagnostic comparison only) | `0` |
| `DXMT9_SHADER_AIR_BACKEND` | Opt-in experimental clean-room direct AIR `.metallib` shader backend (`R-CORE-SHADER-10.5`); falls back automatically to MSL when unsupported or on error | `0` |
| `DXMT9_DIRECT_ARGBUF` | Direct-wire slot-30 Direct Argument Buffer writer with 8x32 VS float constant bank splitting (`dxmt9_vs_const_banks.hpp`) and fragment resource-array table caching. Default ON (`1`); set `0` to fall back to direct slot 0/3/resource bindings. | `1` |
| `DXMT9_TILE_FFP` | FFP route selector with values `off` / `auto` / `force`. `off` is the default portable provider. `auto` currently fails closed to portable (`R-BACK-13.7`). `force` is a correctness-invalid diagnostic for focused full-attachment fixtures. Read once at first use by `selectTileFfpForPass`. | `off` |
| `DXMT_DISABLE_ALPHA_TEST` | Disable alpha-test state and strip generated alpha-test `discard_fragment()` from FFP/translated fragment source; participates in the shader debug-env key. Correctness-invalid diagnostic for paired probes | `0` |
| `DXMT9_DISCARD_RANGE_UPLOAD` | Route Default-pool dynamic `DISCARD` writable unlocks through exact-range upload instead of full-buffer upload and skip full-backing `DISCARD` zero-fill. Default ON (`1`); set `0` to restore full-buffer zero-fill and full upload | `1` |
| `DXMT_FORCE_WINDOWED` | Force windowed mode | `0` |
| `DXMT9_SUPPRESS_RT_PIXEL_FORMAT_VIEW` | Opt-in experiment: for R32F render targets only, omit `PixelFormatView` usage and the swizzled shader-read texture view | `0` |
| `DXMT9_SUPPRESS_X8_RT_PIXEL_FORMAT_VIEW` | Opt-in experiment: for X8R8G8B8/X8B8G8R8 render targets only, omit `PixelFormatView` usage and the swizzled shader-read texture view | `0` |
| `DXMT9_TRIM_UNUSED_VARYINGS` | Pair-local VSOut liveness trim (default enabled; set `0` to opt out). The fragment shader's actual stage-in reads (plus `fogFactor` only when fog is active) select the shared VS/FS `VSOut` layout | `1` |
| `DXMT9_TRIM_UNUSED_VARYINGS_VS_HASHES` / `_PS_HASHES` | Optional comma-separated VS/PS shader hash allowlists scoping `DXMT9_TRIM_UNUSED_VARYINGS` for visual bisection | unset |
| `DXMT9_PROBE_DISABLE_ALPHA_BLEND` | Opt-in diagnostic: force Metal color blending off while preserving color-write masks | `0` |
| `DXMT_DISABLE_FOG` | Global fog-disable classifier: strips generated fog blend from FFP/translated fragment source and participates in the shader debug-env key | `0` |
| `DXMT_FORCE_TEXTURE_WHITE` | Global texture classifier: replace fragment texture samples with white | `0` |
| `DXMT_FORCE_SAMPLED_DEPTH_WHITE` | Global sampled-depth classifier: replace only fragment samples from typed `DF16`/`DF24`/`INTZ` depth stages with white | `0` |
| `DXMT9_PROBE_FORCE_TEXTURE_WHITE_SAMPLER_MASK` | Optional bit mask that narrows an active white-texture probe to named fragment sampler stages (`0` replaces all samplers) | `0` |
| `DXMT9_PROBE_FORCE_SAMPLER_MIP_NONE_PS` / `_STAGE` / `_VALUE` | Diagnostic-only sampler A/B for a selected original D3D pixel-shader hash and stage (`0` NONE, `1` POINT, `2` LINEAR) | unset / `0` |
| `DXMT9_PROBE_FORCE_SAMPLER_LOD_BIAS` | Apply a signed integer LOD bias (`-16..16`) to the sampler selected by `..._PS` and `..._STAGE` | unset |
| `DXMT9_PROBE_HALF_VSOUT` | Opt-in diagnostic probe: request half-precision user varyings in the shared Metal `VSOut` | `0` |
| `DXMT9_LAYER_FRAMEBUFFER_ONLY` | Set `CAMetalLayer.framebufferOnly=true` (enabled by default). Set `0` to fall back to general drawable storage for non-D3D9 frameworks that read the presented drawable | `1` |
| `DXMT9_VSYNC_OFF_FRAME_LATENCY` | Overrides the effective present-ordinal frame latency (`1..3`) used when `D3DPRESENT_INTERVAL_IMMEDIATE` is active and max frame latency is still at `core::kDefaultFrameLatency` | `3` |
| `DXMT9_MAX_CHUNKS_PER_CB` | Maximum number of DirectWire command chunks coalesced into one deferred Metal command buffer before flushing (`>= 1`) | `64` |
| `DXMT9_MAX_PASSES_PER_CB` | Maximum number of opened Metal render passes coalesced into one deferred Metal command buffer before flushing (`>= 1`) | `64` |
| `DXMT9_DEFERRED_CB_TIMEOUT_MS` | Idle timeout in milliseconds before flushing an open deferred Metal command buffer when the DirectWire encode queue is empty (`>= 1`) | `3` |
