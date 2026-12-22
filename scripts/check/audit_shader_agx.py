#!/usr/bin/env python3
"""Offline AGX machine-code disassembly audit and provenance receipt generator."""
from __future__ import annotations

import argparse
from contextlib import redirect_stdout
from datetime import datetime, timezone
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parents[2]
APPLEGPU_DIR = ROOT / "subprojects/applegpu"
sys.path.insert(0, str(APPLEGPU_DIR))

import disassemble  # type: ignore  # noqa: E402


GPR_RE = re.compile(r"(?<![A-Za-z0-9])r(\d+)([lh])?(?![A-Za-z0-9])")
UREG_RE = re.compile(r"(?<![A-Za-z0-9])u(\d+)([lh])?(?![A-Za-z0-9])")

# AGX3B / G17P architectural thresholds (see docs/research/aurora-silicon-agx-and-gpubench.md):
# - Fragment constant preamble (cprog) needs headroom below 512 uniform halves (~500 safe cap).
# - AGX3B occupancy drops sharply when peak half-register count sits just above discrete tiers.
AGX3_CPROG_SAFE_UNIFORM_HALVES = 500
AGX3B_OCCUPANCY_CLIFF_THRESHOLDS = (104, 112, 128, 136, 144, 160, 184)


def classify_agx3b_occupancy_cliff(peak_half_regs: int) -> int:
    """Return the crossed AGX3B occupancy cliff threshold if inside a cliff band, else 0."""
    for threshold in reversed(AGX3B_OCCUPANCY_CLIFF_THRESHOLDS):
        band_width = 8 if threshold <= 144 else 16
        if threshold < peak_half_regs <= threshold + band_width:
            return threshold
    return 0


def _uniform_store_end_half(operands: str) -> int:
    """Parse `uniform_store <unk>, <fmt>, <mask>, <b>, <R>, <offset>[, ...]` end half-index."""
    parts = [p.strip() for p in operands.split(",")]
    if len(parts) < 6:
        return 0
    fmt = parts[1]
    mask = parts[2]
    offset_tok = parts[5].split()[0] if parts[5] else ""
    try:
        base_half = int(offset_tok, 0)
    except ValueError:
        return 0
    lanes = sum(1 for ch in mask if ch in "xyzw")
    if lanes <= 0:
        lanes = 1
    if fmt == "i32":
        halves = lanes * 2
    elif fmt in {"i16", "f16", "u16norm", "s16norm"}:
        halves = lanes
    else:
        halves = max(1, (lanes + 1) // 2)
    return base_half + halves


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def git_head_commit(root: Path) -> str:
    proc = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "HEAD"],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode == 0:
        return proc.stdout.strip()
    return "unknown"


def extract_and_disassemble(extractor: Path, archive_path: Path) -> dict[str, str]:
    sections: dict[str, str] = {}
    for stage in ("vertex", "fragment", "compute", "dylib"):
        stage_blob = subprocess.check_output(
            [str(extractor), f"--extract-{stage}", "-", str(archive_path)]
        )
        if not stage_blob:
            continue
        listing = subprocess.check_output(
            [str(extractor), "--list-shaders", "-"],
            input=stage_blob,
        ).decode("utf-8")
        entries = [line.partition(" ") for line in listing.splitlines() if line.strip()]
        sort_order = {"_agc.main.constant_program": 1, "_agc.main": 2}
        entries.sort(key=lambda item: sort_order.get(item[2], 0))
        use_offsets = any(name not in sort_order for _, _, name in entries)
        for offset_str, _, name in entries:
            data = subprocess.check_output(
                [str(extractor), "--extract-named-shader", name, "--output", "-", "-"],
                input=stage_blob,
            )
            while len(data) > 2 and data[-2] == 8 and data[-1] == 0:
                data = data[:-2]
            if not any(b != 0 for b in data):
                continue
            code_offset = int(offset_str, 0) if use_offsets else 0
            buf = io.StringIO()
            with redirect_stdout(buf):
                disassemble.disassemble(data, code_offset=code_offset)
            friendly = {
                "_agc.main.constant_program": f"{stage}_prolog",
                "_agc.main": f"{stage}_main",
            }.get(name, f"{stage}:{name}")
            sections[friendly] = buf.getvalue()
    return sections


def analyze_disassembly(text: str) -> dict[str, int]:
    insns = 0
    max_gpr = -1
    max_half_gpr = -1
    max_uniform_half_read = -1
    max_uniform_halves_written = 0
    todo_ops = 0
    stack_ops = 0
    stack_store_ops = 0
    stack_load_ops = 0
    uniform_store_ops = 0
    fp16_ops = 0
    sat_ops = 0
    sin_ops = 0
    sample_mask_ops = 0
    zs_emit_ops = 0
    wait_ops = 0
    branch_ops = 0
    cmpsel_ops = 0

    for raw in text.splitlines():
        line = raw.strip()
        if not line or ":" not in line:
            continue
        parts = line.split(None, 3)
        if len(parts) < 3 or not parts[0].endswith(":"):
            continue
        insns += 1
        mnem = parts[2]
        operands = parts[3] if len(parts) > 3 else ""
        base_mnem = mnem.split(".", 1)[0]

        if "TODO" in mnem or "?" in mnem:
            todo_ops += 1
        if mnem.startswith("stack_") or mnem.startswith("TODO.stack_"):
            stack_ops += 1
        if base_mnem == "stack_store":
            stack_store_ops += 1
        if base_mnem == "stack_load":
            stack_load_ops += 1
        if base_mnem == "uniform_store":
            uniform_store_ops += 1
            max_uniform_halves_written = max(
                max_uniform_halves_written, _uniform_store_end_half(operands)
            )
        if "16" in base_mnem:
            fp16_ops += 1
        if ".sat" in mnem:
            sat_ops += 1
        if base_mnem in {"sin_pt_1", "sin_pt_2"}:
            sin_ops += 1
        if base_mnem == "sample_mask":
            sample_mask_ops += 1
        if base_mnem == "zs_emit":
            zs_emit_ops += 1
        if base_mnem in {"wait", "wait_pix"}:
            wait_ops += 1
        if base_mnem.startswith(("if_", "else_", "while_", "jmp_", "call", "pop_exec")):
            branch_ops += 1
        if base_mnem in {"fcmpsel", "icmpsel"}:
            cmpsel_ops += 1

        # Split `_` so multi-register tokens like r0_r1_r2_r3, r0l_r0h, or u4_u5 match cleanly.
        for token in operands.replace("_", " ").split():
            for match in GPR_RE.finditer(token):
                reg_idx = int(match.group(1))
                suffix = match.group(2)
                max_gpr = max(max_gpr, reg_idx)
                half_idx = reg_idx * 2 if suffix == "l" else reg_idx * 2 + 1
                max_half_gpr = max(max_half_gpr, half_idx)
            for match in UREG_RE.finditer(token):
                ureg_idx = int(match.group(1))
                suffix = match.group(2)
                half_idx = ureg_idx * 2 if suffix == "l" else ureg_idx * 2 + 1
                max_uniform_half_read = max(max_uniform_half_read, half_idx)

    peak_half_regs = (max_half_gpr + 1) if max_half_gpr >= 0 else 0
    uniform_halves_read = (max_uniform_half_read + 1) if max_uniform_half_read >= 0 else 0
    peak_uniform_halves = max(uniform_halves_read, max_uniform_halves_written)

    return {
        "insns": insns,
        "max_gpr": max_gpr,
        "peak_half_regs": peak_half_regs,
        "agx3b_cliff_threshold": classify_agx3b_occupancy_cliff(peak_half_regs),
        "uniform_halves_read": uniform_halves_read,
        "uniform_halves_written": max_uniform_halves_written,
        "peak_uniform_halves": peak_uniform_halves,
        "cprog_over_cap": 1 if peak_uniform_halves > AGX3_CPROG_SAFE_UNIFORM_HALVES else 0,
        "todo_ops": todo_ops,
        "stack_ops": stack_ops,
        "stack_store_ops": stack_store_ops,
        "stack_load_ops": stack_load_ops,
        "uniform_store_ops": uniform_store_ops,
        "fp16_ops": fp16_ops,
        "sat_ops": sat_ops,
        "sin_ops": sin_ops,
        "sample_mask_ops": sample_mask_ops,
        "zs_emit_ops": zs_emit_ops,
        "wait_ops": wait_ops,
        "branch_ops": branch_ops,
        "cmpsel_ops": cmpsel_ops,
    }


def empty_metrics() -> dict[str, int]:
    return {
        "insns": 0,
        "max_gpr": -1,
        "peak_half_regs": 0,
        "agx3b_cliff_threshold": 0,
        "uniform_halves_read": 0,
        "uniform_halves_written": 0,
        "peak_uniform_halves": 0,
        "cprog_over_cap": 0,
        "todo_ops": 0,
        "stack_ops": 0,
        "stack_store_ops": 0,
        "stack_load_ops": 0,
        "uniform_store_ops": 0,
        "fp16_ops": 0,
        "sat_ops": 0,
        "sin_ops": 0,
        "sample_mask_ops": 0,
        "zs_emit_ops": 0,
        "wait_ops": 0,
        "branch_ops": 0,
        "cmpsel_ops": 0,
    }


def evaluate_case_expectations(
    row: dict,
    metrics: dict[str, dict[str, int]],
) -> list[str]:
    failures: list[str] = []
    vs = metrics.get("vertex_main", empty_metrics())
    fs = metrics.get("fragment_main", empty_metrics())
    vs_pro = metrics.get("vertex_prolog", empty_metrics())
    fs_pro = metrics.get("fragment_prolog", empty_metrics())

    total_todo = sum(sec["todo_ops"] for sec in metrics.values())

    if "expect_max_todo_ops" in row and total_todo > row["expect_max_todo_ops"]:
        failures.append(f"todo_ops={total_todo} > {row['expect_max_todo_ops']}")
    if "expect_max_vs_stack_ops" in row and vs["stack_ops"] > row["expect_max_vs_stack_ops"]:
        failures.append(f"vs.stack_ops={vs['stack_ops']} > {row['expect_max_vs_stack_ops']}")
    if "expect_min_vs_stack_ops" in row and vs["stack_ops"] < row["expect_min_vs_stack_ops"]:
        failures.append(f"vs.stack_ops={vs['stack_ops']} < {row['expect_min_vs_stack_ops']}")
    if "expect_max_fs_stack_ops" in row and fs["stack_ops"] > row["expect_max_fs_stack_ops"]:
        failures.append(f"fs.stack_ops={fs['stack_ops']} > {row['expect_max_fs_stack_ops']}")
    if "expect_min_fs_stack_ops" in row and fs["stack_ops"] < row["expect_min_fs_stack_ops"]:
        failures.append(f"fs.stack_ops={fs['stack_ops']} < {row['expect_min_fs_stack_ops']}")
    if "expect_max_fs_sample_mask_ops" in row and fs["sample_mask_ops"] > row["expect_max_fs_sample_mask_ops"]:
        failures.append(
            f"fs.sample_mask_ops={fs['sample_mask_ops']} > {row['expect_max_fs_sample_mask_ops']}"
        )
    if "expect_min_fs_sample_mask_ops" in row and fs["sample_mask_ops"] < row["expect_min_fs_sample_mask_ops"]:
        failures.append(
            f"fs.sample_mask_ops={fs['sample_mask_ops']} < {row['expect_min_fs_sample_mask_ops']}"
        )
    if "expect_max_fs_zs_emit_ops" in row and fs["zs_emit_ops"] > row["expect_max_fs_zs_emit_ops"]:
        failures.append(
            f"fs.zs_emit_ops={fs['zs_emit_ops']} > {row['expect_max_fs_zs_emit_ops']}"
        )
    if "expect_min_fs_fp16_ops" in row and fs["fp16_ops"] < row["expect_min_fs_fp16_ops"]:
        failures.append(f"fs.fp16_ops={fs['fp16_ops']} < {row['expect_min_fs_fp16_ops']}")
    if "expect_min_vs_sin_ops" in row and vs["sin_ops"] < row["expect_min_vs_sin_ops"]:
        failures.append(f"vs.sin_ops={vs['sin_ops']} < {row['expect_min_vs_sin_ops']}")
    if "expect_min_vs_sat_ops" in row:
        vs_sat = vs["sat_ops"] + vs_pro["sat_ops"]
        if vs_sat < row["expect_min_vs_sat_ops"]:
            failures.append(f"vs.sat_ops={vs_sat} < {row['expect_min_vs_sat_ops']}")
    if "expect_min_fs_sat_ops" in row:
        fs_sat = fs["sat_ops"] + fs_pro["sat_ops"]
        if fs_sat < row["expect_min_fs_sat_ops"]:
            failures.append(f"fs.sat_ops={fs_sat} < {row['expect_min_fs_sat_ops']}")
    if "expect_min_vs_prolog_ustores" in row and vs_pro["uniform_store_ops"] < row["expect_min_vs_prolog_ustores"]:
        failures.append(
            f"vs_prolog.uniform_store_ops={vs_pro['uniform_store_ops']} < {row['expect_min_vs_prolog_ustores']}"
        )
    if "expect_min_fs_prolog_ustores" in row and fs_pro["uniform_store_ops"] < row["expect_min_fs_prolog_ustores"]:
        failures.append(
            f"fs_prolog.uniform_store_ops={fs_pro['uniform_store_ops']} < {row['expect_min_fs_prolog_ustores']}"
        )
    vs_u_halves = max(vs["peak_uniform_halves"], vs_pro["peak_uniform_halves"])
    fs_u_halves = max(fs["peak_uniform_halves"], fs_pro["peak_uniform_halves"])
    if "expect_max_vs_uniform_halves" in row and vs_u_halves > row["expect_max_vs_uniform_halves"]:
        failures.append(f"vs.uniform_halves={vs_u_halves} > {row['expect_max_vs_uniform_halves']}")
    if "expect_max_fs_uniform_halves" in row and fs_u_halves > row["expect_max_fs_uniform_halves"]:
        failures.append(f"fs.uniform_halves={fs_u_halves} > {row['expect_max_fs_uniform_halves']}")
    if "expect_max_vs_half_regs" in row and vs["peak_half_regs"] > row["expect_max_vs_half_regs"]:
        failures.append(f"vs.peak_half_regs={vs['peak_half_regs']} > {row['expect_max_vs_half_regs']}")
    if "expect_max_fs_half_regs" in row and fs["peak_half_regs"] > row["expect_max_fs_half_regs"]:
        failures.append(f"fs.peak_half_regs={fs['peak_half_regs']} > {row['expect_max_fs_half_regs']}")
    return failures


def probe_host_gpu(compiler: Path) -> tuple[int, dict]:
    proc = subprocess.run(
        [str(compiler), "--probe-host"],
        capture_output=True,
        text=True,
        check=False,
    )
    info: dict = {}
    if proc.stdout.strip():
        try:
            info = json.loads(proc.stdout.strip().splitlines()[-1])
        except json.JSONDecodeError:
            info = {"available": False, "raw": proc.stdout.strip()}
    return proc.returncode, info


def run_manifest_mode(args: argparse.Namespace) -> int:
    pin_script = ROOT / "scripts/check/check_applegpu_pin.py"
    pin_proc = subprocess.run([sys.executable, str(pin_script)], capture_output=True, text=True, check=False)
    if pin_proc.returncode != 0:
        print(pin_proc.stdout, end="")
        print(pin_proc.stderr, end="", file=sys.stderr)
        return 1

    manifest_check = ROOT / "scripts/check/check_shader_agx_manifest.py"
    manifest_proc = subprocess.run(
        [
            sys.executable,
            str(manifest_check),
            "--manifest",
            str(args.manifest),
            "--root",
            str(ROOT),
            "--emitter",
            str(args.emitter),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if manifest_proc.returncode != 0:
        print(manifest_proc.stdout, end="")
        print(manifest_proc.stderr, end="", file=sys.stderr)
        return 1

    probe_rc, host_gpu = probe_host_gpu(args.compiler)
    if probe_rc == 77 or not host_gpu.get("available") or not host_gpu.get("is_apple_gpu"):
        msg = f"AGX audit skipped: host GPU unavailable or non-Apple Silicon ({host_gpu})"
        print(msg, file=sys.stderr)
        return 77 if args.meson_test else 1

    manifest_data = tomllib.loads(args.manifest.read_text(encoding="utf-8"))
    manifest_dir = args.manifest.parent
    cases = [row for row in manifest_data.get("case", []) if row.get("status") == "active"]

    case_receipts: list[dict] = []
    any_failure = False

    with tempfile.TemporaryDirectory() as tmpdir_str:
        tmpdir = Path(tmpdir_str)
        for row in cases:
            cid = row["id"]
            kind = row["kind"]
            pixel_format = row["pixel_format"]
            archive_path = tmpdir / f"{cid}.bin"
            case_meta: dict = {
                "id": cid,
                "kind": kind,
                "pixel_format": pixel_format,
                "requirements": row["requirements"],
                "exclusions": row["exclusions"],
            }

            if kind == "control-msl":
                fixture_path = manifest_dir / row["file"]
                case_meta["fixture_file"] = row["file"]
                case_meta["msl_sha256"] = sha256_file(fixture_path)
                compile_cmd = [
                    str(args.compiler),
                    "--output",
                    str(archive_path),
                    "--msl",
                    str(fixture_path),
                    "--pixel-format",
                    pixel_format,
                ]
            elif kind in {"dxmt9-translated-air", "dxmt9-ffp-air"}:
                vs_path = tmpdir / f"{cid}.vs.metallib"
                fs_path = tmpdir / f"{cid}.fs.metallib"
                emit_out = subprocess.check_output(
                    [
                        str(args.emitter),
                        "--case",
                        cid,
                        "--vs-out",
                        str(vs_path),
                        "--fs-out",
                        str(fs_path),
                    ],
                    text=True,
                )
                emit_info = json.loads(emit_out.strip().splitlines()[-1])
                case_meta["vs_bytecode_hash"] = emit_info["vs_bytecode_hash"]
                case_meta["ps_bytecode_hash"] = emit_info["ps_bytecode_hash"]
                case_meta["vs_metallib_sha256"] = sha256_file(vs_path)
                case_meta["fs_metallib_sha256"] = sha256_file(fs_path)
                compile_cmd = [
                    str(args.compiler),
                    "--output",
                    str(archive_path),
                    "--vs-metallib",
                    str(vs_path),
                    "--fs-metallib",
                    str(fs_path),
                    "--pixel-format",
                    pixel_format,
                ]
            else:
                vs_path = tmpdir / f"{cid}.vs.metal"
                fs_path = tmpdir / f"{cid}.fs.metal"
                emit_out = subprocess.check_output(
                    [
                        str(args.emitter),
                        "--case",
                        cid,
                        "--vs-out",
                        str(vs_path),
                        "--fs-out",
                        str(fs_path),
                    ],
                    text=True,
                )
                emit_info = json.loads(emit_out.strip().splitlines()[-1])
                case_meta["vs_bytecode_hash"] = emit_info["vs_bytecode_hash"]
                case_meta["ps_bytecode_hash"] = emit_info["ps_bytecode_hash"]
                case_meta["vs_msl_sha256"] = sha256_file(vs_path)
                case_meta["fs_msl_sha256"] = sha256_file(fs_path)
                compile_cmd = [
                    str(args.compiler),
                    "--output",
                    str(archive_path),
                    "--vs",
                    str(vs_path),
                    "--fs",
                    str(fs_path),
                    "--pixel-format",
                    pixel_format,
                ]

            subprocess.check_output(compile_cmd, text=True)
            case_meta["archive_sha256"] = sha256_file(archive_path)

            sections = extract_and_disassemble(args.extractor, archive_path)
            metrics = {sec: analyze_disassembly(asm) for sec, asm in sections.items()}
            failures = evaluate_case_expectations(row, metrics)

            case_meta["metrics"] = metrics
            case_meta["failures"] = failures
            case_meta["passed"] = len(failures) == 0
            case_receipts.append(case_meta)

            vs_m = metrics.get("vertex_main", empty_metrics())
            fs_m = metrics.get("fragment_main", empty_metrics())
            vs_p = metrics.get("vertex_prolog", empty_metrics())
            fs_p = metrics.get("fragment_prolog", empty_metrics())
            vs_uh = max(vs_m["peak_uniform_halves"], vs_p["peak_uniform_halves"])
            fs_uh = max(fs_m["peak_uniform_halves"], fs_p["peak_uniform_halves"])
            status_tag = "PASS" if case_meta["passed"] else "FAIL"
            print(
                f"[{status_tag}] {cid}: vs(insns={vs_m['insns']}, max_r={vs_m['max_gpr']}, "
                f"hregs={vs_m['peak_half_regs']}, u_halves={vs_uh}, stack={vs_m['stack_ops']}, "
                f"sin={vs_m['sin_ops']}, sat={vs_m['sat_ops']}) "
                f"fs(insns={fs_m['insns']}, max_r={fs_m['max_gpr']}, hregs={fs_m['peak_half_regs']}, "
                f"u_halves={fs_uh}, stack={fs_m['stack_ops']}, "
                f"fp16={fs_m['fp16_ops']}, sample_mask={fs_m['sample_mask_ops']}, "
                f"zs_emit={fs_m['zs_emit_ops']})"
            )
            if failures:
                any_failure = True
                for failure in failures:
                    print(f"  assertion failed: {failure}", file=sys.stderr)

    receipt = {
        "schema_version": manifest_data["policy"]["receipt_schema_version"],
        "generated_at_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "dxmt9_commit": git_head_commit(ROOT),
        "applegpu_commit": manifest_data["upstream"]["upstream_commit"],
        "applegpu_pin_verified": True,
        "manifest_path": str(args.manifest.relative_to(ROOT))
        if args.manifest.resolve().is_relative_to(ROOT)
        else str(args.manifest),
        "manifest_sha256": sha256_file(args.manifest),
        "target_gpu_family": manifest_data["policy"]["target_gpu_family"],
        "exclusions": manifest_data["policy"]["exclusions"],
        "host_gpu": host_gpu,
        "all_passed": not any_failure,
        "cases": case_receipts,
    }

    if args.receipt_out is not None:
        args.receipt_out.parent.mkdir(parents=True, exist_ok=True)
        args.receipt_out.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")

    return 1 if any_failure else 0


def run_adhoc_mode(args: argparse.Namespace) -> int:
    with tempfile.TemporaryDirectory() as tmpdir_str:
        tmpdir = Path(tmpdir_str)
        if args.archive is not None:
            archive_path = args.archive
        else:
            archive_path = tmpdir / "shader.bin"
            cmd = [
                str(args.compiler),
                "--output",
                str(archive_path),
                "--pixel-format",
                args.pixel_format,
            ]
            if args.msl is not None:
                cmd.extend(["--msl", str(args.msl)])
            elif args.vs_metallib is not None:
                cmd.extend(["--vs-metallib", str(args.vs_metallib), "--fs-metallib", str(args.fs_metallib)])
            else:
                cmd.extend(["--vs", str(args.vs), "--fs", str(args.fs)])
            subprocess.check_output(cmd, text=True)

        sections = extract_and_disassemble(args.extractor, archive_path)
        metrics = {sec: analyze_disassembly(asm) for sec, asm in sections.items()}

        if args.json:
            print(json.dumps({"archive": str(archive_path), "metrics": metrics}, indent=2))
        else:
            for sec, m in metrics.items():
                cliff_str = f" cliff={m['agx3b_cliff_threshold']}" if m["agx3b_cliff_threshold"] else ""
                cap_str = " CPROG_OVER_CAP" if m["cprog_over_cap"] else ""
                print(
                    f"{sec}: insns={m['insns']} max_r={m['max_gpr']} hregs={m['peak_half_regs']}"
                    f"{cliff_str} u_halves={m['peak_uniform_halves']}{cap_str} todo={m['todo_ops']} "
                    f"stack={m['stack_ops']} ustore={m['uniform_store_ops']} fp16={m['fp16_ops']} "
                    f"sat={m['sat_ops']} sin={m['sin_ops']} sample_mask={m['sample_mask_ops']} "
                    f"zs_emit={m['zs_emit_ops']}"
                )
        if args.dump_asm:
            for sec, asm in sections.items():
                print(f"\n=== {sec} ===")
                print(asm.rstrip())
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=None)
    parser.add_argument("--extractor", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--emitter", type=Path, default=None)
    parser.add_argument("--receipt-out", type=Path, default=None)
    parser.add_argument("--meson-test", action="store_true")
    parser.add_argument("--msl", type=Path, default=None)
    parser.add_argument("--vs", type=Path, default=None)
    parser.add_argument("--fs", type=Path, default=None)
    parser.add_argument("--vs-metallib", type=Path, default=None)
    parser.add_argument("--fs-metallib", type=Path, default=None)
    parser.add_argument("--archive", type=Path, default=None)
    parser.add_argument("--pixel-format", choices=("rgba8unorm", "rgba16float"), default="rgba8unorm")
    parser.add_argument("--dump-asm", action="store_true")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()

    if args.manifest is not None:
        if args.emitter is None:
            parser.error("--manifest requires --emitter")
        return run_manifest_mode(args)

    has_combined = args.msl is not None
    has_split = args.vs is not None and args.fs is not None
    has_metallib = args.vs_metallib is not None and args.fs_metallib is not None
    has_archive = args.archive is not None
    if sum([has_combined, has_split, has_metallib, has_archive]) != 1:
        parser.error(
            "Provide --manifest or exactly one of --msl, (--vs and --fs), "
            "(--vs-metallib and --fs-metallib), or --archive"
        )
    return run_adhoc_mode(args)


if __name__ == "__main__":
    raise SystemExit(main())
