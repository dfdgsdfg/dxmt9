# dxmt9 Environment Variables - Renderer / DirectWireEncode

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index. DirectWireEncode is the sole backend execution architecture. Legacy
renderer mode, execution-lane, partition, identity, offload, tape, and
frame-graph optimizer/debug selectors have been removed.

## Metal backend selection

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_METAL4` | Opt in to the native Metal 4 (`MTL4CommandQueue` / `MTL4CommandBuffer` / `MTL4CommandAllocator` / `MTL4ArgumentTable` / `MTL4RenderCommandEncoder`) execution backend on macOS 26+ Apple Silicon devices supporting `MTLGPUFamilyMetal4`. Falls back to Metal 3 when unset, `0`, or unsupported by the host OS/GPU. | `0` |

See [DirectWireEncode requirements](../../specs/backend/direct-wire-encode/requirements.md)
and [qualification gaps](../../specs/backend/direct-wire-encode/gap.md).

## General renderer controls

Shader, Metal encoding, caches and debug controls remain owned by their domain
files:

| Domain | Active control documentation |
|---|---|
| Shader/PSO compilation, cache root and archive prewarm | [Pipeline cache](environment_variables_cache.rules.md) |
| Metal state/encoder diagnostics, shader routing and sub-command-buffer policy | [Encoder / state debug](environment_variables_encoder.rules.md) |
| Texture/shader dumps, validation and GPU capture | [Capture / Debug](environment_variables_capture.rules.md) |
| Performance counters and observer gating | [Perf counters](environment_variables_perf.rules.md) |
| Drawable acquisition, Present boundary and frame latency | [Present policy](environment_variables_present.rules.md) |
| Canonical V2 recording and full-snapshot diagnostics | [PE bridge / recorder](environment_variables_bridge.rules.md) |

Range-upload arena serialization, bounded captured-backing stamp batches and
immutable preparation remain unconditional synchronization contracts. See
[lock-scope refinement](../../specs/backend/lock-scope-refinement.md).
