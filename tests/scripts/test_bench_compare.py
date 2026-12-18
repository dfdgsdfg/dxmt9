"""Deterministic comparator contract; no machine-dependent timing runs."""
import copy
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class BenchCompare(unittest.TestCase):
  def setUp(self):
    self.baseline = {"results": {
      "draw": {"value": 100, "unit": "draws/sec"},
      "latency": {"value": 100, "unit": "ms"},
      "budget": {"value": 1, "unit": "ops"}},
      "counters": {"total_bridge_ops": 1}}

  def compare(self, candidate, expected):
    with tempfile.TemporaryDirectory() as directory:
      baseline = Path(directory) / "baseline.json"
      result = Path(directory) / "candidate.json"
      baseline.write_text(json.dumps(self.baseline), encoding="utf-8")
      result.write_text(candidate if isinstance(candidate, str) else json.dumps(candidate), encoding="utf-8")
      completed = subprocess.run([str(ROOT / "scripts/bench_compare.sh"), str(baseline), str(result)],
                                 capture_output=True, text=True, env=os.environ.copy())
      self.assertEqual(completed.returncode, expected, completed.stdout + completed.stderr)
      return completed

  def differential(self, rows, expected):
    with tempfile.TemporaryDirectory() as directory:
      path = Path(directory) / "samples.jsonl"
      path.write_text("\n".join(json.dumps(row) for row in rows), encoding="utf-8")
      result = subprocess.run([str(ROOT / "scripts/bench_compare.sh"), "--samples", str(path)],
                              capture_output=True, text=True)
      self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
      return result

  def rows(self):
    return [{"scenario": "direct_encode_chunk", "seed_id": "steady", "lane": lane,
             "seed_sha256": "a" * 64, "campaign_id": "synthetic", "workload_class": "steady",
             "seed": "steady.bin", "round": i, "sample": 0, "iterations": 1,
             "elapsed_ns": 100, "ns_per_record": value, "post_warmup_allocs": 0}
            for i, (lane, value) in enumerate((("serial", 20), ("direct-wire", 10),
                                               ("direct-wire", 14), ("serial", 28)))]

  def test_differential_statistics(self):
    result = self.differential(self.rows(), 0)
    self.assertIn("24.000000 8.000000 12.000000 4.000000 2.000000", result.stdout)

  def test_differential_missing_lane(self):
    self.differential(self.rows()[:1], 1)

  def test_differential_duplicate(self):
    rows = self.rows()
    self.differential(rows + [rows[0]], 1)

  def test_differential_allocation(self):
    rows = self.rows()
    rows[1]["post_warmup_allocs"] = 1
    self.differential(rows, 1)

  def test_differential_provenance(self):
    rows = self.rows()
    rows[1]["seed_sha256"] = "b" * 64
    self.differential(rows, 1)

  def test_differential_incomplete_abba(self):
    self.differential(self.rows()[:2], 1)

  def test_differential_wrong_order(self):
    rows = self.rows()
    rows[1]["round"] = 4
    self.differential(rows, 1)

  def test_differential_nonfinite(self):
    rows = self.rows()
    rows[1]["ns_per_record"] = float("nan")
    self.differential(rows, 1)

  def test_differential_batched_iterations(self):
    rows = self.rows()
    for r in rows:
      r["iterations"] = 8
    result = self.differential(rows, 0)
    self.assertIn("24.000000 8.000000 12.000000 4.000000 2.000000", result.stdout)

  def test_differential_zero_iterations(self):
    rows = self.rows()
    rows[0]["iterations"] = 0
    self.differential(rows, 1)

  def test_differential_policy_abba_lanes(self):
    for lane_a, lane_b in (("conservative", "tbdr"), ("policy-off", "policy-per-pass")):
      rows = [{"scenario": "direct_encode_chunk", "seed_id": "pass_elision_tbdr", "lane": lane,
               "seed_sha256": "a" * 64, "campaign_id": "pbt-bench-v1", "workload_class": "pass_elision",
               "seed": "pass_elision_tbdr.bin", "round": i, "sample": 0, "iterations": 8,
               "elapsed_ns": 1000, "ns_per_record": value, "post_warmup_allocs": 0}
              for i, (lane, value) in enumerate(((lane_a, 20), (lane_b, 40),
                                                 (lane_b, 44), (lane_a, 22)))]
      result = self.differential(rows, 0)
      self.assertIn("observer-off policy ABBA", result.stdout)
      self.assertIn("0.500000", result.stdout)

      bad_alloc = copy.deepcopy(rows)
      bad_alloc[0]["post_warmup_allocs"] = 1
      self.differential(bad_alloc, 1)
      bad_alloc_b = copy.deepcopy(rows)
      bad_alloc_b[1]["post_warmup_allocs"] = 1
      self.differential(bad_alloc_b, 1)

  def test_differential_gpu_policy_abba(self):
    rows = [{"scenario": "direct_metal4_gpu", "seed_id": "pass_elision_tbdr", "lane": lane,
             "qualification": "observer-off-native-metal4-gpu-policy-abba",
             "allocation_scope": "unmeasured-metal-driver", "gpu_errors": 0,
             "seed_sha256": "a" * 64, "campaign_id": "pbt-bench-v1", "workload_class": "pass_elision",
             "seed": "pass_elision_tbdr.bin", "round": i, "sample": 0, "iterations": 1,
             "elapsed_ns": 1000000, "ns_per_record": value}
            for i, (lane, value) in enumerate((("conservative", 2000), ("tbdr", 1500),
                                               ("tbdr", 1500), ("conservative", 2000)))]
    result = self.differential(rows, 0)
    self.assertIn("observer-off policy ABBA", result.stdout)

    bad_err = copy.deepcopy(rows)
    bad_err[1]["gpu_errors"] = 1
    self.differential(bad_err, 1)

    bad_scope = copy.deepcopy(rows)
    del bad_scope[1]["allocation_scope"]
    self.differential(bad_scope, 1)

  def test_help(self):
    result = subprocess.run([str(ROOT / "scripts/bench_compare.sh"), "--help"], capture_output=True, text=True)
    self.assertEqual(result.returncode, 0)
    self.assertIn("--live", result.stdout)

  def test_equal(self):
    self.assertIn("1.000000", self.compare(self.baseline, 0).stdout)

  def test_within_five_percent(self):
    candidate = copy.deepcopy(self.baseline)
    candidate["results"]["draw"]["value"] = 95
    candidate["results"]["latency"]["value"] = 105
    self.compare(candidate, 0)

  def test_throughput_regression(self):
    candidate = copy.deepcopy(self.baseline)
    candidate["results"]["draw"]["value"] = 94.999
    self.compare(candidate, 1)

  def test_latency_regression(self):
    candidate = copy.deepcopy(self.baseline)
    candidate["results"]["latency"]["value"] = 105.001
    self.compare(candidate, 1)

  def test_bridge_budget_regression(self):
    candidate = copy.deepcopy(self.baseline)
    candidate["results"]["budget"]["value"] = 2
    self.compare(candidate, 1)

  def test_raw_bridge_budget_regression(self):
    candidate = copy.deepcopy(self.baseline)
    candidate["counters"]["total_bridge_ops"] = 2
    self.compare(candidate, 1)

  def test_malformed(self):
    self.compare("{broken", 1)

  def test_missing_metric(self):
    candidate = copy.deepcopy(self.baseline)
    del candidate["results"]["draw"]
    self.compare(candidate, 1)

  def test_missing_value(self):
    candidate = copy.deepcopy(self.baseline)
    del candidate["results"]["draw"]["value"]
    self.compare(candidate, 1)

  def test_nonfinite(self):
    candidate = copy.deepcopy(self.baseline)
    candidate["results"]["draw"]["value"] = float("nan")
    self.compare(candidate, 1)

  def test_tail_regression(self):
    self.baseline["results"]["latency"]["p99_ms"] = 100
    candidate = copy.deepcopy(self.baseline)
    candidate["results"]["latency"]["p99_ms"] = 106
    self.compare(candidate, 1)

  def test_upload_direction(self):
    self.baseline["results"]["draw"]["unit"] = "MB/s"
    candidate = copy.deepcopy(self.baseline)
    candidate["results"]["draw"]["value"] = 90
    self.compare(candidate, 1)

  def test_duplicate_json_key(self):
    self.compare('{"results":{},"results":{}}', 1)


if __name__ == "__main__":
  unittest.main()
