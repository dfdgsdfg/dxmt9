#!/usr/bin/env python3
"""Audit portable D3D9 profiles, optionally checking the archived local evidence."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import sys
import tomllib

ROOT = Path(__file__).resolve().parents[3]
for _p in (ROOT / "tests/verification/generators", ROOT / "tests/verification/hunt"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import benchmark_workloads as benchmarks
import cop_workloads as cop
import query_profile as query

ASSETS = Path("tests/verification/generators/profiles")
MANIFEST = "PROVENANCE.json"
BENCHMARKS = "BENCHMARKS.json"
COP_FILES = {"query": "cop-day.json", "stream": "cop-stream.json", "pass": "cop-pass.json"}
FILES = {**COP_FILES, **{t: t + ".json" for t in benchmarks.SOURCES}}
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
    "sfiv": "reviewed-up-and-stream-zero+synthetic-slices-order-and-cuts",
    "3dmark05": "reviewed-stream-and-indexed-draw+synthetic-bindings-order-and-cuts",
    "3dmark06": "reviewed-attachment-and-clear-masks+synthetic-order-and-cuts",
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
    for target, name in COP_FILES.items():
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
                   generator="tests/verification/generators/" + generator,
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


def benchmark_profiles(assets):
    inputs = {}
    for target in benchmarks.SOURCES:
        path = assets / FILES[target]
        require(not path.is_symlink(), "profile must be a regular file")
        inputs[target] = load(path.read_bytes())
        benchmarks.validate(target, inputs[target])
    return inputs


def benchmark_manifest(assets, records):
    rows = {}
    for target, profile in benchmark_profiles(assets).items():
        app, module, digest, roles = benchmarks.SOURCES[target]
        sources = {}
        for role, va in roles.items():
            record = records[target, role]
            source = dict(va=va, rva=hex(int(va, 16) - 0x400000),
                          evidence_id=profile["procedures"][role]["evidence_id"],
                          archive_sha256=fingerprint(record["archive_sha256"]),
                          analysis_profile_sha256=fingerprint(record["analysis_profile_sha256"]),
                          operation="procedure_pseudo_code", checkpoint=True)
            if role == "stream_source":
                source.update(operation="read_bytes", length=36)
            sources[role] = source
        rows[target] = dict(app=app, module=dict(name=module, sha256=digest, format="PE32",
                                                architecture="x86", image_base="0x400000"),
                            file=FILES[target], sha256=query.sha(assets / FILES[target]),
                            method=METHODS[target], procedures=sources)
    generators = {f"tests/verification/generators/{name}": query.sha(Path(__file__).with_name(name))
                  for name in ("benchmark_workloads.py", "cop_workloads.py")}
    return dict(schema="dxmt9.benchmark-provenance.v1", license_scope="external-not-vendored",
                analysis=dict(rea="7.1.0", provider="ghidra", version="12.2", preset="ghidra-default",
                              evidence_format=2, address_space="static-va", reproducibility="reviewed-behavior"),
                generators=generators, profiles=rows)


def audit_benchmarks(assets):
    path = assets / BENCHMARKS
    require(not path.is_symlink(), "manifest must be a regular file")
    data = load(path.read_bytes())
    records = {(t, role): data["profiles"][t]["procedures"][role]
               for t, (_, _, _, roles) in benchmarks.SOURCES.items() for role in roles}
    expected = benchmark_manifest(assets, records)
    require(json.dumps(data, sort_keys=True) == json.dumps(expected, sort_keys=True),
            "unexpected benchmark provenance fields or workload drift")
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
        name, check = (BENCHMARKS, audit_benchmarks) if target in benchmarks.SOURCES else (MANIFEST, audit)
        row = check(assets)["profiles"][target]
        require(sha256(raw).hexdigest() == row["sha256"], "profile changed during audit")
        report["workload_provenance"] = dict(manifest=str(ASSETS / name),
                                             manifest_sha256=query.sha(assets / name),
                                             file=row["file"], file_sha256=row["sha256"], method=row["method"])
    return profile


def archives(output, wanted):
    for path in sorted((output / "rea").rglob("*.json")):
        if not path.name.endswith((".decompile.json", ".instructions.json")):
            continue
        raw = path.read_bytes()
        try:
            ev = json.loads(raw)
        except ValueError:
            continue  # unrelated incomplete export
        if isinstance(ev, dict) and ev.get("evidence_id") in wanted:
            yield wanted[ev["evidence_id"]], ev, sha256(raw).hexdigest()


def local_benchmarks(root):
    assets = root / ASSETS
    inputs = benchmark_profiles(assets)
    catalog = tomllib.loads((root / "experiments/CATALOGUE.toml").read_text())
    wanted = {}
    for target, (name, module, digest, roles) in benchmarks.SOURCES.items():
        app, = [a for a in catalog["app"] if a["name"] == name]
        binary = root / app["binary"]
        require(app["license_scope"] == "external-not-vendored" and binary.name == module
                and query.sha(binary) == digest, f"unrecognized local executable for {target}")
        for role in roles:
            wanted[inputs[target]["procedures"][role]["evidence_id"]] = (target, role)
    records = {}
    for (target, role), ev, archive_hash in archives(root / "experiments/output", wanted):
        _, module, digest, roles = benchmarks.SOURCES[target]
        identity = ev["subject"]["identity"]
        params = ev["analysis_profile"]["parameters"]
        result = ev["normalized_result"]
        if role == "stream_source":
            valid = (ev["operation"] == "read_bytes" and ev["parameters"]["length"] == 36
                     and ev["parameters"]["address"] == "ram:" + roles[role]
                     and result["complete"] and result["returned_bytes"] == 36
                     and int(result["address"], 16) == int(roles[role], 16)
                     and len(bytes.fromhex(result["bytes_hex"])) == 36)
        else:
            valid = (ev["operation"] == "procedure_pseudo_code" and result
                     and ev["parameters"]["procedure"] == "ram:" + roles[role])
        require(valid and identity["sha256"] == digest and identity["architecture"] == "x86"
                and identity["format"] == "pe" and ev["subject"]["name"] == module
                and ev["evidence_format"] == 2 and ev["provider"]["id"] == "ghidra"
                and ev["provider"]["version"] == "12.2" and params["producer"]["rea_version"] == "7.1.0"
                and params["analyzer_preset"] == "ghidra-default" and "owned_checkpoint" in params,
                f"local evidence mismatch for {target}/{role}")
        record = dict(archive_sha256=archive_hash, analysis_profile_sha256=ev["analysis_profile"]["digest"])
        require(records.setdefault((target, role), record) == record, f"ambiguous archive for {role}")
    require(len(records) == sum(len(s[3]) for s in benchmarks.SOURCES.values()), "missing benchmark evidence")
    return benchmark_manifest(assets, records)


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
    for (target, role), ev, archive_hash in archives(output, wanted):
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
        record = dict(archive_sha256=archive_hash,
                      analysis_profile_sha256=ev["analysis_profile"]["digest"])
        require(records.setdefault(role, record) == record, f"ambiguous archive for {role}")
        if target == "query":
            require(query.build(renderer, ev, probe) == inputs[target], "query calibration mismatch")
    require(len(records) == sum(map(len, ROLES.values())), "missing archived REA evidence")
    return manifest(assets, records, query.sha(probe.with_suffix(".diag.json")))


def check_index(root):
    """Catch forced additions in the Git index, including files deleted from the worktree."""
    paths = subprocess.check_output(["git", "ls-files", "-z"], cwd=root).decode().split("\0")
    allowed = {str(ASSETS / name) for name in [MANIFEST, BENCHMARKS, *FILES.values()]}
    for path in paths:
        if path == "experiments/output/.gitkeep":
            continue
        lower = path.lower()
        raw = (lower.startswith(("experiments/output/", "experiments/apps_3rd/", "tests/ephyra/out/",
                                 "tests/verification/fuzz/out/"))
               or lower.endswith((".decompile.json", ".instructions.json", ".rea-snapshot.json",
                                  ".disasm", ".pe", ".gpr", ".gzf", ".dll", ".exe"))
               or ".rep/" in lower or "ghidra-checkpoint/" in lower)
        require(not raw and (not path.startswith(str(ASSETS) + "/") or path in allowed),
                f"unapproved tracked artifact: {path}")
    result = subprocess.run(["git", "grep", "--cached", "-IlE",
                             r'"(normalized_result|raw_result|caller_input_path|bytes_hex)"[[:space:]]*:',
                             "--", "*.json", "*.jsonl", "*.txt", "*.md"], cwd=root, capture_output=True, text=True)
    require(result.returncode == 1, "check staged REA exports: " + (result.stdout or result.stderr).strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify-local", action="store_true", help="also verify original private inputs")
    mode.add_argument("--candidate", action="store_true", help="print allowlisted metadata from local evidence")
    parser.add_argument("--benchmarks", action="store_true", help="select SFIV and 3DMark for --candidate")
    parser.add_argument("--check-index", action="store_true", help="reject tracked raw analysis artifacts")
    args = parser.parse_args()
    if args.benchmarks and not args.candidate:
        parser.error("--benchmarks requires --candidate")
    try:
        if args.check_index:
            check_index(ROOT)
        if args.candidate:
            print(json.dumps(local_benchmarks(ROOT) if args.benchmarks else local_manifest(ROOT), indent=2))
            return
        data = audit(ROOT / ASSETS)
        titles = audit_benchmarks(ROOT / ASSETS)
        if args.verify_local:
            require(data == local_manifest(ROOT), "archived evidence changed, review before accepting")
            require(titles == local_benchmarks(ROOT), "archived benchmark evidence changed, review before accepting")
    except (KeyError, ValueError, TypeError, OSError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
    print("CoP, SFIV and 3DMark workload provenance passed" + (" with local archives" if args.verify_local else ""))


if __name__ == "__main__":
    main()
