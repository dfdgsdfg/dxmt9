#!/usr/bin/env python3
"""Run and summarize property-fuzz-driven native CPU DirectWire V2 benchmarks."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import math
from pathlib import Path
import platform
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_MANIFEST = ROOT / "benchmarks/seeds/pbt/MANIFEST.toml"
DEFAULT_BIN = ROOT / "build/benchmarks/dxmt9-bench"

COUNTER_KEYS = (
    "opened_passes",
    "fused_clears",
    "raw_hazard_splits",
    "committed_sub_cbs",
    "discarded_color_stores",
    "discarded_depth_stores",
    "discarded_stencil_stores",
    "post_warmup_allocs",
)

# For binary ABBA, higher discarded_* is better; higher cost/split/alloc counters are regressions.
HIGHER_IS_BETTER_COUNTERS = {
    "discarded_color_stores",
    "discarded_depth_stores",
    "discarded_stencil_stores",
}

POLICY_ABBA_PAIRS = {
    "lowering": ("conservative", "tbdr"),
    "commit-policy": ("policy-off", "policy-per-pass"),
}


def nearest_rank(sorted_vals: list[float], pct: float) -> float:
    if not sorted_vals:
        raise ValueError("empty sample list")
    idx = max(0, math.ceil(pct * len(sorted_vals)) - 1)
    return sorted_vals[idx]


def portable_seed_path(raw_seed: str, manifest_path: Path | None = None) -> str:
    p = Path(raw_seed)
    try:
        return p.resolve().relative_to(ROOT.resolve()).as_posix()
    except ValueError:
        if manifest_path is not None:
            try:
                return p.resolve().relative_to(manifest_path.resolve().parent).as_posix()
            except ValueError:
                pass
        return p.name


def parse_jsonl_rows(text: str) -> list[dict]:
    rows = []
    for line in text.splitlines():
        if not line.strip():
            continue
        row = json.loads(line)
        if not isinstance(row, dict):
            raise ValueError("JSONL row must be an object")
        rows.append(row)
    if not rows:
        raise ValueError("empty JSONL output")
    return rows


def compute_spread(values: list[float], draw_count: int, batch: int) -> dict:
    sorted_ns = sorted(values)
    med_ns = statistics.median(sorted_ns)
    q25 = nearest_rank(sorted_ns, 0.25)
    q75 = nearest_rank(sorted_ns, 0.75)
    iqr_ns = q75 - q25
    iqr_pct = (iqr_ns / med_ns * 100.0) if med_ns > 0 else math.inf
    total_draws = draw_count * batch
    med_per_draw = med_ns / total_draws
    return {
        "median_elapsed_ns": med_ns,
        "median_ns_per_draw": med_per_draw,
        "draws_per_sec": total_draws * 1e9 / med_ns,
        "p50_ms": med_ns / (batch * 1e6),
        "p95_ms": nearest_rank(sorted_ns, 0.95) / (batch * 1e6),
        "p99_ms": nearest_rank(sorted_ns, 0.99) / (batch * 1e6),
        "min_ms": sorted_ns[0] / (batch * 1e6),
        "max_ms": sorted_ns[-1] / (batch * 1e6),
        "mean_ms": statistics.mean(sorted_ns) / (batch * 1e6),
        "iqr_ns_per_draw": iqr_ns / total_draws,
        "iqr_pct": iqr_pct,
        "samples": len(sorted_ns),
    }


def aggregate_baseline(
    rows: list[dict],
    *,
    manifest_path: Path,
    manifest_sha256: str,
    pass_lowering: str,
    policy: str,
    batch: int,
    machine: str | None = None,
) -> dict:
    grouped: dict[tuple[str, str], list[dict]] = {}
    for row in rows:
        if row.get("post_warmup_allocs", 0) != 0 and row.get("lane") != "serial":
            raise ValueError(f"{row.get('seed_id')}: nonzero post_warmup_allocs={row.get('post_warmup_allocs')}")
        key = (row["scenario"], row["seed_id"])
        grouped.setdefault(key, []).append(row)

    provider_lane = f"direct_wire_encode:{pass_lowering}:{policy}"
    results: dict[str, dict] = {}
    totals = {f"total_{k}": 0 for k in COUNTER_KEYS}

    for (scenario, seed_id), group in sorted(grouped.items()):
        first = group[0]
        prov_keys = ("seed_sha256", "campaign_id", "workload_class", "record_count", "draw_count", "iterations")
        first_prov = tuple(first[k] for k in prov_keys)
        first_counters = {k: int(first[k]) for k in COUNTER_KEYS}
        elapsed_list = []
        for row in group:
            if tuple(row[k] for k in prov_keys) != first_prov:
                raise ValueError(f"{scenario}:{seed_id}: mismatched sample provenance")
            if {k: int(row[k]) for k in COUNTER_KEYS} != first_counters:
                raise ValueError(f"{scenario}:{seed_id}: mismatched sample counters")
            elapsed = float(row["elapsed_ns"])
            if not math.isfinite(elapsed) or elapsed <= 0:
                raise ValueError(f"{scenario}:{seed_id}: nonpositive elapsed_ns")
            elapsed_list.append(elapsed)

        draw_count = int(first["draw_count"])
        iters = int(first["iterations"])
        stats = compute_spread(elapsed_list, draw_count, iters)
        metric_name = f"{scenario}:{seed_id}"
        results[metric_name] = {
            "value": stats["draws_per_sec"],
            "unit": "draws/sec",
            "p50_ms": stats["p50_ms"],
            "ns_per_draw": stats["median_ns_per_draw"],
            "provider_lane": provider_lane,
            "execution_scope": "native-cpu-observer-off",
            "counter_scope": first["counter_scope"],
            "seed": portable_seed_path(first["seed"], manifest_path),
            "seed_sha256": first["seed_sha256"],
            "campaign_id": first["campaign_id"],
            "workload_class": first["workload_class"],
            "draws_per_iteration": draw_count * iters,
            "counters": first_counters,
            "spread": {
                "p95_ms": stats["p95_ms"],
                "p99_ms": stats["p99_ms"],
                "min_ms": stats["min_ms"],
                "max_ms": stats["max_ms"],
                "mean_ms": stats["mean_ms"],
                "iqr_ns_per_draw": stats["iqr_ns_per_draw"],
                "iqr_pct": stats["iqr_pct"],
                "samples": stats["samples"],
            },
        }
        for k, v in first_counters.items():
            totals[f"total_{k}"] += v

    return {
        "schema": 1,
        "machine": machine or f"{platform.machine()}-{platform.system().lower()}",
        "provider_lane": provider_lane,
        "counter_scope": "separate-direct-fake-precheck",
        "manifest": portable_seed_path(str(manifest_path)),
        "manifest_sha256": manifest_sha256,
        "batch": batch,
        "results": results,
        "counters": totals,
    }


def check_repeatability(aggregate: dict, max_iqr_pct: float) -> list[str]:
    failures = []
    for metric, entry in sorted(aggregate["results"].items()):
        iqr_pct = float(entry["spread"]["iqr_pct"])
        if not math.isfinite(iqr_pct) or iqr_pct > max_iqr_pct:
            failures.append(f"{metric}: IQR={iqr_pct:.2f}% > {max_iqr_pct:.2f}%")
    return failures


def summarize_abba_rows(
    rows: list[dict],
    *,
    lane_a: str,
    lane_b: str,
    is_policy_abba: bool = False,
) -> tuple[list[dict], bool]:
    grouped: dict[tuple[str, str], dict[str, list[dict]]] = {}
    identities: dict[tuple[str, str], tuple] = {}
    seen: set[tuple[str, str, str, int, int]] = set()
    rounds_seen: dict[tuple[str, str], dict[int, set[int]]] = {}

    for row in rows:
        key = (row["scenario"], row["seed_id"])
        lane = row["lane"]
        if lane not in (lane_a, lane_b):
            raise ValueError(f"unexpected lane {lane!r}, expected {lane_a!r} or {lane_b!r}")
        r = row["round"]
        s = row["sample"]
        if isinstance(r, bool) or not isinstance(r, int) or r < 0 or isinstance(s, bool) or not isinstance(s, int) or s < 0:
            raise ValueError("invalid round/sample ordinal")
        expected_lane = lane_a if r % 4 in (0, 3) else lane_b
        if lane != expected_lane:
            raise ValueError(f"non-ABBA round order at round={r}, got {lane}, expected {expected_lane}")
        ident = (row["seed_sha256"], row["campaign_id"], row["workload_class"], int(row["record_count"]), int(row["draw_count"]))
        if identities.setdefault(key, ident) != ident:
            raise ValueError(f"{key}: mismatched seed provenance across ABBA lanes")
        sample_id = (key[0], key[1], lane, r, s)
        if sample_id in seen:
            raise ValueError(f"duplicate sample {sample_id}")
        seen.add(sample_id)
        if lane != "serial" and int(row["post_warmup_allocs"]) != 0:
            raise ValueError(f"{key}/{lane}: nonzero post_warmup_allocs={row['post_warmup_allocs']}")
        if float(row["elapsed_ns"]) <= 0 or int(row["iterations"]) <= 0:
            raise ValueError(f"{key}/{lane}: invalid timing values")
        grouped.setdefault(key, {}).setdefault(lane, []).append(row)
        rounds_seen.setdefault(key, {}).setdefault(r, set()).add(s)

    if not grouped:
        raise ValueError("empty ABBA samples")

    summaries = []
    regressed = False
    for key in sorted(grouped):
        lanes = grouped[key]
        rs = rounds_seen[key]
        if len(rs) % 4 != 0 or set(rs) != set(range(len(rs))):
            raise ValueError(f"{key}: incomplete ABBA rounds")
        expected_samples = set(range(len(rs[0])))
        if any(samples != expected_samples for samples in rs.values()):
            raise ValueError(f"{key}: incomplete samples inside round")
        if set(lanes) != {lane_a, lane_b} or len(lanes[lane_a]) != len(lanes[lane_b]):
            raise ValueError(f"{key}: unequal ABBA lane counts")

        a_rows = lanes[lane_a]
        b_rows = lanes[lane_b]
        draw_count = int(a_rows[0]["draw_count"])
        iters_a = int(a_rows[0]["iterations"])
        iters_b = int(b_rows[0]["iterations"])
        if iters_a != iters_b:
            raise ValueError(f"{key}: mismatched batch/iterations across lanes")
        stats_a = compute_spread([float(r["elapsed_ns"]) for r in a_rows], draw_count, iters_a)
        stats_b = compute_spread([float(r["elapsed_ns"]) for r in b_rows], draw_count, iters_b)
        cnt_a = {k: int(a_rows[0][k]) for k in COUNTER_KEYS}
        cnt_b = {k: int(b_rows[0][k]) for k in COUNTER_KEYS}

        med_a = stats_a["median_ns_per_draw"]
        med_b = stats_b["median_ns_per_draw"]
        ratio = med_b / med_a if med_a > 0 else math.inf
        speedup = med_a / med_b if med_b > 0 else math.inf

        row_status = "PASS"
        if not is_policy_abba:
            if med_b > med_a * 1.05:
                row_status = "REGRESSION(>5%)"
                regressed = True
            else:
                for ck in COUNTER_KEYS:
                    va, vb = cnt_a[ck], cnt_b[ck]
                    if ck in HIGHER_IS_BETTER_COUNTERS:
                        if vb < va:
                            row_status = f"COUNTER_REGR({ck}:{va}->{vb})"
                            regressed = True
                            break
                    elif vb > va:
                        row_status = f"COUNTER_REGR({ck}:{va}->{vb})"
                        regressed = True
                        break
        summaries.append(
            {
                "scenario": key[0],
                "seed_id": key[1],
                "lane_a": lane_a,
                "lane_b": lane_b,
                "a_ns_per_draw": med_a,
                "a_iqr_pct": stats_a["iqr_pct"],
                "b_ns_per_draw": med_b,
                "b_iqr_pct": stats_b["iqr_pct"],
                "ratio": ratio,
                "speedup": speedup,
                "counters_a": cnt_a,
                "counters_b": cnt_b,
                "status": row_status,
            }
        )
    return summaries, regressed


def run_bench_cmd(args: list[str]) -> list[dict]:
    completed = subprocess.run(args, capture_output=True, text=True)
    if completed.returncode != 0:
        raise RuntimeError(f"command failed ({completed.returncode}): {' '.join(args)}\n{completed.stderr}")
    return parse_jsonl_rows(completed.stdout)


def print_baseline_table(aggregate: dict) -> None:
    print(f"{'Metric':<40} {'ns/draw':>10} {'draws/s':>12} {'IQR%':>7} {'passes':>7} {'splits':>7} {'disc_c':>7} {'disc_d':>7}")
    print("-" * 106)
    for metric, entry in sorted(aggregate["results"].items()):
        c = entry["counters"]
        sp = entry["spread"]
        print(
            f"{metric:<40} {entry['ns_per_draw']:>10.3f} {entry['value']:>12.0f} "
            f"{sp['iqr_pct']:>6.2f}% {c['opened_passes']:>7} {c['raw_hazard_splits']:>7} "
            f"{c['discarded_color_stores']:>7} {c['discarded_depth_stores']:>7}"
        )


def print_abba_table(summaries: list[dict], *, is_policy_abba: bool) -> None:
    if not summaries:
        return
    la = summaries[0]["lane_a"]
    lb = summaries[0]["lane_b"]
    print(
        f"{'Scenario:Seed':<36} {la+'(ns/d)':>12} {'IQR%':>6} {lb+'(ns/d)':>12} {'IQR%':>6} "
        f"{'B/A':>7} {'Speedup':>8} {'Status':<16}"
    )
    print("-" * 112)
    for s in summaries:
        label = f"{s['scenario']}:{s['seed_id']}"
        print(
            f"{label:<36} {s['a_ns_per_draw']:>12.3f} {s['a_iqr_pct']:>5.2f}% "
            f"{s['b_ns_per_draw']:>12.3f} {s['b_iqr_pct']:>5.2f}% "
            f"{s['ratio']:>7.4f} {s['speedup']:>7.4f}x {s['status']:<16}"
        )
        if is_policy_abba:
            ca, cb = s["counters_a"], s["counters_b"]
            diffs = [
                f"{k}:{ca[k]}->{cb[k]}"
                for k in ("opened_passes", "fused_clears", "raw_hazard_splits", "committed_sub_cbs",
                          "discarded_color_stores", "discarded_depth_stores", "discarded_stencil_stores")
                if ca[k] != cb[k]
            ]
            if diffs:
                print(f"    counter deltas: {', '.join(diffs)}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("baseline", "abba", "policy-abba"), default="baseline")
    parser.add_argument("--bin", type=Path, default=DEFAULT_BIN, help="dxmt9-bench binary for baseline/policy-abba")
    parser.add_argument("--baseline-bin", type=Path, help="Baseline dxmt9-bench binary for --mode abba")
    parser.add_argument("--candidate-bin", type=Path, help="Candidate dxmt9-bench binary for --mode abba")
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--seed", default="", help="Optional seed ID or path filter")
    parser.add_argument("--scenarios", default="direct_encode_chunk", help="Comma-separated scenario names")
    parser.add_argument("--batch", type=int, default=8)
    parser.add_argument("--warmup", type=int, default=50)
    parser.add_argument("--iters", type=int, default=40)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--policy", choices=("off", "per-pass", "per-n"), default="off")
    parser.add_argument("--policy-cap", type=int, default=None)
    parser.add_argument("--pass-lowering", choices=("tbdr", "conservative"), default="tbdr")
    parser.add_argument("--compare", choices=("lowering", "commit-policy"), default="lowering")
    parser.add_argument("--max-iqr-pct", type=float, default=None)
    parser.add_argument("--strict-repeatability", action="store_true")
    parser.add_argument("--raw-out", type=Path)
    parser.add_argument("--json-out", type=Path)
    args = parser.parse_args()

    manifest = args.manifest.resolve()
    manifest_sha = sha256(manifest.read_bytes()).hexdigest()
    scenarios = [s.strip() for s in args.scenarios.split(",") if s.strip()]
    if not scenarios:
        raise ValueError("empty scenarios")
    max_iqr = args.max_iqr_pct if args.max_iqr_pct is not None else (2.0 if args.strict_repeatability else 5.0)

    def common_flags(scenario: str) -> list[str]:
        flags = [
            "--manifest", str(manifest),
            "--scenario", scenario,
            "--batch", str(args.batch),
            "--warmup", str(args.warmup),
            "--iters", str(args.iters),
            "--policy", args.policy,
            "--pass-lowering", args.pass_lowering,
        ]
        if args.policy_cap is not None:
            flags.extend(["--policy-cap", str(args.policy_cap)])
        if args.seed:
            flags.extend(["--seed", args.seed])
        return flags

    if args.mode == "baseline":
        all_rows: list[dict] = []
        for sc in scenarios:
            cmd = [str(args.bin.resolve()), "--lane", "direct-wire", "--rounds", str(args.rounds)] + common_flags(sc)
            all_rows.extend(run_bench_cmd(cmd))
        if args.raw_out:
            args.raw_out.parent.mkdir(parents=True, exist_ok=True)
            args.raw_out.write_text("\n".join(json.dumps(r) for r in all_rows) + "\n", encoding="utf-8")
        agg = aggregate_baseline(
            all_rows,
            manifest_path=manifest,
            manifest_sha256=manifest_sha,
            pass_lowering=args.pass_lowering,
            policy=args.policy,
            batch=args.batch,
        )
        if args.json_out:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(json.dumps(agg, indent=2) + "\n", encoding="utf-8")
        print_baseline_table(agg)
        rep_issues = check_repeatability(agg, max_iqr)
        if rep_issues:
            stream = sys.stderr
            print("Repeatability warnings/violations:", file=stream)
            for issue in rep_issues:
                print(f"  {issue}", file=stream)
            if args.strict_repeatability:
                return 1
        return 0

    if args.rounds % 4 != 0:
        raise ValueError(f"--mode {args.mode} requires --rounds to be a multiple of 4 (ABBA)")

    if args.mode == "policy-abba":
        if scenarios != ["direct_encode_chunk"]:
            raise ValueError("--mode policy-abba supports --scenarios direct_encode_chunk only")
        cmd = [
            str(args.bin.resolve()),
            "--compare",
            args.compare,
            "--rounds",
            str(args.rounds),
        ] + common_flags("direct_encode_chunk")
        rows = run_bench_cmd(cmd)
        if args.raw_out:
            args.raw_out.parent.mkdir(parents=True, exist_ok=True)
            args.raw_out.write_text("\n".join(json.dumps(r) for r in rows) + "\n", encoding="utf-8")
        lane_a, lane_b = POLICY_ABBA_PAIRS[args.compare]
        summaries, _ = summarize_abba_rows(rows, lane_a=lane_a, lane_b=lane_b, is_policy_abba=True)
        if args.json_out:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(
                json.dumps({"schema": 1, "mode": "policy-abba", "compare": args.compare, "summaries": summaries}, indent=2)
                + "\n",
                encoding="utf-8",
            )
        print_abba_table(summaries, is_policy_abba=True)
        return 0

    # --mode abba (two separate binaries interleaved A -> B -> B -> A per round)
    if not args.baseline_bin or not args.candidate_bin:
        raise ValueError("--mode abba requires --baseline-bin and --candidate-bin")
    base_bin = args.baseline_bin.resolve()
    cand_bin = args.candidate_bin.resolve()
    all_rows = []
    for sc in scenarios:
        flags = common_flags(sc)
        for r in range(args.rounds):
            is_base = r % 4 in (0, 3)
            bin_path = base_bin if is_base else cand_bin
            lane_label = "baseline" if is_base else "candidate"
            rows = run_bench_cmd([str(bin_path), "--lane", "direct-wire", "--rounds", "1"] + flags)
            for row in rows:
                row["round"] = r
                row["lane"] = lane_label
            all_rows.extend(rows)
    if args.raw_out:
        args.raw_out.parent.mkdir(parents=True, exist_ok=True)
        args.raw_out.write_text("\n".join(json.dumps(r) for r in all_rows) + "\n", encoding="utf-8")
    summaries, regressed = summarize_abba_rows(all_rows, lane_a="baseline", lane_b="candidate", is_policy_abba=False)
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(
            json.dumps({"schema": 1, "mode": "abba", "regressed": regressed, "summaries": summaries}, indent=2) + "\n",
            encoding="utf-8",
        )
    print_abba_table(summaries, is_policy_abba=False)
    return 1 if regressed else 0


if __name__ == "__main__":
    raise SystemExit(main())
