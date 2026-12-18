#!/bin/sh
# Pure shell launcher; JSON and arithmetic belong to the locked Python stdlib.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
exec "$ROOT/scripts/run_python.sh" -c '
import json
import math
import sys
import statistics
import subprocess


def unique(pairs):
  result = {}
  for key, value in pairs:
    if key in result:
      raise ValueError("duplicate JSON key: " + key)
    result[key] = value
  return result


def load(path):
  with open(path, encoding="utf-8") as stream:
    data = json.load(stream, object_pairs_hook=unique)
  if not isinstance(data, dict) or not isinstance(data.get("results"), dict) or not data["results"]:
    raise ValueError("missing nonempty results object")
  return data


def numeric(value):
  if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or value < 0:
    raise ValueError("metric must be finite and nonnegative")
  return value


VALID_ABBA_PAIRS = {
  ("serial", "direct-wire"),
  ("conservative", "tbdr"),
  ("policy-off", "policy-per-pass"),
}
ALLOWED_LANES = {lane for pair in VALID_ABBA_PAIRS for lane in pair}


def differential(lines):
  groups = {}
  group_slots = {}
  identities = {}
  seen = set()
  for line in lines.splitlines():
    if not line.strip():
      continue
    row = json.loads(line, object_pairs_hook=unique)
    key = (row["scenario"], row["seed_id"])
    lane = row["lane"]
    if lane not in ALLOWED_LANES:
      raise ValueError("unknown lane")
    if (isinstance(row["round"], bool) or not isinstance(row["round"], int) or row["round"] < 0 or
        isinstance(row["sample"], bool) or not isinstance(row["sample"], int) or row["sample"] < 0):
      raise ValueError("invalid sample ordinal")
    slot = 0 if row["round"] % 4 in (0, 3) else 1
    slots = group_slots.setdefault(key, {})
    if slots.setdefault(slot, lane) != lane:
      raise ValueError("non-ABBA sample order")
    if 0 in slots and 1 in slots and (slots[0], slots[1]) not in VALID_ABBA_PAIRS:
      raise ValueError("non-ABBA sample order")
    identity = tuple(row.get(k) for k in ("seed_sha256", "campaign_id", "workload_class", "seed"))
    if not all(identity) or identities.setdefault(key, identity) != identity:
      raise ValueError("missing or mismatched seed provenance")
    sample = key + (lane, row["round"], row["sample"])
    if sample in seen:
      raise ValueError("duplicate sample")
    seen.add(sample)
    if (isinstance(row["iterations"], bool) or not isinstance(row["iterations"], int) or
        row["iterations"] <= 0 or numeric(row["elapsed_ns"]) <= 0):
      raise ValueError("invalid timing denominator")
    is_gpu = str(row.get("qualification", "")).startswith("observer-off-native-metal4-gpu")
    if is_gpu:
      if "gpu_errors" not in row or numeric(row["gpu_errors"]) != 0:
        raise ValueError("nonzero or missing gpu_errors on GPU row")
      if row.get("allocation_scope") != "unmeasured-metal-driver":
        raise ValueError("GPU row missing unmeasured-metal-driver allocation_scope")
    elif lane != "serial" and numeric(row["post_warmup_allocs"]) != 0:
      raise ValueError("direct lane allocated after warmup")
    value = numeric(row["ns_per_record"])
    if value <= 0:
      raise ValueError("nonpositive record latency")
    groups.setdefault(key, {}).setdefault(lane, []).append(value)
  if not groups:
    raise ValueError("empty differential samples")
  header_printed = False
  for key, lanes in sorted(groups.items()):
    slots = group_slots[key]
    if 0 not in slots or 1 not in slots or (slots[0], slots[1]) not in VALID_ABBA_PAIRS:
      raise ValueError("incomplete ABBA rounds")
    pair = (slots[0], slots[1])
    if not header_printed:
      if pair == ("serial", "direct-wire"):
        print("Scenario seed serial_median_ns/record serial_IQR direct_median_ns/record direct_IQR speedup (serial oracle diagnostic/unqualified)")
      else:
        print(f"Scenario seed {pair[0]}_median_ns/record {pair[0]}_IQR {pair[1]}_median_ns/record {pair[1]}_IQR speedup (observer-off policy ABBA)")
      header_printed = True
    rounds = {}
    for scenario, seed, lane, round_id, sample_id in seen:
      if (scenario, seed) == key:
        rounds.setdefault(round_id, set()).add(sample_id)
    if len(rounds) % 4 or set(rounds) != set(range(len(rounds))):
      raise ValueError("incomplete ABBA rounds")
    expected_samples = set(range(len(rounds[0])))
    if any(samples != expected_samples for samples in rounds.values()):
      raise ValueError("incomplete round samples")
    if set(lanes) != set(pair) or len(lanes[pair[0]]) != len(lanes[pair[1]]):
      raise ValueError("missing or unequal lane samples")
    values = []
    for lane in pair:
      data = sorted(lanes[lane])
      def rank(p):
        return data[max(0, math.ceil(p * len(data)) - 1)]
      values.extend((statistics.median(data), rank(.75) - rank(.25)))
      print(f"  {key[1]} {lane} P50={rank(.5):.6f} P95={rank(.95):.6f} P99={rank(.99):.6f}")
    print(f"{key[0]} {key[1]} {values[0]:.6f} {values[1]:.6f} {values[2]:.6f} {values[3]:.6f} {values[0]/values[2]:.6f}")
  return 0


def main():
  if sys.argv[1:] == ["--help"]:
    print("usage: bench_compare.sh BASELINE.json CANDIDATE.json\n       bench_compare.sh --samples ABBA.jsonl\n       bench_compare.sh --live DXMT9-BENCH [benchmark flags (lane must be both)]")
    return 0
  if len(sys.argv) >= 3 and sys.argv[1] == "--live":
    result = subprocess.run([sys.argv[2], "--lane", "both"] + sys.argv[3:], capture_output=True, text=True, check=True)
    return differential(result.stdout)
  if len(sys.argv) == 3 and sys.argv[1] == "--samples":
    with open(sys.argv[2], encoding="utf-8") as stream:
      return differential(stream.read())
  if len(sys.argv) != 3:
    raise ValueError("usage: bench_compare.sh BASELINE.json CANDIDATE.json")
  baseline, candidate = map(load, sys.argv[1:])
  for field in ("machine", "provider_lane"):
    if baseline.get(field) != candidate.get(field):
      raise ValueError("incompatible " + field)
  if baseline["results"].keys() != candidate["results"].keys():
    raise ValueError("missing or unexpected workload metric")
  failed = False
  print("Metric  baseline  candidate  candidate/baseline  speedup  status")

  def compare(name, before, after, higher=False):
    nonlocal failed
    before, after = numeric(before), numeric(after)
    ratio = after / before if before else (1.0 if not after else math.inf)
    speedup = ratio if higher else (before / after if after else (1.0 if not before else math.inf))
    bad = after < before * 0.95 if higher else after > before * 1.05
    failed |= bad
    status = "↓ REGRESSION" if bad else "PASS"
    print(f"{name}  {before:.12g}  {after:.12g}  {ratio:.6f}  {speedup:.6f}  {status}")

  def counters(name, before, after):
    if not isinstance(before, dict) or not isinstance(after, dict) or before.keys() != after.keys():
      raise ValueError("missing or mismatched counters: " + name)
    for key in sorted(before):
      compare(name + "." + key, before[key], after[key])

  for name, before in sorted(baseline["results"].items()):
    after = candidate["results"][name]
    if not isinstance(before, dict) or not isinstance(after, dict):
      raise ValueError("metric must be an object: " + name)
    unit = before.get("unit")
    if unit not in ("draws/sec", "MB/s", "ms", "ns/draw", "ops") or unit != after.get("unit"):
      raise ValueError("missing, unknown or mismatched unit: " + name)
    for field in ("provider_lane", "execution_scope", "counter_scope", "seed", "seed_sha256", "campaign_id", "workload_class", "draws_per_iteration"):
      if before.get(field) != after.get(field):
        raise ValueError("mismatched provenance: " + name + "." + field)
    compare(name, before["value"], after["value"], unit in ("draws/sec", "MB/s"))
    for field in ("p50_ms", "p95_ms", "p99_ms", "min_ms", "max_ms", "mean_ms", "ns_per_draw"):
      if field in before or field in after:
        compare(name + "." + field, before[field], after[field])
    if "counters" in before or "counters" in after:
      counters(name + ".counters", before["counters"], after["counters"])
  if baseline.get("counter_scope") != candidate.get("counter_scope"):
    raise ValueError("mismatched counter scope")
  if "counters" in baseline or "counters" in candidate:
    counters("counters", baseline["counters"], candidate["counters"])
  return int(failed)

try:
  sys.exit(main())
except (ValueError, KeyError, TypeError, OSError, OverflowError, subprocess.CalledProcessError) as error:
  print("bench_compare: " + str(error), file=sys.stderr)
  sys.exit(1)
' "$@"
