# scripts/perf

Performance probe launchers, Xcode/xctrace/shader analyzers, ROI/image gates,
PE economy runners, and result summarizers. None are wired directly to Meson
runtime tests (their unit tests live in `tests/scripts/`).

## 3DMark05 & Xcode / xctrace Probe Pipeline
- `run_3dmark05_perf_probe.sh` — supervised 3DMark05 GT1 launcher (watchdogs,
  timeouts, capture-layer preflight, frame sampling, proof gates).
- `finalize_3dmark05_perf_probe.sh` — post-run/post-Xcode finalizer combining
  perf counters, encoder CSVs, Xcode exports, and comparison gates.
- `run_3dmark05_system_trace_sidecar.sh` — guarded wrapper launching
  `xcrun xctrace record --template 'Metal System Trace'` alongside a probe.
- `summarize_3dmark05_perf.py` — parse dxmt9 per-run perf logs into encoder,
  stream, indexed-probe, and per-frame sampling CSVs.
- `compare_3dmark05_perf_counters.py` — compare baseline/candidate probe outputs
  with strict P2/P3/P4, uniform-owner, compact-carrier, and locality gates.
- `compare_3dmark05_p4_pair.py` — compare paired P4 pacing/enqueue runs.
- `summarize_3dmark05_perf_gates.py` — aggregate VS-buffer scaling, semantic
  replay, PSO/visibility/backend-escape inputs into optimization gate verdicts.
- `summarize_3dmark05_cleanup_candidates.py` — non-destructive storage audit
  marking run IDs referenced by `docs/performance/**/*.md`.
- `summarize_index_cache_runtime.py` — summarize encoder-only reordered index
  cache telemetry.
- `summarize_visibility_scout.py` — summarize `frame<N>-visibility-scout.csv`.
- `select_3dmark05_payload_window.py` — rank row-local shader/state draw groups
  to choose same-run geometry capture windows.
- `summarize_xctrace_metal_intervals.py` — parse xctrace `metal-gpu-intervals`
  and join dxmt9 encoder attribution by `RenderPass[seq=...,enc=...]`.
- `summarize_xctrace_cpu_threads.py` — parse xctrace `time-profile` /
  `time-sample` / `thread-info` XML and emit P4 producer-thread wait verdicts.
- `summarize_gt2_present_gpu_latency.py` — phase-align GT2 Core Animation
  commits and Metal GPU/driver intervals across present intervals.
- `summarize_guest_pc_window.py` — difference complete guest-PC snapshots
  bracketed by encoded frame logs.
- `summarize_xcode_encoder_counters.py`, `analyze_xcode_dxmt_encoder_attribution.py`,
  `analyze_xcode_replay_variance.py`, `analyze_xcode_row_drift.py`,
  `compare_xcode_dxmt_bottlenecks.py` — parse, attribute, drift-check, and
  compare Xcode GPU encoder counter exports against dxmt9 rows.

## Backend-Shape, Route, & Shader Analyzers
- `analyze_vs_buffer_scaling.py` — decompose VS write movement across captures.
- `analyze_alpha_backend_candidates.py`, `analyze_encoder_row_shape.py`,
  `analyze_index_merge_scout.py`, `analyze_indexed_probe_classes.py`,
  `analyze_programmable_route_feasibility.py`, `analyze_pso_backend_churn.py`,
  `analyze_stream_ib_backend_churn.py`, `analyze_stream_ib_staging_feasibility.py`
  — preflight route, PSO, stream/IB, and geometry feasibility before Xcode runs.
- `analyze_shader_dumps.py`, `analyze_metal_shader_codegen.py`,
  `analyze_metal_shader_variants.py` — offline D3DBC/MSL/Metal shader-dump and
  variant codegen analysis.
- `plan_backend_escape_reduced_ab.py` — convert `audit_backend_escape_surface.py`
  findings into reduced A/B gate plans.
- `summarize_fragmentless_depth_route_gate.py` — gate fragmentless depth-only
  route equality and Xcode counter proofs.

## Visual ROI & Image Comparison
- `compare_experiment_images.py` — compare before/after screenshots with
  optional `--roi` scoring.
- `compare_attachment_dumps.py`, `summarize_color_attachment_dumps.py` —
  inspect and compare raw color/depth attachment binary dumps.
- `summarize_capture_rois.py`, `summarize_effect_geometry_roi.py`,
  `plan_effect_roi_forcewhite_probes.py`, `summarize_3dmark05_visual_target_gate.py`
  — detect candidate bright/warm ROIs, overlap effect-geometry draws, build
  force-white queues, and gate visual-target readiness.

## PE Economy & Present Policy Benchmarks
- `run_pe_constant_economy.py` / `summarize_pe_constant_economy.py` — run and
  qualify the 66-cell actual-PE constant-setter matrix.
- `run_pe_draw_parent_economy.py` / `summarize_pe_draw_parent_economy.py` — run
  and qualify the 27-cell public-COM setter/primitive/indexed matrix.
- `run_dx9_present_policy_ab.py` — A/B compare present policies across apps for
  `specs/benchmarks/`.
- `summarize_stkcop_fps.py` — summarize S.T.A.L.K.E.R. Call of Pripyat benchmark
  FPS windows and late stalls.
