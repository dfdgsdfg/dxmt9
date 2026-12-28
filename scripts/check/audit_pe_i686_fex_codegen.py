#!/usr/bin/env python3
"""Audit 32-bit i686 PE d3d9.dll / d3d8.dll disassembly for FEX-friendly codegen invariants.

Enforces Axis 1 & Axis 3 binary invariants from the algebraic refinement cycle:
  1. Zero `cmpxchg8b` instructions inside `DualComLifetime` and hot COM/draw/
     bind/StateBlock symbols (DualComLifetime uses 32-bit Indicator-Sum atomics:
     `total = I(pub > 0) + priv`). Cold 64-bit VRAM/trace/ID/constructor atomics
     are capped by `--max-cold-cmpxchg8b` (profile default: 25 for `d3d9`, 0 for `d3d8`).
  2. Zero CRT float rounding calls (`_ceilf`, `_floorf`, `_truncf`) globally
     (`-msse4.1` lowers them to inline `roundss`).
  3. Zero real x87 instructions inside hot PE symbols (exempting the COM ABI
     `GetNPatchMode` `fldz` return and ignoring jump-table data artifacts
     decoded as `filds`/`fidivrl`/`fimull`).
  4. When `--require-sse41` is active (default), confirms `roundss` appears in
     the linked DLL, and `pextrd` appears for the `d3d9` profile.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path


_CMPXCHG8B_RE = re.compile(r"\bcmpxchg8b\b", re.IGNORECASE)
_FORBIDDEN_CRT_ROUND_RE = re.compile(r"\bcalll?\b.*<_(?:ceilf|floorf|truncf)>", re.IGNORECASE)
_FORBIDDEN_TEXTNV_SYNC_RE = re.compile(
    r"\b(?:lock|xchg\w*|cmpxchg8b|mfence|sfence|lfence|pause)\b", re.IGNORECASE
)
_SECTION_RE = re.compile(r"^Disassembly of section ([^:]+):")
_INST_ADDR_RE = re.compile(r"^\s*([0-9a-fA-F]+):")
_JMPTBL_REF_RE = re.compile(r"\bjmpl?\s+\*0x([0-9a-fA-F]+)\(")

# F-REC-1.7 / F-REC-1.8 / F-REC-1.9 Plane 1 symbols required to reside inside
# `.textnv` for d3d9.dll.
_REQUIRED_D3D9_NV_PLANE_SYMBOLS = (
    "tryLockPeBufferFastNv",
    "tryUnlockPeBufferFastNv",
    "tryAppendConstantRecordFastNv",
    "tryAppendSemanticConstantInChunkFastNv",
    "stageDrawPrimitiveUpHeaderNv",
    "stageDrawIndexedPrimitiveUpHeaderNv",
    "applyStateBlockPodCategoriesNv",
    "tryPrepareTexture2dLockFastNv",
    "tryAppendDrawInChunkFastNv",
    "stageUmaStageBanksPayload",
    "computeDirtySummary",
    "prepareChunkRecord",
    "settleSemanticEmitter",
    "16D3D9DeviceStImpl10SetTexture",
    "16D3D9DeviceStImpl15SetStreamSource",
    "16D3D9DeviceStImpl10SetIndices",
    "16D3D9DeviceStImpl15SetVertexShader",
    "16D3D9DeviceStImpl14SetPixelShader",
    "16D3D9DeviceStImpl20SetVertexDeclaration",
    "SetVertexDeclAndShader",
)

_HOT_SYMBOL_PATTERNS = (
    re.compile(r"D3D9DeviceImpl::"),
    re.compile(r"ZN14D3D9DeviceImpl"),
    re.compile(r"D3D9DeviceStImpl::"),
    re.compile(r"ZN16D3D9DeviceStImpl"),
    re.compile(r"D3D9Pe"),
    re.compile(r"DualComLifetime::"),
    re.compile(r"pePerfElapsedNs"),
    re.compile(r"D3D9\w*Impl::(?:AddRef|Release)\("),
    re.compile(r"ZN\d+D3D9\w*Impl(?:6AddRef|7Release)Ev"),
    re.compile(r"std::__\d+::__hash_table"),
    re.compile(r"D3D8Device::"),
    re.compile(r"ZN5dxmt94d3d810D3D8Device"),
    re.compile(r"D3D8DeviceStImpl::"),
    re.compile(r"ZN5dxmt94d3d816D3D8DeviceStImpl"),
    re.compile(r"D3D8\w+::(?:AddRef|Release)\("),
    re.compile(r"ZN5dxmt94d3d8\d+D3D8\w+(?:6AddRef|7Release)Ev"),
    re.compile(r"dxmt9::d3d8::"),
    re.compile(r"ZN5dxmt94d3d8"),
)

_HOT_CMPXCHG8B_PATTERNS = (
    re.compile(r"DualComLifetime"),
    re.compile(r"D3D9Pe(?:Acquire|Release)Private"),
    re.compile(r"CommitStateBlockApplyForChild"),
    re.compile(r"D3D9\w*Impl::(?:AddRef|Release)\("),
    re.compile(r"ZN\d+D3D9\w*Impl(?:6AddRef|7Release)Ev"),
    re.compile(
        r"D3D9Device(?:St)?Impl::(?:SetTexture|SetStreamSource|SetIndices|SetVertexShader|"
        r"SetPixelShader|SetRenderState|SetSamplerState|SetTextureStageState|"
        r"DrawPrimitive|DrawIndexedPrimitive|Present|BeginScene|EndScene|Clear)\b"
    ),
    re.compile(
        r"ZN(?:14D3D9DeviceImpl|16D3D9DeviceStImpl)\d+(?:SetTexture|SetStreamSource|SetIndices|SetVertexShader|"
        r"SetPixelShader|SetRenderState|SetSamplerState|SetTextureStageState|"
        r"DrawPrimitive|DrawIndexedPrimitive|Present|BeginScene|EndScene|Clear)"
    ),
    re.compile(r"pePerfElapsedNs"),
    re.compile(r"D3D8Device(?:StImpl)?::"),
    re.compile(r"ZN5dxmt94d3d8(?:10D3D8Device|16D3D8DeviceStImpl)"),
    re.compile(r"D3D8\w+::(?:AddRef|Release)\("),
    re.compile(r"ZN5dxmt94d3d8\d+D3D8\w+(?:6AddRef|7Release)Ev"),
)

_EXEMPT_SYMBOL_RE = re.compile(r"GetNPatchMode")

_REAL_X87_MNEM_RE = re.compile(
    r"^(?:fldcw|fnstcw|frndint|fildll|fisttpll|fldt|fadd\w*|fsub\w*|fmul\w*|fdiv\w*|fstp\w*|flds|fldl)$",
    re.IGNORECASE,
)


def _is_hot_symbol(symbol: str) -> bool:
    if _EXEMPT_SYMBOL_RE.search(symbol):
        return False
    return any(pat.search(symbol) for pat in _HOT_SYMBOL_PATTERNS)


def _is_hot_cmpxchg8b_symbol(symbol: str) -> bool:
    return any(pat.search(symbol) for pat in _HOT_CMPXCHG8B_PATTERNS)


def audit_disassembly_text(
    disasm: str,
    *,
    require_sse41: bool = True,
    require_pextrd: bool = True,
    max_cold_cmpxchg8b: int = 25,
    require_nv_plane_symbols: bool = False,
) -> dict:
    cmpxchg8b_sites: list[str] = []
    hot_cmpxchg8b_sites: list[str] = []
    forbidden_crt_calls: list[str] = []
    hot_x87_violations: list[str] = []
    textnv_sync_violations: list[str] = []
    found_nv_plane_symbols: set[str] = set()
    roundss_count = 0
    pextrd_count = 0

    current_section = ""
    current_fn = "<unknown>"
    current_is_hot = False
    current_is_hot_cx8 = False
    jump_table_starts: set[int] = set()
    in_jump_table = False

    for raw_line in disasm.splitlines():
        sec_match = _SECTION_RE.match(raw_line)
        if sec_match:
            current_section = sec_match.group(1)
            continue
        if raw_line and not raw_line[0].isspace() and raw_line.endswith(":"):
            m = re.search(r"<(.+)>:", raw_line)
            if m:
                current_fn = m.group(1)
                current_is_hot = _is_hot_symbol(current_fn)
                current_is_hot_cx8 = _is_hot_cmpxchg8b_symbol(current_fn)
                jump_table_starts.clear()
                in_jump_table = False
                if current_section == ".textnv":
                    for req in _REQUIRED_D3D9_NV_PLANE_SYMBOLS:
                        if req in current_fn:
                            found_nv_plane_symbols.add(req)
            continue
        if "\t" not in raw_line:
            continue
        parts = raw_line.split("\t")
        if len(parts) < 2:
            continue
        inst = " ".join(p.strip() for p in parts[1:] if p.strip())
        if not inst:
            continue
        toks = inst.split()
        mnem = toks[1] if toks[0] == "lock" and len(toks) > 1 else toks[0]
        mnem_low = mnem.lower()

        addr_match = _INST_ADDR_RE.match(raw_line)
        addr = int(addr_match.group(1), 16) if addr_match else None
        if addr is not None and addr in jump_table_starts:
            in_jump_table = True
        if in_jump_table:
            if mnem_low == "int3":
                in_jump_table = False
            continue
        jt_match = _JMPTBL_REF_RE.search(inst)
        if jt_match:
            jump_table_starts.add(int(jt_match.group(1), 16))

        if _CMPXCHG8B_RE.search(inst):
            site = f"{current_fn}: {inst}"
            cmpxchg8b_sites.append(site)
            if current_is_hot_cx8:
                hot_cmpxchg8b_sites.append(site)
        if _FORBIDDEN_CRT_ROUND_RE.search(inst):
            forbidden_crt_calls.append(f"{current_fn}: {inst}")
        if current_is_hot and _REAL_X87_MNEM_RE.match(mnem_low):
            hot_x87_violations.append(f"{current_fn}: {inst}")
        if current_section == ".textnv" and _FORBIDDEN_TEXTNV_SYNC_RE.search(inst):
            textnv_sync_violations.append(f"{current_fn}: {inst}")
        if mnem_low == "roundss":
            roundss_count += 1
        elif mnem_low == "pextrd":
            pextrd_count += 1

    errors: list[str] = []
    if hot_cmpxchg8b_sites:
        errors.append(
            f"found {len(hot_cmpxchg8b_sites)} hot/DualCom cmpxchg8b instruction(s); "
            f"sample: {hot_cmpxchg8b_sites[0]}"
        )
    if len(cmpxchg8b_sites) > max_cold_cmpxchg8b:
        errors.append(
            f"found {len(cmpxchg8b_sites)} total cmpxchg8b instruction(s) "
            f"(exceeds cold cap {max_cold_cmpxchg8b}); sample: {cmpxchg8b_sites[0]}"
        )
    if forbidden_crt_calls:
        errors.append(
            f"found {len(forbidden_crt_calls)} forbidden CRT round call(s); "
            f"sample: {forbidden_crt_calls[0]}"
        )
    if hot_x87_violations:
        errors.append(
            f"found {len(hot_x87_violations)} real x87 instruction(s) in hot PE symbols; "
            f"sample: {hot_x87_violations[0]}"
        )
    if textnv_sync_violations:
        errors.append(
            f"found {len(textnv_sync_violations)} forbidden sync instruction(s) in .textnv; "
            f"sample: {textnv_sync_violations[0]}"
        )
    missing_nv_plane_symbols = (
        sorted(set(_REQUIRED_D3D9_NV_PLANE_SYMBOLS) - found_nv_plane_symbols)
        if require_nv_plane_symbols
        else []
    )
    if missing_nv_plane_symbols:
        errors.append(
            f"missing F-REC-1.7 Plane 1 symbol(s) in .textnv: {', '.join(missing_nv_plane_symbols)}"
        )
    if require_sse41:
        if roundss_count == 0:
            errors.append("missing SSE4.1 roundss instructions")
        if require_pextrd and pextrd_count == 0:
            errors.append("missing SSE4.1 pextrd instructions")

    return {
        "ok": not errors,
        "cmpxchg8b_count": len(cmpxchg8b_sites),
        "hot_cmpxchg8b_violations": len(hot_cmpxchg8b_sites),
        "max_cold_cmpxchg8b": max_cold_cmpxchg8b,
        "forbidden_crt_round_calls": len(forbidden_crt_calls),
        "hot_x87_violations": len(hot_x87_violations),
        "textnv_sync_violations": len(textnv_sync_violations),
        "missing_nv_plane_symbols": missing_nv_plane_symbols,
        "roundss_count": roundss_count,
        "pextrd_count": pextrd_count,
        "errors": errors,
    }


def _find_llvm_objdump(explicit: Path | None) -> Path:
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"llvm-objdump not found: {explicit}")
        return explicit
    env_path = os.environ.get("LLVM_OBJDUMP")
    if env_path:
        candidate = Path(env_path)
        if candidate.is_file():
            return candidate
    found = shutil.which("llvm-objdump")
    if found:
        return Path(found)
    raise FileNotFoundError("llvm-objdump not found (pass --llvm-objdump or set LLVM_OBJDUMP)")


def main() -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Audit 32-bit i686 PE d3d9.dll / d3d8.dll disassembly for "
            "FEX-friendly codegen invariants."
        )
    )
    parser.add_argument("--dll", type=Path, required=True, help="Path to 32-bit i686 DLL")
    parser.add_argument(
        "--profile",
        choices=("d3d9", "d3d8", "winemetal"),
        default="d3d9",
        help="Target DLL profile (default: d3d9).",
    )
    parser.add_argument("--llvm-objdump", type=Path, default=None, help="Explicit llvm-objdump path")
    parser.add_argument(
        "--max-cold-cmpxchg8b",
        type=int,
        default=None,
        help=(
            "Maximum allowed cold non-DualCom cmpxchg8b instructions across the DLL "
            "(defaults to 25 for d3d9, 0 for d3d8)."
        ),
    )
    parser.add_argument(
        "--no-require-sse41",
        action="store_true",
        help="Do not require SSE4.1 roundss/pextrd presence.",
    )
    args = parser.parse_args()

    if args.max_cold_cmpxchg8b is None:
        max_cold_cmpxchg8b = 0 if args.profile in ("d3d8", "winemetal") else 25
    else:
        max_cold_cmpxchg8b = args.max_cold_cmpxchg8b
    # d3d8.dll no longer pulls in std::unordered_map (whose libc++ bucket resize
    # math emitted the only ceilf/roundss ops in the shim), so SSE4.1 presence
    # checks only apply to d3d9 unless a caller explicitly requests them via API.
    require_sse41 = (not args.no_require_sse41) and (args.profile == "d3d9")
    require_pextrd = args.profile == "d3d9"

    if not args.dll.is_file():
        print(f"error: DLL not found: {args.dll}", file=sys.stderr)
        return 1
    objdump = _find_llvm_objdump(args.llvm_objdump)
    res = subprocess.run(
        [str(objdump), "-d", "-C", str(args.dll)],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        print(f"error: llvm-objdump failed (rc={res.returncode}): {res.stderr.strip()}", file=sys.stderr)
        return 1

    report = audit_disassembly_text(
        res.stdout,
        require_sse41=require_sse41,
        require_pextrd=require_pextrd,
        max_cold_cmpxchg8b=max_cold_cmpxchg8b,
        require_nv_plane_symbols=(args.profile == "d3d9"),
    )
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
