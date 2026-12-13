# dxmt9 Environment Variables — Capture / Debug

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (frame capture, dump, and validation knobs).
A flag is "set" when its value is a non-empty string that is not `0`, unless
documented otherwise. See the index for global notes.

## Capture / Debug

| Var | Purpose | Default | Where |
|---|---|---|---|
| `MTL_CAPTURE_ENABLED` / `METAL_CAPTURE_ENABLED` | Apple's Metal capture-layer env spellings seen in local workflows. Do **not** set these by default for 3DMark05 perf probes: current Wine/3DMark05 startup can black-screen with capture-layer env present. `run_3dmark05_perf_probe.sh` uses dxmt9's own `DXMT9_METAL_CAPTURE_FRAME/PATH` trigger and only adds `MTL_CAPTURE_ENABLED=1` when `DXMT9_3DMARK05_SET_MTL_CAPTURE_ENABLED=1` is deliberately set; either env satisfies the file-capture-layer preflight if a caller sets it explicitly | unset | Metal runtime |
| `DXMT9_SYNC_PSO_COMPILE` | Force draw/library PSO compilation to run inline instead of on the async compile queues. `MTL_CAPTURE_ENABLED=1` or `METAL_CAPTURE_ENABLED=1` also enables this path automatically because the capture layer has reproduced a hang while the encode thread waits on an async prefetched PSO future | `0` | `dxmt9_pipeline_cache.mm` |
| `DXMT9_3DMARK05_METAL_CAPTURE_DESTINATION` | 3DMark05 wrapper-only forwarder for `DXMT9_METAL_CAPTURE_DESTINATION`; use `developerTools` only when testing Xcode-attached capture without defaulting to `MTL_CAPTURE_ENABLED=1`. Preflight that Xcode can attach to the real Wine child and choose a reachable target frame; this route proves `destination=1` start/stop log lines and does not directly write `frame<N>.gputrace` | unset | `run_3dmark05_perf_probe.sh` |
| `DXMT9_3DMARK05_ALLOW_NO_FILE_CAPTURE_LAYER` | Disable the 3DMark05 wrapper's file-capture-layer preflight. Use only for deliberate late-failure diagnostics where `Capture layer is not inserted` at frame capture time is the expected evidence; normal file `.gputrace` runs should fail before Wine launch when the Wine child lacks `MetalCaptureEnabled` and no explicit `MTL_CAPTURE_ENABLED` / `METAL_CAPTURE_ENABLED` env is set | `0` | `run_3dmark05_perf_probe.sh` |
| `DXMT9_DUMP_GPU_TEXTURE_HANDLE` | Dump a specific texture (BMP) post-readback | unset | `dxmt9_capture.cpp` |
| `DXMT9_DUMP_GPU_TEXTURE_PATH` | Output path for texture BMP | unset | `dxmt9_capture.cpp` |
| `DXMT9_DUMP_TEXTURE_HANDLE` / `DXMT9_DUMP_TEXTURE_DIR` | CPU-shadow texture dump at upload. Writes the existing BMP view plus a full raw `.bin` for every selected 2D/cube/volume subresource; the raw filename records dimensions, row pitch, and slice pitch so signed/non-color formats and mip chains remain inspectable | unset | core/texture path |
| `DXMT9_DUMP_SHADER_DIR` / `DXMT9_DUMP_SHADER_BYTECODE_DIR` | Shader translation / bytecode dumps. `DXMT9_DUMP_SHADER_DIR` also writes `compiled/<sha256>.metal` and per-attempt JSON at shader library compilation, recording the exact UTF-8 source digest, options, success, architecture, OS and device. Any nonempty directory, including literal `0`, is enabled and diagnostic-only | unset | shader transform; `dxmt9_metal_async_compile.mm` |
| `DXMT9_FORCE_PRESENT_TEXTURE_HANDLE` | Force a specific texture as present source | unset | presenter |
| `DXMT9_CAPTURE_FRAME` | Internal backbuffer capture frame; also primary frame for multi-frame runs | unset | core / experiment runner |
| `DXMT9_CAPTURE_FRAMES` | Comma-separated internal backbuffer capture frame list | unset | core / experiment runner |
| `DXMT9_CAPTURE_RANGE` | Inclusive internal backbuffer capture range `start:end:interval` | unset | core / experiment runner |
| `DXMT9_EXPERIMENT_CAPTURE_PATH` | Single-frame experiment-harness capture path | unset | experiment runner |
| `DXMT9_EXPERIMENT_CAPTURE_DIR` | Multi-frame internal capture output directory (`frameNNNNNN.bmp`) | unset | core / experiment runner |
