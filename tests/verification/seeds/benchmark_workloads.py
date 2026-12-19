"""Reviewed D3D9 operations with synthetic draw order, offsets and encoder cuts."""
from fractions import Fraction
import random
import re

import cop_workloads as cop
from query_monitor import Violation

# Catalogue entry, executable, digest and reviewed x86 procedure VAs.
SOURCES = {
    "sfiv": ("app-d3d9-sfiv-benchmark", "StreetFighterIV_Benchmark.exe",
             "91dbc67824e60c3435b66db6728a0992c9d5a0034713b694bba4685bb76ddbf6",
             {"draw_up": "0x00570dc0", "stream_zero": "0x00570e30"}),
    "3dmark05": ("app-d3d9-3dmark05", "3DMark05.exe",
                 "434fc2da885bc558247e6ff954a3c964e9477f975952f2bac10b1d6da929df04",
                 {"stream_source": "0x0042d860", "draw_indexed": "0x0042b290"}),
    "3dmark06": ("app-d3d9-3dmark06", "3DMark06.exe",
                 "a8270172b9356e5e4870658a54a2b06ef5545c4c771b0c456aa5d490b0f0a8a3",
                 {"render_target": "0x00432fa0", "depth_surface": "0x00432fe0",
                  "clear": "0x004330a0", "clear_masks": "0x0045d000"}),
}
ACTIONS = {
    "sfiv": ["UP", "Stream", "StreamOffset"],
    "3dmark05": ["Indexed", "IndexedOffset", "IndexedOther", "IndexedPair"],
    "3dmark06": ["Draw", "SwitchRT", "SwitchDS", "Color", "ColorDepth"],
}
ALPHABETS = {t: ops + [op + "+cut" for op in ops] for t, ops in ACTIONS.items()}
SEEDS = {
    "sfiv": [["Stream", "UP", "UP", "Stream"], ["Stream", "Stream+cut", "Stream", "StreamOffset"],
             ["Stream", "UP", "UP+cut", "Stream"]],
    "3dmark05": [["Indexed", "IndexedOffset", "IndexedOther", "IndexedPair"],
                 ["IndexedPair", "IndexedPair+cut", "IndexedPair", "IndexedOffset"]],
    "3dmark06": [["Color", "SwitchRT", "SwitchDS", "ColorDepth"],
                 ["Draw+cut", "ColorDepth+cut", "Color", "Draw"]],
}


def validate(target, profile):
    if (target not in SOURCES or not isinstance(profile, dict)
            or set(profile) != {"schema", "target", "module_sha256", "procedures", "patterns"}
            or profile["schema"] != "dxmt9.benchmark.static.v1" or profile["target"] != target
            or profile["module_sha256"] != SOURCES[target][2]):
        raise ValueError("invalid benchmark profile")
    roles = SOURCES[target][3]
    refs = profile["procedures"]
    if not isinstance(refs, dict) or refs.keys() != roles.keys():
        raise ValueError("missing benchmark procedures")
    for role, va in roles.items():
        ref = refs[role]
        if (not isinstance(ref, dict) or set(ref) != {"address", "evidence_id"}
                or ref["address"] != va or not isinstance(ref["evidence_id"], str)
                or not re.fullmatch("ev_[0-9a-f]{64}", ref["evidence_id"])):
            raise ValueError("invalid benchmark evidence")
    patterns = profile["patterns"]
    if (not isinstance(patterns, list) or not 1 <= len(patterns) <= 16
            or any(not isinstance(p, list) or not 4 <= len(p) <= 8
                   or any(op not in ACTIONS[target] for op in p) for p in patterns)
            or {op for p in patterns for op in p} != set(ACTIONS[target])):
        raise ValueError("invalid or incomplete benchmark patterns")


def schedules(target, profile, seed):
    rng = random.Random(seed)
    patterns = profile["patterns"]
    index = 0
    while True:
        pattern = patterns[index] if index < len(patterns) else rng.choice(patterns)
        index += 1
        yield pattern.copy()
        child = pattern.copy()
        # Cutting before the first binding would create an empty encoder.
        child[rng.randrange(int(target != "3dmark06"), len(child))] += "+cut"
        yield child


def bindings(run, trace, lane):
    # Each action declares all streams consumed by this draw. A UP draw
    # uses a new slice of one shared upload buffer and replaces slot zero.
    begin, end, draw = ([op] + [0] * 7 for op in (0, 1, 13))
    commands = [begin]
    shadow = {}
    passes = 1
    full = offsets = skips = upload = up_full = 0
    for i, action in enumerate(trace):
        op, _, boundary = action.partition("+")
        if i and boundary and lane == "scheduled":
            commands.extend([end, begin])
            shadow.clear()
            passes += 1
        if op == "UP":
            streams = [(0x8001, upload)]
            upload += 64
        else:
            streams = [(2 if op == "IndexedOther" else 1, 64 if op.endswith("Offset") else 0)]
            if op == "IndexedPair":
                streams.append((3, 0))
        for slot, (handle, offset) in enumerate(streams):
            commands.append([5 if op == "UP" else 4, slot, handle, offset, 0, 0, 0, 0])
            previous = shadow.get(slot)
            if previous == (handle, offset):
                skips += 1
            elif previous and previous[0] == handle:
                offsets += 1
            else:
                full += 1
                up_full += op == "UP"
            shadow[slot] = (handle, offset)
        if op != "UP":
            commands.append(draw)
    commands.append(end)
    row = run(commands)
    cop.check(row, dict(draws=len(trace), passes=passes, set_buffer_ops=full,
                        set_offset_ops=offsets, skip_ops=skips), "StreamBindingHistory")
    return dict(commands=commands, counters=row, full_binds=row["set_buffer_ops"], up_full_binds=up_full,
                binding_writes=row["set_buffer_ops"] + row["set_offset_ops"])


def measure(target, run, trace, metrics):
    if not 4 <= len(trace) <= 8 or any(op not in ALPHABETS[target] for op in trace):
        raise ValueError("invalid benchmark schedule")
    workload = cop.render_pass if target == "3dmark06" else bindings
    pair = {}
    for lane in ("eager", "scheduled"):
        try:
            pair[lane] = workload(run, trace, lane)
            if target == "3dmark06":
                clears = sum(op.removesuffix("+cut") == "ColorDepth" for op in trace)
                pair[lane]["lost_depth_discards"] = clears - pair[lane]["counters"]["depth"]
        except Violation as exc:
            exc.finding["lane"] = lane
            raise
    return pair, {m: Fraction(pair["scheduled"][m] - pair["eager"][m], len(trace)) for m in metrics}


def coverage(target, trace, pair):
    ops = [op.removesuffix("+cut") for op in trace]
    row = pair["scheduled"]["counters"]
    if target == "3dmark06":
        return dict(color="Color" in ops, color_depth="ColorDepth" in ops,
                    rt_switch="SwitchRT" in ops, ds_switch="SwitchDS" in ops, split=row["chunks"] > 1)
    hits = dict(offset=row["set_offset_ops"] > 0, reuse=row["skip_ops"] > 0, split=row["passes"] > 1)
    if target == "sfiv":
        hits["up_rebind"] = any(a == "UP" and b in ("Stream", "StreamOffset") for a, b in zip(ops, trace[1:]))
    else:
        hits.update(second_stream="IndexedPair" in ops, other_buffer="IndexedOther" in ops)
    return hits
