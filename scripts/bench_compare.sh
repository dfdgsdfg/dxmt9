#!/bin/sh
# Pure shell launcher; JSON and arithmetic belong to the locked Python stdlib.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
exec "$ROOT/scripts/run_python.sh" -c '
import json
import math
import sys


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


def main():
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
except (ValueError, KeyError, TypeError, OSError, OverflowError) as error:
  print("bench_compare: " + str(error), file=sys.stderr)
  sys.exit(1)
' "$@"
