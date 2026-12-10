# tests/native/backend

Metal backend specs — descriptor/key transforms, render-pass actions, queue
observer, and Apple-Silicon Stage 2 features (argbuf hybrid, tile FFP, MTLHeap
pooling). Most are CPU-only; a few hold `WMT::Reference<>` defaults so
NSObject release symbols link against winemetal.

| Spec | Covers (R-* anchor) |
|------|---------------------|
| `direct_wire_metal_oracle_spec.mm` | Live Metal 3 / Metal 4 DirectWire GPU readback oracle (57 scenarios) |
| `direct_wire_metal_lifecycle_spec.mm` | Live Metal DirectWire lifecycle, reset, and completion invariants |
| `drawable_token_spec.cpp` | Production stash/take/complete/fail predicates and deterministic wait handoff (`R-VERIF-3.6`) |
| `resource_lifetime_spec.cpp` | Initializer/reference lifetime truth tables plus direct HandleArena ABA reuse (`R-VERIF-3.1`–`3.4`) |
| `resource_hazard_spec.cpp` | Encoder hazard FSM via fake backend (`R-BACK-2.14-2.28`, `R-VERIF-4.4`) |
| `allocation_counter_spec.cpp` | Real perf-counter emission for Metal buffer allocations (wrapped via `assert_perf_counters`) (`R-BENCH-2.5`) |
| `metalcapture_spec.cpp` | MetalCapture marker placement + counter |
| `heap_pooling_spec.cpp` | MTLHeap small-resource pooling classify + lifetime (`R-BACK-5.9, 5.10, 14.*`) |
| `wmt_generate_mipmaps_metal_spec.mm` | Blit RGBA16Float 1024x1024 complete 11-level 2x2 mip-chain oracle (`R-BACK-5.*`) |
| `tile_ffp_selector_spec.cpp` | Tile-shader FFP capability gate + per-pass selector (`R-BACK-13.*`) |
| `tile_ffp_msl_spec.cpp` | Tile-FFP MSL emitter source contract |
| `wave5_metal_hw_opt_prop_spec.mm` | Untracked heap/mirror dedup, memoryless depth/load-action, and function-constant PSO specialization property & GPU oracle tests |
| `wave6_metal4_backend_prop_spec.mm` | Metal 4 command-allocator ring property tests, live Metal 4 vs Metal 3 GPU oracle, allocator stress, and offscreen present |

## Running

```sh
meson test -C build dxmt9-resource-hazard-spec
meson test -C build dxmt9-wave6-metal4-backend-prop-spec
```

`dxmt9-allocation-counter-spec` runs the test exe via the
`scripts/check/assert_perf_counters.py` wrapper to verify expected counter
keys appear in the perf JSON.

## Conventions

- Spec files: `<area>_spec.cpp` (snake_case). Probe-only files use an
  `_probe` suffix.
- Test target name: `dxmt9-<name>` (kebab).
- Specs holding `WMT::Reference<>` instances need `dxmt9_winemetal_dep`
  added to `dependencies:` so NSObject_release links — the test never
  actually constructs a live handle (default `handle == 0`).
- Probes that reach into bridge / commit_chunk paths from native main()
  may surface ASan halt-on-error issues; document non-registered probes
  with a comment in `meson.build`.
