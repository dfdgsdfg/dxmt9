#!/usr/bin/env python3
"""Drive real Metal DirectWire work through the engine Perfetto capture path."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import subprocess
import sys
import tempfile
from dataclasses import replace
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from scripts.run_apps.tracing_harness import (  # noqa: E402
    TRACE_PROFILES,
    attempt_paths,
    atomic_write_json,
    make_trace_request,
)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(message)


def read_capture(binary: Path, root: Path, mode: str) -> tuple[dict, dict, list[dict]]:
    run_id = f"production-{mode}"
    paths = attempt_paths(root, run_id)
    paths["root"].mkdir(parents=True)
    categories = ("import", "replay", "queue", "encode", "wait", "submit", "completion")
    profile = replace(TRACE_PROFILES["timeline"], categories=categories)
    include_gpu = mode != "cpu-only"
    level = "encoder-stage" if mode == "encoder-stage" else "command-buffer"
    request = make_trace_request(
        profile,
        run_id=run_id,
        attempt_id=f"attempt-{mode}",
        paths=paths,
        duration_ms=10_000,
        include_metal=include_gpu,
        gpu_level=level,
        gpu_capacity=64,
    )
    atomic_write_json(paths["request"], request)
    environment = os.environ.copy()
    environment["DXMT9_TRACE_CONFIG"] = str(paths["request"])
    completed = subprocess.run(
        [str(binary), str(paths["request"])],
        cwd=ROOT,
        env=environment,
        text=True,
        capture_output=True,
        timeout=80,
        check=False,
    )
    (paths["root"] / "workload.stdout.log").write_text(completed.stdout)
    (paths["root"] / "workload.stderr.log").write_text(completed.stderr)
    if completed.returncode == 77:
        raise SystemExit(77)
    require(completed.returncode == 0,
            f"{mode} production capture failed ({completed.returncode}): "
            f"{completed.stdout}\n{completed.stderr}")
    raw_path = Path(str(paths["pftrace"]) + ".raw.jsonl")
    require(raw_path.is_file(), f"{mode} raw engine event artifact exists")
    require(paths["pftrace"].is_file() and paths["pftrace"].stat().st_size > 0,
            f"{mode} native Perfetto protobuf exists")
    require(paths["receipt"].is_file(), f"{mode} completion receipt exists")
    receipt = json.loads(paths["receipt"].read_text())
    require(receipt.get("status") == "complete", f"{mode} receipt is complete: {receipt}")
    require(Path(str(paths["receipt"]) + ".completion.json").is_file(),
            f"{mode} durable completion proof exists")
    bundle = paths["root"] / "normalized-bundle.json"
    normalized = subprocess.run(
        [sys.executable, str(ROOT / "scripts/tracing/tracing_normalize.py"), str(raw_path),
         "--output", str(bundle), "--format", "dxmt9-v1", "--run-id", run_id,
         "--require-complete"],
        cwd=ROOT,
        text=True,
        capture_output=True,
        timeout=30,
        check=False,
    )
    require(normalized.returncode == 0,
            f"{mode} raw production capture normalizes completely: "
            f"{normalized.stdout}\n{normalized.stderr}")
    consumed = subprocess.run(
        [sys.executable, str(ROOT / "scripts/tracing/tracing_consumer.py"),
         str(paths["pftrace"]), "--bundle", str(bundle), "--receipt",
         str(paths["root"] / "trace-processor-receipt.json")],
        cwd=ROOT,
        text=True,
        capture_output=True,
        timeout=60,
        check=False,
    )
    require(consumed.returncode == 0,
            f"{mode} native protobuf passes pinned Trace Processor: "
            f"{consumed.stdout}\n{consumed.stderr}")
    require((paths["root"] / "trace-processor-receipt.json").is_file(),
            f"{mode} pinned Trace Processor receipt exists")
    lines = [json.loads(line) for line in raw_path.read_text().splitlines() if line]
    require(lines and lines[0].get("schema") == "dxmt9.trace.raw.v1",
            f"{mode} raw event schema is recognized")
    return lines[0], receipt, lines[1:]


def check_pipeline(mode: str, header: dict, receipt: dict, events: list[dict]) -> None:
    by_category: dict[str, list[dict]] = {}
    for event in events:
        by_category.setdefault(event.get("category", ""), []).append(event)
    required = ("import", "replay", "queue", "encode", "wait", "submit", "completion")
    applicability = receipt.get("applicability", {})
    for category in required:
        require(by_category.get(category), f"{mode} production path emitted {category} events")
        state = applicability.get(category, {}).get("status")
        require(state == "observed", f"{mode} receipt marks {category} observed (got {state})")

    worker_begins = [event for event in by_category["wait"]
                     if event.get("event_type") == 44]
    worker_ends = [event for event in by_category["wait"]
                   if event.get("event_type") == 45]
    require(worker_begins and len(worker_begins) == len(worker_ends),
            f"{mode} capture records a real parked encode-worker wait")
    worker_ids = {event.get("scope_id") for event in worker_begins}
    require(all(value not in (None, "0") for value in worker_ids) and
            {event.get("scope_id") for event in worker_ends} == worker_ids,
            f"{mode} worker wait begin/end scopes are paired")

    relations = header.get("relations", [])
    relation_types = {relation.get("type") for relation in relations}
    for relation in ("publishes", "consumes"):
        require(relation in relation_types,
                f"{mode} raw trace has production {relation} relation: {relation_types}")
    require("encoded_in" in relation_types,
            f"{mode} raw trace binds queue encode work to its Metal submit")
    # Follow the same work through every edge; isolated event families are not
    # evidence that a production submission is connected end to end.
    frontier = {edge["source_event"] for edge in relations if edge["type"] == "publishes"}
    for kind in ("publishes", "consumes", "encoded_in"):
        frontier = {edge["target_event"] for edge in relations
                    if edge["type"] == kind and edge["source_event"] in frontier}
        require(frontier, f"{mode} connected production chain reaches {kind}")
    require(any(edge["type"] == "observed_complete" and edge["source_event"] in frontier
                for edge in relations),
            f"{mode} connected submission reaches its actual completion callback")
    if mode != "cpu-only":
        require(any(edge["type"] == "submitted_in" and edge["source_event"] in frontier
                    for edge in relations),
                f"{mode} connected submission reaches actual GPU execution timestamps")

    gpu_events = by_category.get("gpu", [])
    if mode == "cpu-only":
        require(not gpu_events, "CPU-only production capture has no GPU counter samples")
        return

    begins = [event for event in gpu_events if event.get("event_type") == 18]
    ends = [event for event in gpu_events if event.get("event_type") == 19]
    require(begins and len(begins) == len(ends),
            f"{mode} capture has paired real Metal command-buffer timestamps")
    cb_ids = {event.get("scope_id") for event in begins}
    require(all(value not in (None, "0") for value in cb_ids),
            f"{mode} GPU command-buffer IDs are nonzero")
    require({event.get("scope_id") for event in ends} == cb_ids,
            f"{mode} begin and end timestamps have matching command-buffer IDs")
    require(all(event.get("source_clock_id") not in (None, "0")
                for event in begins),
            f"{mode} GPU events retain source clock identity")
    require("submitted_in" in relation_types,
            f"{mode} submit and Metal command-buffer identity are joined")

    stage_begins = [event for event in gpu_events if event.get("event_type") == 22]
    stage_ends = [event for event in gpu_events if event.get("event_type") == 23]
    if mode == "command-buffer":
        require(not stage_begins and not stage_ends,
                "command-buffer timing does not install render-stage timestamp writes")
    else:
        require(stage_begins and len(stage_begins) == len(stage_ends),
                "encoder-stage request resolves paired Metal stage timestamps")
        stage_ids = [event.get("scope_id") for event in stage_begins]
        require(all(value not in (None, "0") for value in stage_ids),
                "encoder-stage identities are nonzero")
        require(len(stage_ids) == len(set(stage_ids)),
                "each encoder-stage interval has its own identity")
        require({event.get("scope_id") for event in stage_ends} == set(stage_ids),
                "encoder-stage begin and end timestamps share interval identities")
        require(all(event.get("source_clock_id") not in (None, "0") and
                    event.get("calibration_id") not in (None, "0")
                    for event in stage_begins),
                "encoder-stage intervals retain an explicit calibrated clock mapping")
        cb_windows = {event["owner_id"]: [int(event["timestamp_ns"]), 0] for event in begins}
        for event in ends:
            cb_windows[event["owner_id"]][1] = int(event["timestamp_ns"])
        for event in stage_begins + stage_ends:
            require(int(event.get("clock_frequency", "0")) > 0,
                    "encoder-stage records the device counter frequency")
            lower, upper = cb_windows[event["owner_id"]]
            timestamp = int(event["timestamp_ns"])
            error = int(event["uncertainty_ns"])
            require(lower - error <= timestamp <= upper + error,
                    "calibrated stage endpoint agrees with independent Metal CB host timing")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture_executable", type=Path)
    parser.add_argument(
        "--output-root", type=Path,
        help="retain all artifacts below this unique, non-existing directory",
    )
    args = parser.parse_args()
    binary = args.capture_executable.resolve()
    require(binary.is_file(), f"capture executable exists: {binary}")

    def run(root: Path) -> None:
        executable_bytes = binary.read_bytes()
        atomic_write_json(root / "build-provenance.json", {
            "executable": str(binary),
            "sha256": hashlib.sha256(executable_bytes).hexdigest(),
            "bytes": len(executable_bytes),
            "platform": platform.platform(),
            "machine": platform.machine(),
            "workload": "native provider shared-ring and contiguous DirectWire clear/readback",
        })
        for mode in ("cpu-only", "command-buffer", "encoder-stage"):
            header, receipt, events = read_capture(binary, root, mode)
            check_pipeline(mode, header, receipt, events)

    if args.output_root is None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-trace-production-") as temporary:
            run(Path(temporary))
    else:
        root = args.output_root.expanduser().resolve()
        require(not root.exists(), f"artifact output root must not already exist: {root}")
        root.mkdir(parents=True)
        run(root)
        print(f"retained production capture artifacts: {root}")
    print("production Metal DirectWire Perfetto captures: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
