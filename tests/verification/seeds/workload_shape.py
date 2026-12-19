"""Offline comparison of reviewed synthetic workload shapes with DXMT counters.

This module only calibrates aggregate dimensions that have a defensible mapping
to the harness actions. Captured renderer counters never alter the independent
property oracle or its observations.
"""
from copy import deepcopy
from fractions import Fraction
from hashlib import sha256
import json
from pathlib import Path
import re

import benchmark_workloads as benchmarks
import workload_provenance as provenance

SCHEMA = "dxmt9.workload-shape.v1"
SUPPORTED = {"sfiv", "3dmark05", "3dmark06", "query", "stream", "pass"}
CAPTURE_TARGET = {"sfiv": "sfiv", "3dmark05": "3dmark05", "3dmark06": "3dmark06",
                  "query": "cop", "stream": "cop", "pass": "cop"}
COUNTERS = ("draw_calls", "draw_indexed", "draw_expanded_indexed", "draw_shared_up_calls",
            "d3d9_buffer_lock_calls", "render_pass_begin", "render_split_clear",
            "render_split_rt_change", "render_split_query", "pso_memo_probes", "pso_memo_hits",
            "const_flat_direct_binds", "const_flat_hash_bytes", "const_flat_cache_hits",
            "const_flat_upload_bytes", "const_flat_shadow_bytes", "const_bank_shadow_bytes")
BRIDGE_COUNTERS = ("bridge_query", "bridge_query_get_data", "bridge_draw", "bridge_state",
                   "bridge_commit_chunk")
CAPTURE_COUNTERS = (*COUNTERS, *BRIDGE_COUNTERS)


def _sha(path):
    return sha256(path.read_bytes()).hexdigest()


def _read_pe_snapshots(output_dir):
    rows = []
    for path in sorted(output_dir.glob("*_dxmt9.log")):
        snapshots = {"command_stream": None, "indexed_constants": None}
        counts = dict.fromkeys(snapshots, 0)
        for line in path.read_text(errors="replace").splitlines():
            _, marker, data = line.partition("[dxmt9-device] info: ")
            kind, _, values = data.partition(" ")
            if not marker or kind not in snapshots:
                continue
            snapshots[kind] = {key: int(value) for key, value in re.findall(r"([a-z_]+)=(\d+)", values)}
            counts[kind] += 1
        rows.append({"file": path.name, "sha256": _sha(path),
                     "snapshot_count": counts["command_stream"], "last_snapshot": snapshots["command_stream"],
                     "indexed_snapshot_count": counts["indexed_constants"],
                     "last_indexed_snapshot": snapshots["indexed_constants"]})
    return rows


def _capture_identity(source, target, result, descriptor):
    app = benchmarks.SOURCES[target][0] if target in benchmarks.SOURCES else provenance.APP
    if result.get("name") != app or descriptor.get("name", app) != app or descriptor.get("app", app) != app:
        raise ValueError(f"capture target mismatch: expected {app}")
    identity = {key: result[key] for key in (
        "binary", "launcher", "wine", "profile", "staged_build", "benchmark_lane", "launcher_env",
        "benchmark_conditions", "fex_l1_control") if key in result}
    inputs = source.with_name("inputs.json")
    if inputs.is_file() and "output" in descriptor:
        row = json.loads(inputs.read_text()).get("apps", {}).get(app, {})
        if not row or row.get("binary") != result.get("binary"):
            raise ValueError("capture executable differs from suite inputs")
        # CoP profiles identify xrRender_R2.dll. The suite records xrEngine.exe.
        if target in benchmarks.SOURCES and row.get("sha256") != benchmarks.SOURCES[target][2]:
            raise ValueError("capture executable differs from reviewed module")
        identity.update(inputs_sha256=_sha(inputs), executable_sha256=row.get("sha256"))
    return identity


def load_capture(path, target):
    """Load a runner descriptor or result.json and retain its counter provenance."""
    if target not in SUPPORTED:
        raise ValueError("unsupported workload-shape target")
    source = Path(path).resolve()
    descriptor = json.loads(source.read_text())
    if "dxmt9_perf_counters" in descriptor:
        result_path = source
        metadata_path = None
        output_dir = source.parent
        scene = (descriptor.get("benchmark_lane") or {}).get("name", "")
        runner_status = descriptor.get("status")
        returncode = descriptor.get("returncode", 0)
        measurement = {}
    else:
        metadata_path = source
        output = descriptor.get("output")
        if not isinstance(output, str) or not output:
            raise ValueError("capture descriptor is missing its output directory")
        output_dir = Path(output)
        if not output_dir.is_absolute():
            descriptor_relative = (source.parent / output_dir).resolve()
            output_dir = descriptor_relative if descriptor_relative.exists() else output_dir.resolve()
        result_path = output_dir / "result.json"
        scene = descriptor.get("scene", "")
        runner_status = descriptor.get("status")
        returncode = descriptor.get("returncode")
        measurement = descriptor.get("measurement", {})
    if not result_path.is_file():
        raise ValueError(f"capture result missing: {result_path}")
    result = json.loads(result_path.read_text())
    identity = _capture_identity(source, target, result, descriptor)
    counters = result.get("dxmt9_perf_counters")
    if not isinstance(counters, dict):
        raise ValueError("capture result is missing dxmt9_perf_counters")
    available = {}
    for key in COUNTERS:
        value = counters.get(key)
        if isinstance(value, int) and not isinstance(value, bool) and value >= 0:
            available[key] = value
    bridge_counters = result.get("dxmt9_bridge_counters", {})
    if isinstance(bridge_counters, dict):
        for key in BRIDGE_COUNTERS:
            value = bridge_counters.get(key)
            if isinstance(value, int) and not isinstance(value, bool) and value >= 0:
                available[key] = value
    log_path = output_dir / "dxmt9.log"
    pe_snapshots = _read_pe_snapshots(output_dir)
    metadata_hash = _sha(metadata_path) if metadata_path is not None else None
    partial = result.get("timed_out") is True
    result_returncode = result.get("returncode", 0)
    failed = (result.get("status") not in ("pass", "passed") or result.get("failures")
              or result.get("error") or (result.get("benchmark_conditions") or {}).get("errors")
              or not partial and result_returncode != 0
              or metadata_path is not None and (
                  returncode != 0 or descriptor.get("error") or runner_status not in (None, "pass", "passed")
                  or measurement.get("timed_out", partial) != partial))
    payload = {
        "schema": SCHEMA,
        "target": target,
        "capture_target": CAPTURE_TARGET[target],
        "scene": scene or (result.get("benchmark_lane") or {}).get("name", ""),
        "result_name": result["name"],
        "status": "failed" if failed else "partial" if partial else "pass",
        "returncode": returncode,
        "process_returncode": result_returncode,
        "partial": partial,
        "run_identity": identity,
        "source": str(source),
        "result": str(result_path.resolve()),
        "output": str(output_dir.resolve()),
        "metadata_sha256": metadata_hash,
        "result_sha256": _sha(result_path),
        "log_sha256": _sha(log_path) if log_path.is_file() else None,
        "pe_logs": pe_snapshots,
        "counters": available,
    }
    payload["capture_sha256"] = digest(payload)
    return payload


def digest(value):
    return sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def validate_capture(capture, target):
    if (not isinstance(capture, dict) or capture.get("schema") != SCHEMA
            or capture.get("target") != target or capture.get("capture_target") != CAPTURE_TARGET[target]
            or capture.get("capture_sha256") != digest({k: v for k, v in capture.items()
                                                         if k != "capture_sha256"})
            or not isinstance(capture.get("counters"), dict)):
        raise ValueError("invalid workload-shape capture record")


def _ratio(capture, numerator, denominator):
    counters = capture["counters"]
    if numerator not in counters or denominator not in counters or counters[denominator] <= 0:
        return None
    if counters[numerator] > counters[denominator]:
        raise ValueError(f"capture counter {numerator} exceeds {denominator}")
    return Fraction(counters[numerator], counters[denominator])


def guide_patterns(target, profile, capture):
    """Project measured SFIV shared-UP share into a synthetic pattern of 4–8 draws."""
    validate_capture(capture, target)
    if target != "sfiv":
        return None
    if not isinstance(profile, dict) or profile.get("target") != target or not profile.get("patterns"):
        raise ValueError("shape guidance requires the matching reviewed workload profile")
    if capture["status"] not in ("pass", "partial"):
        raise ValueError("shape guidance requires a completed capture")
    measured = _ratio(capture, "draw_shared_up_calls", "draw_calls")
    if measured is None:
        raise ValueError("SFIV shape guidance needs draw_shared_up_calls and draw_calls")
    # All three reviewed action kinds must remain represented. Only shared UP is
    # measured; the one StreamOffset action is a minimum coverage choice, not a
    # captured frequency. Other residual draw kinds remain unknown.
    options = []
    for size in range(4, 9):
        for up_count in range(1, size - 1):
            rate = Fraction(up_count, size)
            options.append((abs(rate - measured), size, up_count, rate))
    _, size, up_count, projected = min(options)
    counts = {"UP": up_count, "StreamOffset": 1, "Stream": size - up_count - 1}
    # Round-robin interleave the calibrated UP count with the uncalibrated
    # stream actions. Ordering and stream/offset identity remain synthetic.
    pattern = []
    remaining = counts.copy()
    order = ("UP", "Stream", "StreamOffset")
    while len(pattern) < size:
        for action in order:
            if remaining[action]:
                pattern.append(action)
                remaining[action] -= 1
    return {
        "target": target,
        "capture_sha256": capture["capture_sha256"],
        "metric": "draw_shared_up_calls / draw_calls",
        "measured": _fraction(measured),
        "projected": _fraction(projected),
        "absolute_error": _fraction(abs(projected - measured)),
        "guided_patterns": [pattern],
        "action_counts": counts,
        "unknown": ["Inline UP share", "Stream versus StreamOffset share", "draws outside the reviewed procedures"],
    }


def _fraction(value):
    return {"numerator": value.numerator, "denominator": value.denominator,
            "decimal": float(value)}


def _aggregate_traces(inputs):
    totals = {}
    sources = {"projection": {}, "perturbation": {}}
    for row in inputs:
        source = row.get("source")
        if source not in sources:
            continue
        for action in row.get("trace", []):
            op = action.split("+", 1)[0]
            totals[op] = totals.get(op, 0) + 1
            sources[source][op] = sources[source].get(op, 0) + 1
    return totals, sources


def _aggregate_adapter_counts(inputs):
    totals = {"projection": {}, "perturbation": {}}
    rows = {"projection": 0, "perturbation": 0}
    for sample in inputs:
        source = sample.get("source")
        if source not in totals or not isinstance(sample.get("counts"), dict):
            continue
        rows[source] += 1
        for lane, counters in sample["counts"].items():
            if not isinstance(counters, dict):
                continue
            lane_totals = totals[source].setdefault(lane, {})
            for key, value in counters.items():
                if isinstance(value, int) and not isinstance(value, bool):
                    lane_totals[key] = lane_totals.get(key, 0) + value
    return {"rows": rows, "counts": totals}


def compare(target, capture, inputs, guidance=None):
    """Compare only dimensions with explicit counter/action units; label the rest unknown."""
    validate_capture(capture, target)
    totals, by_source = _aggregate_traces(inputs)
    adapter_projection = _aggregate_adapter_counts(inputs)
    dimensions = {}
    if target == "sfiv":
        observed = _ratio(capture, "draw_shared_up_calls", "draw_calls")
        n = sum(totals.values())
        projected = Fraction(totals.get("UP", 0), n) if n else None
        dimensions["shared_up_draw_share"] = _comparison(
            observed, projected, capture_coverage=observed, projected_coverage=projected,
            unknown=["Inline UP and ordinary stream calls are indistinguishable in the remaining draws",
                     "Stream versus StreamOffset capture frequency"],
            metric="draw_shared_up_calls / draw_calls", unit="draw-call share")
    elif target == "3dmark05":
        observed = _ratio(capture, "draw_indexed", "draw_calls")
        n = sum(totals.values())
        indexed = sum(count for action, count in totals.items() if action.startswith("Indexed"))
        projected = Fraction(indexed, n) if n else None
        dimensions["indexed_draw_share"] = _comparison(
            observed, projected, capture_coverage=observed,
            projected_coverage=Fraction(indexed, n) if n else None,
            unknown=["Indexed/IndexedOffset/IndexedOther/IndexedPair relative frequencies"],
            metric="draw_indexed / draw_calls", unit="draw-call share")
    else:
        dimensions["action_mix"] = {
            "status": "unknown", "observed": None, "projected": None,
            "absolute_error": None,
            "coverage": {"capture_counters_present": sorted(capture["counters"]),
                         "projection_actions": totals},
            "unknown": (["No captured counter identifies the reviewed clear/attachment action mix"]
                        if target == "3dmark06" else
                        ["Aggregate calls do not identify the CoP query retry, lock-size, or pass histories"]),
        }
    pe_up = next((row["last_snapshot"].get("up_shared")
                  for row in capture["pe_logs"] if row["last_snapshot"] is not None
                  and "up_shared" in row["last_snapshot"]), None)
    host_up = capture["counters"].get("draw_shared_up_calls")
    return {
        "schema": SCHEMA,
        "target": target,
        "capture_sha256": capture["capture_sha256"],
        "capture_status": capture["status"],
        "partial_capture": capture["partial"],
        "captured_counters": {key: capture["counters"].get(key) for key in CAPTURE_COUNTERS
                              if key in capture["counters"]},
        "counter_units": {key: "bytes" if key.endswith("_bytes") else "count"
                          for key in CAPTURE_COUNTERS if key in capture["counters"]},
        "pe_host_window_note": ({"pe_last_up_shared": pe_up, "host_draw_shared_up_calls": host_up,
                                 "status": "separate_windows_not_compared",
                                 "note": "PE command-stream tail and host DXMT counters are not window synchronized"}
                                if pe_up is not None and host_up is not None else None),
        "projected_action_counts": totals,
        "projection_counts_by_source": by_source,
        "projected_adapter_counts": adapter_projection,
        "dimensions": dimensions,
        "guidance": guidance,
    }


def _comparison(observed, projected, capture_coverage, projected_coverage, unknown, metric, unit):
    if observed is None or projected is None:
        return {"status": "unknown", "metric": metric, "unit": unit,
                "observed": _fraction(observed) if observed is not None else None,
                "projected": _fraction(projected) if projected is not None else None,
                "signed_error": None, "absolute_error": None, "relative_error": None,
                "coverage": {"capture": None, "projection": None},
                "unknown": unknown}
    return {"status": "partial" if unknown else "matched", "metric": metric, "unit": unit,
            "observed": _fraction(observed), "projected": _fraction(projected),
            "signed_error": _fraction(projected - observed),
            "absolute_error": _fraction(abs(observed - projected)),
            "relative_error": _fraction(abs(observed - projected) / observed) if observed else None,
            "coverage": {"capture": _fraction(capture_coverage) if capture_coverage is not None else None,
                         "projection": _fraction(projected_coverage) if projected_coverage is not None else None},
            "unknown": unknown}


def apply_guidance(profile, guidance):
    """Copy a reviewed profile and replace only its synthetic action frequencies."""
    if guidance is None:
        return profile
    if (guidance.get("capture_sha256") is None or not guidance.get("guided_patterns")
            or profile.get("target") != guidance.get("target")):
        raise ValueError("invalid workload-shape guidance")
    result = deepcopy(profile)
    result["patterns"] = deepcopy(guidance["guided_patterns"])
    return result
