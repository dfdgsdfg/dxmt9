#!/usr/bin/env python3
"""Thin cross-layer verification orchestrator CLI (R-VERIF-41.6).

Delegates to layer-owned runners without duplicating logic:
  - formal/prove.py
  - formal/generator/generate.py
  - Meson (`tests/`)
  - tests/verification/hunt/hunt_*.py
  - scripts/run_suites/run_d3d9_conformance.py
  - scripts/run_apps/run_experiment.py
"""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import sys

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts.verify.binding_audit import audit as audit_bindings
from scripts.verify.impact import compute_impact, git_changed_files
from scripts.verify.matrix import build_matrix, render_markdown


def _run_py(script: str, args: list[str]) -> int:
    cmd = ["bash", str(REPO_ROOT / "scripts/run_python.sh"), str(REPO_ROOT / script), *args]
    return subprocess.run(cmd, cwd=REPO_ROOT).returncode


def _run_cmd(cmd: list[str]) -> int:
    return subprocess.run(cmd, cwd=REPO_ROOT).returncode


def cmd_plan(args: argparse.Namespace) -> int:
    files = args.files if args.files else (git_changed_files(REPO_ROOT) if args.changed else [])
    plan = compute_impact(files, REPO_ROOT)
    if args.json:
        print(json.dumps(plan, indent=2))
    else:
        print(f"changed_files: {len(plan['changed_files'])}")
        print(f"impacted_domains: {', '.join(plan['impacted_domains']) or '(none)'}")
        print(f"lean_suites: {', '.join(plan['lean_suites']) or '(none)'}")
        print(f"tla_domains: {', '.join(plan['tla_domains']) or '(none)'}")
        print(f"generate: lean={plan['need_generate_lean']} tla={plan['need_generate_tla']}")
        print(f"verification_tests: {', '.join(plan['verification_tests']) or '(none)'}")
        print(f"gpu_oracles: {', '.join(plan['gpu_oracles']) or '(none)'}")
    return 0


def cmd_prove(args: argparse.Namespace) -> int:
    fwd: list[str] = []
    if args.lean is not None:
        fwd.extend(["--lean", args.lean])
    if args.tla:
        fwd.append("--tla")
    if args.tlaps:
        fwd.append("--tlaps")
    if args.domain:
        fwd.extend(["--domain", args.domain])
    if args.model:
        fwd.extend(["--model", args.model])
    if args.inventory_only:
        fwd.append("--inventory-only")
    if args.strict:
        fwd.append("--strict")
    return _run_py("formal/prove.py", fwd)


def cmd_generate(args: argparse.Namespace) -> int:
    fwd: list[str] = ["--write" if args.write else "--check"]
    if args.constants:
        fwd.append("--constants")
    elif args.lean:
        fwd.append("--lean")
    elif args.tla:
        fwd.append("--tla")
    else:
        fwd.append("--all")
    if args.strict:
        fwd.append("--strict")
    return _run_py("formal/generator/generate.py", fwd)


def cmd_bind(args: argparse.Namespace) -> int:
    rc = _run_cmd(["meson", "test", "-C", args.build_dir, "--suite", "verification", "--print-errorlogs"])
    if rc != 0:
        return rc
    return _run_cmd(["meson", "test", "-C", args.build_dir, "dxmt9-ephyra-manifest-check", "dxmt9-formal-manifest-audit", "--print-errorlogs"])


def cmd_hunt(args: argparse.Namespace) -> int:
    if args.kind == "direct-wire":
        return _run_py("tests/verification/hunt/hunt_ephyra.py", args.extra)
    return _run_py("tests/verification/hunt/hunt_temporal.py", args.extra)


def cmd_test(args: argparse.Namespace) -> int:
    if args.tier == "unit":
        return _run_cmd(["meson", "test", "-C", args.build_dir, "--suite", "cpu", "--print-errorlogs"])
    if args.tier == "gpu":
        return _run_cmd(["meson", "test", "-C", args.build_dir, "--suite", "gpu", "--print-errorlogs"])
    if args.tier == "conformance":
        return _run_py("scripts/run_suites/run_d3d9_conformance.py", args.extra)
    if args.tier == "wild":
        return _run_py("scripts/run_apps/run_experiment.py", args.extra)
    print(f"unsupported tier: {args.tier}", file=sys.stderr)
    return 2


def cmd_audit_bindings(_: argparse.Namespace) -> int:
    errors = audit_bindings(REPO_ROOT)
    if errors:
        for err in errors:
            print(f"formal binding audit: {err}", file=sys.stderr)
        return 1
    print("formal binding audit ok")
    return 0


def cmd_matrix(args: argparse.Namespace) -> int:
    rows = build_matrix(REPO_ROOT)
    if args.json:
        print(json.dumps(rows, indent=2))
    else:
        print(render_markdown(rows))
    return 0


def cmd_tri_oracle(args: argparse.Namespace) -> int:
    fwd = ["--build-dir", args.build_dir]
    if args.live_tlc:
        fwd.append("--live-tlc")
    else:
        fwd.append("--offline-traces")
    if args.run_cpp:
        fwd.append("--run-cpp")
    if args.strict:
        fwd.append("--strict")
    if args.json:
        fwd.append("--json")
    return _run_py("scripts/check/verify_tla_tri_oracle.py", fwd)


def cmd_gate(args: argparse.Namespace) -> int:
    effective_strict = bool(args.strict or args.profile == "strict")
    tla_args = ["--tla", *(["--strict"] if effective_strict else [])]
    if args.profile != "release" and not args.full_tla:
        tla_args.append("--inventory-only")
    tri_args = ["--offline-traces", "--build-dir", args.build_dir]
    if args.profile in {"merge", "release", "strict"}:
        tri_args.append("--run-cpp")
    if effective_strict:
        tri_args.append("--strict")
    steps: list[tuple[str, callable]] = [
        ("audit-bindings", lambda: cmd_audit_bindings(args)),
        ("generate-check", lambda: _run_py("formal/generator/generate.py", ["--check", "--all", *(["--strict"] if effective_strict else [])])),
        ("prove-lean", lambda: _run_py("formal/prove.py", ["--lean", "all", *(["--strict"] if effective_strict else [])])),
        ("prove-tla" if "--inventory-only" not in tla_args else "prove-tla-inventory", lambda: _run_py("formal/prove.py", tla_args)),
        ("tri-oracle", lambda: _run_py("scripts/check/verify_tla_tri_oracle.py", tri_args)),
    ]
    if args.profile in {"merge", "release", "strict"}:
        steps.append(("bind", lambda: cmd_bind(args)))
    if args.profile in {"release", "strict"}:
        steps.append(("test-gpu", lambda: _run_cmd(["meson", "test", "-C", args.build_dir, "--suite", "gpu", "--print-errorlogs"])))

    results: list[dict] = []
    overall = "pass"
    exit_code = 0
    for name, fn in steps:
        rc = fn()
        status = "pass" if rc == 0 else ("skip" if rc == 77 and not effective_strict else "fail")
        results.append({"step": name, "returncode": rc, "status": status})
        if status == "fail":
            overall = "fail"
            exit_code = rc
            break

    receipt = {
        "schema": "dxmt9.verification_receipt.v1",
        "profile": args.profile,
        "strict": effective_strict,
        "timestamp": datetime.now(timezone.utc).isoformat(),
        "status": overall,
        "steps": results,
    }
    if args.receipt:
        out = Path(args.receipt)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    else:
        print(json.dumps(receipt, indent=2))
    return exit_code


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_plan = sub.add_parser("plan", help="Derive impacted formal domains and checks from changed files")
    p_plan.add_argument("--changed", action="store_true")
    p_plan.add_argument("--files", nargs="*", default=[])
    p_plan.add_argument("--json", action="store_true")
    p_plan.set_defaults(func=cmd_plan)

    p_prove = sub.add_parser("prove", help="Delegate to formal/prove.py")
    p_prove.add_argument("--lean", nargs="?", const="all")
    p_prove.add_argument("--tla", action="store_true")
    p_prove.add_argument("--tlaps", action="store_true")
    p_prove.add_argument("--domain")
    p_prove.add_argument("--model")
    p_prove.add_argument("--inventory-only", action="store_true")
    p_prove.add_argument("--strict", action="store_true")
    p_prove.set_defaults(func=cmd_prove)

    p_gen = sub.add_parser("generate", help="Delegate to formal/generator/generate.py")
    mode = p_gen.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--write", action="store_true")
    scope = p_gen.add_mutually_exclusive_group()
    scope.add_argument("--all", action="store_true")
    scope.add_argument("--constants", action="store_true")
    scope.add_argument("--lean", action="store_true")
    scope.add_argument("--tla", action="store_true")
    p_gen.add_argument("--strict", action="store_true")
    p_gen.set_defaults(func=cmd_generate)

    p_bind = sub.add_parser("bind", help="Run formal-bound verification specs and manifest audits")
    p_bind.add_argument("--build-dir", default="build")
    p_bind.set_defaults(func=cmd_bind)

    p_hunt = sub.add_parser("hunt", help="Delegate to cost or temporal hunting drivers")
    p_hunt.add_argument("--kind", choices=["temporal", "direct-wire"], default="temporal")
    p_hunt.add_argument("extra", nargs=argparse.REMAINDER)
    p_hunt.set_defaults(func=cmd_hunt)

    p_test = sub.add_parser("test", help="Run traditional test tier")
    p_test.add_argument("--tier", choices=["unit", "gpu", "conformance", "wild"], required=True)
    p_test.add_argument("--build-dir", default="build")
    p_test.add_argument("extra", nargs=argparse.REMAINDER)
    p_test.set_defaults(func=cmd_test)

    p_audit = sub.add_parser("audit-bindings", help="Audit formal/MANIFEST.toml and @formal-binding anchors")
    p_audit.set_defaults(func=cmd_audit_bindings)

    p_matrix = sub.add_parser("matrix", help="Print domain formal traceability matrix")
    p_matrix.add_argument("--json", action="store_true")
    p_matrix.set_defaults(func=cmd_matrix)

    p_tri = sub.add_parser("tri-oracle", help="Run Core 36-Model TLA+/Lean/C++ Tri-Oracle replay")
    p_tri.add_argument("--build-dir", default="build")
    p_tri.add_argument("--live-tlc", action="store_true")
    p_tri.add_argument("--run-cpp", action="store_true")
    p_tri.add_argument("--strict", action="store_true")
    p_tri.add_argument("--json", action="store_true")
    p_tri.set_defaults(func=cmd_tri_oracle)

    p_gate = sub.add_parser("gate", help="Run ordered verification gate and emit receipt JSON")
    p_gate.add_argument("--profile", choices=["pr", "merge", "release", "strict"], default="pr")
    p_gate.add_argument("--build-dir", default="build")
    p_gate.add_argument("--strict", action="store_true")
    p_gate.add_argument("--full-tla", action="store_true", help="Run full TLC model checking instead of inventory-only on pr/merge")
    p_gate.add_argument("--receipt")
    p_gate.set_defaults(func=cmd_gate)

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
