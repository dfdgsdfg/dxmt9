# Python harness tests and static/manifest/style audit tests.

if host_machine.system() == 'darwin'
  test('dxmt9-thread-cpu-calibration', dxmt9_thread_cpu_tool,
       args: ['--self-check'],
       suite: ['scripts', 'cpu'],
       timeout: 15)
  test('dxmt9-thread-cpu-peer', python3,
       args: [join_paths(meson.project_source_root(), 'tests/scripts/test_darwin_thread_cpu_peer.py'),
              dxmt9_thread_cpu_tool.full_path()],
       suite: ['scripts', 'cpu'],
       timeout: 15)
endif

test('dxmt9-observe-darwin-thread-cpu', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_observe_darwin_thread_cpu.py')],
     suite: ['scripts', 'cpu'])

test('dxmt9-d3d9-pe-process-vertices-split-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_d3d9_pe_process_vertices_split.py')],
     suite: ['pe', 'audits', 'scripts'])

test('dxmt9-pe-multithreaded-guard-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_pe_multithreaded_guards.py')],
     suite: ['pe', 'audits', 'scripts'])

test('dxmt9-pe-layer-boundaries-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_pe_layer_boundaries.py')],
     suite: ['pe', 'audits', 'scripts'])

test('dxmt9-dxmt9-layer-boundaries-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_dxmt9_layer_boundaries.py')],
     suite: ['dxmt9', 'audits', 'scripts'])

test('dxmt9-code-style-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_code_style.py')],
     suite: ['audits', 'scripts'])

clang_format = find_program('clang-format', required: false)
if clang_format.found()
  test('dxmt9-clang-format-audit', python3,
       args: [join_paths(meson.project_source_root(), 'scripts/check/audit_clang_format.py'),
              '--clang-format', clang_format.full_path()],
       suite: ['audits', 'scripts'])
endif

test('dxmt9-specs-hygiene-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_specs_hygiene.py')],
     suite: ['audits', 'scripts'])
test('dxmt9-test-audit-specs-hygiene', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_audit_specs_hygiene.py')],
     suite: ['audits', 'scripts', 'cpu'])

test('dxmt9-test-present-work', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_present_work.py')],
     suite: ['scripts', 'cpu'])

test('dxmt9-test-bench-compare', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_bench_compare.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-test-pbt-bench-corpus', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_pbt_bench_corpus.py')],
     suite: ['scripts', 'cpu'])

test('dxmt9-ephyra-manifest-check', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_ephyra_manifest.py')],
     suite: ['ephyra', 'audits', 'scripts'])
test('dxmt9-formal-manifest-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/verify/cli.py'), 'audit-bindings'],
     suite: ['verification', 'audits', 'scripts'])
test('dxmt9-api-constants-drift-audit', python3,
     args: [join_paths(meson.project_source_root(), 'formal/generator/generate.py'),
            '--check', '--constants'],
     suite: ['verification', 'audits', 'scripts'])
# Offline structural audit: checks TLA+ manifest/cfg non-equivalence, replays
# Lean 4 safe/mutant queries, and runs shared C++ differential suites. Live
# per-model TLC counterexample replay runs under `--live-tlc` / `meson test -C build --suite tla`.
test('dxmt9-tla-tri-oracle-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/verify_tla_tri_oracle.py'),
            '--offline-traces', '--run-cpp', '--build-dir', meson.project_build_root()],
     depends: [
       ring_lean_differential_prop_spec,
       state_lean_differential_prop_spec,
       formal_lean_differential_prop_spec,
       semantics_lean_differential_prop_spec,
     ],
     suite: ['verification', 'audits', 'scripts'],
     timeout: 120)
test('dxmt9-test-verify-orchestrator', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_verify_orchestrator.py')],
     suite: ['verification', 'scripts', 'cpu'])
test('dxmt9-test-check-ephyra-manifest', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_check_ephyra_manifest.py')],
     suite: ['ephyra', 'scripts', 'cpu'])
test('dxmt9-test-hunt-ephyra', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_hunt_ephyra.py')],
     suite: ['ephyra', 'scripts', 'cpu'])
test('dxmt9-test-temporal-hunt', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_temporal_hunt.py')],
     suite: ['ephyra', 'scripts', 'cpu'])

# PE ABI/codegen source audit and fault-matrix / bridge-codegen Python harnesses.
test('dxmt9-d3d9-fault-matrix-script-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_d3d9_fault_matrix.py')],
     env: dxmt9_native_test_env,
     suite: ['pe', 'scripts', 'cpu'])
test('dxmt9-bridge-codegen-abi-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_bridge_codegen_abi.py')],
     env: dxmt9_native_test_env,
     suite: ['bridge', 'scripts', 'cpu'])
test('dxmt9-install-sh-script-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_install_sh.py')],
     env: dxmt9_native_test_env,
     suite: ['scripts', 'cpu'])
test('dxmt9-notproton-packaging-script-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_notproton_packaging.py')],
     env: dxmt9_native_test_env,
     suite: ['scripts', 'cpu'])
test('dxmt9-arm64-packaging-script-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_arm64_packaging.py')],
     env: dxmt9_native_test_env,
     suite: ['scripts', 'cpu'])
test('dxmt9-stamp-volatile-metadata-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_stamp_volatile_metadata.py')],
     env: dxmt9_native_test_env,
     suite: ['scripts', 'cpu'])
test('dxmt9-pe-device-abi-source-spec', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_d3d9_pe_abi_codegen.py'),
            '--source-only'],
     env: dxmt9_native_test_env,
     suite: ['pe', 'audits', 'scripts'])
test('dxmt9-pe-device-abi-audit-negative-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_audit_d3d9_pe_abi_codegen.py')],
     env: dxmt9_native_test_env,
     suite: ['pe', 'audits', 'scripts'])
test('dxmt9-pe-i686-fex-codegen-audit-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_audit_pe_i686_fex_codegen.py')],
     env: dxmt9_native_test_env,
     suite: ['pe', 'audits', 'scripts'])

verify_tla_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_tla.sh')
test('dxmt9-verify-tla-inventory', bash, args: [verify_tla_script, '--inventory-only'],
     suite: ['tla', 'audits', 'scripts'],
     is_parallel: false,
     timeout: 60)
foreach tla_dom : ['d3d8', 'direct_wire', 'pe', 'pipeline', 'present', 'queries', 'resources', 'rings', 'tracing']
  test('dxmt9-verify-tla-' + tla_dom.replace('_', '-'), bash,
       args: [verify_tla_script, '--domain', tla_dom],
       suite: ['tla'],
       is_parallel: false,
       timeout: 600)
endforeach
verify_tlaps_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_tlaps.sh')
test('dxmt9-verify-tlaps-inventory', bash, args: [verify_tlaps_script, '--inventory-only'],
     suite: ['tlaps', 'tla', 'audits', 'scripts'],
     is_parallel: false,
     timeout: 60)
test('dxmt9-verify-tlaps', bash, args: [verify_tlaps_script],
     suite: ['tlaps', 'verification', 'scripts'],
     is_parallel: false,
     timeout: 600)
verify_lean_rings_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_rings.sh')
test('dxmt9-verify-lean-rings', bash, args: [verify_lean_rings_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_formal_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_formal.sh')
test('dxmt9-verify-lean-formal', bash, args: [verify_lean_formal_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_semantics_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_semantics.sh')
test('dxmt9-verify-lean-semantics', bash, args: [verify_lean_semantics_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_air_validator_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_air_validator.sh')
test('dxmt9-verify-lean-air-validator', bash, args: [verify_lean_air_validator_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_msl_validator_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_msl_validator.sh')
test('dxmt9-verify-lean-msl-validator', bash, args: [verify_lean_msl_validator_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_d3dbc_validator_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_d3dbc_validator.sh')
test('dxmt9-verify-lean-d3dbc-validator', bash, args: [verify_lean_d3dbc_validator_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_tbdr_validator_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_tbdr_validator.sh')
test('dxmt9-verify-lean-tbdr-validator', bash, args: [verify_lean_tbdr_validator_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_cross_validator_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_cross_validator.sh')
test('dxmt9-verify-lean-cross-validator', bash, args: [verify_lean_cross_validator_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
verify_lean_d3d8_script = join_paths(meson.project_source_root(), 'scripts', 'check', 'verify_lean_d3d8.sh')
test('dxmt9-verify-lean-d3d8', bash, args: [verify_lean_d3d8_script],
     suite: ['verification', 'scripts', 'cpu'],
     is_parallel: false,
     timeout: 180)
test('dxmt9-manifest-check', bash,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_manifest.sh')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-shader-corpus-gaps', python3,
     args: [
       join_paths(meson.project_source_root(), 'scripts/tools/shader_corpus_tool.py'),
       'gaps',
       '--fail-on-metadata-gaps',
     ],
     suite: ['shader', 'audits', 'scripts'],
     is_parallel: false)
test('dxmt9-d3d9-conformance-manifest-check', bash,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_d3d9_conformance_manifest.sh')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-d3d9-conformance-status-report', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_d3d9_conformance_status.py')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-drift-report', bash,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_drift.sh')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-perf-counter-table-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_perf_counter_table.py')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-perf-counter-table-audit-unit', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_audit_perf_counter_table.py')],
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-perf-counter-callsite-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_perf_counter_callsites.py')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-perf-counter-schema-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_perf_counter_schema.py')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-perf-docs-source-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_perf_docs_sources.py')],
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-python-environment-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_python_environment.py')],
     workdir: meson.project_source_root(),
     suite: ['audits', 'scripts'],
     is_parallel: false)
# winemetal_dxmt9.so install_name fixup audit — see
# scripts/check/audit_winemetal_install_names.py for the rationale. Catches
# a partial-build regression where the post-link `winemetal_unix_install_name_fixup`
# custom_target did not run and the .so kept bare `winemac.so`/`ntdll.so`
# deps that silently break the PE/unix bridge lookup.
test('dxmt9-winemetal-install-name-audit', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/audit_winemetal_install_names.py')],
     depends: dxmt9_winemetal_unix_install_name_fixup,
     suite: ['audits', 'scripts'],
     is_parallel: false)
test('dxmt9-corpus-sync-smoke', python3,
     args: [join_paths(meson.project_source_root(), 'tests/shader_runner/corpus_sync_smoke.py')],
     suite: ['scripts', 'cpu'],
     is_parallel: false)
foreach wine_test : ['install_hadron', 'wow64_stage', 'hadron_benchmarks']
  test('dxmt9-' + wine_test.replace('_', '-'), python3,
       args: [join_paths(meson.project_source_root(), 'tests/scripts/test_' + wine_test + '.py')],
       workdir: meson.project_source_root(),
       suite: ['scripts', 'cpu'])
endforeach
test('dxmt9-wine-resolve', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_wine_resolve.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-run-d3d9-conformance', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_run_d3d9_conformance.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-winemetal-module-identity', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_winemetal_module_identity.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)

test('dxmt9-run-experiment-wsi-acquisition', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_wsi_layer_acquisition_extract.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-run-experiment-renderer-defaults', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_run_experiment_renderer_defaults.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-run-experiment-counters', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_run_experiment_counters.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-experiment-profile-defaults', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_experiment_profile_defaults.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)

# Script unit tests: test_<stem>.py -> dxmt9-<stem with dashes>.
test('dxmt9-3dmark05-probe-scripts', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_3dmark05_probe_scripts.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     timeout: 120,
     is_parallel: false)
test('dxmt9-3dmark05-lane', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_3dmark05_lane.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-3dmark06-lane', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_3dmark06_lane.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-sfiv-config', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_sfiv_config.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-supcom-fa-launcher', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_supcom_fa_launcher.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-d3d8-launchers', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_d3d8_launchers.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'])
test('dxmt9-stkcop-lane', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_stkcop_lane.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-3dmark-result-artifacts', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_3dmark_result_artifacts.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-alpha-backend-candidates', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_alpha_backend_candidates.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-encoder-row-shape', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_encoder_row_shape.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-index-merge-scout', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_index_merge_scout.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-indexed-probe-classes', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_indexed_probe_classes.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-programmable-route-feasibility', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_programmable_route_feasibility.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-pso-backend-churn', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_pso_backend_churn.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-shader-dumps', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_shader_dumps.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-stream-ib-backend-churn', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_stream_ib_backend_churn.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-stream-ib-staging-feasibility', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_stream_ib_staging_feasibility.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-vs-buffer-scaling', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_vs_buffer_scaling.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-xcode-dxmt-encoder-attribution', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_xcode_dxmt_encoder_attribution.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-xcode-replay-variance', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_xcode_replay_variance.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-analyze-xcode-row-drift', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_analyze_xcode_row_drift.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-audit-backend-escape-surface', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_audit_backend_escape_surface.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-audit-perf-docs-sources', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_audit_perf_docs_sources.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-compare-3dmark05-perf-counters', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_compare_3dmark05_perf_counters.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-compare-attachment-dumps', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_compare_attachment_dumps.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-compare-experiment-images', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_compare_experiment_images.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-compare-xcode-dxmt-bottlenecks', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_compare_xcode_dxmt_bottlenecks.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-metal-shader-codegen', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_metal_shader_codegen.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-plan-backend-escape-reduced-ab', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_plan_backend_escape_reduced_ab.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-plan-effect-roi-forcewhite-probes', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_plan_effect_roi_forcewhite_probes.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-select-3dmark05-payload-window', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_select_3dmark05_payload_window.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-3dmark05-cleanup-candidates', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_3dmark05_cleanup_candidates.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-3dmark05-perf', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_3dmark05_perf.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-pe-constant-economy', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_pe_constant_economy.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-pe-draw-parent-economy', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_pe_draw_parent_economy.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-3dmark05-perf-gates', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_3dmark05_perf_gates.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-3dmark05-visual-target-gate', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_3dmark05_visual_target_gate.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-capture-rois', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_capture_rois.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-color-attachment-dumps', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_color_attachment_dumps.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-effect-geometry-roi', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_effect_geometry_roi.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-fragmentless-depth-route-gate', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_fragmentless_depth_route_gate.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-index-cache-runtime', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_index_cache_runtime.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-visibility-scout', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_visibility_scout.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-xcode-encoder-counters', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_xcode_encoder_counters.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-xctrace-cpu-threads', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_xctrace_cpu_threads.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-summarize-xctrace-metal-intervals', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_summarize_xctrace_metal_intervals.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)
test('dxmt9-symbolicate-xctrace-pe', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_symbolicate_xctrace_pe.py')],
     workdir: meson.project_source_root(),
     suite: ['scripts', 'cpu'],
     is_parallel: false)

foreach tracing_test : ['harness', 'normalize', 'consumer', 'external', 'store', 'sidecar']
  test('dxmt9-tracing-' + tracing_test, python3,
       args: [join_paths(meson.project_source_root(),
              'tests/scripts/test_tracing_' + tracing_test + '.py')],
       suite: ['scripts', 'cpu'])
endforeach
test('dxmt9-trace-mcp-server', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_trace_mcp_server.py')],
     suite: ['scripts', 'cpu'])
foreach retention_test : ['retention_archive', 'trace_retention', 'retention_resolver']
  test('dxmt9-' + retention_test.replace('_', '-'), python3,
       args: [join_paths(meson.project_source_root(),
              'tests/scripts/test_' + retention_test + '.py')],
       suite: ['scripts', 'cpu'], is_parallel: false)
endforeach
test('dxmt9-tracing-observer-controls', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_qualify_trace_observer.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-tracing-lifecycle-binding', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_tracing_lifecycle.py')],
     suite: ['audits', 'scripts'])
test('dxmt9-tracing-gpu-retirement-binding', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_tracing_gpu_retirement.py')],
     suite: ['audits', 'scripts'])
test('dxmt9-tracing-sdk-pin', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_tracing_sdk_pin.py')],
     suite: ['audits', 'scripts'])
test('dxmt9-applegpu-pin', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_applegpu_pin.py')],
     suite: ['audits', 'scripts'])
test('dxmt9-shader-agx-manifest-check', python3,
     args: [join_paths(meson.project_source_root(), 'scripts/check/check_shader_agx_manifest.py')],
     suite: ['shader', 'audits', 'scripts'])
test('dxmt9-staging-build-parity-test', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_staging_build_parity.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-test-check-shader-agx-manifest', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_check_shader_agx_manifest.py')],
     suite: ['shader', 'scripts', 'cpu'])
test('dxmt9-runtime-policy-retirement', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_runtime_policy_retirement.py')],
     suite: ['audits', 'scripts'])
test('dxmt9-shared-diagnostic-store', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_shared_diagnostic_store.py')],
     suite: ['observability', 'scripts'])
test('dxmt9-stkcop-fps-windows', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_stkcop_fps_windows.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-stkcop-audio-controls', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_stkcop_audio_controls.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-binprobe-pe-d3d9-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_binprobe_pe_d3d9.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-wine-prefix-skill-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_wine_prefix_skill.py')],
     suite: ['scripts', 'cpu'])
test('dxmt9-macos-foreground-spec', python3,
     args: [join_paths(meson.project_source_root(), 'tests/scripts/test_macos_foreground.py')],
     suite: ['scripts', 'cpu'])
