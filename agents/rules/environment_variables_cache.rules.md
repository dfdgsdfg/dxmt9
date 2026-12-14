# dxmt9 Environment Variables — Pipeline cache

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (archive prewarm and cache-root controls). A flag is "set" when its value
is a non-empty string that is not `0`, unless documented otherwise. See the
index for global notes.

## Pipeline cache

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_PREWARM` | Override Metal 4 `MTL4Archive` / `MTL4PipelineDataSetSerializer` prewarm mode: `full` / `lazy` / `disabled`. `full` loads the base archive and `.delta.0..3` companion deltas asynchronously off the device-init critical path (PSO lookups compile-fallback until attach and serialize new entries into rolling `.delta.0..3` slots) | release=`full`, debug=`lazy` |
| `DXMT9_ARCHIVE_MAX_PREWARM_MB` | Size guard for `full` prewarm (numeric MiB): an archive larger than this demotes to the lazy path with one warn and a counter instead of loading. `0`/unparseable falls back to the default | `512` |
| `DXMT9_CACHE_DIR` | Override dxmt9 cache root for shader archives | platform cache dir |
| `DXMT9_CLEAR_SHADER_CACHE` | Clear cached Metal 4 shader archives on startup before prewarm | `0` |
| `DXMT9_PSO_COMPILE_THREADS` | Override the PSO compile thread-pool worker count (numeric); `0`/unparseable falls back to the hardware-concurrency default | derived |
| `DXMT9_PSO_PREFETCH_CAP` | Maximum number of in-flight lookahead async PSO prefetch jobs queued at once (numeric; `0` disables prefetch) | `16` |
