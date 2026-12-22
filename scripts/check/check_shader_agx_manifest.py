#!/usr/bin/env python3
"""Audit the shader AGX verification manifest and fixture parity without GPU tools."""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tomllib

ENUMS = {
    "license_scope": {"third-party-bsd3-dev-only"},
    "kind": {"control-msl", "dxmt9-translated", "dxmt9-ffp", "dxmt9-translated-air", "dxmt9-ffp-air"},
    "status": {"active", "planned", "retired"},
    "pixel_format": {"rgba8unorm", "rgba16float"},
}

EXPECT_KEYS = {
    "expect_max_todo_ops",
    "expect_max_vs_stack_ops",
    "expect_min_vs_stack_ops",
    "expect_max_fs_stack_ops",
    "expect_min_fs_stack_ops",
    "expect_max_fs_sample_mask_ops",
    "expect_min_fs_sample_mask_ops",
    "expect_max_fs_zs_emit_ops",
    "expect_min_fs_fp16_ops",
    "expect_min_vs_sin_ops",
    "expect_min_vs_sat_ops",
    "expect_min_fs_sat_ops",
    "expect_min_vs_prolog_ustores",
    "expect_min_fs_prolog_ustores",
    "expect_max_vs_uniform_halves",
    "expect_max_fs_uniform_halves",
    "expect_max_vs_half_regs",
    "expect_max_fs_half_regs",
}


def audit(manifest: Path, root: Path, emitter: Path | None = None) -> list[str]:
    errors: list[str] = []
    root = root.resolve()
    manifest = manifest.resolve()
    if not manifest.is_file():
        return [f"missing manifest: {manifest}"]

    try:
        data = tomllib.loads(manifest.read_text(encoding="utf-8"))
    except tomllib.TOMLDecodeError as exc:
        return [f"invalid TOML in {manifest}: {exc}"]

    base = manifest.parent

    def require(condition: bool, message: str) -> None:
        if not condition:
            errors.append(message)

    def enum(row: dict, key: str) -> None:
        require(row.get(key) in ENUMS[key], f"invalid {key}: {row.get(key)!r}")

    def local_file(parent: Path, rel_path: str) -> Path | None:
        if not rel_path:
            return None
        candidate = (parent / rel_path).resolve()
        if not candidate.is_relative_to(parent.resolve()):
            errors.append(f"path escapes root: {rel_path}")
            return None
        return candidate

    upstream = data.get("upstream", {})
    enum(upstream, "license_scope")
    require(upstream.get("license") == "BSD-3-Clause", "upstream license must be BSD-3-Clause")
    commit = upstream.get("upstream_commit", "")
    require(bool(re.fullmatch(r"[0-9a-f]{40}", commit)), "upstream_commit must be a full SHA")
    require(bool(upstream.get("upstream_url")), "missing upstream_url")
    for key in ("notice_path", "pin_doc", "pin_script"):
        rel = upstream.get(key, "")
        target = local_file(root, rel)
        require(target is not None and target.is_file(), f"missing {key}: {rel!r}")
        if key == "pin_doc" and target is not None and target.is_file() and commit:
            require(commit in target.read_text(encoding="utf-8"),
                    f"pin_doc missing upstream_commit {commit}")

    policy = data.get("policy", {})
    require(policy.get("schema_version") == "dxmt9.agx_audit_manifest.v1",
            "invalid policy.schema_version")
    require(policy.get("receipt_schema_version") == "dxmt9.agx_audit_receipt.v1",
            "invalid policy.receipt_schema_version")
    require(bool(policy.get("target_gpu_family")), "missing policy.target_gpu_family")
    require(bool(policy.get("exclusions")) and
            all(isinstance(x, str) and x.strip() for x in policy["exclusions"]),
            "empty policy.exclusions")

    cases = data.get("case", [])
    require(len(cases) > 0, "manifest has no [[case]] entries")
    case_ids = [row.get("id") for row in cases]
    require(all(isinstance(cid, str) and cid.strip() for cid in case_ids), "empty case id")
    require(len(set(case_ids)) == len(case_ids), "duplicate case id")

    control_files: list[str] = []
    live_case_ids: set[str] = set()
    has_negative_control = False
    has_live_case = False

    for row in cases:
        cid = row.get("id", "<unknown>")
        enum(row, "kind")
        enum(row, "status")
        enum(row, "pixel_format")
        require(bool(row.get("requirements")) and
                all(isinstance(x, str) and x.strip() for x in row["requirements"]),
                f"empty requirements: {cid}")
        require(bool(row.get("exclusions")) and
                all(isinstance(x, str) and x.strip() for x in row["exclusions"]),
                f"empty exclusions: {cid}")

        present_expects = [k for k in row if k.startswith("expect_")]
        require(bool(present_expects), f"missing expect_* bounds: {cid}")
        for key in present_expects:
            require(key in EXPECT_KEYS, f"unknown expectation key {key} in {cid}")
            require(isinstance(row[key], int) and not isinstance(row[key], bool) and row[key] >= 0,
                    f"non-integer expectation {key} in {cid}")

        kind = row.get("kind")
        if kind == "control-msl":
            rel = row.get("file", "")
            require(rel.startswith("fixtures/") and rel.endswith(".metal"),
                    f"control-msl file outside fixtures/*.metal: {rel!r}")
            control_files.append(rel)
            path = local_file(base, rel)
            if path is None or not path.is_file():
                errors.append(f"missing control fixture: {rel}")
            else:
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                require(row.get("sha256") == digest, f"SHA-256 mismatch: {rel}")
            if row.get("status") == "active" and row.get("expect_min_vs_stack_ops", 0) >= 1:
                has_negative_control = True
        elif kind in {"dxmt9-translated", "dxmt9-ffp", "dxmt9-translated-air", "dxmt9-ffp-air"}:
            require("file" not in row, f"live case must not set file: {cid}")
            if row.get("status") == "active":
                has_live_case = True
                if isinstance(cid, str):
                    live_case_ids.add(cid)

    require(len(set(control_files)) == len(control_files), "duplicate control fixture file")
    fixtures_dir = base / "fixtures"
    disk_fixtures = (
        {p.relative_to(base).as_posix() for p in fixtures_dir.rglob("*") if p.is_file()}
        if fixtures_dir.exists() else set()
    )
    require(set(control_files) == disk_fixtures,
            f"fixture parity mismatch: manifest={sorted(control_files)}, disk={sorted(disk_fixtures)}")
    require(has_negative_control, "manifest must retain at least one active negative spill control")
    require(has_live_case, "manifest must include at least one active live dxmt9 case")

    if emitter is not None:
        proc = subprocess.run([str(emitter), "--list"], capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            errors.append(f"emitter --list failed ({proc.returncode}): {proc.stderr.strip()}")
        else:
            emitted_ids = {line.strip() for line in proc.stdout.splitlines() if line.strip()}
            require(emitted_ids == live_case_ids,
                    f"emitter case parity mismatch: manifest={sorted(live_case_ids)}, emitter={sorted(emitted_ids)}")

    return errors


def main() -> int:
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path,
                        default=root / "tests/native/shader/agx/MANIFEST.toml")
    parser.add_argument("--root", type=Path, default=root)
    parser.add_argument("--emitter", type=Path, default=None)
    args = parser.parse_args()
    errors = audit(args.manifest, args.root, args.emitter)
    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1
    data = tomllib.loads(args.manifest.read_text(encoding="utf-8"))
    print(f"shader agx manifest ok: {len(data.get('case', []))} cases")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
