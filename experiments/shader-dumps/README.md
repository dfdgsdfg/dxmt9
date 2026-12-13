# Real-World D3DBC Shader Dumps (`experiments/shader-dumps/`)

Local-only storage for captured D3DBC bytecode bundles (`*.bin` / `*.txt`
from `DXMT9_DUMP_SHADER_BYTECODE_DIR`) used by `dxmt9-shader-air-batch-gate`.

- Everything under `experiments/shader-dumps/<bundle-id>/` is gitignored via
  `experiments/shader-dumps/*` (keeping only this `README.md` tracked).
- **Never** force-add (`git add -f`) third-party `.bin` / `.txt` shader dumps or
  per-bundle manifests into git.

## Required Per-Bundle Provenance (`MANIFEST.toml`)

Every bundle directory under `experiments/shader-dumps/<bundle-id>/` must carry
a `MANIFEST.toml` alongside its `*.bin` files:

```toml
manifest_version = 1
schema = "dxmt9.d3dbc_dump_manifest.v1"

[provenance]
bundle_id = "3dmark05-gt1"
app_id = "app-d3d9-3dmark05"
scene = "gt1"
source_kind = "local-capture"          # or "synthetic-selftest"
license_scope = "local-only-third-party"
captured_at = "2026-12-10T11:30:00Z"  # RFC 3339 UTC
dxmt9_git_sha = "60435da4"
wine_id = "sikarugir-cx-24.0.7"
capture_command = "..."
notes = ""

[summary]
bin_count = 142
unique_hash_count = 142
content_sha256 = "<optional sha256 over sorted (relpath, sha256)>"
```

Full specification: [d3dbc_batch_gate_spec.md](../../specs/d3d9/shader/d3dbc_batch_gate_spec.md)
(`R-CORE-SHADER-12.*`).
