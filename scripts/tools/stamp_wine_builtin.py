#!/usr/bin/env python3
"""Stamp PE DLLs with the exact 32-byte Wine builtin module signature.

Wine's `tools/winebuild/spec32.c:make_builtin_files` writes the 32-byte
null-padded string `"Wine builtin DLL"` immediately after the 64-byte DOS
header (file offsets `0x40..0x60`), and both `server/mapping.c` and
`dlls/ntdll/loader.c` check that exact byte span when classifying a PE image
as a Wine builtin. This helper lets standalone `-Dwine_builtin_dll=true`
builds (without a local Wine source/install tree) emit valid builtin PE
modules reproducibly from Python.
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path


WINE_BUILTIN_SIGNATURE = b"Wine builtin DLL" + b"\x00" * 16
DOS_HEADER_SIZE = 0x40
SIGNATURE_OFFSET = DOS_HEADER_SIZE
SIGNATURE_END = SIGNATURE_OFFSET + len(WINE_BUILTIN_SIGNATURE)
PE_SIGNATURE_OFFSET_FIELD = 0x3C
MIN_PE_FILE_SIZE = SIGNATURE_END + 4


def _validate_pe_header(data: bytes | bytearray, path: Path) -> int:
    file_size = len(data)
    if file_size < MIN_PE_FILE_SIZE:
        raise ValueError(f"{path}: file too small ({file_size} bytes) for Wine builtin PE header")
    if data[0:2] != b"MZ":
        raise ValueError(f"{path}: missing MZ DOS signature")
    (e_lfanew,) = struct.unpack_from("<I", data, PE_SIGNATURE_OFFSET_FIELD)
    if e_lfanew < SIGNATURE_END or e_lfanew > file_size - 4:
        raise ValueError(
            f"{path}: invalid or cramped e_lfanew=0x{e_lfanew:x} "
            f"(need 0x{SIGNATURE_END:x} <= e_lfanew <= 0x{file_size - 4:x})"
        )
    if data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        raise ValueError(f"{path}: missing PE\\0\\0 signature at offset 0x{e_lfanew:x}")
    return e_lfanew


def has_wine_builtin_signature(path: Path) -> bool:
    data = path.read_bytes()
    _validate_pe_header(data, path)
    return data[SIGNATURE_OFFSET:SIGNATURE_END] == WINE_BUILTIN_SIGNATURE


def stamp_wine_builtin(path: Path) -> None:
    if not path.is_file():
        raise FileNotFoundError(f"PE file not found: {path}")
    data = bytearray(path.read_bytes())
    _validate_pe_header(data, path)
    if data[SIGNATURE_OFFSET:SIGNATURE_END] != WINE_BUILTIN_SIGNATURE:
        data[SIGNATURE_OFFSET:SIGNATURE_END] = WINE_BUILTIN_SIGNATURE
        path.write_bytes(data)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Stamp or verify the 32-byte Wine builtin DLL signature in PE modules.",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify that all given PE files carry the exact Wine builtin signature.",
    )
    parser.add_argument(
        "--stamp",
        type=Path,
        default=None,
        help="Stamp output file to touch after stamping (ignored in --check mode).",
    )
    parser.add_argument("pe_paths", nargs="+", type=Path, help="PE DLL file(s) to process.")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    if args.check:
        failed = False
        for pe_path in args.pe_paths:
            try:
                ok = has_wine_builtin_signature(pe_path)
            except (OSError, ValueError) as exc:
                print(f"error: {exc}", file=sys.stderr)
                failed = True
                continue
            if not ok:
                print(f"error: {pe_path}: missing Wine builtin DLL signature", file=sys.stderr)
                failed = True
        return 1 if failed else 0

    for pe_path in args.pe_paths:
        try:
            stamp_wine_builtin(pe_path)
            if not has_wine_builtin_signature(pe_path):
                raise ValueError(f"{pe_path}: post-stamp Wine builtin signature check failed")
        except (OSError, ValueError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1

    if args.stamp is not None:
        args.stamp.parent.mkdir(parents=True, exist_ok=True)
        args.stamp.touch()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
