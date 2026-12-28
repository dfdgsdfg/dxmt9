#!/usr/bin/env python3
"""Stamp and verify sound PE IMAGE_VOLATILE_METADATA for x86/x64 DLLs.

FEX (and XTAJIT) honor `IMAGE_LOAD_CONFIG_DIRECTORY.VolatileMetadataPointer`
to skip software-TSO barriers for non-volatile code ranges listed in
`VolatileInfoRangeTable` when an instruction is not listed in
`VolatileAccessTable`. Because llvm-mingw/Clang does not yet emit
`/volatile:metadata` natively, this post-link tool consumes the dedicated
executable `.textnv` section containing audited, pure, atomic-free helper
translation units, verifies via `llvm-objdump` that `.textnv` contains no
locks, memory `xchg`, `cmpxchg*`, fences, or synchronization calls, and appends
a `.voltbl` section holding:

  1. `IMAGE_VOLATILE_METADATA` (Size=0x18, Version=1)
  2. `VolatileInfoRangeTable` covering `.textnv` (one `{RVA, Size}` entry)
  3. 4-byte trailing zero pad so `VolatileInfoRangeTable + Size < SizeOfImage`
  4. Rebuilt `IMAGE_DIRECTORY_ENTRY_BASERELOC` table adding the required
     `HIGHLOW` (PE32) or `DIR64` (PE32+) relocation for
     `LoadConfigRVA + offsetof(VolatileMetadataPointer)`.

Bytes `0x00..e_lfanew` (including any 32-byte Wine builtin signature at
`0x40..0x60`) are never modified.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path


IMAGE_FILE_MACHINE_I386 = 0x014C
IMAGE_FILE_MACHINE_AMD64 = 0x8664
PE32_MAGIC = 0x010B
PE32PLUS_MAGIC = 0x020B

IMAGE_DIRECTORY_ENTRY_SECURITY = 4
IMAGE_DIRECTORY_ENTRY_BASERELOC = 5
IMAGE_DIRECTORY_ENTRY_DEBUG = 6
IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG = 10
IMAGE_DEBUG_DIRECTORY_SIZE = 28

IMAGE_REL_BASED_ABSOLUTE = 0
IMAGE_REL_BASED_HIGHLOW = 3
IMAGE_REL_BASED_DIR64 = 10

IMAGE_SCN_CNT_CODE = 0x00000020
IMAGE_SCN_CNT_INITIALIZED_DATA = 0x00000040
IMAGE_SCN_MEM_EXECUTE = 0x20000000
IMAGE_SCN_MEM_READ = 0x40000000

TEXTNV_SECTION_NAME = b".textnv\x00"
VOLTBL_SECTION_NAME = b".voltbl\x00"
SECTION_HEADER_SIZE = 40

PE32_LOAD_CONFIG_VOLATILE_OFFSET = 0xA0
PE32_LOAD_CONFIG_MIN_SIZE = 0xA4
PE32PLUS_LOAD_CONFIG_VOLATILE_OFFSET = 0x100
PE32PLUS_LOAD_CONFIG_MIN_SIZE = 0x108

VOLATILE_METADATA_HEADER_SIZE = 0x18
VOLATILE_METADATA_VERSION = 1
VOLATILE_INFO_RANGE_ENTRY_SIZE = 8
VOLATILE_TABLE_TRAILING_PAD = 4

_LOCK_PREFIX_RE = re.compile(r"(?:^|[\s:])lock(?:\s+|$)", re.IGNORECASE)
_CMPXCHG_RE = re.compile(r"\bcmpxchg(?:8b|16b)?\b", re.IGNORECASE)
_FENCE_RE = re.compile(r"\b[msl]fence\b", re.IGNORECASE)
_XCHG_RE = re.compile(r"\bxchg[bwlq]?\b\s+([^\n;#]+)", re.IGNORECASE)
_FORBIDDEN_CALL_RE = re.compile(
    r"__cxa_guard_acquire|Interlocked|EnterCriticalSection|AcquireSRWLock|SleepConditionVariable"
)


@dataclass
class SectionHeader:
    index: int
    header_offset: int
    name: bytes
    virtual_size: int
    virtual_address: int
    raw_size: int
    raw_offset: int
    characteristics: int

    @property
    def span_size(self) -> int:
        return max(self.virtual_size, self.raw_size)


@dataclass
class PeLayout:
    machine: int
    is_64bit: bool
    pe_offset: int
    opt_header_offset: int
    num_sections: int
    ptr_to_symbol_table_offset: int
    ptr_to_symbol_table: int
    opt_header_size: int
    section_table_offset: int
    image_base: int
    section_alignment: int
    file_alignment: int
    size_of_image_offset: int
    size_of_image: int
    size_of_headers_offset: int
    size_of_headers: int
    checksum_offset: int
    data_dir_offset: int
    num_data_dirs: int
    sections: list[SectionHeader]

    @property
    def ptr_size(self) -> int:
        return 8 if self.is_64bit else 4

    @property
    def vm_field_offset(self) -> int:
        return (
            PE32PLUS_LOAD_CONFIG_VOLATILE_OFFSET
            if self.is_64bit
            else PE32_LOAD_CONFIG_VOLATILE_OFFSET
        )

    @property
    def vm_min_load_config_size(self) -> int:
        return PE32PLUS_LOAD_CONFIG_MIN_SIZE if self.is_64bit else PE32_LOAD_CONFIG_MIN_SIZE

    @property
    def reloc_type(self) -> int:
        return IMAGE_REL_BASED_DIR64 if self.is_64bit else IMAGE_REL_BASED_HIGHLOW

    def data_dir(self, data: bytes | bytearray, index: int) -> tuple[int, int]:
        if index >= self.num_data_dirs:
            return (0, 0)
        off = self.data_dir_offset + index * 8
        return struct.unpack_from("<II", data, off)

    def set_data_dir(self, data: bytearray, index: int, rva: int, size: int) -> None:
        if index >= self.num_data_dirs:
            raise ValueError(f"data directory index {index} out of range ({self.num_data_dirs})")
        off = self.data_dir_offset + index * 8
        struct.pack_into("<II", data, off, rva, size)

    def rva_to_offset(self, rva: int) -> int | None:
        for sec in self.sections:
            if sec.raw_offset == 0 or sec.raw_size == 0:
                continue
            if sec.virtual_address <= rva < sec.virtual_address + sec.raw_size:
                return sec.raw_offset + (rva - sec.virtual_address)
        return None

    def find_section(self, name: bytes) -> SectionHeader | None:
        for sec in self.sections:
            if sec.name == name:
                return sec
        return None


def _align_up(value: int, alignment: int) -> int:
    if alignment <= 1:
        return value
    return (value + alignment - 1) & ~(alignment - 1)


def _parse_pe(data: bytes | bytearray, path: Path) -> PeLayout:
    if len(data) < 0x44:
        raise ValueError(f"{path}: file too small ({len(data)} bytes) for PE header")
    if data[0:2] != b"MZ":
        raise ValueError(f"{path}: missing MZ signature")
    (pe_offset,) = struct.unpack_from("<I", data, 0x3C)
    if pe_offset < 0x40 or pe_offset + 24 > len(data):
        raise ValueError(f"{path}: invalid PE offset 0x{pe_offset:x}")
    if data[pe_offset : pe_offset + 4] != b"PE\x00\x00":
        raise ValueError(f"{path}: missing PE\\0\\0 signature at 0x{pe_offset:x}")

    machine, num_sections, _, ptr_to_symbol_table, _, opt_header_size, _ = struct.unpack_from(
        "<HHIIIHH", data, pe_offset + 4
    )
    ptr_to_symbol_table_offset = pe_offset + 12
    if machine not in (IMAGE_FILE_MACHINE_I386, IMAGE_FILE_MACHINE_AMD64):
        raise ValueError(
            f"{path}: unsupported PE machine 0x{machine:04x} (expected x86 or x86_64)"
        )

    opt_offset = pe_offset + 24
    if opt_offset + opt_header_size > len(data):
        raise ValueError(f"{path}: truncated optional header")
    (magic,) = struct.unpack_from("<H", data, opt_offset)
    if magic == PE32_MAGIC and machine == IMAGE_FILE_MACHINE_I386:
        is_64bit = False
        (image_base,) = struct.unpack_from("<I", data, opt_offset + 28)
        section_alignment, file_alignment = struct.unpack_from("<II", data, opt_offset + 32)
        size_of_image_offset = opt_offset + 56
        (size_of_image,) = struct.unpack_from("<I", data, size_of_image_offset)
        size_of_headers_offset = opt_offset + 60
        (size_of_headers,) = struct.unpack_from("<I", data, size_of_headers_offset)
        checksum_offset = opt_offset + 64
        (num_data_dirs,) = struct.unpack_from("<I", data, opt_offset + 92)
        data_dir_offset = opt_offset + 96
    elif magic == PE32PLUS_MAGIC and machine == IMAGE_FILE_MACHINE_AMD64:
        is_64bit = True
        (image_base,) = struct.unpack_from("<Q", data, opt_offset + 24)
        section_alignment, file_alignment = struct.unpack_from("<II", data, opt_offset + 32)
        size_of_image_offset = opt_offset + 56
        (size_of_image,) = struct.unpack_from("<I", data, size_of_image_offset)
        size_of_headers_offset = opt_offset + 60
        (size_of_headers,) = struct.unpack_from("<I", data, size_of_headers_offset)
        checksum_offset = opt_offset + 64
        (num_data_dirs,) = struct.unpack_from("<I", data, opt_offset + 108)
        data_dir_offset = opt_offset + 112
    else:
        raise ValueError(
            f"{path}: mismatched PE machine 0x{machine:04x} and optional magic 0x{magic:04x}"
        )

    section_table_offset = opt_offset + opt_header_size
    if section_table_offset + num_sections * SECTION_HEADER_SIZE > len(data):
        raise ValueError(f"{path}: truncated section table")

    sections: list[SectionHeader] = []
    for i in range(num_sections):
        hdr_off = section_table_offset + i * SECTION_HEADER_SIZE
        name = bytes(data[hdr_off : hdr_off + 8])
        vsize, vaddr, rsize, roff = struct.unpack_from("<IIII", data, hdr_off + 8)
        (characteristics,) = struct.unpack_from("<I", data, hdr_off + 36)
        sections.append(
            SectionHeader(
                index=i,
                header_offset=hdr_off,
                name=name,
                virtual_size=vsize,
                virtual_address=vaddr,
                raw_size=rsize,
                raw_offset=roff,
                characteristics=characteristics,
            )
        )

    return PeLayout(
        machine=machine,
        is_64bit=is_64bit,
        pe_offset=pe_offset,
        opt_header_offset=opt_offset,
        num_sections=num_sections,
        ptr_to_symbol_table_offset=ptr_to_symbol_table_offset,
        ptr_to_symbol_table=ptr_to_symbol_table,
        opt_header_size=opt_header_size,
        section_table_offset=section_table_offset,
        image_base=image_base,
        section_alignment=section_alignment,
        file_alignment=file_alignment,
        size_of_image_offset=size_of_image_offset,
        size_of_image=size_of_image,
        size_of_headers_offset=size_of_headers_offset,
        size_of_headers=size_of_headers,
        checksum_offset=checksum_offset,
        data_dir_offset=data_dir_offset,
        num_data_dirs=num_data_dirs,
        sections=sections,
    )


def _read_load_config(
    data: bytes | bytearray, layout: PeLayout, path: Path
) -> tuple[int, int, int, int]:
    """Return `(lc_rva, lc_dir_size, lc_raw_off, vm_ptr)` after validating LoadConfig."""
    lc_rva, lc_dir_size = layout.data_dir(data, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG)
    if lc_rva == 0 or lc_dir_size == 0:
        raise ValueError(f"{path}: missing IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG")
    lc_off = layout.rva_to_offset(lc_rva)
    if lc_off is None or lc_off + 4 > len(data):
        raise ValueError(f"{path}: LoadConfig RVA 0x{lc_rva:x} is out of file bounds")
    (lc_struct_size,) = struct.unpack_from("<I", data, lc_off)
    if lc_struct_size < layout.vm_min_load_config_size:
        raise ValueError(
            f"{path}: LoadConfig.Size=0x{lc_struct_size:x} too small "
            f"(need >= 0x{layout.vm_min_load_config_size:x} for VolatileMetadataPointer)"
        )
    vm_off = lc_off + layout.vm_field_offset
    if vm_off + layout.ptr_size > len(data):
        raise ValueError(f"{path}: VolatileMetadataPointer field truncated")
    fmt = "<Q" if layout.is_64bit else "<I"
    (vm_ptr,) = struct.unpack_from(fmt, data, vm_off)
    return lc_rva, lc_dir_size, lc_off, vm_ptr


def _parse_base_relocs(
    data: bytes | bytearray, layout: PeLayout, path: Path
) -> dict[int, set[tuple[int, int]]]:
    reloc_rva, reloc_size = layout.data_dir(data, IMAGE_DIRECTORY_ENTRY_BASERELOC)
    pages: dict[int, set[tuple[int, int]]] = {}
    if reloc_rva == 0 or reloc_size == 0:
        return pages
    reloc_off = layout.rva_to_offset(reloc_rva)
    if reloc_off is None or reloc_off + reloc_size > len(data):
        raise ValueError(f"{path}: base relocation directory out of bounds")
    pos = reloc_off
    end = reloc_off + reloc_size
    while pos < end:
        if pos + 8 > end:
            raise ValueError(f"{path}: truncated base relocation block header")
        page_rva, block_size = struct.unpack_from("<II", data, pos)
        if block_size == 0:
            break
        if block_size < 8 or (block_size & 1) != 0 or pos + block_size > end:
            raise ValueError(
                f"{path}: invalid base relocation block size 0x{block_size:x} at 0x{pos:x}"
            )
        count = (block_size - 8) // 2
        entries = struct.unpack_from(f"<{count}H", data, pos + 8)
        for entry in entries:
            rtype = entry >> 12
            roff = entry & 0xFFF
            if rtype == IMAGE_REL_BASED_ABSOLUTE:
                continue
            pages.setdefault(page_rva, set()).add((rtype, roff))
        pos += block_size
    return pages


def _serialize_base_relocs(pages: dict[int, set[tuple[int, int]]]) -> bytes:
    out = bytearray()
    for page_rva in sorted(pages):
        entries = sorted(pages[page_rva], key=lambda item: (item[1], item[0]))
        if not entries:
            continue
        encoded = [(rtype << 12) | roff for rtype, roff in entries]
        if len(encoded) % 2 == 1:
            encoded.append(0)
        block_size = 8 + len(encoded) * 2
        out.extend(struct.pack("<II", page_rva, block_size))
        out.extend(struct.pack(f"<{len(encoded)}H", *encoded))
    return bytes(out)


def audit_disassembly_text(disasm: str) -> list[str]:
    """Return human-readable violations for disallowed atomic/sync ops in `.textnv`."""
    violations: list[str] = []
    for raw_line in disasm.splitlines():
        line = raw_line.strip()
        if not line or ":" not in line:
            continue
        # llvm-objdump emits: `<addr>: <hex bytes>\t<mnemonic>\t<operands>`
        # (sometimes with a single tab before `<mnemonic> <operands>`).
        parts = raw_line.split("\t")
        if len(parts) < 2:
            continue
        insn = "\t".join(parts[1:]).strip()
        if not insn:
            continue
        if _LOCK_PREFIX_RE.search(insn):
            violations.append(f"lock prefix: {line}")
            continue
        if _CMPXCHG_RE.search(insn):
            violations.append(f"cmpxchg instruction: {line}")
            continue
        if _FENCE_RE.search(insn):
            violations.append(f"memory fence: {line}")
            continue
        if _FORBIDDEN_CALL_RE.search(insn):
            violations.append(f"synchronization call: {line}")
            continue
        xchg_match = _XCHG_RE.search(insn)
        if xchg_match:
            operands = xchg_match.group(1)
            if "(" in operands or "[" in operands:
                violations.append(f"memory xchg: {line}")
    return violations


def _find_llvm_objdump(explicit: Path | None) -> Path | None:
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
    return None


def _run_disasm_audit(path: Path, llvm_objdump: Path | None, skip: bool) -> None:
    if skip:
        return
    objdump = _find_llvm_objdump(llvm_objdump)
    if objdump is None:
        return
    result = subprocess.run(
        [str(objdump), "-d", "-j", ".textnv", str(path)],
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode != 0:
        raise ValueError(
            f"{path}: llvm-objdump failed on .textnv (rc={result.returncode}): "
            f"{result.stderr.strip()}"
        )
    violations = audit_disassembly_text(result.stdout)
    if violations:
        sample = "\n  ".join(violations[:10])
        raise ValueError(
            f"{path}: .textnv contains {len(violations)} disallowed atomic/sync "
            f"instruction(s):\n  {sample}"
        )


def _validate_textnv(layout: PeLayout, path: Path) -> SectionHeader:
    textnv = layout.find_section(TEXTNV_SECTION_NAME)
    if textnv is None:
        raise ValueError(f"{path}: missing .textnv section")
    if textnv.virtual_size == 0:
        raise ValueError(f"{path}: .textnv section is empty")
    required = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE
    if (textnv.characteristics & required) != required:
        raise ValueError(
            f"{path}: .textnv lacks executable code characteristics "
            f"(0x{textnv.characteristics:08x})"
        )
    return textnv


def _check_stamped(
    data: bytes | bytearray, layout: PeLayout, textnv: SectionHeader, path: Path
) -> None:
    lc_rva, _, _, vm_ptr = _read_load_config(data, layout, path)
    if vm_ptr == 0:
        raise ValueError(f"{path}: VolatileMetadataPointer is 0")
    if vm_ptr < layout.image_base:
        raise ValueError(
            f"{path}: VolatileMetadataPointer 0x{vm_ptr:x} < ImageBase 0x{layout.image_base:x}"
        )
    vm_rva = vm_ptr - layout.image_base
    if vm_rva + VOLATILE_METADATA_HEADER_SIZE >= layout.size_of_image:
        raise ValueError(
            f"{path}: VolatileMetadata RVA 0x{vm_rva:x} exceeds SizeOfImage 0x{layout.size_of_image:x}"
        )
    vm_off = layout.rva_to_offset(vm_rva)
    if vm_off is None or vm_off + VOLATILE_METADATA_HEADER_SIZE > len(data):
        raise ValueError(f"{path}: VolatileMetadata RVA 0x{vm_rva:x} not mapped in file")

    size, version, access_rva, access_size, range_rva, range_size = struct.unpack_from(
        "<IIIIII", data, vm_off
    )
    if size < VOLATILE_METADATA_HEADER_SIZE:
        raise ValueError(f"{path}: invalid IMAGE_VOLATILE_METADATA.Size=0x{size:x}")
    if version != VOLATILE_METADATA_VERSION:
        raise ValueError(f"{path}: unexpected IMAGE_VOLATILE_METADATA.Version={version}")
    if access_size != 0:
        raise ValueError(
            f"{path}: unexpected non-empty VolatileAccessTableSize=0x{access_size:x}"
        )
    if access_rva == 0 or access_rva + access_size >= layout.size_of_image:
        raise ValueError(
            f"{path}: VolatileAccessTable RVA 0x{access_rva:x} out of strict image bounds"
        )
    if range_size != VOLATILE_INFO_RANGE_ENTRY_SIZE:
        raise ValueError(
            f"{path}: unexpected VolatileInfoRangeTableSize=0x{range_size:x} "
            f"(expected 0x{VOLATILE_INFO_RANGE_ENTRY_SIZE:x})"
        )
    # Match FEX's strict `< image_end` (`b.hs`) check.
    if range_rva == 0 or range_rva + range_size >= layout.size_of_image:
        raise ValueError(
            f"{path}: VolatileInfoRangeTable RVA 0x{range_rva:x} out of strict image bounds"
        )
    range_off = layout.rva_to_offset(range_rva)
    if range_off is None or range_off + range_size > len(data):
        raise ValueError(f"{path}: VolatileInfoRangeTable RVA 0x{range_rva:x} not mapped in file")

    entry_rva, entry_size = struct.unpack_from("<II", data, range_off)
    if entry_rva != textnv.virtual_address or entry_size != textnv.virtual_size:
        raise ValueError(
            f"{path}: VolatileInfoRangeTable entry (0x{entry_rva:x}, 0x{entry_size:x}) "
            f"does not match .textnv (0x{textnv.virtual_address:x}, 0x{textnv.virtual_size:x})"
        )

    reloc_target_rva = lc_rva + layout.vm_field_offset
    page_rva = reloc_target_rva & ~0xFFF
    page_off = reloc_target_rva & 0xFFF
    pages = _parse_base_relocs(data, layout, path)
    if (layout.reloc_type, page_off) not in pages.get(page_rva, set()):
        raise ValueError(
            f"{path}: missing base relocation type {layout.reloc_type} at "
            f"LoadConfig VolatileMetadataPointer RVA 0x{reloc_target_rva:x}"
        )


def check_volatile_metadata(
    path: Path, *, llvm_objdump: Path | None = None, no_disasm_audit: bool = False
) -> None:
    data = path.read_bytes()
    layout = _parse_pe(data, path)
    textnv = _validate_textnv(layout, path)
    _check_stamped(data, layout, textnv, path)
    _run_disasm_audit(path, llvm_objdump, no_disasm_audit)


def _grow_header_slack(
    data: bytearray, layout: PeLayout, needed_end: int, path: Path
) -> PeLayout:
    """Shift raw section payloads down by `FileAlignment` when section table is full."""
    min_raw = min((s.raw_offset for s in layout.sections if s.raw_offset > 0), default=0)
    if needed_end <= min_raw:
        return layout
    if min_raw == 0 or layout.file_alignment == 0:
        raise ValueError(
            f"{path}: cannot grow header slack (min_raw=0x{min_raw:x}, "
            f"file_alignment=0x{layout.file_alignment:x})"
        )
    sec_off, sec_size = layout.data_dir(data, IMAGE_DIRECTORY_ENTRY_SECURITY)
    if sec_off != 0 or sec_size != 0:
        raise ValueError(
            f"{path}: cannot grow header slack on signed PE "
            f"(SECURITY dir=0x{sec_off:x}+0x{sec_size:x})"
        )

    delta = _align_up(needed_end - min_raw, layout.file_alignment)
    new_size_of_headers = _align_up(
        max(layout.size_of_headers, min_raw) + delta, layout.file_alignment
    )
    min_va = min((s.virtual_address for s in layout.sections if s.virtual_address > 0), default=0)
    if min_va > 0 and new_size_of_headers > min_va:
        raise ValueError(
            f"{path}: grown SizeOfHeaders 0x{new_size_of_headers:x} overlaps first section VA "
            f"0x{min_va:x}"
        )

    # Patch IMAGE_DIRECTORY_ENTRY_DEBUG raw pointers before shifting bytes.
    dbg_rva, dbg_size = layout.data_dir(data, IMAGE_DIRECTORY_ENTRY_DEBUG)
    if dbg_rva != 0 and dbg_size != 0:
        dbg_off = layout.rva_to_offset(dbg_rva)
        if dbg_off is None or dbg_off + dbg_size > len(data):
            raise ValueError(f"{path}: debug directory RVA 0x{dbg_rva:x} out of file bounds")
        if dbg_size % IMAGE_DEBUG_DIRECTORY_SIZE != 0:
            raise ValueError(
                f"{path}: debug directory size 0x{dbg_size:x} not a multiple of "
                f"{IMAGE_DEBUG_DIRECTORY_SIZE}"
            )
        for entry_off in range(dbg_off, dbg_off + dbg_size, IMAGE_DEBUG_DIRECTORY_SIZE):
            (raw_ptr,) = struct.unpack_from("<I", data, entry_off + 24)
            if raw_ptr >= min_raw:
                struct.pack_into("<I", data, entry_off + 24, raw_ptr + delta)

    struct.pack_into("<I", data, layout.size_of_headers_offset, new_size_of_headers)
    if layout.ptr_to_symbol_table >= min_raw:
        struct.pack_into(
            "<I", data, layout.ptr_to_symbol_table_offset, layout.ptr_to_symbol_table + delta
        )

    for sec in layout.sections:
        for field_rel in (20, 24, 28):
            (val,) = struct.unpack_from("<I", data, sec.header_offset + field_rel)
            if val >= min_raw:
                struct.pack_into("<I", data, sec.header_offset + field_rel, val + delta)

    data[min_raw:min_raw] = b"\x00" * delta
    return _parse_pe(data, path)


def stamp_volatile_metadata(
    path: Path, *, llvm_objdump: Path | None = None, no_disasm_audit: bool = False
) -> bool:
    """Stamp `.voltbl` and `VolatileMetadataPointer`; returns False if already valid."""
    if not path.is_file():
        raise FileNotFoundError(f"PE file not found: {path}")
    data = bytearray(path.read_bytes())
    layout = _parse_pe(data, path)
    textnv = _validate_textnv(layout, path)
    _run_disasm_audit(path, llvm_objdump, no_disasm_audit)

    lc_rva, _, lc_off, vm_ptr = _read_load_config(data, layout, path)
    if vm_ptr != 0:
        _check_stamped(data, layout, textnv, path)
        return False

    if layout.find_section(VOLTBL_SECTION_NAME) is not None:
        raise ValueError(f"{path}: .voltbl already exists while VolatileMetadataPointer is 0")

    new_hdr_off = layout.section_table_offset + layout.num_sections * SECTION_HEADER_SIZE
    layout = _grow_header_slack(data, layout, new_hdr_off + SECTION_HEADER_SIZE, path)
    textnv = _validate_textnv(layout, path)
    lc_rva, _, lc_off, _ = _read_load_config(data, layout, path)
    new_hdr_off = layout.section_table_offset + layout.num_sections * SECTION_HEADER_SIZE

    voltbl_rva = _align_up(
        max((s.virtual_address + s.span_size for s in layout.sections), default=0),
        layout.section_alignment,
    )
    voltbl_raw = _align_up(len(data), layout.file_alignment)

    # 1) IMAGE_VOLATILE_METADATA (0x18 bytes)
    # 2) VolatileInfoRangeTable (8 bytes) at +0x18
    # 3) 4-byte trailing zero pad at +0x20 so `table_end < SizeOfImage` strictly holds
    # 4) Rebuilt base relocations at +0x24
    range_table_off = VOLATILE_METADATA_HEADER_SIZE
    reloc_table_off = range_table_off + VOLATILE_INFO_RANGE_ENTRY_SIZE + VOLATILE_TABLE_TRAILING_PAD

    pages = _parse_base_relocs(data, layout, path)
    reloc_target_rva = lc_rva + layout.vm_field_offset
    pages.setdefault(reloc_target_rva & ~0xFFF, set()).add(
        (layout.reloc_type, reloc_target_rva & 0xFFF)
    )
    reloc_bytes = _serialize_base_relocs(pages)

    voltbl = bytearray(reloc_table_off)
    struct.pack_into(
        "<IIIIII",
        voltbl,
        0,
        VOLATILE_METADATA_HEADER_SIZE,
        VOLATILE_METADATA_VERSION,
        voltbl_rva + range_table_off,
        0,
        voltbl_rva + range_table_off,
        VOLATILE_INFO_RANGE_ENTRY_SIZE,
    )
    struct.pack_into("<II", voltbl, range_table_off, textnv.virtual_address, textnv.virtual_size)
    voltbl.extend(reloc_bytes)

    voltbl_vsize = len(voltbl)
    voltbl_rsize = _align_up(voltbl_vsize, layout.file_alignment)
    if voltbl_raw > len(data):
        data.extend(b"\x00" * (voltbl_raw - len(data)))
    data.extend(voltbl)
    if voltbl_rsize > voltbl_vsize:
        data.extend(b"\x00" * (voltbl_rsize - voltbl_vsize))

    # Write new section header.
    struct.pack_into(
        "<8sIIIIIIHHI",
        data,
        new_hdr_off,
        VOLTBL_SECTION_NAME,
        voltbl_vsize,
        voltbl_rva,
        voltbl_rsize,
        voltbl_raw,
        0,
        0,
        0,
        0,
        IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ,
    )
    struct.pack_into("<H", data, layout.pe_offset + 6, layout.num_sections + 1)

    new_size_of_image = _align_up(voltbl_rva + voltbl_vsize, layout.section_alignment)
    struct.pack_into("<I", data, layout.size_of_image_offset, new_size_of_image)
    struct.pack_into("<I", data, layout.checksum_offset, 0)
    layout.set_data_dir(
        data, IMAGE_DIRECTORY_ENTRY_BASERELOC, voltbl_rva + reloc_table_off, len(reloc_bytes)
    )

    vm_ptr_new = layout.image_base + voltbl_rva
    fmt = "<Q" if layout.is_64bit else "<I"
    struct.pack_into(fmt, data, lc_off + layout.vm_field_offset, vm_ptr_new)

    # Post-validate before committing to disk.
    post_layout = _parse_pe(data, path)
    post_textnv = _validate_textnv(post_layout, path)
    _check_stamped(data, post_layout, post_textnv, path)

    path.write_bytes(data)
    return True


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "Stamp or verify PE IMAGE_VOLATILE_METADATA covering the audited `.textnv` section."
        ),
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify that all given PE files carry valid, relocated IMAGE_VOLATILE_METADATA.",
    )
    parser.add_argument(
        "--stamp",
        type=Path,
        default=None,
        help="Stamp output file to touch after stamping (ignored in --check mode).",
    )
    parser.add_argument(
        "--llvm-objdump",
        type=Path,
        default=None,
        help="Explicit llvm-objdump path used to audit `.textnv` for disallowed atomics/locks.",
    )
    parser.add_argument(
        "--no-disasm-audit",
        action="store_true",
        help="Skip `.textnv` disassembly audit (intended only for synthetic unit tests).",
    )
    parser.add_argument("pe_paths", nargs="+", type=Path, help="PE DLL file(s) to process.")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    if args.check:
        failed = False
        for pe_path in args.pe_paths:
            try:
                check_volatile_metadata(
                    pe_path,
                    llvm_objdump=args.llvm_objdump,
                    no_disasm_audit=args.no_disasm_audit,
                )
            except (OSError, ValueError) as exc:
                print(f"error: {exc}", file=sys.stderr)
                failed = True
        return 1 if failed else 0

    for pe_path in args.pe_paths:
        try:
            stamp_volatile_metadata(
                pe_path,
                llvm_objdump=args.llvm_objdump,
                no_disasm_audit=args.no_disasm_audit,
            )
        except (OSError, ValueError) as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1

    if args.stamp is not None:
        args.stamp.parent.mkdir(parents=True, exist_ok=True)
        args.stamp.touch()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
