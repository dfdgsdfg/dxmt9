# scripts/tools

General-purpose developer utilities that do not belong to a single suite,
check, tracing, or perf-analysis domain. `shader_corpus_tool.py` is also invoked
by Meson tests under `tests/meson.build` and `tests/scripts/meson.build`.

- `cleanup_dxmt9_temp_prefixes.py` — list/prune temporary Wine prefixes created
  by experiment runs.
- `gen_wine_d3d9_test_inventory.py` — regenerate `specs/tests/gap_d3d9_wine_test.md`
  from the local Wine D3D9 test suite checkout.
- `package_app_local.py` — assemble a self-contained `dxmt9-app-local`
  distribution from PE and unix builds.
- `run_with_timeout.py` — cross-platform subprocess timeout supervisor used by
  long-running wrappers.
- `shader_corpus_tool.py` — manage the shader corpus: list passing files,
  drift against upstream, and report model/opcode coverage gaps.
- `sync_corpus.sh` — sync a vkd3d upstream corpus into this tree via
  `shader_corpus_tool.py sync`.
