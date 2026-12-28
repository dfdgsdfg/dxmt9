#!/usr/bin/env python3
from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "scripts" / "check" / "audit_pe_i686_fex_codegen.py"

SPEC = importlib.util.spec_from_file_location("audit_pe_i686_fex_codegen", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
AUDIT = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = AUDIT
SPEC.loader.exec_module(AUDIT)


CLEAN_DISASM = """\
10001000 <__ZN14D3D9DeviceImpl8SetLightEmPK10_D3DLIGHT9@12>:
10001000: 66 0f 3a 0a c0 0a\troundss\t$0xa, %xmm0, %xmm0
10001006: 66 0f 3a 16 c2 01\tpextrd\t$0x1, %xmm0, %edx
1000100c: f0 0f c1 46 08\tlock\txaddl\t%eax, 0x8(%esi)
10001011: c2 0c 00\tretl\t$0xc

10002000 <__ZN14D3D9DeviceImpl13GetNPatchModeEv@4>:
10002000: d9 ee\tfldz
10002002: c2 04 00\tretl\t$0x4

10003000 <__ZN14D3D9DeviceImpl20DrawIndexedPrimitiveE17_D3DPRIMITIVETYPEijjjj@28>:
10003000: df 02\tfilds\t(%edx)
10003002: da 33\tfidivrl\t(%ebx)
10003004: da 09\tfimull\t(%ecx)
10003006: c2 1c 00\tretl\t$0x1c
"""


class AuditPeI686FexCodegenTests(unittest.TestCase):
    def test_clean_disasm_passes(self) -> None:
        report = AUDIT.audit_disassembly_text(CLEAN_DISASM, require_sse41=True)
        self.assertTrue(report["ok"], msg=report)
        self.assertEqual(report["cmpxchg8b_count"], 0)
        self.assertEqual(report["forbidden_crt_round_calls"], 0)
        self.assertEqual(report["hot_x87_violations"], 0)
        self.assertEqual(report["roundss_count"], 1)
        self.assertEqual(report["pextrd_count"], 1)

    def test_cmpxchg8b_rejected(self) -> None:
        bad = CLEAN_DISASM + "\n10004000 <__ZN15D3D9TextureImpl7ReleaseEv@4>:\n10004000: f0 0f c7 0e\tlock cmpxchg8b\t(%esi)\n"
        report = AUDIT.audit_disassembly_text(bad, require_sse41=True)
        self.assertFalse(report["ok"])
        self.assertEqual(report["cmpxchg8b_count"], 1)
        self.assertEqual(report["hot_cmpxchg8b_violations"], 1)

    def test_cold_cmpxchg8b_capped(self) -> None:
        cold = (
            CLEAN_DISASM
            + "\n10004000 <dxmt9PeTraceChunkBegin(D9CDevice*)>:\n"
            + "10004000: f0 0f c7 0e\tlock cmpxchg8b\t(%esi)\n"
            + "10004004: f0 0f c7 0e\tlock cmpxchg8b\t(%esi)\n"
        )
        ok_report = AUDIT.audit_disassembly_text(cold, require_sse41=True, max_cold_cmpxchg8b=2)
        self.assertTrue(ok_report["ok"], msg=ok_report)
        self.assertEqual(ok_report["hot_cmpxchg8b_violations"], 0)
        self.assertEqual(ok_report["cmpxchg8b_count"], 2)

        fail_report = AUDIT.audit_disassembly_text(cold, require_sse41=True, max_cold_cmpxchg8b=1)
        self.assertFalse(fail_report["ok"])
        self.assertEqual(fail_report["hot_cmpxchg8b_violations"], 0)
        self.assertEqual(fail_report["cmpxchg8b_count"], 2)

    def test_forbidden_crt_round_call_rejected(self) -> None:
        bad = CLEAN_DISASM + "\n10004000 <__ZN14D3D9DeviceImpl8SetLightEmPK10_D3DLIGHT9@12>:\n10004000: e8 00 00 00 00\tcalll\t0x100b0000 <_ceilf>\n"
        report = AUDIT.audit_disassembly_text(bad, require_sse41=True)
        self.assertFalse(report["ok"])
        self.assertEqual(report["forbidden_crt_round_calls"], 1)

    def test_hot_x87_rejected(self) -> None:
        bad_cases = [
            ("D3D9DeviceImpl::SetLight", "fstps\t0x10(%esp)"),
            ("(anonymous namespace)::pePerfElapsedNs(unsigned long long, unsigned long long)", "fildll\t0x18(%esp)"),
            ("std::__1::__hash_table::rehash", "fldcw\t(%esp)"),
        ]
        for sym, insn in bad_cases:
            disasm = CLEAN_DISASM + f"\n10005000 <{sym}>:\n10005000: d9 5c 24 10\t{insn}\n"
            report = AUDIT.audit_disassembly_text(disasm, require_sse41=True)
            self.assertFalse(report["ok"], msg=f"expected failure for {sym}: {insn}")
            self.assertGreaterEqual(report["hot_x87_violations"], 1)

    def test_missing_sse41_rejected_when_required(self) -> None:
        no_sse41 = """\
10001000 <__ZN14D3D9DeviceImpl8SetLightEmPK10_D3DLIGHT9@12>:
10001000: c2 0c 00\tretl\t$0xc
"""
        report = AUDIT.audit_disassembly_text(no_sse41, require_sse41=True)
        self.assertFalse(report["ok"])
        self.assertEqual(report["roundss_count"], 0)
        self.assertEqual(report["pextrd_count"], 0)
        self.assertTrue(AUDIT.audit_disassembly_text(no_sse41, require_sse41=False)["ok"])

    def test_d3d8_clean_disasm_without_pextrd_passes(self) -> None:
        d3d8_disasm = """\
10001000 <dxmt9::d3d8::D3D8Device::SetRenderState(unsigned int, unsigned int)>:
10001000: 66 0f 3a 0a c0 0a\troundss\t$0xa, %xmm0, %xmm0
10001006: c2 0c 00\tretl\t$0xc
"""
        report = AUDIT.audit_disassembly_text(
            d3d8_disasm, require_sse41=True, require_pextrd=False, max_cold_cmpxchg8b=0
        )
        self.assertTrue(report["ok"], msg=report)
        self.assertEqual(report["pextrd_count"], 0)
        self.assertEqual(report["roundss_count"], 1)

    def test_d3d8_hot_cmpxchg8b_rejected(self) -> None:
        for sym in (
            "dxmt9::d3d8::D3D8Texture::Release()",
            "__ZN5dxmt94d3d810D3D8Device15SetVertexShaderEm@8",
        ):
            bad = (
                "10001000 <dxmt9::d3d8::D3D8Device::SetRenderState(unsigned int, unsigned int)>:\n"
                "10001000: 66 0f 3a 0a c0 0a\troundss\t$0xa, %xmm0, %xmm0\n"
                f"10002000 <{sym}>:\n"
                "10002000: f0 0f c7 0e\tlock cmpxchg8b\t(%esi)\n"
            )
            report = AUDIT.audit_disassembly_text(
                bad, require_sse41=True, require_pextrd=False, max_cold_cmpxchg8b=0
            )
            self.assertFalse(report["ok"], msg=f"expected failure for {sym}")
            self.assertEqual(report["hot_cmpxchg8b_violations"], 1)

    def test_d3d8_hot_x87_rejected(self) -> None:
        bad = (
            "10001000 <dxmt9::d3d8::D3D8Device::SetViewport(_D3DVIEWPORT8 const*)>:\n"
            "10001000: 66 0f 3a 0a c0 0a\troundss\t$0xa, %xmm0, %xmm0\n"
            "10001006: d9 5c 24 10\tfstps\t0x10(%esp)\n"
        )
        report = AUDIT.audit_disassembly_text(
            bad, require_sse41=True, require_pextrd=False, max_cold_cmpxchg8b=0
        )
        self.assertFalse(report["ok"], msg=report)
        self.assertGreaterEqual(report["hot_x87_violations"], 1)

    def test_jump_table_data_bytes_ignored(self) -> None:
        disasm = (
            CLEAN_DISASM
            + "\n1003e8b0 <D3D9PePendingCommandRetainer::release(D3D9PePendingCommandRetainer::Entry const&)>:\n"
            + "1003e8c2: ff 24 8d 54 e9 03 10\tjmpl\t*0x1003e954(,%ecx,4)\n"
            + "1003e950: c3\tretl\n"
            + "1003e954: c9\tleave\n"
            + "1003e964: de e8\tfsubrp\t%st, %st(0)\n"
            + "1003e96c: cc\tint3\n"
        )
        report = AUDIT.audit_disassembly_text(disasm, require_sse41=True)
        self.assertTrue(report["ok"], msg=report)
        self.assertEqual(report["hot_x87_violations"], 0)

    def test_d3d8_missing_roundss_rejected(self) -> None:
        no_roundss = (
            "10001000 <dxmt9::d3d8::D3D8Device::SetViewport(_D3DVIEWPORT8 const*)>:\n"
            "10001000: c2 08 00\tretl\t$0x8\n"
        )
        report = AUDIT.audit_disassembly_text(
            no_roundss, require_sse41=True, require_pextrd=False, max_cold_cmpxchg8b=0
        )
        self.assertFalse(report["ok"], msg=report)
        self.assertEqual(report["roundss_count"], 0)


if __name__ == "__main__":
    unittest.main()
