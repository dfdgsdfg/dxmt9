#!/usr/bin/env python3
"""Audit portable CoP profiles, optionally checking the archived local evidence."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import tomllib

import cop_workloads as cop
import query_profile as query

ROOT = Path(__file__).resolve().parents[2]
ASSETS = Path("agents/skills/workload-hunt/assets")
MANIFEST = "PROVENANCE.json"
FILES = {"query": "cop-day.json", "stream": "cop-stream.json", "pass": "cop-pass.json"}
MODULE = "xrRender_R2.dll"
APP = "app-d3d9-stkcop-bench"
RUN = "cop-query-policy-20261215-1946"
BASE = 0x10000000
SCHEMA = "dxmt9.workload-provenance.v1"
ROLES = {"query": {"flush_retry": "0x10024bb0"}, **cop.PROCEDURES}
METHODS = {
    "query": "reviewed-flush-loop+recent-stall-histogram",
    "stream": "reviewed-lock-branches+synthetic-sizes-and-retirement",
    "pass": "reviewed-bind-clear-branches+synthetic-order-and-cuts",
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def load(data):
    def unique(pairs):
        obj = dict(pairs)
        require(len(pairs) == len(obj), "duplicate provenance or profile key")
        return obj
    return json.loads(data, object_pairs_hook=unique)


def fingerprint(value):
    require(isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value), "invalid evidence digest")
    return value


def profiles(assets):
    result = {}
    for target, name in FILES.items():
        path = assets / name
        require(not path.is_symlink(), "profile must be a regular file")
        data = load(path.read_bytes())
        if target == "query":
            query.validate(data)
            require(data["capture"] and data["capture"]["tag"] == "00-probe", "wrong query capture")
        else:
            cop.validate(target, data)
        require(data["module_sha256"] == cop.R2_SHA256, "renderer mismatch")
        result[target] = data
    return result


def manifest(assets, records, diag_hash):
    """Reconstruct only the approved fields. Never merge a provider object into the manifest."""
    rows = {}
    for target, profile in profiles(assets).items():
        sources = {}
        for role, va in ROLES[target].items():
            ref = profile if target == "query" else profile["procedures"][role]
            address = ref["procedure"] if target == "query" else ref["address"]
            require(address.removeprefix("ram:") == va, "wrong procedure address")
            record = records[role]
            sources[role] = dict(va=va, rva=hex(int(va, 16) - BASE), evidence_id=ref["evidence_id"],
                                 archive_sha256=fingerprint(record["archive_sha256"]),
                                 analysis_profile_sha256=fingerprint(record["analysis_profile_sha256"]),
                                 checkpoint=target == "stream")
        generator = "query_profile.py" if target == "query" else "cop_workloads.py"
        row = dict(file=FILES[target], sha256=query.sha(assets / FILES[target]),
                   generator="scripts/run_suites/" + generator,
                   generator_sha256=query.sha(Path(__file__).with_name(generator)),
                   method=METHODS[target], procedures=sources)
        if target == "query":
            capture = profile["capture"]
            row["calibration"] = dict(run=RUN, probe=capture["tag"] + ".pe",
                                      probe_sha256=capture["probe_sha256"], diag_sha256=fingerprint(diag_hash),
                                      issue_frames=capture["issue_frames"], pending_cap=query.CAP,
                                      renderer_hash_attested_by_probe=False)
        rows[target] = row
    return dict(schema=SCHEMA, app=APP, license_scope="external-not-vendored",
                module=dict(name=MODULE, sha256=cop.R2_SHA256, format="PE32", architecture="x86",
                            image_base=hex(BASE)),
                analysis=dict(rea="7.1.0", provider="ghidra", version="12.2", preset="ghidra-default",
                              operation="procedure_pseudo_code", evidence_format=2,
                              address_space="static-va", reproducibility="reviewed-behavior"),
                profiles=rows)


def audit(assets):
    path = assets / MANIFEST
    require(not path.is_symlink(), "manifest must be a regular file")
    data = load(path.read_bytes())
    rows = data["profiles"]
    records = {role: rows[t]["procedures"][role] for t in ROLES for role in ROLES[t]}
    expected = manifest(assets, records, rows["query"]["calibration"]["diag_sha256"])
    require(json.dumps(data, sort_keys=True) == json.dumps(expected, sort_keys=True),
            "unexpected provenance fields or workload drift")
    for key in ("archive_sha256", "evidence_id"):
        require(len({r[key] for r in records.values()}) == len(records), "duplicate evidence")
    return data


def load_profile(path, target, report):
    """Only the registered assets get a reference to the reviewed manifest."""
    assets = ROOT / ASSETS
    raw = path.read_bytes()
    profile = load(raw)
    require(profile is not None, "empty workload profile")
    if path.resolve().parent == assets.resolve():
        require(path.resolve().name == FILES.get(target), "wrong bundled workload profile")
        row = audit(assets)["profiles"][target]
        require(sha256(raw).hexdigest() == row["sha256"], "profile changed during audit")
        report["workload_provenance"] = dict(manifest=str(ASSETS / MANIFEST),
                                             manifest_sha256=query.sha(assets / MANIFEST),
                                             file=row["file"], file_sha256=row["sha256"], method=row["method"])
    return profile


def local_manifest(root):
    """Bind the five reviewed REA records by ID. Archive hashes identify this capture only."""
    assets = root / ASSETS
    inputs = profiles(assets)
    catalog = tomllib.loads((root / "experiments/CATALOGUE.toml").read_text())
    app, = [a for a in catalog["app"] if a["name"] == APP]
    renderer = (root / app["binary"]).with_name(MODULE)
    require(app["license_scope"] == "external-not-vendored" and query.sha(renderer) == cop.R2_SHA256,
            "unrecognized local renderer")
    output = root / "experiments/output"
    probe = output / RUN / "00-probe.pe"
    wanted = {inputs["query"]["evidence_id"]: ("query", "flush_retry")}
    for target in cop.PROCEDURES:
        for role, ref in inputs[target]["procedures"].items():
            wanted[ref["evidence_id"]] = (target, role)
    records = {}
    for path in sorted((output / "rea").rglob("*.decompile.json")):
        raw = path.read_bytes()
        try:
            ev = json.loads(raw)
        except ValueError:
            continue  # unrelated incomplete export
        if not isinstance(ev, dict) or ev.get("evidence_id") not in wanted:
            continue
        target, role = wanted[ev["evidence_id"]]
        identity = ev["subject"]["identity"]
        params = ev["analysis_profile"]["parameters"]
        require(identity["sha256"] == cop.R2_SHA256 and identity["architecture"] == "x86"
                and identity["format"] == "pe" and ev["subject"]["name"] == MODULE
                and ev["operation"] == "procedure_pseudo_code" and ev["evidence_format"] == 2
                and ev["normalized_result"] and ev["provider"]["id"] == "ghidra"
                and ev["provider"]["version"] == "12.2" and params["producer"]["rea_version"] == "7.1.0"
                and params["analyzer_preset"] == "ghidra-default"
                and ("owned_checkpoint" in params) == (target == "stream")
                and ev["parameters"]["procedure"].removeprefix("ram:") == ROLES[target][role],
                f"local evidence mismatch for {role}")
        record = dict(archive_sha256=sha256(raw).hexdigest(),
                      analysis_profile_sha256=ev["analysis_profile"]["digest"])
        require(records.setdefault(role, record) == record, f"ambiguous archive for {role}")
        if target == "query":
            require(query.build(renderer, ev, probe) == inputs[target], "query calibration mismatch")
    require(len(records) == sum(map(len, ROLES.values())), "missing archived REA evidence")
    return manifest(assets, records, query.sha(probe.with_suffix(".diag.json")))


def check_index(root):
    """Catch forced additions in the Git index, including files deleted from the worktree."""
    paths = subprocess.check_output(["git", "ls-files", "-z"], cwd=root).decode().split("\0")
    allowed = {str(ASSETS / name) for name in [MANIFEST, *FILES.values()]}
    for path in paths:
        if path == "experiments/output/.gitkeep":
            continue
        lower = path.lower()
        raw = (lower.startswith(("experiments/output/", "experiments/apps_3rd/", "tests/ephyra/out/"))
               or lower.endswith((".decompile.json", ".instructions.json", ".rea-snapshot.json",
                                  ".disasm", ".pe", ".gpr", ".dll", ".exe"))
               or ".rep/" in lower or "ghidra-checkpoint/" in lower)
        require(not raw and (not path.startswith(str(ASSETS) + "/") or path in allowed),
                f"unapproved tracked artifact: {path}")
    result = subprocess.run(["git", "grep", "--cached", "-IlE",
                             r'"(normalized_result|raw_result|caller_input_path)"[[:space:]]*:',
                             "--", "*.json", "*.jsonl", "*.txt", "*.md"], cwd=root, capture_output=True, text=True)
    require(result.returncode == 1, "check staged REA exports: " + (result.stdout or result.stderr).strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify-local", action="store_true", help="also verify original private inputs")
    mode.add_argument("--candidate", action="store_true", help="print allowlisted metadata from local evidence")
    parser.add_argument("--check-index", action="store_true", help="reject tracked raw analysis artifacts")
    args = parser.parse_args()
    try:
        if args.check_index:
            check_index(ROOT)
        if args.candidate:
            print(json.dumps(local_manifest(ROOT), indent=2))
            return
        data = audit(ROOT / ASSETS)
        if args.verify_local:
            require(data == local_manifest(ROOT), "archived evidence changed, review before accepting")
    except (KeyError, ValueError, TypeError, OSError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
    print("CoP workload provenance passed" + (" with local archives" if args.verify_local else ""))


if __name__ == "__main__":
    main()
