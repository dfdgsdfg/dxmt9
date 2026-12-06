# dxmt9 Environment Variables - Renderer / DirectWireEncode

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index. DirectWireEncode is the sole documented backend execution architecture;
single-architecture runtime cutover is in progress. Legacy renderer mode,
partition, identity, offload, tape and frame-graph optimizer/debug selectors
are retired policy surfaces and must not be used to qualify the new architecture.

## Direct wire execution

| Var | Purpose | Cutover status |
|---|---|---|
| `DXMT9_EXECUTION_LANE` | Transitional device-immutable routing request. Exact `direct-wire` requests validated V2 ingress and the bounded chunk/mutation FIFO consumed directly by Encode. The pre-cutover implementation still resolves absence or unsupported requests/conflicts to its old route; that behavior is not a supported second architecture and must disappear with runtime cutover. | Transitional selector; do not infer a default-on flip from documentation deletion. |

See [DirectWireEncode requirements](../../specs/backend/direct-wire-encode/requirements.md)
and [qualification gaps](../../specs/backend/direct-wire-encode/gap.md).
T17 Wine wild correctness and T18 matched observer-off performance are next;
selecting the direct route alone does not supply that evidence.

## General renderer controls

Shader, Metal encoding, caches and debug controls remain owned by their domain
files; removing retired execution modes must not silently change these knobs:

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
[lock-scope refinement](../../specs/backend/lock-scope-refinement.md); this is
not a renderer mode or permission to retain a retired final-slot pipeline.
