#!/usr/bin/env python3
from __future__ import annotations

import importlib.util
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "scripts" / "tools" / "stamp_volatile_metadata.py"
BUILTIN_SCRIPT = REPO_ROOT / "scripts" / "tools" / "stamp_wine_builtin.py"

SPEC = importlib.util.spec_from_file_location("stamp_volatile_metadata", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
SVM = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = SVM
SPEC.loader.exec_module(SVM)


def build_synthetic_pe(
    path: Path,
    *,
    is_64bit: bool,
    with_builtin_sig: bool = False,
    same_page_reloc: bool = False,
    textnv_chars: int = SVM.IMAGE_SCN_CNT_CODE | SVM.IMAGE_SCN_MEM_EXECUTE,
    include_textnv: bool = True,
    pe_off: int = 0x80,
    extra_dummy_sections: int = 0,
    with_debug_dir: bool = False,
    with_coff_symtab: bool = False,
) -> None:
    file_align = 0x200
    sec_align = 0x1000
    image_base = 0x180000000 if is_64bit else 0x10000000
    machine = SVM.IMAGE_FILE_MACHINE_AMD64 if is_64bit else SVM.IMAGE_FILE_MACHINE_I386
    magic = SVM.PE32PLUS_MAGIC if is_64bit else SVM.PE32_MAGIC
    opt_size = 0xF0 if is_64bit else 0xE0

    sections: list[tuple[bytes, int, int, bytes, int]] = [
        (b".text\x00\x00\x00", 0x1000, 0x100, b"\xC3" * 0x100, SVM.IMAGE_SCN_CNT_CODE | SVM.IMAGE_SCN_MEM_EXECUTE),
    ]
    next_rva = 0x2000
    if include_textnv:
        sections.append((b".textnv\x00", next_rva, 0x120, b"\x90" * 0x120, textnv_chars))
        next_rva += 0x1000

    rdata_rva = next_rva
    lc_size = 0x138 if is_64bit else 0xBC
    rdata = bytearray(lc_size)
    struct.pack_into("<I", rdata, 0, lc_size)
    dbg_entry_rel = 0
    dbg_marker_rel = 0
    if with_debug_dir:
        dbg_entry_rel = len(rdata)
        rdata.extend(b"\x00" * SVM.IMAGE_DEBUG_DIRECTORY_SIZE)
        dbg_marker_rel = len(rdata)
        rdata.extend(b"RSDS_TEST_MARK")
    sections.append((b".rdata\x00\x00", rdata_rva, len(rdata), bytes(rdata), SVM.IMAGE_SCN_CNT_INITIALIZED_DATA | SVM.IMAGE_SCN_MEM_READ))
    next_rva += 0x1000

    reloc_rva = next_rva
    # Place one existing relocation on either LoadConfig's page or .text's page.
    existing_page = rdata_rva if same_page_reloc else 0x1000
    existing_rtype = SVM.IMAGE_REL_BASED_DIR64 if is_64bit else SVM.IMAGE_REL_BASED_HIGHLOW
    reloc = struct.pack("<IIHH", existing_page, 12, (existing_rtype << 12) | 0x10, 0)
    sections.append((b".reloc\x00\x00", reloc_rva, len(reloc), reloc, SVM.IMAGE_SCN_CNT_INITIALIZED_DATA | SVM.IMAGE_SCN_MEM_READ))
    next_rva += 0x1000

    for idx in range(extra_dummy_sections):
        name = f".pad{idx:02d}".encode("ascii").ljust(8, b"\x00")
        sections.append((name, next_rva, 0x10, b"\x00" * 0x10, SVM.IMAGE_SCN_CNT_INITIALIZED_DATA | SVM.IMAGE_SCN_MEM_READ))
        next_rva += 0x1000

    # Headers fit in 0x400 so there is ample slack for adding .voltbl unless extra sections fill it.
    headers_raw = 0x400
    buf = bytearray(headers_raw)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, pe_off)
    if with_builtin_sig:
        buf[0x40:0x60] = b"Wine builtin DLL" + b"\x00" * 16

    buf[pe_off : pe_off + 4] = b"PE\x00\x00"
    struct.pack_into("<HHIIIHH", buf, pe_off + 4, machine, len(sections), 0, 0, 0, opt_size, 0x2000)

    opt_off = pe_off + 24
    struct.pack_into("<H", buf, opt_off, magic)
    if is_64bit:
        struct.pack_into("<Q", buf, opt_off + 24, image_base)
        struct.pack_into("<II", buf, opt_off + 32, sec_align, file_align)
        struct.pack_into("<I", buf, opt_off + 56, next_rva)
        struct.pack_into("<I", buf, opt_off + 60, headers_raw)
        struct.pack_into("<I", buf, opt_off + 108, 16)
        dd_off = opt_off + 112
    else:
        struct.pack_into("<I", buf, opt_off + 28, image_base)
        struct.pack_into("<II", buf, opt_off + 32, sec_align, file_align)
        struct.pack_into("<I", buf, opt_off + 56, next_rva)
        struct.pack_into("<I", buf, opt_off + 60, headers_raw)
        struct.pack_into("<I", buf, opt_off + 92, 16)
        dd_off = opt_off + 96

    struct.pack_into("<II", buf, dd_off + SVM.IMAGE_DIRECTORY_ENTRY_BASERELOC * 8, reloc_rva, len(reloc))
    struct.pack_into("<II", buf, dd_off + SVM.IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG * 8, rdata_rva, lc_size)
    if with_debug_dir:
        struct.pack_into(
            "<II",
            buf,
            dd_off + SVM.IMAGE_DIRECTORY_ENTRY_DEBUG * 8,
            rdata_rva + dbg_entry_rel,
            SVM.IMAGE_DEBUG_DIRECTORY_SIZE,
        )

    sec_tbl_off = opt_off + opt_size
    cur_raw = headers_raw
    rdata_raw_off = 0
    for idx, (name, vaddr, vsize, payload, chars) in enumerate(sections):
        rsize = SVM._align_up(len(payload), file_align)
        if name == b".rdata\x00\x00":
            rdata_raw_off = cur_raw
        struct.pack_into(
            "<8sIIIIIIHHI",
            buf,
            sec_tbl_off + idx * 40,
            name,
            vsize,
            vaddr,
            rsize,
            cur_raw,
            0,
            0,
            0,
            0,
            chars,
        )
        buf.extend(payload)
        if rsize > len(payload):
            buf.extend(b"\x00" * (rsize - len(payload)))
        cur_raw += rsize

    if with_debug_dir:
        dbg_raw_off = rdata_raw_off + dbg_entry_rel
        marker_raw_off = rdata_raw_off + dbg_marker_rel
        struct.pack_into(
            "<IIHHIIII",
            buf,
            dbg_raw_off,
            0,
            0,
            0,
            0,
            2,  # IMAGE_DEBUG_TYPE_CODEVIEW
            len(b"RSDS_TEST_MARK"),
            rdata_rva + dbg_marker_rel,
            marker_raw_off,
        )

    if with_coff_symtab:
        symtab_off = len(buf)
        buf.extend(b"COFFSYMS")
        struct.pack_into("<I", buf, pe_off + 12, symtab_off)

    path.write_bytes(buf)


class StampVolatileMetadataTests(unittest.TestCase):
    def _assert_roundtrip(self, is_64bit: bool, with_builtin_sig: bool, same_page_reloc: bool) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dll = root / "d3d9.dll"
            stamp = root / "d3d9.dll.volmeta"
            build_synthetic_pe(
                dll,
                is_64bit=is_64bit,
                with_builtin_sig=with_builtin_sig,
                same_page_reloc=same_page_reloc,
            )

            # Unstamped PE must fail --check.
            pre_check = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--check", "--no-disasm-audit", str(dll)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(pre_check.returncode, 0)

            # Stamp once.
            res = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--no-disasm-audit", "--stamp", str(stamp), str(dll)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertTrue(stamp.is_file())

            # --check must pass.
            chk = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--check", "--no-disasm-audit", str(dll)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(chk.returncode, 0, msg=chk.stderr)

            # Verify Wine builtin signature is untouched.
            if with_builtin_sig:
                sig_chk = subprocess.run(
                    [sys.executable, str(BUILTIN_SCRIPT), "--check", str(dll)],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(sig_chk.returncode, 0, msg=sig_chk.stderr)

            # Inspect stamped PE structure directly.
            data = dll.read_bytes()
            layout = SVM._parse_pe(data, dll)
            textnv = layout.find_section(SVM.TEXTNV_SECTION_NAME)
            voltbl = layout.find_section(SVM.VOLTBL_SECTION_NAME)
            self.assertIsNotNone(textnv)
            self.assertIsNotNone(voltbl)
            assert textnv is not None and voltbl is not None

            lc_rva, _, _, vm_ptr = SVM._read_load_config(data, layout, dll)
            self.assertEqual(vm_ptr, layout.image_base + voltbl.virtual_address)
            vm_off = layout.rva_to_offset(voltbl.virtual_address)
            assert vm_off is not None
            size, version, access_rva, access_size, range_rva, range_size = struct.unpack_from(
                "<IIIIII", data, vm_off
            )
            self.assertEqual(size, 0x18)
            self.assertEqual(version, 1)
            self.assertEqual(access_size, 0)
            self.assertEqual(range_size, 8)
            self.assertLess(access_rva, layout.size_of_image)
            self.assertLess(range_rva + range_size, layout.size_of_image)

            # Verify original relocation is preserved alongside the new VM pointer relocation.
            pages = SVM._parse_base_relocs(data, layout, dll)
            expected_existing_page = lc_rva if same_page_reloc else 0x1000
            self.assertIn((layout.reloc_type, 0x10), pages[expected_existing_page])
            target_rva = lc_rva + layout.vm_field_offset
            self.assertIn((layout.reloc_type, target_rva & 0xFFF), pages[target_rva & ~0xFFF])

            # Second stamp must be idempotent (bytes unchanged, single .voltbl section).
            bytes_after_first = dll.read_bytes()
            res2 = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--no-disasm-audit", str(dll)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res2.returncode, 0, msg=res2.stderr)
            self.assertEqual(dll.read_bytes(), bytes_after_first)

    def test_stamp_pe32_and_pe32plus_variants(self) -> None:
        self._assert_roundtrip(is_64bit=False, with_builtin_sig=False, same_page_reloc=False)
        self._assert_roundtrip(is_64bit=False, with_builtin_sig=True, same_page_reloc=True)
        self._assert_roundtrip(is_64bit=True, with_builtin_sig=False, same_page_reloc=False)
        self._assert_roundtrip(is_64bit=True, with_builtin_sig=True, same_page_reloc=True)

    def test_stamp_grows_header_slack_when_section_table_full(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dll = root / "d3d9.dll"
            # 16 sections with pe_off=0x78 puts section table end at 0x170 + 16*0x28 = 0x3F0,
            # so appending .voltbl needs 0x418 > 0x400 and forces +0x200 header-slack growth.
            build_synthetic_pe(
                dll,
                is_64bit=False,
                with_builtin_sig=True,
                pe_off=0x78,
                extra_dummy_sections=12,
                with_debug_dir=True,
                with_coff_symtab=True,
            )
            pre_layout = SVM._parse_pe(dll.read_bytes(), dll)
            self.assertEqual(pre_layout.num_sections, 16)
            self.assertEqual(pre_layout.size_of_headers, 0x400)
            pre_raw_offsets = {s.name: s.raw_offset for s in pre_layout.sections}

            changed = SVM.stamp_volatile_metadata(dll, no_disasm_audit=True)
            self.assertTrue(changed)
            SVM.check_volatile_metadata(dll, no_disasm_audit=True)

            sig_chk = subprocess.run(
                [sys.executable, str(BUILTIN_SCRIPT), "--check", str(dll)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(sig_chk.returncode, 0, msg=sig_chk.stderr)

            data = dll.read_bytes()
            post_layout = SVM._parse_pe(data, dll)
            self.assertEqual(post_layout.size_of_headers, 0x600)
            self.assertEqual(post_layout.num_sections, 17)
            for name, old_off in pre_raw_offsets.items():
                sec = post_layout.find_section(name)
                self.assertIsNotNone(sec)
                assert sec is not None
                self.assertEqual(sec.raw_offset, old_off + 0x200)

            self.assertEqual(
                data[post_layout.ptr_to_symbol_table : post_layout.ptr_to_symbol_table + 8],
                b"COFFSYMS",
            )
            dbg_rva, dbg_size = post_layout.data_dir(data, SVM.IMAGE_DIRECTORY_ENTRY_DEBUG)
            self.assertEqual(dbg_size, SVM.IMAGE_DEBUG_DIRECTORY_SIZE)
            dbg_off = post_layout.rva_to_offset(dbg_rva)
            assert dbg_off is not None
            (dbg_raw_ptr,) = struct.unpack_from("<I", data, dbg_off + 24)
            self.assertEqual(
                data[dbg_raw_ptr : dbg_raw_ptr + len(b"RSDS_TEST_MARK")],
                b"RSDS_TEST_MARK",
            )

            # Second stamp must be idempotent.
            self.assertFalse(SVM.stamp_volatile_metadata(dll, no_disasm_audit=True))
            self.assertEqual(dll.read_bytes(), data)

    def test_check_rejects_corrupted_metadata(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dll = root / "d3d9.dll"
            build_synthetic_pe(dll, is_64bit=False, with_builtin_sig=True)
            SVM.stamp_volatile_metadata(dll, no_disasm_audit=True)

            # 1) Corrupt base reloc directory to simulate missing VM pointer reloc.
            data = bytearray(dll.read_bytes())
            layout = SVM._parse_pe(data, dll)
            layout.set_data_dir(data, SVM.IMAGE_DIRECTORY_ENTRY_BASERELOC, 0, 0)
            bad_reloc = root / "bad_reloc.dll"
            bad_reloc.write_bytes(data)
            with self.assertRaisesRegex(ValueError, "missing base relocation"):
                SVM.check_volatile_metadata(bad_reloc, no_disasm_audit=True)

            # 2) Out-of-bounds VolatileMetadataPointer.
            data2 = bytearray(dll.read_bytes())
            layout2 = SVM._parse_pe(data2, dll)
            _, _, lc_off, _ = SVM._read_load_config(data2, layout2, dll)
            struct.pack_into("<I", data2, lc_off + layout2.vm_field_offset, layout2.image_base + layout2.size_of_image)
            bad_oob = root / "bad_oob.dll"
            bad_oob.write_bytes(data2)
            with self.assertRaisesRegex(ValueError, "exceeds SizeOfImage"):
                SVM.check_volatile_metadata(bad_oob, no_disasm_audit=True)

            # 3) Non-executable .textnv section.
            non_exec = root / "non_exec.dll"
            build_synthetic_pe(
                non_exec,
                is_64bit=False,
                textnv_chars=SVM.IMAGE_SCN_CNT_INITIALIZED_DATA | SVM.IMAGE_SCN_MEM_READ,
            )
            with self.assertRaisesRegex(ValueError, "lacks executable code"):
                SVM.stamp_volatile_metadata(non_exec, no_disasm_audit=True)

    def test_disassembly_safety_audit(self) -> None:
        safe = "\n".join(
            [
                "10001000: 8b 44 24 04\tmovl\t0x4(%esp), %eax",
                "10001004: 87 c1\txchgl\t%ecx, %eax",
                "10001006: f3 0f 58 c1\taddss\t%xmm1, %xmm0",
                "1000100a: c3\tretl",
            ]
        )
        self.assertEqual(SVM.audit_disassembly_text(safe), [])

        cases = [
            ("10001000: f0 01 01\tlock addl\t%eax, (%ecx)", "lock prefix"),
            ("10001000: f0 0f c7 0e\tlock cmpxchg8b\t(%esi)", "lock prefix"),
            ("10001000: 0f c7 0e\tcmpxchg8b\t(%esi)", "cmpxchg"),
            ("10001000: 87 01\txchgl\t%eax, (%ecx)", "memory xchg"),
            ("10001000: 0f ae f0\tmfence", "memory fence"),
            ("10001000: e8 10 00 00 00\tcalll\t0x10001015 <___cxa_guard_acquire>", "synchronization call"),
        ]
        for line, expected in cases:
            violations = SVM.audit_disassembly_text(line)
            self.assertEqual(len(violations), 1, msg=f"expected 1 violation for {line!r}, got {violations}")
            self.assertIn(expected, violations[0])


if __name__ == "__main__":
    unittest.main()
