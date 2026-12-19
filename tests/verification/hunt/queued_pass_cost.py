"""Replay attachment histories through the production encoder and symbolic Metal sink."""
from hashlib import sha256
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
for _p in (ROOT / "tests/verification/generators", ROOT / "tests/verification/hunt"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import benchmark_workloads as benchmarks
import cop_workloads as cop
DEFAULT = ROOT / "build/tests/native/metal/dxmt9-cross-chunk-render-graph-prop-spec"
MODELS = ("QueuedPassContinuation", "CrossChunkRenderGraph")
ACTIONS = {"Draw": "D", "Back": "B", "Offscreen": "O", "Rect": "R", "Color": "C",
           "ColorDepth": "Z", "SwitchRT": "T", "SwitchDS": "S"}
LANES = ("whole", "closed", "queued", "carry", "late", "middle", "blind_carry")
FIELDS = ("passes", "color_stores", "depth_stores", "stencil_stores")
TARGETS = {"pass": cop.ALPHABETS["pass"], "3dmark06": benchmarks.ALPHABETS["3dmark06"]}


def encode(target, trace):
    if (target not in TARGETS or not 1 <= len(trace) <= 8
            or any(op not in TARGETS[target] for op in trace)):
        raise ValueError("invalid queued attachment history")
    actions = "".join(ACTIONS[op.removesuffix("+cut")] for op in trace)
    mask = sum(1 << i for i, op in enumerate(trace) if op.endswith("+cut"))
    return f"{actions} {mask}\n"


def check_budget(lanes, case, trace):
    """Count physical boundaries and dead prior writes in the two bounded grammars."""
    # Implicit initial draw to RT0/DS0. Each following action ends in a
    # draw. A clear can kill a previous write only on the same attachment.
    rt = ds = 0
    colors, depths = {rt}, {ds}
    passes = 1
    cuts = extra = middle = 0
    dead_color = dead_depth = dead_stencil = 0
    for action in trace:
        op = action.removesuffix("+cut")
        if op == "Back":
            rt = 0
        elif op == "Offscreen":
            rt = 1
        elif op == "SwitchRT":
            rt ^= 1
        elif op == "SwitchDS":
            ds ^= 1
        dead_color += rt in colors and op in ("Offscreen", "Color", "ColorDepth")
        dead_depth += ds in depths and op in ("Back", "Offscreen", "ColorDepth")
        dead_stencil += ds in depths and op in ("Back", "Offscreen")
        colors.add(rt)
        depths.add(ds)
        # A switch or a clear already starts a pass. Only a cut before
        # a compatible draw can add a pass to this stream.
        passes += op != "Draw"
        if action.endswith("+cut"):
            cuts += 1
            extra += op == "Draw"
            middle += cuts == 2 and op == "Draw"

    for lane, counts in lanes.items():
        cost = passes
        if lane in ("queued", "closed", "late"):
            cost += extra
        elif lane == "middle":
            cost += middle
        budget = (cost, cost - dead_color, cost - dead_depth, cost - dead_stencil)
        # Without a queued suffix, retaining a store is legal if the next
        # overwrite is still invisible. Pass counts are always exact.
        blind = cuts and lane in ("closed", "blind_carry")
        for key, target in zip(FIELDS, budget):
            value = counts[key]
            if value < target or (value > target and (key == "passes" or not blind)):
                raise ValueError(f"{lane} {key} cost drift at case {case}: "
                                 f"{trace} measured={value} budget={target}")


def decode(line, case, trace):
    values = list(map(int, line.split()))
    if len(values) != len(LANES) * len(FIELDS):
        raise ValueError(f"missing encoder cost at case {case}")
    it = iter(values)
    lanes = {lane: {field: next(it) for field in FIELDS} for lane in LANES}
    for lane, counts in lanes.items():
        passes = counts["passes"]
        if (not 1 <= passes <= len(trace) + 1
                or not all(0 <= count <= passes for count in counts.values())):
            raise ValueError(f"invalid {lane} counts at case {case}")
    check_budget(lanes, case, trace)
    return lanes


def measure(binary, target, inputs):
    """Replay every retained input. Preserve raw counts and report the first failing case."""
    if not inputs:
        raise ValueError("empty queued attachment campaign")
    program = Path(binary).resolve()
    payload = "".join(encode(target, row["trace"]) for row in inputs)
    result = subprocess.run([program, "--queued-cost"], text=True, input=payload,
                            capture_output=True, timeout=120)
    lines = result.stdout.splitlines()
    if result.returncode or len(lines) != len(inputs):
        index = len(lines)
        trace = inputs[index]["trace"] if index < len(inputs) else None
        raise ValueError(f"queued encoder failure at case {index}: {trace} {result.stderr[-1000:]}")
    rows = [decode(line, i, row["trace"]) for i, (row, line) in enumerate(zip(inputs, lines))]
    totals = {lane: {key: sum(row[lane][key] for row in rows) for key in FIELDS}
              for lane in LANES}
    models = {
        name + ext: sha256(
            next((ROOT / "formal/tla").rglob(name + ext)).read_bytes()
        ).hexdigest()
        for name in MODELS for ext in (".tla", ".cfg")
    }
    return dict(schema="dxmt9.queued-cost.v1", models=models, rows=rows, totals=totals,
                input_sha256=sha256(payload.encode()).hexdigest())


def record(binary, report):
    try:
        path = Path(binary).resolve()
        report["queued_encoder_sha256"] = sha256(path.read_bytes()).hexdigest()
        report["queued_cost"] = measure(path, report["target"], report["inputs"])
    except Exception:
        report["status"] = "incomplete"
        raise
    totals = report["queued_cost"]["totals"]
    print("queued encoder", report["target"], len(report["inputs"]), "inputs",
          "forced", totals["queued"], "carry", totals["carry"])


def replay(binary, report):
    # The report cannot choose an executable. A rebuilt binary may have a
    # different digest and must reproduce every per-case observation.
    digest = report.get("queued_encoder_sha256")
    if ("queued_cost" not in report or not isinstance(digest, str) or len(digest) != 64
            or any(c not in "0123456789abcdef" for c in digest)):
        raise ValueError("incomplete queued encoder evidence")
    if measure(binary, report["target"], report["inputs"]) != report["queued_cost"]:
        raise ValueError("queued encoder replay mismatch")
