# dxmt9 Environment Variables — Capture / Debug

Part of the [`index.md`](index.md)
index (frame capture, dump, and validation knobs).
A flag is "set" when its value is a non-empty string that is not `0`, unless
documented otherwise. See the index for global notes.

## Capture / Debug

| Var | Purpose | Default | Where |
|---|---|---|---|
| `MTL_CAPTURE_ENABLED` / `METAL_CAPTURE_ENABLED` | Apple's Metal capture-layer env spellings seen in local workflows. Do **not** set these by default for 3DMark05 perf probes: current Wine/3DMark05 startup can black-screen with capture-layer env present. `run_3dmark05_perf_probe.sh` uses dxmt9's own `DXMT9_METAL_CAPTURE_FRAME/PATH` trigger and only adds `MTL_CAPTURE_ENABLED=1` when `DXMT9_3DMARK05_SET_MTL_CAPTURE_ENABLED=1` is deliberately set; either env satisfies the file-capture-layer preflight if a caller sets it explicitly. Also automatically switches PSO compilation to synchronous mode to avoid capture-layer hangs | unset | Metal runtime; `dxmt9_pipeline_cache.mm` |
| `DXMT9_3DMARK05_METAL_CAPTURE_DESTINATION` | 3DMark05 wrapper-only forwarder for `DXMT9_METAL_CAPTURE_DESTINATION`; use `developerTools` only when testing Xcode-attached capture without defaulting to `MTL_CAPTURE_ENABLED=1`. Preflight that Xcode can attach to the real Wine child and choose a reachable target frame; this route proves `destination=1` start/stop log lines and does not directly write `frame<N>.gputrace` | unset | `run_3dmark05_perf_probe.sh` |
| `DXMT9_3DMARK05_ALLOW_NO_FILE_CAPTURE_LAYER` | Disable the 3DMark05 wrapper's file-capture-layer preflight. Use only for deliberate late-failure diagnostics where `Capture layer is not inserted` at frame capture time is the expected evidence; normal file `.gputrace` runs should fail before Wine launch when the Wine child lacks `MetalCaptureEnabled` and no explicit `MTL_CAPTURE_ENABLED` / `METAL_CAPTURE_ENABLED` env is set | `0` | `run_3dmark05_perf_probe.sh` |
| `DXMT9_DUMP_SHADER_DIR` / `DXMT9_DUMP_SHADER_BYTECODE_DIR` | Shader translation / bytecode dumps. `DXMT9_DUMP_SHADER_DIR` writes generated MSL sources as `<label>-shader-<h>-source-<h>.metal` in `dxmt9_draw_shader.cpp` and disables direct async compile in `dxmt9_metal_async_compile.mm`. Any nonempty directory, including literal `0`, is enabled and diagnostic-only | unset | `dxmt9_draw_shader.cpp`; `dxmt9_metal_async_compile.mm` |
| `DXMT9_CERTIFY_D3DBC` | Opt-in runtime certified translation validation for `translateD3DBytecodeToShaderIR` and `lowerD3dbcToSsaIr` via `dxmt9-shader-d3dbc-validator` (`LOWER_TRACE_V1`). `0`/unset disables with zero overhead; `1`/`log` logs `REJECT`; `strict`/`abort` logs `REJECT` and aborts immediately | `0` | `dxmt9_shader_d3dbc_validator_client.cpp`; `dxmt9_shader_translator.cpp`; `dxmt9_pipeline_cache.mm` |
| `DXMT9_CERTIFY_D3DBC_VALIDATOR` | Path to the `dxmt9-shader-d3dbc-validator` executable used when `DXMT9_CERTIFY_D3DBC` is enabled | `formal/lean/.lake/build/bin/dxmt9-shader-d3dbc-validator` | `dxmt9_shader_d3dbc_validator_client.cpp` |
| `DXMT9_CERTIFY_AIR` | Opt-in runtime certified translation validation for `SSA IR -> Direct AIR` via `dxmt9-shader-air-validator` (`TRACE_V1`). `0`/unset disables with zero overhead; `1`/`fallback` logs `REJECT` and falls back to MSL; `strict`/`abort` logs `REJECT` and aborts immediately | `0` | `dxmt9_shader_air_validator_client.cpp`; `dxmt9_pipeline_cache.mm` |
| `DXMT9_CERTIFY_AIR_VALIDATOR` | Path to the `dxmt9-shader-air-validator` executable used when `DXMT9_CERTIFY_AIR` is enabled | `formal/lean/.lake/build/bin/dxmt9-shader-air-validator` | `dxmt9_shader_air_validator_client.cpp` |
| `DXMT9_CERTIFY_MSL` | Opt-in runtime certified translation validation for `optimizeSsaIr`, `lowerRuntimeAbi`, and `tryEmitRuntimeMsl` via `dxmt9-shader-msl-validator` (`OPT_TRACE_V1`, `ABI_TRACE_V1`, `MSL_TRACE_V1`). `0`/unset disables with zero overhead; `1`/`log` logs `REJECT`; `strict`/`abort` logs `REJECT` and aborts immediately | `0` | `dxmt9_shader_msl_validator_client.cpp`; `dxmt9_pipeline_cache.mm` |
| `DXMT9_CERTIFY_MSL_VALIDATOR` | Path to the `dxmt9-shader-msl-validator` executable used when `DXMT9_CERTIFY_MSL` is enabled | `formal/lean/.lake/build/bin/dxmt9-shader-msl-validator` | `dxmt9_shader_msl_validator_client.cpp` |
| `DXMT9_CERTIFY_TBDR` | Opt-in runtime certified end-to-end TBDR translation validation (`LOWERING_TRACE_V1`) via `dxmt9-tbdr-validator`. `0`/unset disables with zero overhead; `1`/`log` logs `REJECT`; `strict`/`abort` logs `REJECT` and aborts immediately | `0` | `dxmt9_tbdr_validator_client.cpp`; `dxmt9_command_queue.mm` |
| `DXMT9_CERTIFY_TBDR_VALIDATOR` | Path to the `dxmt9-tbdr-validator` executable used when `DXMT9_CERTIFY_TBDR` is enabled | `formal/lean/.lake/build/bin/dxmt9-tbdr-validator` | `dxmt9_tbdr_validator_client.cpp` |
| `DXMT9_CAPTURE_FRAME` | Internal backbuffer capture frame; also primary frame for multi-frame runs | unset | core / experiment runner |
| `DXMT9_CAPTURE_FRAMES` | Comma-separated internal backbuffer capture frame list | unset | core / experiment runner |
| `DXMT9_CAPTURE_RANGE` | Inclusive internal backbuffer capture range `start:end:interval` | unset | core / experiment runner |
| `DXMT9_EXPERIMENT_CAPTURE_PATH` | Single-frame experiment-harness capture path | unset | experiment runner |
| `DXMT9_EXPERIMENT_CAPTURE_DIR` | Multi-frame internal capture output directory (`frameNNNNNN.bmp`) | unset | core / experiment runner |
