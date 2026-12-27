#!/usr/bin/env python3
"""Paired, bounded schedule search and replay for native Ephyra properties."""
import argparse
import ctypes as ct
from fractions import Fraction
from hashlib import sha256
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tomllib

HUNT_DIR = Path(__file__).resolve().parent
ROOT = HUNT_DIR.parents[2]
GEN_DIR = ROOT / "tests/verification/seeds"
for _p in (GEN_DIR, HUNT_DIR):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import benchmark_workloads as benchmarks
import cop_workloads
import family_monitors
import lean_oracle_client
import query_profile
import queued_pass_cost
import workload_provenance
import workload_shape
from query_monitor import (CONTROLS, DRAIN, MIDDLE, MODEL, PREFIX, TLA, Violation,
                           check_control, import_tlc, monitor)
from temporal_workloads import ADAPTERS, OBJECTIVES, adapter, measure

BUILD = ROOT / "build-ephyra/tests/verification/fuzz"
SCHEMA = "dxmt9.temporal.v1"
MODELS = {
    "query": MODEL, "queue": "CommandQueue", "resource": "ProducerMarkReclaim",
    "present": "PresentFrameLatency", "buffer": "DynamicBufferStagedRingRefinement",
    "stream": "DynamicBufferStagedRingRefinement", "pass": "PassStoreElisionRefinement",
    "sfiv": "DirectBindingShadowRefinement", "3dmark05": "DirectBindingShadowRefinement",
    "3dmark06": "PassStoreElisionRefinement", "d3d8": "D3d8WrapperCacheLifetime",
}
# Prefix is the training issue and target END. The drain is always executed.
QUERY_SEEDS = [
    ["Record", "Record", "Draw", "Poll", "Flush", "Submit", "Complete", "Record", "Read"],
    ["BeginOther", "Draw", "EndOther", "Decline", "Flush", "Flush"],
    ["Close", "Poll", "Poll", "Flush", "Submit", "Poll", "Complete", "Read"],
    ["Draw", "Submit", "Complete", "Read"],
]
FIXTURES = {
    "CoverageSound": ["End", "Flush", "RejectHint"],
    "NoEarlyResult": ["End", "Flush", "Poll"],
    "FlushProgress": ["End", "Flush", "RejectHint", "Flush", "Stutter"],
    "CutAfterEnd": PREFIX + ["BeginOther", "Draw"],
}


def digest(value):
    return sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def audit(target="query"):
    """Each projected property must have a positive config, named mutant and native control."""
    manifest = tomllib.loads((ROOT / "tests/verification/fuzz/MANIFEST.toml").read_text())
    targets = {row["driver"]: row for row in manifest["target"]}
    binding = MODELS[target]
    if binding not in targets[ADAPTERS[target]]["tla_models"]:
        raise ValueError(f"missing {target} model binding")
    if target != "query":
        if target in family_monitors.FAMILY_CONTROLS:
            return family_monitors.audit_family_controls(target, ROOT)
        tla_root = ROOT / "formal/tla"
        return {name: sha256(next(tla_root.rglob(name)).read_bytes()).hexdigest()
                for name in (binding + ".tla", binding + ".cfg")}
    query = targets[ADAPTERS["query"]]
    if (MODEL not in query["tla_models"] or set(query["temporal_properties"]) != set(CONTROLS)
            or set(FIXTURES) != set(CONTROLS) or not set(ADAPTERS.values()) <= targets.keys()):
        raise ValueError("temporal registry mismatch")
    files = [MODEL + ".tla", MODEL + ".cfg", MODEL + ".progress.cfg"]
    model = (TLA / files[0]).read_text()
    for name, (suffix, mutation, _) in CONTROLS.items():
        config = f"{MODEL}.{suffix}.counterexample.cfg"
        files.append(config)
        negative = (TLA / config).read_text()
        positive = (TLA / files[2 if name == "FlushProgress" else 1]).read_text()
        kind = "PROPERTY" if name == "FlushProgress" else "INVARIANT"
        if (f"\n{name} ==" not in model or f'{kind} {name}' not in negative
                or f'CONSTANT Mutation = "{mutation}"' not in negative
                or not any(line.startswith(kind) and name in line.split()[1:] for line in positive.splitlines())):
            raise ValueError(f"unbound temporal control {name}")
    return {name: sha256((TLA / name).read_bytes()).hexdigest() for name in files}


def verify_tlc(jar, directory, run):
    directory.mkdir()
    for name in audit():
        shutil.copyfile(TLA / name, directory / name)
    for cfg in sorted(directory.glob("*.cfg")):
        command = ["java", "-cp", str(jar.resolve()), "tlc2.TLC", "-workers", "1", "-metadir",
                   str(directory.resolve() / (cfg.name + ".states")), "-config", cfg.name, MODEL + ".tla"]
        result = subprocess.run(command, cwd=directory, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, timeout=120)
        (directory / (cfg.name + ".log")).write_text(result.stdout)
        mutant = ".counterexample." in cfg.name
        if mutant:
            if result.returncode not in (12, 13):
                raise ValueError(f"missing TLC counterexample: {cfg.name}")
        elif result.returncode or "No error has been found" not in result.stdout:
            raise ValueError(f"failed positive TLC run: {cfg.name}")
    return import_tlc(directory, run)


def controls(run):
    results = {name: check_control(run, actions, name, CONTROLS[name][2])
               for name, actions in FIXTURES.items()}
    results["IndividualFlushCoverage"] = check_control(run, PREFIX + ["Draw"], "IndividualFlushCoverage", 3)
    for suffix, cancelled, outstanding in (([], 0, 1), (["Reset"], 1, 0), (["End"], 1, 0)):
        actions = ["End", "Flush"] + suffix
        if monitor(actions, run(actions), True) != dict(cancelled=cancelled, outstanding=outstanding):
            raise ValueError("obligation disposition mismatch")
    return results


def mutate(trace, rng, alphabet, low, high):
    child = trace.copy()
    i = rng.randrange(len(child))
    choice = rng.randrange(3)
    if choice == 0 and len(child) > low:
        child.pop(i)
    elif choice == 1 and len(child) < high:
        child.insert(i, rng.choice(alphabet))
    else:
        child[i] = rng.choice([op for op in alphabet if op != child[i]])
    return child


def reduce_trace(trace, low, accepts):
    # Preserve order, implicit setup and terminal drain. Stop at a deletion fixed point.
    while len(trace) > low:
        for i in range(len(trace)):
            candidate = trace[:i] + trace[i + 1:]
            if accepts(candidate):
                trace = candidate
                break
        else:
            break
    return trace


def capture_failure(target, run, trace):
    try:
        measure(target, run, trace)
    except Violation as exc:
        return exc.finding
    return None


def reduce_failure(target, run, trace, first, low):
    # Do not substitute another failing lane, trigger, generation or outcome.
    def signature(candidate, finding):
        if not finding:
            return None
        if target == "query":
            action = (PREFIX + candidate + DRAIN)[finding["step"]]
            return finding["property"], finding["lane"], action, finding["actual"], finding["expected"]
        return finding["property"], finding.get("lane"), finding["actual"], finding["expected"]

    identity = signature(trace, first)
    reduced = reduce_trace(trace, low, lambda t: signature(t, capture_failure(target, run, t)) == identity)
    finding = capture_failure(target, run, reduced)
    if signature(reduced, finding) != identity or finding != capture_failure(target, run, reduced):
        raise ValueError("unstable failure reduction")
    return dict(trace=reduced, sha256=digest(reduced), first=finding)


def profile_inputs(target, profile, seed, cases, guidance=None):
    if profile is None:
        return
    if target == "query":
        query_profile.validate(profile)
        minimum = sum(bool(n) for n in profile["weights"])
        traces = query_profile.schedules(profile, seed)
    else:
        generator = benchmarks if target in benchmarks.SOURCES else cop_workloads
        generator.validate(target, profile)
        active_profile = workload_shape.apply_guidance(profile, guidance) if generator is benchmarks else profile
        if active_profile is not profile:
            generator.validate(target, active_profile)
        minimum = len(active_profile["patterns"])
        traces = generator.schedules(target, active_profile, seed)
    # Keep the initial controls and every fresh schedule.
    slots = range(13, cases - 1, 6)
    if len(slots) < minimum:
        raise ValueError("too few cases to exercise all workload buckets")
    for i in slots:
        yield i, dict(trace=next(traces), parent=None, objective=None, source="projection")
        yield i + 1, dict(trace=next(traces), parent=i, objective=None, source="perturbation")


def profile_counts(target, pair):
    if target == "query":
        return {lane: {key: row[key] for key in OBJECTIVES[target]} for lane, row in pair.items()}
    return {lane: row["counters"] for lane, row in pair.items()}


def search(target, run, seed, cases, report, profile=None, shape_capture=None, shape_guide=False):
    if cases < 12:
        raise ValueError("at least 12 cases required for controls, feedback and fresh schedules")
    metrics = OBJECTIVES[target]
    query = target == "query"
    alphabet, low, high = (MIDDLE, 1, 24) if query else (["Hold", "Release"], 4, 8)
    seeds = QUERY_SEEDS if query else [["Release"] * 4, ["Hold", "Hold", "Release", "Hold"]]
    if target in cop_workloads.ALPHABETS:
        alphabet, seeds = cop_workloads.ALPHABETS[target], cop_workloads.SEEDS[target]
    elif target in benchmarks.ALPHABETS:
        alphabet, seeds = benchmarks.ALPHABETS[target], benchmarks.SEEDS[target]
    rng = random.Random(seed)
    winners, inputs = {}, []
    hits = dict(positive=0, baseline=0, fresh=0, feedback=0)
    if query:
        hits.update(accepted=0, declined=0, paused=0, repeated_flush=0)
    elif target == "stream":
        hits.update(vb_wrap=0, ib_wrap=0, append=0, hazard=0, reuse=0)
    elif target == "pass":
        hits.update(rt_switch=0, ds_switch=0, full_clear=0, partial_clear=0, split=0)
    report.update(status="incomplete", hits=hits, inputs=inputs, executed=0, cases=cases, seed=seed,
                  prefix=PREFIX if query else [], drain=DRAIN if query else [])
    guidance = workload_shape.guide_patterns(target, profile, shape_capture) if shape_guide else None
    if shape_capture is not None:
        report["workload_shape_capture"] = shape_capture
        report["workload_shape_guidance"] = guidance
        report["workload_shape"] = workload_shape.compare(target, shape_capture, [], guidance)
    projected = iter(profile_inputs(target, profile, seed, cases, guidance))
    slot, sample = next(projected, (None, None))
    if profile is not None:
        report.update(workload_profile=profile, workload_sha256=digest(profile))
        hits.update(projection=0, perturbation=0)

    def evaluate(trace):
        try:
            return measure(target, run, trace)
        except Violation as exc:
            report.update(status="failed", failure=dict(trace=trace, sha256=digest(trace),
                          case=report["executed"], first=exc.finding, replay=None))
            failure = report["failure"]
            failure["replay"] = capture_failure(target, run, trace)
            if failure["replay"] == exc.finding:
                failure["reduced"] = reduce_failure(target, run, trace, exc.finding, low)
            if shape_capture is not None:
                report["workload_shape"] = workload_shape.compare(target, shape_capture, inputs, guidance)
            raise

    def retain(trace, pair, score):
        return dict(trace=trace, pair=pair, score=str(score), sha256=digest(trace))

    for case in range(cases):
        parent = metric = None
        if case == slot:
            trace = sample["trace"]
            hits[sample["source"]] += 1
        elif case < len(seeds):
            trace = seeds[case]
        elif case % 3 == 0:
            trace = rng.choices(alphabet, k=rng.randint(low, high))
            hits["fresh"] += 1
        else:
            metric = metrics[hits["feedback"] % len(metrics)]
            parent = winners[metric]["case"]
            trace = mutate(winners[metric]["trace"], rng, alphabet, low, high)
            hits["feedback"] += 1
        inputs.append(sample if case == slot else dict(trace=trace, parent=parent, objective=metric))
        pair, scores = evaluate(trace)
        if case == slot:
            sample["counts"] = profile_counts(target, pair)
            slot, sample = next(projected, (None, None))
        report["executed"] += 1
        hits["positive"] += int(any(v > 0 for v in scores.values()))
        hits["baseline"] += int(any(v == 0 for v in scores.values()))
        if query:
            events = pair["grouped"]["events"]
            hits["accepted"] += int(any(e["attempts"] and e["requests"] > e["flushes"] for e in events))
            hits["declined"] += int(any(e["attempts"] and not e["requested"] for e in events))
            hits["paused"] += int(any(op == "Draw" and trace[i - 1] == "BeginOther"
                                      and not events[i + 3]["attempts"] for i, op in enumerate(trace) if i))
            hits["repeated_flush"] += int(any(op == "Flush" and events[i - 1]["covered"]
                                              and not e["complete"] and e["flushes"] == 1
                                              for i, (op, e) in enumerate(zip(PREFIX + trace + DRAIN, events))))
        elif target in benchmarks.SOURCES:
            for key, covered in benchmarks.coverage(target, trace, pair).items():
                hits[key] = hits.get(key, 0) + int(covered)
        elif target == "stream":
            commands = pair["scheduled"]["commands"]
            for buf, key in enumerate(("vb_wrap", "ib_wrap")):
                hits[key] += int(any(cmd[:2] == [1, buf] for cmd in commands))
            hits["append"] += int(pair["scheduled"]["counters"]["nooverwrite"] > 0)
            hits["reuse"] += int(pair["scheduled"]["counters"]["reused"] > 0)
            hits["hazard"] += int(pair["scheduled"]["hazard_seals"] > 0)
        elif target == "pass":
            counters = pair["scheduled"]["counters"]
            hits["rt_switch"] += int(any(op.startswith("SwitchRT") for op in trace))
            hits["ds_switch"] += int(any(op.startswith("SwitchDS") for op in trace))
            hits["full_clear"] += int(counters["depth"] > 0 and counters["stencil"] > 0)
            hits["partial_clear"] += int(any(op.startswith("Rect") for op in trace))
            hits["split"] += int(counters["chunks"] > 1)
        for name, value in scores.items():
            if name not in winners or value > Fraction(winners[name]["score"]):
                winners[name] = dict(case=case, **retain(trace, pair, value))
    if not all(hits.values()) or hits["feedback"] < len(metrics):
        raise ValueError(f"missing temporal coverage: {hits}")
    if shape_capture is not None:
        report["workload_shape"] = workload_shape.compare(target, shape_capture, inputs, guidance)
    for name, item in winners.items():
        floor = Fraction(item["score"]) * Fraction(3, 4)
        if floor <= 0:
            raise ValueError(f"missing cost observation {name}")
        trace = reduce_trace(item["trace"], low, lambda t: evaluate(t)[1][name] >= floor)
        pair, scores = evaluate(trace)
        if evaluate(trace) != (pair, scores) or scores[name] < floor:
            raise ValueError(f"unstable reduction {name}")
        item.update(threshold=str(floor), reduced=retain(trace, pair, scores[name]))
    report.update(status="passed", winners=winners)


def verify_lean_report(target, report, strict=False):
    """Cross-check winning reduced schedule against its Lean 4 oracle and stamp leanVerified."""
    winners = report.get("winners", {})
    sample_trace = []
    if winners:
        first_metric = next(iter(winners))
        sample_trace = winners[first_metric].get("reduced", {}).get("trace", [])
    result = lean_oracle_client.verify_target_schedule(target, sample_trace, strict=strict)
    report["leanVerified"] = bool(result["leanVerified"])
    report["leanOracle"] = result
    return result


def replay(target, run, report):
    if report["status"] not in ("passed", "failed"):
        raise ValueError("incomplete temporal campaign")
    if report["prefix"] != (PREFIX if target == "query" else []) or report["drain"] != (
            DRAIN if target == "query" else []):
        raise ValueError("setup or drain mismatch")
    shape_fields = {"workload_shape_capture", "workload_shape_guidance", "workload_shape"}
    has_shape = bool(shape_fields.intersection(report))
    if has_shape and (not shape_fields.issubset(report) or report["workload_shape_capture"] is None):
        raise ValueError("incomplete workload-shape provenance")
    if (has_shape or "workload_profile" in report or "workload_sha256" in report or "projection" in report["hits"]
            or any("source" in row for row in report["inputs"])):
        profile = report.get("workload_profile")
        if profile is None or digest(profile) != report.get("workload_sha256"):
            raise ValueError("damaged workload profile")
        capture = report.get("workload_shape_capture")
        guidance = report.get("workload_shape_guidance")
        if has_shape:
            workload_shape.validate_capture(capture, target)
            expected_guidance = (workload_shape.guide_patterns(target, profile, capture)
                                 if guidance is not None else None)
            if expected_guidance != guidance:
                raise ValueError("workload-shape guidance mismatch")
            if workload_shape.compare(target, capture, report["inputs"], guidance) != report["workload_shape"]:
                raise ValueError("workload-shape comparison mismatch")
        expected = profile_inputs(target, profile, report["seed"], report["cases"], guidance)
        totals = dict(projection=0, perturbation=0)
        for index, sample in expected:
            if index >= len(report["inputs"]):
                break
            row = report["inputs"][index]
            totals[sample["source"]] += 1
            if index < report["executed"]:
                sample["counts"] = profile_counts(target, measure(target, run, sample["trace"])[0])
            if row != sample:
                raise ValueError("workload replay mismatch")
        if (any(report["hits"].get(key) != n for key, n in totals.items()) or
                sum("source" in row for row in report["inputs"]) != sum(totals.values())):
            raise ValueError("workload coverage mismatch")
    if report["status"] == "failed":
        failure = report["failure"]
        for item in [failure] + ([failure["reduced"]] if "reduced" in failure else []):
            if digest(item["trace"]) != item["sha256"]:
                raise ValueError("damaged failure")
            if capture_failure(target, run, item["trace"]) != item["first"]:
                raise ValueError("failure did not reproduce")
        finding = failure["first"]
        raise Violation(finding["property"], finding["step"], finding["actual"], finding["expected"])
    if (report["status"] != "passed" or report["executed"] != report["cases"] or report["cases"] < 12
            or report["executed"] != len(report["inputs"]) or not report["hits"]
            or not all(report["hits"].values())):
        raise ValueError("incomplete temporal campaign")
    for metric in OBJECTIVES[target]:
        winner = report["winners"][metric]
        reduced = winner["reduced"]
        parent = iter(winner["trace"])
        if (report["inputs"][winner["case"]]["trace"] != winner["trace"]
                or not all(op in parent for op in reduced["trace"])):
            raise ValueError("lost schedule identity")
        for item in (winner, reduced):
            if digest(item["trace"]) != item["sha256"]:
                raise ValueError("damaged trace")
            pair, scores = measure(target, run, item["trace"])
            if pair != item["pair"] or str(scores[metric]) != item["score"]:
                raise ValueError(f"replay mismatch: {metric}")
        floor = Fraction(winner["score"]) * Fraction(3, 4)
        if floor <= 0 or str(floor) != winner["threshold"] or Fraction(reduced["score"]) < floor:
            raise ValueError("threshold mismatch")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=ADAPTERS, default="query")
    parser.add_argument("--seed", type=int, default=12345)
    parser.add_argument("--cases", type=int, default=128)
    parser.add_argument("--workload-profile", type=Path, help="reviewed CoP, SFIV or 3DMark profile")
    parser.add_argument("--shape-capture", type=Path,
                        help="compare projections with an offline run descriptor or result.json")
    parser.add_argument("--shape-guide", action="store_true",
                        help="guide SFIV shared-UP share from measured draw counters")
    parser.add_argument("--lib-dir", type=Path, default=BUILD)
    parser.add_argument("--queued-encoder", type=Path, nargs="?", const=queued_pass_cost.DEFAULT,
                        help="also replay pass/3dmark06 inputs through the native cross-chunk oracle")
    parser.add_argument("--tlc-jar", type=Path, help="verify query model and project four counterexamples")
    parser.add_argument("--verify-lean", action="store_true",
                        help="cross-check winning schedule against built Lean 4 oracle binaries")
    parser.add_argument("--strict-lean", action="store_true",
                        help="fail if Lean 4 oracle binary is unavailable during --verify-lean")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--out", type=Path)
    mode.add_argument("--replay", type=Path)
    args = parser.parse_args()
    if args.workload_profile and (args.replay or args.target not in workload_provenance.FILES):
        parser.error("--workload-profile requires a new workload-enabled campaign")
    if args.shape_capture and (args.replay or not args.workload_profile):
        parser.error("--shape-capture requires a new campaign with --workload-profile")
    if args.shape_guide and (not args.shape_capture or args.target != "sfiv"):
        parser.error("--shape-guide requires --shape-capture and --target sfiv")
    if args.tlc_jar and (args.replay or args.target != "query"):
        parser.error("--tlc-jar requires a new query campaign")
    scratch = ROOT / "tests/verification/fuzz/out"
    scratch.mkdir(exist_ok=True)
    os.environ.setdefault("LLVM_PROFILE_FILE", str(scratch / "temporal-%p.profraw"))
    report = json.loads(args.replay.read_text()) if args.replay else {}
    target = report["target"] if args.replay else args.target
    if args.queued_encoder and target not in queued_pass_cost.TARGETS:
        parser.error("--queued-encoder requires pass or 3dmark06")
    library = args.lib_dir / f"libdxmt9_ephyra_{ADAPTERS[target]}.dylib"
    run = adapter(ct.CDLL(str(library.resolve())), target)
    if args.replay:
        if report["schema"] != SCHEMA or report["models"] != audit(target):
            raise ValueError("schema or model mismatch")
        if target == "query":
            if report["controls"] != controls(run):
                raise ValueError("control mismatch")
            if "tlc" in report and report["tlc"] != import_tlc(args.replay.parent / "tlc", run):
                raise ValueError("TLC witness mismatch")
        replay(target, run, report)
        if "queued_cost" in report or "queued_encoder_sha256" in report:
            queued_pass_cost.replay(args.queued_encoder or queued_pass_cost.DEFAULT, report)
        elif args.queued_encoder:
            parser.error("the original campaign did not record queued encoder costs")
        print(f"{target}: original and reduced schedules reproduced")
        return
    args.out.mkdir(parents=True, exist_ok=False)
    report.update(schema=SCHEMA, target=target, seed=args.seed, cases=args.cases, status="incomplete",
                  argv=sys.argv, python=sys.version, models=audit(target), initial_state="fresh",
                  library_sha256=sha256(library.read_bytes()).hexdigest(),
                  generator_sha256={
                      p: sha256((HUNT_DIR if p in ("hunt_temporal.py", "query_monitor.py", "queued_pass_cost.py")
                                 else GEN_DIR).joinpath(p).read_bytes()).hexdigest()
                      for p in ("hunt_temporal.py", "query_monitor.py", "temporal_workloads.py",
                                "query_profile.py", "cop_workloads.py", "benchmark_workloads.py",
                                "workload_provenance.py", "workload_shape.py", "queued_pass_cost.py")},
                  revision=subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                  dirty=bool(subprocess.check_output(["git", "status", "--porcelain"], cwd=ROOT)))
    try:
        database = next((p / "compile_commands.json" for p in args.lib_dir.resolve().parents
                         if (p / "compile_commands.json").is_file()), None)
        if database is not None:
            report["compile_commands"] = [e["command"] for e in json.loads(database.read_text())
                                          if Path(e["file"]).name in {ADAPTERS[target] + "_abi.cpp",
                                          "query_schedule.cpp" if target == "query" else ""}]
        if target == "query":
            report["controls"] = controls(run)
            if args.tlc_jar:
                report["tlc"] = verify_tlc(args.tlc_jar, args.out / "tlc", run)
        profile = (workload_provenance.load_profile(args.workload_profile, target, report)
                   if args.workload_profile else None)
        shape_capture = (workload_shape.load_capture(args.shape_capture, target)
                         if args.shape_capture else None)
        search(target, run, args.seed, args.cases, report, profile, shape_capture, args.shape_guide)
        if args.verify_lean or args.strict_lean:
            verify_lean_report(target, report, strict=args.strict_lean)
        else:
            # Opportunistically attach Lean oracle verification when binaries exist locally.
            verify_lean_report(target, report, strict=False)
        if args.queued_encoder:
            queued_pass_cost.record(args.queued_encoder, report)
        if profile:
            print(target, "projected", report["hits"]["projection"], "perturbed",
                  report["hits"]["perturbation"], report["workload_sha256"])
        for metric, item in report["winners"].items():
            print(target, metric, item["score"], "->", item["reduced"]["score"], item["reduced"]["trace"])
    except Exception as exc:
        report["diagnostic"] = str(exc)
        raise
    finally:
        (args.out / "report.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
