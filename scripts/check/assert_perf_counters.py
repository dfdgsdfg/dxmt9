#!/usr/bin/env python3
import os
import re
import subprocess
import sys


COUNTER_RE = re.compile(r"\b([a-zA-Z0-9_]+)=([^\s]+)")
PERF_PREFIX = "[dxmt9-perf] "


def fail(message: str) -> int:
    print(f"assert_perf_counters.py: {message}", file=sys.stderr)
    return 1


def main() -> int:
    if len(sys.argv) < 2:
        return fail("usage: assert_perf_counters.py <executable>")

    env = os.environ.copy()
    env["DXMT_PERF_COUNTERS"] = "1"
    result = subprocess.run(
        sys.argv[1:],
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if result.returncode != 0:
        sys.stdout.write(result.stdout)
        sys.stderr.write(result.stderr)
        return result.returncode

    perf_lines = [
        line for line in result.stderr.splitlines() if line.startswith(PERF_PREFIX)
    ]
    if len(perf_lines) != 1:
        return fail(f"expected one {PERF_PREFIX!r} line, got {len(perf_lines)}")

    counters = dict(COUNTER_RE.findall(perf_lines[0]))
    expected = {
        "metal_buffers": "2",
        "metal_buffer_bytes": "768",
        "draw_geometry_samples": "1",
        "draw_geometry_ffp": "1",
        "draw_geometry_vs": "0",
        "draw_geometry_indexed": "1",
        "draw_geometry_index16": "1",
        "draw_geometry_index32": "0",
        "draw_geometry_direct": "0",
        "draw_geometry_up": "1",
        "draw_geometry_expanded": "0",
        "draw_geometry_nonzero_base_vertex": "1",
        "draw_geometry_nonzero_start_index": "1",
        "draw_geometry_nonzero_stream0_offset": "1",
        "draw_geometry_last_stream0_stride": "32",
        "draw_geometry_last_decl_hash": "0x1234",
        "uniform_vs_consts_calls": "0",
        "uniform_vs_consts_bytes": "0",
        "uniform_ps_consts_calls": "0",
        "uniform_ps_consts_bytes": "0",
        "ring_arena_heap_fallback_count": "0",
        "ring_arena_heap_fallback_bytes": "0",
        "ring_arena_heap_fallback_argbuf": "0",
        "ring_arena_heap_fallback_lambda": "0",
        "ring_arena_heap_fallback_staging": "0",
        "ring_arena_heap_fallback_copytemp": "0",
        "render_pass_store_action_store": "0",
        "render_pass_store_action_dontcare": "0",
        "render_pass_store_action_resolve": "0",
        "render_pass_store_action_depth_store": "0",
        "render_pass_store_action_depth_dontcare": "0",
        "render_pass_store_action_stencil_store": "0",
        "render_pass_store_action_stencil_dontcare": "0",
    }
    for key, value in expected.items():
        actual = counters.get(key)
        if actual != value:
            return fail(f"expected {key}={value}, got {actual!r}")

    # encodeDraw() sub-phase CPU timers must always be emitted so that downstream
    # parsers can consume them; the allocation-counter spec exercises no real
    # encodeDraw path, so these are presence-only checks (exact ms is non-deterministic).
    sub_phase_keys = (
        "d3d9_snapshot_cache_hit_cpu_ms",
        "d3d9_snapshot_cache_miss_cpu_ms",
        "d3d9_snapshot_cache_direct_hit_cpu_ms",
        "d3d9_snapshot_cache_direct_miss_cpu_ms",
        "d3d9_snapshot_cache_batch_hit_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_cpu_ms",
        "d3d9_snapshot_cache_binding_layout_cpu_ms",
        "d3d9_snapshot_cache_uniform_refresh_cpu_ms",
        "d3d9_snapshot_cache_uniform_build_cpu_ms",
        "d3d9_snapshot_cache_uniform_hash_cpu_ms",
        "d3d9_snapshot_cache_miss_shader_layout_cpu_ms",
        "d3d9_snapshot_cache_miss_uniform_build_cpu_ms",
        "d3d9_snapshot_cache_miss_hot_build_cpu_ms",
        "d3d9_snapshot_cache_direct_miss_shader_layout_cpu_ms",
        "d3d9_snapshot_cache_direct_miss_uniform_build_cpu_ms",
        "d3d9_snapshot_cache_direct_miss_hot_build_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_shader_layout_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_zero_init_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_zero_init_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_stream_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_shader_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_constant_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_texture_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_sampler_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_render_state_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_attachment_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_key_uniform_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_binding_copy_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_render_state_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_texture_stage_state_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_sampler_state_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_tail_copy_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_hot_build_flat_render_reuse_hits",
        "d3d9_snapshot_cache_batch_miss_hot_build_flat_render_reuse_misses",
        "d3d9_snapshot_cache_batch_miss_hot_build_flat_tss_reuse_hits",
        "d3d9_snapshot_cache_batch_miss_hot_build_flat_tss_reuse_misses",
        "d3d9_snapshot_cache_batch_miss_hot_build_flat_sampler_reuse_hits",
        "d3d9_snapshot_cache_batch_miss_hot_build_flat_sampler_reuse_misses",
        "d3d9_snapshot_cache_batch_miss_uniform_nonconst_hash_reuse_hits",
        "d3d9_snapshot_cache_batch_miss_uniform_nonconst_hash_reuse_misses",
        "d3d9_snapshot_cache_batch_miss_uniform_build_calls",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_copy_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_copy_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ffp_matrix_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ffp_material_light_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_texture_transform_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_clip_plane_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_hash_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_world_view_proj_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_ffp_world_view_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_ffp_normal_matrix_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_material_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_lights_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_ffp_blend_wvp_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_texture_transforms_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_nonconst_hash_clip_planes_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_payload_combine_hash_cpu_ms",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_no_usage",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full_no_usage",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_unknown",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full_unknown",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_unknown_bytecode",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full_unknown_bytecode",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_unknown_non_bytecode",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full_unknown_non_bytecode",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_indexed_float",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_indexed_float_min_safe_bytes",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_indexed_float_potential_saved_bytes",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full_indexed_float",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_indexed_int",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full_indexed_int",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_full_indexed_bool",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_full_indexed_bool",
        "d3d9_snapshot_cache_batch_miss_uniform_build_vs_const_hash_bytes",
        "d3d9_snapshot_cache_batch_miss_uniform_build_ps_const_hash_bytes",
        "d3d9_snapshot_uniform_build_calls",
        "d3d9_snapshot_uniform_build_vs_const_copy_cpu_ms",
        "d3d9_snapshot_uniform_build_ps_const_copy_cpu_ms",
        "d3d9_snapshot_uniform_build_ffp_matrix_cpu_ms",
        "d3d9_snapshot_uniform_build_ffp_material_light_cpu_ms",
        "d3d9_snapshot_uniform_build_texture_transform_cpu_ms",
        "d3d9_snapshot_uniform_build_clip_plane_cpu_ms",
        "d3d9_snapshot_uniform_build_hash_cpu_ms",
        "d3d9_snapshot_uniform_build_vs_const_hash_cpu_ms",
        "d3d9_snapshot_uniform_build_ps_const_hash_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_world_view_proj_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_ffp_world_view_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_ffp_normal_matrix_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_material_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_lights_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_ffp_blend_wvp_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_texture_transforms_cpu_ms",
        "d3d9_snapshot_uniform_build_nonconst_hash_clip_planes_cpu_ms",
        "d3d9_snapshot_uniform_build_payload_combine_hash_cpu_ms",
        "d3d9_snapshot_uniform_build_vs_const_hash_full",
        "d3d9_snapshot_uniform_build_ps_const_hash_full",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_no_usage",
        "d3d9_snapshot_uniform_build_ps_const_hash_full_no_usage",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_unknown",
        "d3d9_snapshot_uniform_build_ps_const_hash_full_unknown",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_unknown_bytecode",
        "d3d9_snapshot_uniform_build_ps_const_hash_full_unknown_bytecode",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_unknown_non_bytecode",
        "d3d9_snapshot_uniform_build_ps_const_hash_full_unknown_non_bytecode",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_indexed_float",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_indexed_float_min_safe_bytes",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_indexed_float_potential_saved_bytes",
        "d3d9_snapshot_uniform_build_ps_const_hash_full_indexed_float",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_indexed_int",
        "d3d9_snapshot_uniform_build_ps_const_hash_full_indexed_int",
        "d3d9_snapshot_uniform_build_vs_const_hash_full_indexed_bool",
        "d3d9_snapshot_uniform_build_ps_const_hash_full_indexed_bool",
        "d3d9_snapshot_uniform_build_vs_const_hash_bytes",
        "d3d9_snapshot_uniform_build_ps_const_hash_bytes",
    )
    for key in sub_phase_keys:
        if key not in counters:
            return fail(f"expected key {key} present in [dxmt9-perf] line")

    sys.stdout.write(result.stdout)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
