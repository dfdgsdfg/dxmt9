#!/usr/bin/env python3
"""Verify the private, unmodified applegpu disassembler files against their source pin."""
from hashlib import sha256
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SUBPROJECT = ROOT / "subprojects/applegpu"
UPSTREAM_COMMIT = "28dd80468d4a6c94fa4dac34ed488196f5fedc5f"
PINS = {
    "LICENSE": "53fb6880ee8dd5ff3470ac16823d1d017e811a7e9fd731227169a2cf95da440e",
    "applegpu.py": "986f6c6ec5547c5f61e357c7c0df614cb05b3382eed705d4ef7a79c4d3a2c46f",
    "disassemble.py": "e7ef4908a0e35fb62c4c81b8f063f5235cec0221cd377fd3fdfe23981a0b86bd",
    "fma.py": "bc342220f04fc20227d7915af3163bf116daa9e16c49d45da8d876c20f96d539",
    "srgb.py": "21aafd33b0134634ec5a7bd2ec38370b876658855e83d348fe0f3b4957068205",
    "compiler_explorer_tools/metal-archive-extractor.cpp": (
        "8087080453ce1eccc34b7e43fe7569bc1248e01fb0ee2d1e1df3a0c459618867"
    ),
    "compiler_explorer_tools/metal-compile-tool.m": (
        "6097dbec404629da7ec54ce81856656a5abca4afe49a71b6703ba40dfc670d1b"
    ),
}

for name, expected in PINS.items():
    source = SUBPROJECT / name
    if not source.is_file():
        raise SystemExit(f"applegpu pin missing file: {name}")
    actual = sha256(source.read_bytes()).hexdigest()
    if actual != expected:
        raise SystemExit(f"applegpu pin mismatch: {name}: {actual} != {expected}")

notice = SUBPROJECT / "NOTICE.dxmt9"
pinned = SUBPROJECT / "PINNED.md"
if not notice.is_file():
    raise SystemExit("applegpu pin missing NOTICE.dxmt9")
if not pinned.is_file():
    raise SystemExit("applegpu pin missing PINNED.md")

pinned_text = pinned.read_text(encoding="utf-8")
if UPSTREAM_COMMIT not in pinned_text:
    raise SystemExit(f"applegpu PINNED.md missing upstream commit {UPSTREAM_COMMIT}")
for name, expected in PINS.items():
    if expected not in pinned_text:
        raise SystemExit(f"applegpu PINNED.md missing digest for {name}")

print("Private applegpu disassembler revision/digest/license pin: PASS")
