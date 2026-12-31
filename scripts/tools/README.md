# scripts/tools

General-purpose developer utilities that do not belong to a single suite,
check, tracing, or perf-analysis domain. `shader_corpus_tool.py` is also invoked
by Meson tests under `tests/meson.build` and `tests/scripts/meson.build`.

- `cleanup_dxmt9_temp_prefixes.py` — list/prune temporary Wine prefixes created
  by experiment runs.
- `gen_wine_d3d9_test_inventory.py` — regenerate `specs/tests/gap_d3d9_wine_test.md`
  from the local Wine D3D9 test suite checkout.
- `link_arm64x.py` — link ARM64X hybrid `d3d9.dll` and `winemetal_dxmt9.dll`
  (app-local or `--builtin`) from ARM64EC and native ARM64 builds.
- `package_app_local.py` — assemble a self-contained `dxmt9-app-local`
  distribution from PE and unix builds.
- `package_notproton.py` — assemble a standalone NotProton plugin archive
  (`dxmt9-<version>-notproton.{tar.gz,zip}`) from build dirs or
  `--from-bundle`, keeping `winemetal_dxmt9.dll` Wine-builtin-stamped in
  `bridge/` while stripping builtin stamps on staged `d3d9.dll` / `d3d8.dll`.
- `run_with_timeout.py` — cross-platform subprocess timeout supervisor used by
  long-running wrappers.
- `shader_corpus_tool.py` — manage the shader corpus: list passing files,
  drift against upstream, and report model/opcode coverage gaps.
- `stamp_volatile_metadata.py` — audit `.textnv` for disallowed atomics/locks
  and stamp or verify sound PE `IMAGE_VOLATILE_METADATA` (`.voltbl` + base
  relocation) on x86/x64 `d3d9.dll` outputs.
- `stamp_wine_builtin.py` — stamp or verify the 32-byte `"Wine builtin DLL"`
  signature in PE modules for standalone `-Dwine_builtin_dll=true` builds.
- `sync_corpus.sh` — sync a vkd3d upstream corpus into this tree via
  `shader_corpus_tool.py sync`.
