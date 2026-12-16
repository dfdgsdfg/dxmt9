#!/usr/bin/env python3
"""Project a reviewed D3D9 GetData(FLUSH) retry loop into bounded query schedules."""
import argparse
from collections import Counter
from hashlib import file_digest
import json
from pathlib import Path
import random
import re
import struct

SCHEMA = "dxmt9.query.flush-retry.v1"
CAP = 20  # 24 middle actions minus Draw, Submit, Complete and the successful FLUSH.
HEADER = struct.Struct("<3Q")
EPISODE = struct.Struct("<30Q")


def sha(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def calibrate(probe, diag):
    """Read the CoP query-policy PE capture. The preallocated tail is unused."""
    checks = diag["checks"]
    low, high = diag["low"], diag["high_exclusive"]
    history, counts = {}, Counter()
    total = pending = clipped = calls = 0
    with probe.open("rb") as stream:
        header = stream.read(HEADER.size)
        if len(header) != HEADER.size:
            raise ValueError("truncated probe header")
        freq, pid, n = HEADER.unpack(header)
        if (not 0 < n <= 180000 or not freq or not pid or
                (freq, pid, n) != (checks["freq"], checks["pid"], checks["ends"])):
            raise ValueError("probe identity mismatch")
        for _ in range(n):
            data = stream.read(EPISODE.size)
            if len(data) != EPISODE.size:
                raise ValueError("truncated probe row")
            row = EPISODE.unpack(data)
            obj, gen, epoch, issue, kind, frame = row[:6]
            stalled, done, _, polls, flush = row[9:14]
            calls += polls
            if (kind not in (8, 9) or row[23] or polls != flush or bool(polls) != bool(done)
                    or bool(stalled) != (polls > 1) or polls != sum(row[14:18]) + bool(done)):
                raise ValueError("unsupported probe episode")
            if kind != 9:
                continue
            key = obj, gen, epoch
            previous, mask = history.get(key, (-1, 0))
            if issue <= previous:
                raise ValueError("unordered query issues")
            history[key] = issue, ((mask << 1) | bool(stalled)) & 3
            if not done or not low <= frame < high:
                continue
            total += 1
            pending += bool(stalled)
            # The harness trains a recent pending FLUSH before the scored END.
            if mask:
                counts[min(polls - 1, CAP)] += 1
                clipped += polls - 1 > CAP
    if calls != checks["all_polls"] or not counts:
        raise ValueError("poll total mismatch or empty eligible population")
    return dict(probe_sha256=sha(probe), issue_frames=[low, high], resolved=total,
                pending=pending, clipped=clipped, tag=diag["tag"]), counts


def validate(profile):
    def require(condition):
        if not condition:
            raise ValueError("invalid query workload profile")

    def digest(value):
        return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value)

    def integer(value):
        return type(value) is int and 0 <= value <= 180000

    require(isinstance(profile, dict) and set(profile) == {
        "schema", "module_sha256", "procedure", "evidence_id", "capture", "weights"})
    require(profile["schema"] == SCHEMA and digest(profile["module_sha256"]))
    require(isinstance(profile["procedure"], str) and
            re.fullmatch(r"(?:ram:)?0x[0-9a-fA-F]{1,16}", profile["procedure"]))
    require(isinstance(profile["evidence_id"], str) and
            re.fullmatch("ev_[0-9a-f]{64}", profile["evidence_id"]))
    weights = profile["weights"]
    require(isinstance(weights, list) and len(weights) == CAP + 1 and
            all(integer(n) for n in weights) and 0 < sum(weights) <= 180000)
    capture = profile["capture"]
    if capture is None:
        return
    require(isinstance(capture, dict) and set(capture) == {
        "probe_sha256", "issue_frames", "resolved", "pending", "clipped", "tag"})
    require(digest(capture["probe_sha256"]) and isinstance(capture["tag"], str)
            and re.fullmatch(r"[a-zA-Z0-9_.-]{1,100}", capture["tag"]))
    frames = capture["issue_frames"]
    require(isinstance(frames, list) and len(frames) == 2 and
            all(type(i) is int for i in frames) and 0 <= frames[0] < frames[1])
    require(all(integer(capture[k]) for k in ("resolved", "pending", "clipped")))
    require(capture["clipped"] <= weights[CAP] and sum(weights[1:]) <= capture["pending"]
            <= capture["resolved"] - weights[0])


def build(renderer, evidence, probe=None):
    module = sha(renderer)
    if (evidence["operation"] != "procedure_pseudo_code" or not evidence["normalized_result"]
            or evidence["subject"]["identity"]["sha256"] != module):
        raise ValueError("missing decompilation or renderer mismatch")
    capture, counts = None, Counter([0, 1, 2, CAP])
    if probe:
        diag = json.loads(probe.with_suffix(".diag.json").read_text())
        if diag["tag"] != probe.stem:
            raise ValueError("probe tag mismatch")
        capture, counts = calibrate(probe, diag)
    profile = dict(schema=SCHEMA, module_sha256=module, procedure=evidence["parameters"]["procedure"],
                   evidence_id=evidence["evidence_id"], capture=capture,
                   weights=[counts[i] for i in range(CAP + 1)])
    validate(profile)
    return profile


def schedules(profile, seed):
    """Cover each bucket once, then sample by weight. Keep mutations separate."""
    rng = random.Random(seed)
    weights = profile["weights"]
    buckets = [i for i, count in enumerate(weights) if count]
    index = 0
    while True:
        if index < len(buckets):
            pending = buckets[index]
        else:
            pending = rng.choices(range(len(weights)), weights=weights)[0]
        index += 1
        trace = ["Draw"] + ["Flush"] * pending + ["Submit", "Complete", "Flush"]
        yield trace
        # Perturb the cut or move one handoff across a poll, retaining the retry loop.
        variants = [["Decline"] + trace[1:], ["Record"] + trace[1:]]
        if pending:
            variants.extend([trace[:-4] + ["Submit", "Flush", "Complete", "Flush"],
                             trace[:-4] + ["Submit", "Complete", "Flush", "Flush"]])
        yield rng.choice(variants)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--renderer", type=Path, required=True)
    parser.add_argument("--reviewed-flush-loop", type=Path, required=True,
                        help="REA JSON for a manually confirmed GetData(4, FLUSH) retry loop")
    parser.add_argument("--probe", type=Path, help="CoP query-policy .pe with adjacent .diag.json")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    profile = build(args.renderer, json.loads(args.reviewed_flush_loop.read_text()), args.probe)
    with args.out.open("x") as stream:
        json.dump(profile, stream, indent=2)
        stream.write("\n")


if __name__ == "__main__":
    main()
