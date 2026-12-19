#!/usr/bin/env python3
"""Audit the normalized Ephyra registry without Rust or third-party modules."""
from __future__ import annotations

import argparse
from datetime import date
import hashlib
from pathlib import Path
import re
import sys
import tomllib

ENUMS = {
    "license_scope": {"external-not-vendored", "third-party-mit"},
    "status": {"planned", "active", "graduated", "retired"},
    "oracle_kind": {"differential-serial-fake-metal", "differential-ir-interpreter",
                    "invariant-tla-mirror",
                    "parser-memory-safety", "cost-budget-invariant"},
    "kind": {"correctness-counterexample", "budget-violation", "adversarial-perf"},
}


def audit(manifest: Path, root: Path) -> list[str]:
    errors: list[str] = []
    root = root.resolve()
    manifest = manifest.resolve()
    data = tomllib.loads(manifest.read_text(encoding="utf-8"))
    base = manifest.parent

    def require(condition: bool, message: str) -> None:
        if not condition:
            errors.append(message)

    def enum(row: dict, key: str) -> None:
        require(row.get(key) in ENUMS[key], f"invalid {key}: {row.get(key)!r}")

    def local_file(parent: Path, name: str) -> Path | None:
        candidate = (parent / name).resolve()
        if not candidate.is_relative_to(parent.resolve()):
            errors.append(f"path escapes root: {name}")
            return None
        return candidate

    upstream = data.get("upstream", {})
    enum(upstream, "license_scope")
    require(upstream.get("license") == "MIT", "upstream license must be MIT")
    require(bool(re.fullmatch(r"[0-9a-f]{40}", upstream.get("upstream_commit", ""))),
            "upstream_commit must be a full SHA")
    require(bool(upstream.get("upstream_url")), "missing upstream_url")
    if upstream.get("license_scope") == "third-party-mit":
        notice = local_file(root, upstream.get("notice_path", ""))
        require(notice is not None and notice.is_file(), "missing notice_path")
    targets = data.get("target", [])
    target_ids = [row.get("id") for row in targets]
    require(len(set(target_ids)) == len(target_ids), "duplicate target id")
    adapters = set()
    meson = (base / "meson.build").read_text()
    rust = (base / "src/lib.rs").read_text()
    for row in targets:
        enum(row, "status")
        enum(row, "oracle_kind")
        require(bool(row.get("exclusions")) and
                all(isinstance(x, str) and x.strip() for x in row["exclusions"]),
                f"empty exclusions: {row.get('id')}")
        for field in ("id", "abi_entry", "requirements", "tla_models"):
            require(bool(row.get(field)), f"missing target {field}")
        for model in row.get("tla_models", []):
            require(bool(re.fullmatch("[A-Za-z0-9_]+", model)) and
                    any((root / "formal/tla").rglob(model + ".tla")),
                    f"unknown TLA model: {model}")
        if row.get("status") in {"active", "graduated"}:
            stem = row.get("driver", "")
            if not re.fullmatch(r"[a-z0-9_]+", stem):
                errors.append(f"invalid driver: {stem}")
                continue
            require(stem not in adapters, f"duplicate driver: {stem}")
            adapters.add(stem)
            entry = re.escape(row.get("abi_entry", ""))
            for ext in ("cpp", "h"):
                path = base / f"{stem}_abi.{ext}"
                require(path.is_file() and bool(re.search(r"\b" + entry + r"\s*\(", path.read_text())),
                        f"missing ABI entry: {path}")
            require(bool(re.search(r"\bfn\s+" + entry + r"\s*\(", rust)), f"missing Rust ABI: {stem}")
            require(f"'{stem}_abi.cpp'" in meson, f"missing Meson adapter: {stem}")
    for directory, suffix in ((base, "_abi.cpp"), (base, "_abi.h"), (base / "src/bin", "_pbt.rs")):
        files = {p.name.removesuffix(suffix) for p in directory.glob("*" + suffix)}
        require(files == adapters, f"target parity mismatch for {suffix}: {sorted(files ^ adapters)}")
    campaigns = data.get("campaign", [])
    campaign_ids = [row.get("campaign_id") for row in campaigns]
    require(len(set(campaign_ids)) == len(campaign_ids), "duplicate campaign id")
    for row in campaigns:
        require(row.get("target_id") in target_ids, "unknown campaign target")
        enum(row, "oracle_kind")
        require(bool(row.get("campaign_id")), "missing campaign_id")
        for key in ("dxmt9_commit", "ephyra_commit"):
            require(bool(re.fullmatch("[0-9a-f]{40}", row.get(key, ""))), f"invalid {key}")
        try:
            stamp = row.get("oracle_date", "")
            require(date.fromisoformat(stamp).isoformat() == stamp, "invalid oracle_date")
        except (ValueError, TypeError):
            errors.append("invalid oracle_date")
        flags = row.get("build_flags")
        require(isinstance(flags, list) and bool(flags) and all(isinstance(f, str) and f for f in flags),
                "missing build_flags")
        for key in ("coverage_before", "coverage_after"):
            coverage = row.get(key)
            require(isinstance(coverage, dict) and bool(coverage)
                    and all(type(v) in (int, float) and 0 <= v < float("inf") for v in coverage.values()),
                    f"invalid {key}")
        members = [s for s in data.get("seed", []) if s.get("campaign_id") == row.get("campaign_id")]
        for key, expected in (
            ("counterexample_sha256", {s.get("sha256") for s in members if s.get("kind") != "adversarial-perf"}),
            ("graduated_regressions", {d for s in members for d in s.get("graduated_to", [])}),
        ):
            values = row.get(key)
            require(isinstance(values, list) and set(values) == expected, f"invalid campaign {key}")
    seeds = data.get("seed", [])
    names = [row.get("file", "") for row in seeds]
    disk = {p.relative_to(base).as_posix() for p in (base / "seeds").rglob("*")
            if p.is_file()}
    require(len(set(names)) == len(names), "duplicate seed file")
    require(set(names) == disk, f"seed parity mismatch: manifest={sorted(names)}, disk={sorted(disk)}")
    # Keep complete adjacent provenance blocks together: three unrelated comments
    # elsewhere in a file cannot jointly authenticate one graduation.
    block_re = re.compile(r"\[ephyra-provenance\]([^\[]*)")
    linked: set[tuple[str, str, str, str]] = set()
    perf_ids = set()
    for row in seeds:
        enum(row, "kind")
        require(row.get("target_id") in target_ids, "unknown seed target")
        require(row.get("campaign_id") in campaign_ids, "unknown seed campaign")
        campaign = next((c for c in campaigns if c.get("campaign_id") == row.get("campaign_id")), {})
        require(campaign.get("target_id") == row.get("target_id"), "seed/campaign target mismatch")
        require(type(row.get("perf_corpus")) is bool, "missing boolean perf_corpus")
        if row.get("perf_corpus"):
            require(row.get("kind") == "adversarial-perf", "invalid performance seed kind")
            for key in ("seed_id", "source", "workload_class"):
                require(isinstance(row.get(key), str) and bool(row[key].strip()), f"missing perf {key}")
            for key in ("record_count", "draw_count"):
                require(bool(re.fullmatch("[1-9][0-9]*", row.get(key, ""))), f"invalid perf {key}")
            require(row.get("seed_id") not in perf_ids, "duplicate performance seed id")
            perf_ids.add(row.get("seed_id"))
            require(any(d.startswith("benchmarks/") or d == "scripts/check/check_bench_seeds.py"
                        for d in row.get("graduated_to", [])),
                    "missing benchmark graduation")
        name = row.get("file", "")
        require(name.startswith("seeds/"), f"seed outside seeds/: {name}")
        path = local_file(base, name)
        if path is None or not path.is_file():
            errors.append(f"missing disk seed: {name}")
            continue
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        require(row.get("sha256") == digest, f"SHA-256 mismatch: {name}")
        for destination in row.get("graduated_to", []):
            dest = local_file(root, destination)
            if dest is None or not dest.is_file():
                errors.append(f"dangling graduated_to: {destination}")
                continue
            expected = (row.get("campaign_id", ""),
                        path.relative_to(root).as_posix(), row.get("sha256", ""))
            blocks = block_re.findall(dest.read_text(encoding="utf-8"))
            def matches(block: str) -> bool:
                return all(re.search(r"(?m)^\s*(?://|#|\*)?\s*" + key + r":\s*" +
                                     re.escape(value) + r"\s*$", block)
                           for key, value in zip(("campaign_id", "seed", "seed_sha256"), expected))
            require(any(matches(block) for block in blocks),
                    f"missing [ephyra-provenance] back-reference: {destination}")
            linked.add((destination, *expected))
    # Reverse audit: a graduated fixture may not silently outlive its manifest row.
    for directory in (root / "tests/native", root / "benchmarks", root / "tests/shader_runner",
                      root / "scripts/check"):
        if not directory.exists():
            continue
        for path in directory.rglob("*"):
            if not path.is_file() or path.suffix not in {".cpp", ".c", ".mm", ".hpp", ".h", ".rs", ".py", ".toml", ".shader_test"}:
                continue
            if path.resolve() == Path(__file__).resolve():
                continue
            for block in block_re.findall(path.read_text(encoding="utf-8")):
                fields = [re.search(r"(?m)^\s*(?://|#|\*)?\s*" + key + r":\s*(\S+)", block)
                          for key in ("campaign_id", "seed", "seed_sha256")]
                require(all(fields) and (path.relative_to(root).as_posix(),
                        *(m.group(1) for m in fields if m)) in linked,
                        f"unregistered [ephyra-provenance]: {path.relative_to(root)}")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--manifest", type=Path)
    args = parser.parse_args()
    manifest = args.manifest or args.root / "tests/verification/fuzz/MANIFEST.toml"
    try:
        errors = audit(manifest.resolve(), args.root.resolve())
    except (OSError, ValueError, TypeError, KeyError) as exc:
        errors = [str(exc)]
    if errors:
        for error in errors:
            print(f"ephyra manifest: {error}", file=sys.stderr)
        return 1
    print("Ephyra manifest audit passed (targets, campaigns, seeds and graduation links)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
