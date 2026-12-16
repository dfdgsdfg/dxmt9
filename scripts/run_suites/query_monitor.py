"""Finite PeQuerySubmissionHints projection, native observations and TLC controls."""
import ctypes as ct
from hashlib import sha256
from pathlib import Path
import re

MODEL = "PeQuerySubmissionHints"
TLA = Path(__file__).resolve().parents[2] / "specs/verification/tla"
ACTIONS = ("End BeginOther EndOther Draw Decline Record Flush Poll Submit Complete Read Close "
           "Reset RejectHint Stutter AcceptHint").split()
FIELDS = "epoch issue published requested covered submitted complete observed attempts requests flushes pending polled".split()
CONTROLS = {
    "CoverageSound": ("suppress-flush", "SuppressFlush", 1),
    "NoEarlyResult": ("early-result", "EarlyResult", 2),
    "FlushProgress": ("lost-progress", "SuppressFlush", 1),
    "CutAfterEnd": ("split-inside", "SplitInside", 4),
}
# One previously stalled query, reissued, followed by a controllable handoff.
PREFIX = ["End", "Flush", "End"]
DRAIN = ["Flush", "Submit", "Complete", "Read"]
MIDDLE = ["BeginOther", "EndOther", "Draw", "Decline", "Record", "Flush",
          "Poll", "Submit", "Complete", "Read", "Close"]
METRICS = ("publication_distance", "pending_polls", "observation_distance", "repeat_requests")


class Violation(Exception):
    def __init__(self, name, step, actual, expected):
        self.finding = dict(property=name, step=step, actual=actual, expected=expected)
        super().__init__(f"{name} at action {step}")


def native_schedule(lib):
    call = lib.dxmt9_ephyra_query_schedule
    word = ct.c_uint32
    call.argtypes = [ct.POINTER(word), ct.c_size_t, word, word, ct.POINTER(word), ct.c_size_t]
    call.restype = ct.c_int

    def run(actions, grouped=True, control=0):
        if not 1 <= len(actions) <= 64:
            raise ValueError("invalid query length")
        commands = (word * len(actions))(*(ACTIONS.index(a) for a in actions))
        output = (word * (len(actions) * len(FIELDS)))()
        if call(commands, len(actions), grouped, control, output, len(output)):
            raise ValueError("rejected query schedule")
        return [dict(zip(FIELDS, output[i:i + len(FIELDS)])) for i in range(0, len(output), len(FIELDS))]
    return run


def reference(actions, grouped):
    """Ordered END history and writer boundaries, independent of the PE bitmask and budget."""
    epoch, serial = 1, 0
    stalls = []
    armed = inside = spent = False
    row = dict.fromkeys(FIELDS, 0)
    row["epoch"] = epoch
    for op in actions:
        if op in ("End", "RejectHint", "AcceptHint", "Reset"):
            if op == "Reset":
                epoch += 1
                stalls.clear()
                armed = False
                issue = 0
            else:
                serial += 1
                issue = serial
                if grouped and op == "End" and not spent and any(stalls[-2:]):
                    armed = True
                stalls.append(False)
            inside = False
            row = dict.fromkeys(FIELDS, 0)
            row.update(epoch=epoch, issue=issue)
            if op == "AcceptHint":
                row.update(published=1, requested=1, covered=1, requests=1)
        elif op == "Close":
            armed = False
            row["published"] = int(bool(row["issue"]))
        elif op in ("BeginOther", "EndOther"):
            inside = op == "BeginOther"
        elif op in ("Draw", "Decline") and armed and not inside:
            armed, spent = False, True
            row["published"] = 1
            row["attempts"] += 1
            if op == "Draw":
                row["requested"] = 1
                row["requests"] += 1
        elif op in ("Flush", "Poll", "Read") and row["issue"] and not row["observed"]:
            if row["complete"]:
                row["observed"] = 1
            elif op != "Read":
                row["pending"] += 1
                if op == "Flush":
                    stalls[-1] = True
                    row["polled"] = 1
                    if not row["covered"]:
                        armed = False
                        row.update(published=1, requested=1, covered=1, flushes=1)
                        row["requests"] += 1
        elif op == "Submit" and row["requested"]:
            row["submitted"] = 1
        elif op == "Complete" and row["submitted"]:
            row["complete"] = 1
        yield row.copy()


def monitor(actions, events, grouped, *, progress_only=False):
    """A truncated prefix is inconclusive. A fair disabled stutter is a liveness witness."""
    if not actions or len(events) != len(actions):
        raise ValueError("incomplete event stream")
    cancelled = 0
    previous = None
    for step, (op, row, expected) in enumerate(zip(actions, events, reference(actions, grouped))):
        if previous and previous["polled"] and not previous["observed"] and (
                previous["issue"], previous["epoch"]) != (row["issue"], row["epoch"]):
            cancelled += 1
        if op == "Stutter" and row == previous and row["polled"] and not row["requested"] and not (
                row["submitted"] or row["complete"] or row["observed"]):
            raise Violation("FlushProgress", step, row, expected)
        if row["observed"] and not row["complete"]:
            raise Violation("NoEarlyResult", step, row, expected)
        if not progress_only:
            if row["covered"] and not row["requested"]:
                raise Violation("CoverageSound", step, row, expected)
            if row["attempts"] != expected["attempts"]:
                raise Violation("CutAfterEnd", step, row, expected)
            if row["covered"] != expected["covered"]:
                raise Violation("IndividualFlushCoverage", step, row, expected)
            if row != expected:
                raise Violation("QueryTransition", step, row, expected)
        previous = row
    return dict(cancelled=cancelled, outstanding=int(bool(previous["polled"] and not previous["observed"])))


def measure_query(run, actions):
    if (actions[:3] != PREFIX or actions[-4:] != DRAIN or not 8 <= len(actions) <= 31
            or any(a not in MIDDLE for a in actions[3:-4])):
        raise ValueError("invalid paired query grammar")
    lanes = {}
    for grouped, lane in ((False, "off"), (True, "grouped")):
        events = run(actions, grouped)
        try:
            outcome = monitor(actions, events, grouped)
        except Violation as exc:
            exc.finding["lane"] = lane
            raise
        if outcome["outstanding"] or not events[-1]["observed"]:
            raise ValueError("incomplete query drain")
        # Only the reissued END is scored. Training and the old obligation are excluded.
        target = events[2:]
        first = lambda key: next(i for i, event in enumerate(target) if event[key])
        records = sum(op in ("Record", "BeginOther", "EndOther", "Draw", "Decline")
                      for op in actions[3:2 + first("published")])
        # Repeated scheduler opportunities after completion do not add work.
        lag = sum(op in ("Record", "BeginOther", "EndOther", "Draw", "Decline")
                  for op in actions[3 + first("complete"):2 + first("observed")])
        lanes[lane] = dict(events=events, **outcome, publication_distance=records,
                           pending_polls=target[-1]["pending"],
                           observation_distance=lag,
                           repeat_requests=max(0, target[-1]["requests"] - 1))
    return lanes


def check_control(run, actions, prop, control):
    monitor(actions, run(actions), True)
    try:
        monitor(actions, run(actions, True, control), True, progress_only=prop == "FlushProgress")
    except Violation as exc:
        if exc.finding["property"] == prop and exc.finding["step"] == len(actions) - 1:
            return exc.finding
        raise
    raise ValueError(f"missed control {prop}")


def project_tlc(text, prop):
    """Project the supported TLC Issue/Poll counterexample fragment. Reject ambiguous steps."""
    if prop not in CONTROLS:
        raise ValueError("unmapped property")
    error = (f"Temporal property {prop} was violated" if prop == "FlushProgress"
             else f"Invariant {prop} is violated")
    if f"Error: {error}." not in text:
        raise ValueError("wrong TLC verdict")
    blocks = re.split(r"(?m)^State (\d+): ", text)
    actions, states = [], []
    for i in range(1, len(blocks), 2):
        block = blocks[i + 1]
        if int(blocks[i]) != (i + 1) // 2:
            raise ValueError("missing TLC state")
        if block.startswith("Stuttering"):
            if i + 2 != len(blocks) or prop != "FlushProgress":
                raise ValueError("unexpected stutter")
            actions.append("Stutter")
            continue
        def field(key, pattern):
            match = re.search(r"\b" + key + r" \|-> " + pattern, block)
            if not match:
                raise ValueError(f"missing TLC {key}")
            return match[1]
        phase = field("phase", r'"(\w+)"')
        covered, polled, ready = (field(k, "(TRUE|FALSE)") == "TRUE" for k in ("covered", "polled", "gpuReady"))
        state = (phase, covered, polled, ready)
        if not states:
            if state != ("Idle", False, False, False):
                raise ValueError("bad initial state")
        elif prop == "CutAfterEnd" and "inside |-> TRUE" in block:
            actions.append("BeginOther")
        elif prop == "CutAfterEnd" and "badCut |-> TRUE" in block:
            actions.append("Draw" if phase == "Requested" else "Decline")
        elif prop == "FlushProgress" and state == ("Requested", True, False, False):
            # TLC can take a successful immediate Issue before the rejected
            # reissue. No FLUSH was made on this intermediate issue.
            actions.append("AcceptHint")
        elif phase == "Open" and not polled and not ready:
            actions.append("RejectHint" if covered else "End")
        elif polled and not ready and phase in ("Open", "Requested") and not states[-1][2]:
            actions.append("Flush")
        elif prop == "NoEarlyResult" and phase == "Success" and not ready and states[-1][1]:
            actions.append("Poll")
        else:
            raise ValueError(f"unsupported TLC transition {state}")
        states.append(state)
    if not actions or (prop == "FlushProgress" and actions[-1] != "Stutter"):
        raise ValueError("incomplete TLC witness")
    return actions, states


def import_tlc(directory, run):
    """Check the exact model/config snapshot before translating named mutant traces."""
    result = {}
    for prop, (suffix, mutation, control) in CONTROLS.items():
        cfg = f"{MODEL}.{suffix}.counterexample.cfg"
        for name in (MODEL + ".tla", cfg):
            if (directory / name).read_bytes() != (TLA / name).read_bytes():
                raise ValueError(f"model/config drift: {name}")
        log = (directory / (cfg + ".log")).read_text()
        actions, states = project_tlc(log, prop)
        actual = run(actions, True, control)
        for state, event in zip(states[1:], actual):
            phase = "Success" if event["observed"] else "Requested" if event["requested"] else "Open"
            if (phase, event["covered"], event["polled"], event["complete"]) != state:
                raise ValueError("TLC/native projection mismatch")
        finding = check_control(run, actions, prop, control)
        result[prop] = dict(actions=actions, mutation=mutation, finding=finding, config=cfg,
                            log_sha256=sha256(log.encode()).hexdigest(), version=log.splitlines()[0])
    return result
