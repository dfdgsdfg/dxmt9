#!/usr/bin/env python3
"""Unit tests for agents/skills/binprobe/scripts/probe_pe_d3d9.py."""

from __future__ import annotations

import importlib.util
import io
import json
import pathlib
import struct
import tempfile
import unittest
from contextlib import redirect_stdout

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "agents/skills/binprobe/scripts/probe_pe_d3d9.py"

SPEC = importlib.util.spec_from_file_location("probe_pe_d3d9", SCRIPT_PATH)
assert SPEC and SPEC.loader
probe = importlib.util.module_from_spec(SPEC)
import sys

sys.modules["probe_pe_d3d9"] = probe
SPEC.loader.exec_module(probe)


def build_synthetic_pe32(path: pathlib.Path) -> dict[str, int]:
    """Create a minimal valid PE32 image with .text, .rdata, imports, xrefs, and vtable."""
    image_base = 0x10000000
    pe_off = 0x80
    opt_size = 0xE0
    num_sections = 2

    # Raw layout: headers [0..0x200), .text [0x200..0x400), .rdata [0x400..0x600)
    buf = bytearray(0x600)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, pe_off)
    buf[pe_off : pe_off + 4] = b"PE\x00\x00"
    # COFF header: i386 (0x14c), 2 sections, optional header size 0xE0
    struct.pack_into("<HHIIIHH", buf, pe_off + 4, 0x14C, num_sections, 0, 0, 0, opt_size, 0x2102)
    opt_off = pe_off + 24
    struct.pack_into("<H", buf, opt_off, 0x10B)  # PE32 magic
    struct.pack_into("<I", buf, opt_off + 16, 0x1000)  # AddressOfEntryPoint
    struct.pack_into("<I", buf, opt_off + 28, image_base)  # ImageBase
    struct.pack_into("<I", buf, opt_off + 92, 16)  # NumberOfRvaAndSizes
    # DataDirectory[1] = Import Table at RVA 0x2080, size 40
    struct.pack_into("<II", buf, opt_off + 96 + 8, 0x2080, 40)

    sec_off = opt_off + opt_size
    # Section 0: .text (RVA 0x1000, raw 0x200, size 0x200, R-X)
    buf[sec_off : sec_off + 8] = b".text\x00\x00\x00"
    struct.pack_into("<IIII", buf, sec_off + 8, 0x200, 0x1000, 0x200, 0x200)
    struct.pack_into("<I", buf, sec_off + 36, 0x60000020)

    # Section 1: .rdata (RVA 0x2000, raw 0x400, size 0x200, R--)
    sec1 = sec_off + 40
    buf[sec1 : sec1 + 8] = b".rdata\x00\x00"
    struct.pack_into("<IIII", buf, sec1 + 8, 0x200, 0x2000, 0x200, 0x400)
    struct.pack_into("<I", buf, sec1 + 36, 0x40000040)

    # Place "effects\\rain\0" at .rdata+0x00 (RVA 0x2000, VA 0x10002000)
    rain_str_va = image_base + 0x2000
    buf[0x400 : 0x400 + 13] = b"effects\\rain\x00"
    # Place FourCC literals "DF24" and "GET4" in .rdata
    buf[0x420:0x424] = b"DF24"
    buf[0x424:0x428] = b"GET4"

    # Place a 3-slot vtable at .rdata+0x40 (RVA 0x2040, VA 0x10002040)
    vtable_va = image_base + 0x2040
    fn0_va = image_base + 0x1010
    fn1_va = image_base + 0x1050
    fn2_va = image_base + 0x1090
    struct.pack_into("<III", buf, 0x440, fn0_va, fn1_va, fn2_va)

    # Place an abs32 xref to rain_str_va inside .text+0x20 (RVA 0x1020, VA 0x10001020)
    xref_va = image_base + 0x1020
    struct.pack_into("<I", buf, 0x220, rain_str_va)

    # Minimal Import Directory at .rdata+0x80 (RVA 0x2080): d3d9.dll -> Direct3DCreate9
    # Descriptor: OriginalFirstThunk=0x20B0, Name=0x20C0, FirstThunk=0x20B0
    struct.pack_into("<IIIII", buf, 0x480, 0x20B0, 0, 0, 0x20C0, 0x20B0)
    # Thunk array at RVA 0x20B0: points to Hint/Name at RVA 0x20D0, then 0
    struct.pack_into("<II", buf, 0x4B0, 0x20D0, 0)
    # DLL name at RVA 0x20C0
    buf[0x4C0 : 0x4C0 + 9] = b"d3d9.dll\x00"
    # Hint/Name at RVA 0x20D0
    struct.pack_into("<H", buf, 0x4D0, 0)
    buf[0x4D2 : 0x4D2 + 16] = b"Direct3DCreate9\x00"

    path.write_bytes(bytes(buf))
    return {
        "rain_str_va": rain_str_va,
        "xref_va": xref_va,
        "vtable_va": vtable_va,
        "fn0_va": fn0_va,
        "fn1_va": fn1_va,
        "fn2_va": fn2_va,
    }


class TestProbePeD3d9(unittest.TestCase):
    def test_vtable_slot_tables_match_d3d9_com_abi(self) -> None:
        self.assertEqual(probe.D3D9_VTABLES["IDirect3DDevice9"][44], "SetTransform")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3DDevice9"][57], "SetRenderState")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3DDevice9"][82], "DrawIndexedPrimitive")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3DDevice9"][87], "SetVertexDeclaration")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3DDevice9"][100], "SetStreamSource")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3DDevice9"][104], "SetIndices")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3DDevice9"][118], "CreateQuery")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3D9"][10], "CheckDeviceFormat")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3D9"][14], "GetDeviceCaps")
        self.assertEqual(probe.D3D9_VTABLES["IDirect3D9"][16], "CreateDevice")

        hits_x86 = probe.decode_vtable_offset(0x148, ptr_size=4, iface_filter="device")
        self.assertEqual(hits_x86[0], ("IDirect3DDevice9", 82, "DrawIndexedPrimitive"))
        hits_x64 = probe.decode_vtable_offset(0x290, ptr_size=8, iface_filter="device")
        self.assertEqual(hits_x64[0], ("IDirect3DDevice9", 82, "DrawIndexedPrimitive"))

    def test_preflight_xref_and_vtable_on_synthetic_pe(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            pe_path = pathlib.Path(td) / "sample.dll"
            addrs = build_synthetic_pe32(pe_path)

            out = io.StringIO()
            with redirect_stdout(out):
                rc = probe.main(["preflight", str(pe_path), "--json"])
            self.assertEqual(rc, 0)
            rep = json.loads(out.getvalue())
            self.assertEqual(rep["format"], "PE32")
            self.assertEqual(rep["arch"], "x86")
            self.assertEqual(rep["d3d_imports"], {"d3d9.dll": ["Direct3DCreate9"]})
            self.assertEqual(rep["fourcc_hits"]["DF24"], 1)
            self.assertEqual(rep["fourcc_hits"]["GET4"], 1)
            self.assertEqual(rep["packed_warning_sections"], [])

            out = io.StringIO()
            with redirect_stdout(out):
                rc = probe.main(["xref", str(pe_path), "effects\\rain", "--json"])
            self.assertEqual(rc, 0)
            xrefs = json.loads(out.getvalue())
            self.assertEqual(len(xrefs), 1)
            self.assertEqual(xrefs[0]["va"], hex(addrs["rain_str_va"]))
            self.assertEqual(xrefs[0]["xrefs"][0]["va"], hex(addrs["xref_va"]))

            out = io.StringIO()
            with redirect_stdout(out):
                rc = probe.main(
                    ["vtable", str(pe_path), "--va", hex(addrs["vtable_va"]), "--count", "3", "--json"]
                )
            self.assertEqual(rc, 0)
            vt = json.loads(out.getvalue())
            self.assertEqual([r["target_va"] for r in vt], [hex(addrs["fn0_va"]), hex(addrs["fn1_va"]), hex(addrs["fn2_va"])])
            self.assertTrue(all(r["section"] == ".text" for r in vt))

    def test_disasm_annotation_filters_stack_and_annotates_com_and_enums(self) -> None:
        lines = [
            "100aa90c: 6a 16                 pushl $0x16",
            "100aa90f: 8b 82 e4 00 00 00     movl 0xe4(%edx), %eax",
            "100aa928: 8b 54 24 1c           movl 0x1c(%esp), %edx",
            "100aa92c: 8b 45 20              movl 0x20(%ebp), %eax",
            "100aaa0b: 6a 04                 pushl $0x4",
            "100aaa0e: 8b 81 48 01 00 00     movl 0x148(%ecx), %eax",
        ]
        annotated = probe.annotate_disasm_lines(lines, ptr_size=4)
        self.assertIn("Dev::SetRenderState", annotated[1])
        self.assertIn("D3DRS_CULLMODE(22)", annotated[1])
        self.assertNotIn(";;", annotated[2])  # %esp filtered out
        self.assertNotIn(";;", annotated[3])  # %ebp filtered out
        self.assertIn("Dev::DrawIndexedPrimitive", annotated[5])
        self.assertIn("D3DPT_TRIANGLELIST(4)", annotated[5])


if __name__ == "__main__":
    unittest.main()
