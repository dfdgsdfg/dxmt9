#!/usr/bin/env python3
"""Unit tests for scripts/check/check_staging_build_parity.py."""
from __future__ import annotations

import importlib.util
from pathlib import Path
import tempfile
import unittest

SCRIPT_PATH = Path(__file__).resolve().parents[2] / "scripts/check/check_staging_build_parity.py"
SPEC = importlib.util.spec_from_file_location("check_staging_build_parity", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


def _write_dir(root: Path, name: str, version: str | None, abi_hash: str | None) -> Path:
    d = root / name
    d.mkdir(parents=True, exist_ok=True)
    if version is not None:
        (d / "dxmt9_version.generated.h").write_text(
            f'#define DXMT9_VERSION_STR "{version}"\n', encoding="utf-8"
        )
    if abi_hash is not None:
        (d / "dxmt9_bridge_ops.generated.h").write_text(
            f"inline constexpr std::uint64_t kBridgeAbiHash = {abi_hash}ULL;\n",
            encoding="utf-8",
        )
    return d


class StagingBuildParityTest(unittest.TestCase):
    def test_matching_dirs_pass(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            a = _write_dir(root, "build-x86_64-builtin", "v0.1.1-27-g86548fa6", "0x6198d37b0fcf32cb")
            b = _write_dir(root, "build-win32-x64-builtin", "v0.1.1-27-g86548fa6", "0x6198d37b0fcf32cb")
            ok, payload = MOD.check_parity([a, b])
            self.assertTrue(ok, payload)
            self.assertEqual(payload["errors"], [])

    def test_version_mismatch_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            a = _write_dir(root, "build-x86_64-builtin", "v0.1.1-19-gf11e425b", "0x6198d37b0fcf32cb")
            b = _write_dir(root, "build-win32-x64-builtin", "v0.1.1-27-g86548fa6", "0x6198d37b0fcf32cb")
            ok, payload = MOD.check_parity([a, b])
            self.assertFalse(ok)
            self.assertTrue(any("DXMT9_VERSION_STR mismatch" in e for e in payload["errors"]), payload)

    def test_abi_hash_mismatch_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            a = _write_dir(root, "build-x86_64-builtin", "v0.1.1-27-g86548fa6", "0x1111111111111111")
            b = _write_dir(root, "build-win32-x64-builtin", "v0.1.1-27-g86548fa6", "0x2222222222222222")
            ok, payload = MOD.check_parity([a, b])
            self.assertFalse(ok)
            self.assertTrue(any("kBridgeAbiHash mismatch" in e for e in payload["errors"]), payload)

    def test_missing_version_header_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            a = _write_dir(root, "build-x86_64-builtin", None, "0x6198d37b0fcf32cb")
            ok, payload = MOD.check_parity([a])
            self.assertFalse(ok)
            self.assertTrue(any("missing dxmt9_version.generated.h" in e for e in payload["errors"]), payload)


if __name__ == "__main__":
    unittest.main()
