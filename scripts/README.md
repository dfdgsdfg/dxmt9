# scripts

Helper scripts grouped by purpose. Implementation-side conventions live in
`agents/rules/codebase_conventions.rules.md`; generated bridge sources are
produced from `codegen/` and consumed by Meson `custom_target`s.

| Directory     | Role                                                       | Meson-wired |
|---------------|------------------------------------------------------------|-------------|
| `codegen/`    | Build-time codegen consumed by Meson `custom_target`s      | yes         |
| `check/`      | Validation and audit scripts run as Meson tests            | yes         |
| `build_apps/` | D3D9 sample-app build helpers                              | no          |
| `run_apps/`   | Per-app experiment runners and launch wrappers             | no          |
| `run_suites/` | Multi-app conformance, benchmark, and regression suites    | no          |
| `perf/`       | 3DMark05/Xcode/xctrace/shader perf probes and analyzers    | no          |
| `tracing/`    | Perfetto normalization, qualification, and trace retention | no          |
| `install/`    | Wine and Heroic prefix setup                               | no          |
| `wine/`       | Wine toolchain and prefix resolution (`__init__.py`, `resolve.py`, `bootstrap_prefix.py`, `install_wine.py`) | no |
| `tools/`      | General-purpose dev tooling (corpus, packaging, cleanup)   | partial     |

Root helpers:
- `run_python.sh` — uv-locked Python interpreter wrapper used by Meson and CLI scripts.
- `bench_compare.sh` — `dxmt9-bench` JSON/JSONL regression comparison wrapper.

`tools/` is marked partial because `shader_corpus_tool.py` is invoked by the
`dxmt9-shader-corpus-gaps` Meson test even though most other entries in
`tools/` are not.

See the per-directory `README.md` for the file inventory and one-line
descriptions of each script.
