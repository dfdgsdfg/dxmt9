"""Native bounded histories for the temporal search runner. All costs are counts."""
import ctypes as ct
from fractions import Fraction

import benchmark_workloads as benchmarks
import cop_workloads
from query_monitor import DRAIN, METRICS, PREFIX, Violation, measure_query, native_schedule

# Counters are in the order of each existing C result, followed by two u32 diagnostics.
ADAPTERS = {
    "query": "query_lifecycle",
    "queue": "queue_mipmap_tracing",
    "resource": "resource_lifetime_reclaim",
    "present": "present_wsi_tokens",
    "buffer": "buffer_rename_ring",
    "stream": "buffer_rename_ring",
    "pass": "pass_store_elision",
    "sfiv": "direct_binding_shadow",
    "3dmark05": "direct_binding_shadow",
    "3dmark06": "pass_store_elision",
    "d3d8": "d3d8_shim",
}
LAYOUT = {
    "queue": (4, "steps chunks mutations encoded retired rejected mipmap tracing leaked"),
    "resource": (4, "steps marks reclaims hits misses evictions init allocations"),
    "buffer": (6, "steps nooverwrite discards coalesced seals active reused fresh draws allocations"),
    "pass": (8, "steps chunks passes draws depth stencil partial_kept boundary_kept allocations"),
    "shadow": (8, "steps passes draws set_buffer_ops set_offset_ops skip_ops allocations"),
    "d3d8": (6, "steps decl_valid decl_rejected shader_valid shader_rejected dcl_synthesized "
                "format_checked wrap_hits wrap_misses wrap_evictions sb_transitions const_replays "
                "allocations"),
}
OBJECTIVES = {
    "query": METRICS, "queue": ("enqueue_distance",), "resource": ("reclaim_distance",),
    "present": ("outstanding",), "buffer": ("fresh_backings",),
    "stream": ("fresh_backings", "hazard_seals"), "pass": ("passes", "kept_depth_stencil"),
    "sfiv": ("full_binds", "binding_writes", "up_full_binds"),
    "3dmark05": ("full_binds", "binding_writes"),
    "3dmark06": ("passes", "kept_depth_stencil", "lost_depth_discards"),
    "d3d8": ("wrapper_churn",),
}


class ShadowCommand(ct.Structure):
    _fields_ = [("op", ct.c_uint32), ("slot", ct.c_uint32), ("handle", ct.c_uint64),
                ("offset", ct.c_uint64)] + [(name, ct.c_uint32) for name in "abcd"]


def adapter(lib, target):
    if target == "query":
        return native_schedule(lib)
    if target == "present":
        call = lib.dxmt9_ephyra_present_boundary
        call.argtypes, call.restype = [ct.c_uint64, ct.c_uint32], ct.c_uint64
        return call
    layout = {"stream": "buffer", "sfiv": "shadow", "3dmark05": "shadow", "3dmark06": "pass"}.get(target, target)
    width, names = LAYOUT[layout]

    class Result(ct.Structure):
        _fields_ = [(name, ct.c_uint64) for name in names.split()] + [
            ("error", ct.c_uint32), ("failed_step", ct.c_uint32)]

    command = ShadowCommand if layout == "shadow" else ct.c_uint32 * width
    call = getattr(lib, "dxmt9_ephyra_" + ADAPTERS[target])
    call.argtypes, call.restype = [ct.POINTER(command), ct.c_size_t], Result

    def run(commands):
        if not commands or any(len(c) != width for c in commands):
            raise ValueError("bad native commands")
        result = call((command * len(commands))(*(command(*c) for c in commands)), len(commands))
        row = {name: getattr(result, name) for name, _ in Result._fields_}
        if result.error == 1 or (not result.error and result.steps != len(commands)):
            raise ValueError(f"{target} harness rejected input: {row}")
        if result.error or row.get("allocations") or row.get("leaked"):
            raise Violation(f"{target}/native-{result.error}", result.failed_step, row, "clean drain")
        return row
    return run


def require(row, expected, step, prop):
    if any(row[k] != v for k, v in expected.items()):
        raise Violation(prop, step, row, expected)


def queue(run, holds):
    # At most eight chunks for a 16-entry queue. Encode each batch in FIFO order,
    # then submit all completions before admitting the next batch.
    commands, waiting, distance = [], [], 0
    for index, hold in enumerate(holds):
        waiting.append(len(commands))
        commands.append([0, 0, 128, 2])
        if hold and index + 1 < len(holds):
            continue
        for admitted in waiting:
            distance += len(commands) - admitted - 1
            commands.append([2, 0, 0, 0])
        commands.extend([[3, 0, 0, 0]] * len(waiting))
        waiting.clear()
    row = run(commands)
    n = len(holds)
    require(row, dict(chunks=n, encoded=n, retired=n, rejected=0), len(commands), "QueueDrain")
    return dict(commands=commands, counters=row, enqueue_distance=distance)


def resource(run, holds):
    # All records are marked and destroyed before a single completion advance.
    # Slot zero is the tracked record. Reorder identical reclaim probes around it.
    commands = []
    for slot in range(len(holds) + 1):
        commands.extend([[0, slot, 0, 3], [1, slot, 0, 0], [2, slot, 0, 1], [4, slot, 0, 0]])
    require(run(commands), dict(reclaims=0), len(commands), "ReclaimRespectsWatermark")
    commands.append([3, 0, 15, 0])
    before = [i + 1 for i, hold in enumerate(holds) if hold]
    after = [i + 1 for i, hold in enumerate(holds) if not hold]
    commands.extend([4, slot, 0, 0] for slot in before + [0] + after)
    row = run(commands)
    require(row, dict(marks=len(holds) + 1, reclaims=len(holds) + 1), len(commands), "ResourceDrain")
    return dict(commands=commands, counters=row, reclaim_distance=len(before))


def present(boundary, holds):
    # Controlled completion opportunities at a constant latency limit.
    completed, area, events = 0, 0, []
    for ordinal, hold in enumerate(holds, 1):
        target = boundary(ordinal, 3)
        if target != max(0, ordinal - 3):
            raise Violation("PresentOrdinalCorrespondence", ordinal - 1, target, max(0, ordinal - 3))
        completed = max(completed, target)
        if not hold:
            completed = ordinal
        area += ordinal - completed
        events.append(dict(ordinal=ordinal, target=target, retired=completed))
    events.append(dict(retired=len(holds)))
    return dict(events=events, outstanding=area)


def buffer(run, holds):
    commands = []
    for i, hold in enumerate(holds):
        commands.extend([[1, 0, 0, 4, 1 + i, 0], [2, 0, 0, 4, 0, 0], [3, 0, 0, 0, 0, 0]])
        if not hold:
            commands.append([4, 0, 0, 0, 32, 0])
    commands.append([4, 0, 0, 0, 32, 0])
    row = run(commands)
    require(row, dict(draws=len(holds), discards=len(holds)), len(commands), "DrawsObserveCommittedBytes")
    return dict(commands=commands, counters=row, fresh_backings=row["fresh"])


def d3d8(run, holds):
    commands = [[6, 0, 0, 2, 0, 0], [7, 1, 0, 2, 0, 0], [3, 0, 0, 0, 0, 0]]
    for hold in holds:
        if not hold:
            # Steady wrapper cache hit + release keeping base ref alive.
            commands.extend([[3, 0, 0, 0, 0, 0], [5, 0, 0, 0, 0, 0]])
        else:
            # Premature wrapper drop + re-acquire + FVF/VS churn replaying const patches.
            commands.extend([[5, 0, 0, 0, 0, 0], [3, 0, 0, 0, 0, 0],
                             [7, 0, 0, 0, 0, 0], [7, 1, 0, 2, 0, 0]])
    commands.extend([[5, 0, 0, 0, 0, 0], [6, 0, 1, 0, 0, 0]])
    row = run(commands)
    misses = 1 + sum(holds)
    require(row, dict(wrap_misses=misses, wrap_evictions=misses, const_replays=2 * misses),
            len(commands), "D3d8WrapperChurn")
    return dict(commands=commands, counters=row,
                wrapper_churn=row["wrap_misses"] + row["const_replays"])


def measure(target, run, trace):
    if target in benchmarks.ALPHABETS:
        return benchmarks.measure(target, run, trace, OBJECTIVES[target])
    if target in cop_workloads.ALPHABETS:
        return cop_workloads.measure(target, run, trace, OBJECTIVES[target])
    if target == "query":
        pair = measure_query(run, PREFIX + trace + DRAIN)
        return pair, {m: Fraction(pair["grouped"][m]) for m in METRICS}
    if not 4 <= len(trace) <= 8 or any(op not in ("Hold", "Release") for op in trace):
        raise ValueError("invalid service schedule")
    workload = {"queue": queue, "resource": resource, "buffer": buffer,
                "present": present, "d3d8": d3d8}[target]
    pair = {"eager": workload(run, [False] * len(trace)),
            "scheduled": workload(run, [op == "Hold" for op in trace])}
    metric, = OBJECTIVES[target]
    score = Fraction(pair["scheduled"][metric] - pair["eager"][metric], len(trace))
    return pair, {metric: score}
