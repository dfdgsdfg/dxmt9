#!/usr/bin/env python3
"""Deterministic tests for PBT benchmark corpus generation and aggregation."""
from __future__ import annotations

from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[2]


def load_module(name: str, rel_path: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / rel_path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


GEN = load_module("generate_pbt_bench_corpus", "scripts/perf/generate_pbt_bench_corpus.py")
RUN = load_module("run_pbt_bench", "scripts/perf/run_pbt_bench.py")


def make_row(
    *,
    scenario: str = "direct_encode_chunk",
    lane: str = "direct-wire",
    seed_id: str = "steady_512",
    workload_class: str = "steady",
    round_id: int = 0,
    sample_id: int = 0,
    iterations: int = 8,
    elapsed_ns: float = 160000.0,
    draw_count: int = 512,
    record_count: int = 513,
    post_warmup_allocs: int = 0,
    opened_passes: int = 1,
    fused_clears: int = 0,
    raw_hazard_splits: int = 0,
    committed_sub_cbs: int = 1,
    discarded_color_stores: int = 0,
    discarded_depth_stores: int = 0,
    discarded_stencil_stores: int = 0,
) -> dict:
    total_draws = draw_count * iterations
    total_records = record_count * iterations
    return {
        "scenario": scenario,
        "lane": lane,
        "qualification": "observer-off-native-cpu",
        "policy": "off",
        "pass_lowering": "tbdr",
        "seed_id": seed_id,
        "seed_sha256": "a" * 64,
        "campaign_id": "pbt-bench-v1",
        "source": "LGPL-2.1-or-later deterministic property-fuzz V2 benchmark generator",
        "workload_class": workload_class,
        "seed": str(ROOT / "benchmarks/seeds/pbt" / f"{seed_id}.bin"),
        "round": round_id,
        "sample": sample_id,
        "iterations": iterations,
        "elapsed_ns": elapsed_ns,
        "record_count": record_count,
        "draw_count": draw_count,
        "draws_per_sec": total_draws * 1e9 / elapsed_ns,
        "ns_per_record": elapsed_ns / total_records,
        "ns_per_draw": elapsed_ns / total_draws,
        "post_warmup_allocs": post_warmup_allocs,
        "opened_passes": opened_passes,
        "fused_clears": fused_clears,
        "raw_hazard_splits": raw_hazard_splits,
        "committed_sub_cbs": committed_sub_cbs,
        "discarded_color_stores": discarded_color_stores,
        "discarded_depth_stores": discarded_depth_stores,
        "discarded_stencil_stores": discarded_stencil_stores,
        "counter_scope": "separate-direct-fake-precheck",
    }


def make_gpu_row(
    *,
    lane: str = "direct-wire-gpu",
    seed_id: str = "pass_elision_tbdr",
    workload_class: str = "pass_elision",
    round_id: int = 0,
    sample_id: int = 0,
    iterations: int = 1,
    elapsed_ns: float = 1200000.0,
    submit_ns: float = 80000.0,
    encode_ns: float = 400000.0,
    gpu_ns: float = 650000.0,
    gpu_samples: int = 1,
    draw_count: int = 512,
    record_count: int = 599,
    opened_passes: int = 86,
    discarded_color_stores: int = 85,
    discarded_depth_stores: int = 85,
    discarded_stencil_stores: int = 85,
    fused_subpasses: int = 0,
    elided_subpass_stores: int = 0,
    subpass_blocked_uma_const_islands: int = 0,
    fullscreen_overwrite_dont_care_loads: int = 0,
    memoryless_surfaces_created: int = 0,
    gpu_errors: int = 0,
    qualification: str = "observer-off-native-metal4-gpu",
) -> dict:
    total_draws = draw_count * iterations
    total_records = record_count * iterations
    return {
        "scenario": "direct_metal4_gpu",
        "lane": lane,
        "qualification": qualification,
        "pass_lowering": "tbdr" if lane != "conservative" else "conservative",
        "rt_width": 1280,
        "rt_height": 720,
        "seed_id": seed_id,
        "seed_sha256": "b" * 64,
        "campaign_id": "pbt-bench-v1",
        "source": "LGPL-2.1-or-later deterministic property-fuzz V2 benchmark generator",
        "workload_class": workload_class,
        "seed": str(ROOT / "benchmarks/seeds/pbt" / f"{seed_id}.bin"),
        "round": round_id,
        "sample": sample_id,
        "iterations": iterations,
        "elapsed_ns": elapsed_ns,
        "submit_ns": submit_ns,
        "encode_ns": encode_ns,
        "gpu_ns": gpu_ns,
        "gpu_samples": gpu_samples,
        "record_count": record_count,
        "draw_count": draw_count,
        "draws_per_sec": total_draws * 1e9 / elapsed_ns,
        "ns_per_record": elapsed_ns / total_records,
        "ns_per_draw": elapsed_ns / total_draws,
        "gpu_errors": gpu_errors,
        "pixel_parity_checked": True,
        "opened_passes": opened_passes,
        "discarded_color_stores": discarded_color_stores,
        "discarded_depth_stores": discarded_depth_stores,
        "discarded_stencil_stores": discarded_stencil_stores,
        "fused_subpasses": fused_subpasses,
        "elided_subpass_stores": elided_subpass_stores,
        "subpass_blocked_uma_const_islands": subpass_blocked_uma_const_islands,
        "fullscreen_overwrite_dont_care_loads": fullscreen_overwrite_dont_care_loads,
        "memoryless_surfaces_created": memoryless_surfaces_created,
        "counter_scope": "separate-metal4-gpu-precheck",
        "allocation_scope": "unmeasured-metal-driver",
    }


class PbtBenchCorpusTests(unittest.TestCase):
    def test_corpus_determinism_and_parity(self):
        committed = ROOT / "benchmarks/seeds/pbt"
        manifest = tomllib.loads((committed / "MANIFEST.toml").read_text(encoding="utf-8"))
        recipes = json.loads((committed / "recipes.json").read_text(encoding="utf-8"))
        seed_rows = manifest["seed"]
        self.assertEqual(len(seed_rows), 14)
        self.assertEqual(len(seed_rows), len(GEN.WORKLOADS))
        source_assets = recipes.get("source_assets", {})
        for asset_name in ("cop-pass.json", "sfiv.json", "3dmark05.json", "3dmark06.json"):
            rel = f"tests/verification/seeds/profiles/{asset_name}"
            self.assertIn(rel, source_assets)
            self.assertEqual(sha256((ROOT / rel).read_bytes()).hexdigest(), source_assets[rel])

        disk_files = {p.name for p in committed.iterdir() if p.is_file()}
        expected_files = {"MANIFEST.toml", "recipes.json"} | {f"{sid}.bin" for sid, _, _ in GEN.WORKLOADS}
        self.assertEqual(disk_files, expected_files)

        for p in committed.iterdir():
            if p.suffix in (".toml", ".json"):
                self.assertNotIn("[ephyra-provenance]", p.read_text(encoding="utf-8"))

        with tempfile.TemporaryDirectory() as tmp:
            regen_dir = Path(tmp)
            GEN.generate_corpus(
                regen_dir,
                seed=recipes["generator_seed"],
                cases=recipes["cases_per_workload"],
                draws=recipes["target_draws"],
            )
            for row in seed_rows:
                name = row["file"]
                committed_bytes = (committed / name).read_bytes()
                regen_bytes = (regen_dir / name).read_bytes()
                self.assertEqual(committed_bytes, regen_bytes, f"non-deterministic seed: {name}")
                self.assertEqual(sha256(committed_bytes).hexdigest(), row["sha256"])
                self.assertTrue(row["perf_corpus"])
                self.assertEqual(int(row["draw_count"]), recipes["target_draws"])

    def test_baseline_aggregation_and_repeatability(self):
        manifest = ROOT / "benchmarks/seeds/pbt/MANIFEST.toml"
        manifest_sha = sha256(manifest.read_bytes()).hexdigest()
        rows = []
        for s in range(4):
            rows.append(make_row(seed_id="steady_512", sample_id=s, elapsed_ns=160000.0 + s * 400.0))
            rows.append(
                make_row(
                    seed_id="pass_elision_tbdr",
                    workload_class="pass_elision",
                    sample_id=s,
                    elapsed_ns=240000.0,
                    opened_passes=86,
                    fused_clears=86,
                    discarded_color_stores=85,
                    discarded_depth_stores=85,
                    discarded_stencil_stores=85,
                )
            )
        agg = RUN.aggregate_baseline(
            rows,
            manifest_path=manifest,
            manifest_sha256=manifest_sha,
            pass_lowering="tbdr",
            policy="off",
            batch=8,
            machine="arm64-darwin",
        )
        steady = agg["results"]["direct_encode_chunk:steady_512"]
        self.assertEqual(steady["seed"], "benchmarks/seeds/pbt/steady_512.bin")
        self.assertEqual(steady["draws_per_iteration"], 4096)
        self.assertAlmostEqual(steady["ns_per_draw"], 160600.0 / 4096.0)
        self.assertEqual(agg["counters"]["total_discarded_color_stores"], 85)
        self.assertEqual(RUN.check_repeatability(agg, 2.0), [])

        noisy = rows + [make_row(seed_id="steady_512", sample_id=4, elapsed_ns=220000.0)] * 4
        noisy_agg = RUN.aggregate_baseline(
            noisy,
            manifest_path=manifest,
            manifest_sha256=manifest_sha,
            pass_lowering="tbdr",
            policy="off",
            batch=8,
            machine="arm64-darwin",
        )
        self.assertTrue(RUN.check_repeatability(noisy_agg, 2.0))

    def test_bench_compare_compatibility(self):
        manifest = ROOT / "benchmarks/seeds/pbt/MANIFEST.toml"
        manifest_sha = sha256(manifest.read_bytes()).hexdigest()
        base_rows = [make_row(sample_id=i, elapsed_ns=160000.0) for i in range(4)]
        within_rows = [make_row(sample_id=i, elapsed_ns=166000.0) for i in range(4)]
        slow_rows = [make_row(sample_id=i, elapsed_ns=172000.0) for i in range(4)]
        bad_cnt_rows = [make_row(sample_id=i, elapsed_ns=160000.0, raw_hazard_splits=1) for i in range(4)]

        def build(rows):
            return RUN.aggregate_baseline(
                rows,
                manifest_path=manifest,
                manifest_sha256=manifest_sha,
                pass_lowering="tbdr",
                policy="off",
                batch=8,
                machine="arm64-darwin",
            )

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            p_base = t / "base.json"
            p_base.write_text(json.dumps(build(base_rows)), encoding="utf-8")

            for name, rows, rc in (("within", within_rows, 0), ("slow", slow_rows, 1), ("cnt", bad_cnt_rows, 1)):
                p_cand = t / f"{name}.json"
                p_cand.write_text(json.dumps(build(rows)), encoding="utf-8")
                res = subprocess.run(
                    [str(ROOT / "scripts/bench_compare.sh"), str(p_base), str(p_cand)],
                    capture_output=True,
                    text=True,
                    env=os.environ.copy(),
                )
                self.assertEqual(res.returncode, rc, res.stdout + res.stderr)

    def test_abba_summary_and_gates(self):
        def abba_rows(b_ns: float, b_disc: int = 85, b_passes: int = 86, b_allocs: int = 0):
            out = []
            for r in range(4):
                is_a = r % 4 in (0, 3)
                out.append(
                    make_row(
                        lane="baseline" if is_a else "candidate",
                        round_id=r,
                        sample_id=0,
                        elapsed_ns=200000.0 if is_a else b_ns,
                        opened_passes=86 if is_a else b_passes,
                        discarded_color_stores=85 if is_a else b_disc,
                        post_warmup_allocs=0 if is_a else b_allocs,
                    )
                )
            return out

        _, reg = RUN.summarize_abba_rows(abba_rows(200000.0), lane_a="baseline", lane_b="candidate")
        self.assertFalse(reg)
        # Increasing discarded_color_stores is an improvement, not a regression.
        _, reg = RUN.summarize_abba_rows(abba_rows(200000.0, b_disc=86), lane_a="baseline", lane_b="candidate")
        self.assertFalse(reg)
        # Decreasing discarded_color_stores is a counter regression.
        _, reg = RUN.summarize_abba_rows(abba_rows(200000.0, b_disc=84), lane_a="baseline", lane_b="candidate")
        self.assertTrue(reg)
        # Increasing opened_passes is a counter regression.
        _, reg = RUN.summarize_abba_rows(abba_rows(200000.0, b_passes=87), lane_a="baseline", lane_b="candidate")
        self.assertTrue(reg)
        # >5% slowdown is a timing regression.
        _, reg = RUN.summarize_abba_rows(abba_rows(215000.0), lane_a="baseline", lane_b="candidate")
        self.assertTrue(reg)
        with self.assertRaises(ValueError):
            RUN.summarize_abba_rows(abba_rows(200000.0, b_allocs=1), lane_a="baseline", lane_b="candidate")

        # Policy ABBA records timing ratios without failing when a policy costs more CPU.
        pol_rows = []
        for r in range(4):
            is_a = r % 4 in (0, 3)
            pol_rows.append(
                make_row(
                    lane="conservative" if is_a else "tbdr",
                    round_id=r,
                    sample_id=0,
                    elapsed_ns=100000.0 if is_a else 250000.0,
                    discarded_color_stores=0 if is_a else 85,
                )
            )
        summaries, reg = RUN.summarize_abba_rows(
            pol_rows, lane_a="conservative", lane_b="tbdr", is_policy_abba=True
        )
        self.assertFalse(reg)
        self.assertAlmostEqual(summaries[0]["ratio"], 2.5)

    def test_gpu_baseline_and_abba(self):
        manifest = ROOT / "benchmarks/seeds/pbt/MANIFEST.toml"
        manifest_sha = sha256(manifest.read_bytes()).hexdigest()
        gpu_rows = [make_gpu_row(sample_id=i, elapsed_ns=1200000.0 + i * 5000.0) for i in range(4)]
        agg = RUN.aggregate_baseline(
            gpu_rows,
            manifest_path=manifest,
            manifest_sha256=manifest_sha,
            pass_lowering="tbdr",
            policy="off",
            batch=1,
            machine="arm64-darwin",
        )
        self.assertEqual(agg["provider_lane"], "direct_wire_metal4_gpu:tbdr")
        entry = agg["results"]["direct_metal4_gpu:pass_elision_tbdr"]
        self.assertEqual(entry["execution_scope"], "native-metal4-gpu-observer-off")
        self.assertNotIn("post_warmup_allocs", entry["counters"])
        self.assertIn("submit_ms", entry["spread"])
        self.assertIn("encode_ms", entry["spread"])
        self.assertIn("gpu_ms", entry["spread"])
        self.assertAlmostEqual(entry["spread"]["gpu_ms"], 0.65)
        self.assertIn("subpass_blocked_uma_const_islands", entry["counters"])

        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "gpu.json"
            p.write_text(json.dumps(agg), encoding="utf-8")
            res = subprocess.run(
                [str(ROOT / "scripts/bench_compare.sh"), str(p), str(p)],
                capture_output=True,
                text=True,
                env=os.environ.copy(),
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

        def gpu_abba(b_ns: float, b_fused: int = 0, b_err: int = 0):
            out = []
            for r in range(4):
                is_a = r % 4 in (0, 3)
                out.append(
                    make_gpu_row(
                        lane="baseline" if is_a else "candidate",
                        round_id=r,
                        sample_id=0,
                        elapsed_ns=1200000.0 if is_a else b_ns,
                        fused_subpasses=0 if is_a else b_fused,
                        gpu_errors=0 if is_a else b_err,
                    )
                )
            return out

        summaries, reg = RUN.summarize_abba_rows(gpu_abba(1200000.0, b_fused=2), lane_a="baseline", lane_b="candidate")
        self.assertFalse(reg)
        self.assertTrue(summaries[0]["gpu"])
        with self.assertRaises(ValueError):
            RUN.summarize_abba_rows(gpu_abba(1200000.0, b_err=1), lane_a="baseline", lane_b="candidate")

        pol = []
        for r in range(4):
            is_a = r % 4 in (0, 3)
            pol.append(
                make_gpu_row(
                    lane="conservative" if is_a else "tbdr",
                    qualification="observer-off-native-metal4-gpu-policy-abba",
                    round_id=r,
                    sample_id=0,
                    elapsed_ns=1400000.0 if is_a else 1100000.0,
                    discarded_color_stores=0 if is_a else 85,
                )
            )
        pol_sum, pol_reg = RUN.summarize_abba_rows(
            pol, lane_a="conservative", lane_b="tbdr", is_policy_abba=True
        )
        self.assertFalse(pol_reg)
        self.assertLess(pol_sum[0]["ratio"], 1.0)
        self.assertIn("a_gpu_ms", pol_sum[0])
        self.assertIn("b_gpu_ms", pol_sum[0])
        self.assertIn("gpu_ratio", pol_sum[0])


if __name__ == "__main__":
    unittest.main()
