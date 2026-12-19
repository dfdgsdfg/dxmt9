#!/usr/bin/env python3
"""Bounded cost-guided search over validated DirectWire V2 inputs (offline only)."""
from __future__ import annotations

import argparse
import ctypes as ct
from datetime import datetime, timezone
from fractions import Fraction
from hashlib import sha256
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
LIB = ROOT / "build-ephyra/tests/verification/fuzz/libdxmt9_ephyra_direct_encoder.dylib"
OBJECTIVES = ("raw_splits", "extra_commits")
# One elite per objective, 4..32 draws, each with at most one preceding clear.
# A and D read an alias and a distinct owner respectively, C and P clear full/partial.
DRAWS = ("A", "D", "CA", "CD", "PA", "PD")
MIN_DRAWS, MAX_DRAWS = 4, 32


class Result(ct.Structure):
    _fields_ = [(key, ct.c_uint64) for key in (
        "chunks", "records", "draws", "opened_passes", "fused_clears", "flushed_clears",
        "raw_splits", "committed_sub_cbs", "warm_heap_allocs", "fault_checks",
    )] + [(key, ct.c_uint32) for key in ("error", "failed_chunk", "failed_observation", "backend_steps")]


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def wire(trace):
    """Construct canonical V2 records with record-local handle slices."""
    if not MIN_DRAWS <= len(trace) <= MAX_DRAWS or any(op not in DRAWS for op in trace):
        raise ValueError("invalid draw history")
    table, handles, payload = bytearray(), bytearray(), bytearray()

    def append(op, body, handle=None):
        table.extend(words(op, 0, len(payload), len(body), len(handles) // 16, int(handle is not None), 0, 0))
        if handle is not None:
            handles.extend(words(int(op == 28), 1, handle, 0))
        payload.extend(body)

    def binding(draw, kind):
        return words(0, 4 if draw else 0, 0, 0, 0, 0, 0, int(draw), 0, 0, 1, 56, 72, 0,
                     kind | (16 << 16), 1, 72, 16, 0, 1, len(handles) // 16, 0)

    append(28, binding(False, 7), 2)
    for op in trace:
        if len(op) == 2:
            partial = op[0] == "P"
            append(20, words(1, 0xff123456, 0x3f800000, 0, int(partial), 24)
                   + (words(0, 0, 8, 8) if partial else b""))
        append(1, binding(True, 2), 3 if op[-1] == "A" else 5)
    offset = 48 + len(table)
    return words(2, 48, 32, 16, 48, len(table) // 32, offset, len(handles) // 16,
                 offset + len(handles), len(payload), 0, 0) + table + handles + payload


def measure_wire():
    call = ct.CDLL(str(LIB)).dxmt9_ephyra_wire_cost
    call.argtypes = [ct.c_char_p, ct.c_size_t, ct.c_uint32]
    call.restype = Result

    def measure(blob):
        pair = {}
        for policy, name in enumerate(("off", "per_pass")):
            result = call(blob, len(blob), policy)
            pair[name] = {key: getattr(result, key) for key, _ in Result._fields_}
        return pair

    return measure


def check(trace, pair):
    if set(pair) != {"off", "per_pass"}:
        return "harness/missing-policy"
    # Every draw leaves a pass open. A clear closes it before the next read.
    hazards = sum(op == "A" for op in trace[1:])
    for name, result in pair.items():
        if result["error"]:
            code = result["error"]
            kind = "harness" if code in (1, 9) else "budget" if code in (6, 8) else "semantic"
            return f"{kind}/{name}/encoder-{code}"
        if result["draws"] != len(trace) or result["records"] != 1 + sum(map(len, trace)):
            return f"{name}/work-conservation"
        if result["raw_splits"] != hazards:
            return f"{name}/raw-splits"
        if result["warm_heap_allocs"]:
            return f"budget/{name}/warm-allocation"
    return None


def score(metric, pair):
    off, per_pass = pair["off"], pair["per_pass"]
    if metric == "raw_splits":
        return Fraction(off["raw_splits"], off["draws"])
    return Fraction(per_pass["committed_sub_cbs"] - off["committed_sub_cbs"], off["draws"])


def mutate(parent, rng):
    trace = list(parent)
    at = rng.randrange(len(trace))
    choice = rng.randrange(3)
    if choice == 0 and len(trace) > MIN_DRAWS:
        trace.pop(at)
    elif choice == 1 and len(trace) < MAX_DRAWS:
        trace.insert(at, rng.choice(DRAWS))
    else:
        trace[at] = rng.choice([op for op in DRAWS if op != trace[at]])
    return tuple(trace)


def reduce_trace(trace, accepts):
    """Greedy deletion and simplification to a fixed point in the same grammar."""
    while True:
        for i, op in enumerate(trace):
            simpler = ([] if len(trace) == MIN_DRAWS else [()]) + ([(op[-1],)] if len(op) > 1 else [])
            for part in simpler:
                candidate = trace[:i] + part + trace[i + 1:]
                if accepts(candidate):
                    trace = candidate
                    break
            else:
                continue
            break
        else:
            return trace


def search(seed, cases, measure, report):
    if cases < 4:
        raise ValueError("need at least four cases for controls and both feedback paths")
    rng = random.Random(seed)
    elite = {}
    hits = dict(clean=0, alias=0, feedback=0, commit_excess=0)
    report.update(status="incomplete", hits=hits, inputs=[], executed=0)

    def evaluate(trace):
        blob = wire(trace)
        pair = measure(blob)
        problem = check(trace, pair)
        if problem:
            replay = measure(blob)
            report.update(status="incomplete" if problem.startswith("harness/") else "failed",
                          failure=dict(property=problem, trace=trace, pair=pair, wire_hex=blob.hex(),
                                       sha256=sha256(blob).hexdigest(), replay=replay,
                                       reproduced=check(trace, replay) == problem))
            raise ValueError(f"{problem} at case {report['executed']}")
        return pair

    for case in range(cases):
        parent = None
        if case < 2:
            trace = (("D",) * 8, ("D", "A", "D", "A", "CD", "A", "PD", "D"))[case]
        elif case % 3 == 1:
            trace = tuple(rng.choices(DRAWS, k=rng.randint(MIN_DRAWS, MAX_DRAWS)))
        else:
            metric = OBJECTIVES[case % 2]
            parent = elite[metric]["case"]
            trace = mutate(elite[metric]["trace"], rng)
            hits["feedback"] += 1
        report["inputs"].append(dict(parent=parent, trace=trace))
        pair = evaluate(trace)
        report["executed"] += 1
        hits["clean"] += int(pair["off"]["raw_splits"] == 0)
        hits["alias"] += int(pair["off"]["raw_splits"] > 0)
        hits["commit_excess"] += int(score("extra_commits", pair) > 0)
        for metric in OBJECTIVES:
            value = score(metric, pair)
            if metric not in elite or value > score(metric, elite[metric]["pair"]):
                elite[metric] = dict(case=case, trace=trace, pair=pair, score=str(value))
    if not all(hits.values()):
        raise ValueError(f"required scenario missing: {hits}")
    report["winners"] = elite
    for metric, best in elite.items():
        # Preserve positive excess and at least 3/4 per draw, or the best
        # available score when it falls below this predeclared threshold.
        floor = min(Fraction(3, 4), score(metric, best["pair"]))
        blob = wire(best["trace"])
        best.update(wire_hex=blob.hex(), sha256=sha256(blob).hexdigest())
        trace = reduce_trace(best["trace"], lambda t: score(metric, evaluate(t)) >= floor)
        pair = evaluate(trace)
        if pair != evaluate(trace) or score(metric, pair) < floor:
            raise ValueError("reduced cost did not reproduce")
        best["reduced"] = dict(trace=trace, pair=pair, threshold=str(floor),
                               score=str(score(metric, pair)), sha256=sha256(wire(trace)).hexdigest())
    report["status"] = "passed"


def write_manifest(out, report):
    """Emit a staging registry for an independent dxmt9-bench loader check."""
    rows, seen = [], set()
    for metric, best in report["winners"].items():
        item = best["reduced"]
        digest = item["sha256"]
        filename = f"{metric}.bin"
        (out / filename).write_bytes(wire(item["trace"]))
        if digest in seen:
            continue
        seen.add(digest)
        counts = item["pair"]["off"]
        rows.append(f'''[[seed]]
seed_id = "{metric}"
file = "{filename}"
sha256 = "{digest}"
campaign_id = "{report['campaign_id']}"
source = "direct-encoder V2 cost search"
workload_class = "alias-and-clear"
record_count = "{counts['records']}"
draw_count = "{counts['draws']}"
perf_corpus = true
''')
    (out / "MANIFEST.toml").write_text("\n".join(rows))


def replay_report(path, measure):
    report = json.loads(path.read_text())
    if report["schema"] != 1 or report["target"] != "direct-encoder":
        raise ValueError("unsupported report")

    def replay(item, blob):
        if sha256(blob).hexdigest() != item.get("sha256") or blob != wire(item["trace"]):
            raise ValueError("trace or SHA-256 mismatch")
        return measure(blob)

    if "failure" in report:
        failure = report["failure"]
        actual = check(failure["trace"], replay(failure, bytes.fromhex(failure["wire_hex"])))
        if actual != failure["property"]:
            raise ValueError(f"expected {failure['property']}, observed {actual}")
        print(f"reproduced failure: {actual}", file=sys.stderr)
        return 1
    if report["status"] != "passed" or report["executed"] != report["cases"]:
        raise ValueError("incomplete report")
    for metric in OBJECTIVES:
        best = report["winners"][metric]
        reduced = best["reduced"]
        for item, blob in ((best, bytes.fromhex(best["wire_hex"])),
                           (reduced, (path.parent / f"{metric}.bin").read_bytes())):
            pair = replay(item, blob)
            if (check(item["trace"], pair) or pair != item["pair"]
                    or str(score(metric, pair)) != item["score"]):
                raise ValueError(f"{metric} replay mismatch")
        floor = min(Fraction(3, 4), Fraction(best["score"]))
        if floor <= 0 or str(floor) != reduced["threshold"] or Fraction(reduced["score"]) < floor:
            raise ValueError(f"{metric} reduction mismatch")
        print(f"{metric} reproduced")
    return 0


def main():
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("--seed", type=int, default=12345)
    args.add_argument("--cases", type=int, default=256)
    mode = args.add_mutually_exclusive_group(required=True)
    mode.add_argument("--out", type=Path)
    mode.add_argument("--replay", type=Path, help="replay all findings in a saved report")
    ns = args.parse_args()
    scratch = ROOT / "tests/verification/fuzz/out"
    scratch.mkdir(exist_ok=True)
    os.environ.setdefault("LLVM_PROFILE_FILE", str(scratch / "hunt-%p.profraw"))
    measure = measure_wire()
    if ns.replay:
        return replay_report(ns.replay, measure)
    out = ns.out
    out.mkdir(parents=True, exist_ok=False)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S%fZ")
    entries = json.loads((ROOT / "build-ephyra/compile_commands.json").read_text())
    command = next(e["command"] for e in entries if e["file"].endswith("/direct_encoder_abi.cpp"))
    report = dict(schema=1, target="direct-encoder", seed=ns.seed, cases=ns.cases,
                  compile_command=command, initial_state="fresh", oracle="serial-fake-metal+raw",
                  campaign_id=f"wire-{stamp}", argv=sys.argv, python=sys.version,
                  revision=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                  dirty=bool(subprocess.check_output(["git", "status", "--porcelain"], cwd=ROOT)),
                  generator_sha256=sha256(Path(__file__).read_bytes()).hexdigest(),
                  library_sha256=sha256(LIB.read_bytes()).hexdigest(), status="incomplete")
    try:
        search(ns.seed, ns.cases, measure, report)
        write_manifest(out, report)
        for metric, best in report["winners"].items():
            print(metric, best["score"], "->", best["reduced"]["score"], best["reduced"]["trace"])
    except Exception as exc:
        if report["status"] != "failed":
            report["status"] = "incomplete"
        report["diagnostic"] = str(exc)
        raise
    finally:
        (out / "report.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
