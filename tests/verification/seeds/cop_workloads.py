"""Bounded CoP R2 lock and attachment histories for the native Ephyra adapters."""
from fractions import Fraction
import random
import re

from query_monitor import Violation

# Each unit stands for one element in a scaled 16-byte backing. VB uses
# a four-byte surrogate stride. The IB uses 16-bit indices.
LOCKS = [kind + str(n) for kind in ("VB", "IB") for n in (1, 2, 3, 4)]
PHASES = ["Draw", "SwitchRT", "SwitchDS", "Back", "Offscreen", "Rect"]
ALPHABETS = {
    "stream": LOCKS + [op + "+retire" for op in LOCKS],
    "pass": PHASES + [op + "+cut" for op in PHASES],
}
SEEDS = {
    "stream": [["IB1+retire"] * 4, ["VB1", "VB2", "IB4", "IB4", "VB4", "IB4"],
               ["IB4", "IB4+retire", "IB4", "IB4", "IB4"]],
    "pass": [["Draw"] * 4, ["Draw+cut", "Back+cut", "Offscreen", "Rect"],
             ["SwitchRT", "Draw", "SwitchDS", "Back"]],
}
PROCEDURES = {
    "stream": {"vertex_lock": "0x100783f0", "index_lock": "0x100786b0"},
    "pass": {"bind": "0x10058ac0", "clear": "0x10071830"},
}
R2_SHA256 = "6e1914e047075409b727bf9fd3087ae6cb2404ac85fb8cfd2e797550ef3cc776"


def validate(target, profile):
    if (target not in PROCEDURES or not isinstance(profile, dict)
            or set(profile) != {"schema", "module_sha256", "target", "procedures", "patterns"}
            or profile["schema"] != "dxmt9.cop.r2.static.v1" or profile["target"] != target
            or profile["module_sha256"] != R2_SHA256):
        raise ValueError("invalid CoP R2 profile")
    procedures = profile["procedures"]
    if not isinstance(procedures, dict) or procedures.keys() != PROCEDURES[target].keys():
        raise ValueError("missing R2 procedures")
    for name, address in PROCEDURES[target].items():
        row = procedures[name]
        if (not isinstance(row, dict) or set(row) != {"address", "evidence_id"}
                or row["address"] != address or not isinstance(row["evidence_id"], str)
                or not re.fullmatch("ev_[0-9a-f]{64}", row["evidence_id"])):
            raise ValueError("invalid R2 evidence")
    patterns = profile["patterns"]
    allowed = LOCKS if target == "stream" else ["Back", "Offscreen", "Draw"]
    if (not isinstance(patterns, list) or not 1 <= len(patterns) <= 16
            or any(not isinstance(p, list) or not 4 <= len(p) <= 8
                   or any(op not in allowed for op in p) for p in patterns)):
        raise ValueError("invalid R2 pattern")
    ops = {op for pattern in patterns for op in pattern}
    if target == "stream":
        if not all(any(op.startswith(kind) for op in ops) for kind in ("VB", "IB")):
            raise ValueError("missing R2 stream")
    elif not {"Back", "Offscreen"} <= ops:
        raise ValueError("missing R2 clear branch")


def schedules(target, profile, seed):
    rng = random.Random(seed)
    patterns = profile["patterns"]
    index = 0
    while True:
        pattern = patterns[index] if index < len(patterns) else rng.choice(patterns)
        index += 1
        yield pattern.copy()
        child = pattern.copy()
        if target == "stream":
            child[rng.randrange(len(child) - 1)] += "+retire"
        else:
            child[rng.randrange(len(child))] += "+cut"
        yield child


def check(row, expected, name):
    observed = {k: row[k] for k in expected}
    if observed != expected:
        raise Violation(name, row["steps"] - 1, observed, expected)


def stream(run, trace, lane):
    # A common drain releases all earlier commits. In the scheduled lane,
    # a DISCARD can force the adapter to seal outstanding draws on its own.
    commands = []
    cursor = [0, 0]
    discards = 0
    # A full retirement makes every version idle. Between retirements, each
    # DISCARD after the first draw requires a distinct backing for that buffer.
    busy = [0, 0]
    capacity = [1, 1]
    fresh = reused = 0
    pending = set()
    seals = 0
    for i, action in enumerate(trace):
        op, _, retire = action.partition("+")
        buf = int(op.startswith("IB"))
        stride = 2 if buf else 4
        size = int(op[2]) * stride
        start = cursor[buf] + (0 if buf else stride)
        discard = start + size >= 16
        if discard:
            start = 0
            discards += 1
            if busy[buf]:
                if busy[buf] == capacity[buf]:
                    fresh += 1
                    capacity[buf] += 1
                else:
                    reused += 1
                busy[buf] += 1
            if buf in pending:
                seals += 1
                pending.clear()
        busy[buf] = max(1, busy[buf])
        cursor[buf] = start + size
        commands.extend([[int(discard), buf, start, size, i + 1, 0], [2, buf, start, size, 0, 0]])
        pending.add(buf)
        if lane == "eager" or retire:
            commands.extend([[3, 0, 0, 0, 0, 0], [4, 0, 0, 0, 32, 0]])
            pending.clear()
            busy = [0, 0]
    commands.extend([[3, 0, 0, 0, 0, 0], [4, 0, 0, 0, 32, 0]])
    row = run(commands)
    check(row, dict(draws=len(trace), discards=discards, nooverwrite=len(trace) - discards,
                    seals=seals), "StreamLockHistory")
    check(row, dict(active=discards - reused - fresh, reused=reused, fresh=fresh),
          "StreamBackingLifetime")
    return dict(commands=commands, counters=row, fresh_backings=row["fresh"], hazard_seals=row["seals"])


def render_pass(run, trace, lane):
    # Start with live depth. The same draw and clear work runs with and
    # without the scheduled chunk boundaries. Only the RT0 slot is modeled.
    rt, ds = 0, 1
    draw = [1, 0, 0, 0, 0, 0, 0, 0]
    commit = [7, 0, 0, 0, 0, 0, 0, 0]
    commands = [[0, ds, 0, 0, 0, 0, 0, rt], draw]
    passes = chunks = 1
    depth = stencil = 0
    masks = {"Back": 6, "Offscreen": 7, "Rect": 6, "Color": 1, "ColorDepth": 3}
    for i, action in enumerate(trace):
        op, _, boundary = action.partition("+")
        cut = bool(boundary) and lane == "scheduled"
        if cut:
            commands.append(commit)
            chunks += 1
        if op == "SwitchRT":
            rt ^= 1
        elif op == "SwitchDS":
            ds = 3 - ds
        elif op in ("Back", "Offscreen"):
            rt = int(op == "Offscreen")
        if op != "Draw":
            commands.append([0, ds, 0, 0, 0, 0, 0, rt])
        if op in masks:
            flags = masks[op]
            commands.append([2, ds, flags, int(op == "Rect"), 0, 1, i + 1, 0])
            if not cut and op != "Rect":
                depth += bool(flags & 2)
                stencil += bool(flags & 4)
        passes += int(cut or op != "Draw")
        commands.append(draw)
    commands.append(commit)
    row = run(commands)
    check(row, dict(draws=1 + len(trace), chunks=chunks, passes=passes,
                    depth=depth, stencil=stencil), "AttachmentHistory")
    return dict(commands=commands, counters=row, passes=row["passes"],
                kept_depth_stencil=2 * row["passes"] - row["depth"] - row["stencil"])


def measure(target, run, trace, metrics):
    if not 4 <= len(trace) <= 8 or any(op not in ALPHABETS[target] for op in trace):
        raise ValueError("invalid R2 schedule")
    workload = stream if target == "stream" else render_pass
    pair = {}
    for lane in ("eager", "scheduled"):
        try:
            pair[lane] = workload(run, trace, lane)
        except Violation as exc:
            exc.finding["lane"] = lane
            raise
    return pair, {m: Fraction(pair["scheduled"][m] - pair["eager"][m], len(trace)) for m in metrics}
