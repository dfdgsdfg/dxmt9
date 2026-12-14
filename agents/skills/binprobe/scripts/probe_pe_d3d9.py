#!/usr/bin/env python3
"""Lightweight PE and D3D9 COM vtable probe helper for the binprobe skill.

Pure standard-library Python helper for Tier 1 static inspection of target
Windows PE32 / PE32+ D3D9 executables and rendering DLLs. Run via:

  ./scripts/run_python.sh agents/skills/binprobe/scripts/probe_pe_d3d9.py <cmd> ...
"""

from __future__ import annotations

import argparse
import collections
import hashlib
import json
import math
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
from dataclasses import dataclass
from typing import Iterable

# Exact COM vtable method orders verified against llvm-mingw d3d9.h.
D3D9_VTABLES: dict[str, list[str]] = {
    "IDirect3D9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "RegisterSoftwareDevice",
        "GetAdapterCount",
        "GetAdapterIdentifier",
        "GetAdapterModeCount",
        "EnumAdapterModes",
        "GetAdapterDisplayMode",
        "CheckDeviceType",
        "CheckDeviceFormat",
        "CheckDeviceMultiSampleType",
        "CheckDepthStencilMatch",
        "CheckDeviceFormatConversion",
        "GetDeviceCaps",
        "GetAdapterMonitor",
        "CreateDevice",
    ],
    "IDirect3D9Ex": [
        "QueryInterface",
        "AddRef",
        "Release",
        "RegisterSoftwareDevice",
        "GetAdapterCount",
        "GetAdapterIdentifier",
        "GetAdapterModeCount",
        "EnumAdapterModes",
        "GetAdapterDisplayMode",
        "CheckDeviceType",
        "CheckDeviceFormat",
        "CheckDeviceMultiSampleType",
        "CheckDepthStencilMatch",
        "CheckDeviceFormatConversion",
        "GetDeviceCaps",
        "GetAdapterMonitor",
        "CreateDevice",
        "GetAdapterModeCountEx",
        "EnumAdapterModesEx",
        "GetAdapterDisplayModeEx",
        "CreateDeviceEx",
        "GetAdapterLUID",
    ],
    "IDirect3DDevice9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "TestCooperativeLevel",
        "GetAvailableTextureMem",
        "EvictManagedResources",
        "GetDirect3D",
        "GetDeviceCaps",
        "GetDisplayMode",
        "GetCreationParameters",
        "SetCursorProperties",
        "SetCursorPosition",
        "ShowCursor",
        "CreateAdditionalSwapChain",
        "GetSwapChain",
        "GetNumberOfSwapChains",
        "Reset",
        "Present",
        "GetBackBuffer",
        "GetRasterStatus",
        "SetDialogBoxMode",
        "SetGammaRamp",
        "GetGammaRamp",
        "CreateTexture",
        "CreateVolumeTexture",
        "CreateCubeTexture",
        "CreateVertexBuffer",
        "CreateIndexBuffer",
        "CreateRenderTarget",
        "CreateDepthStencilSurface",
        "UpdateSurface",
        "UpdateTexture",
        "GetRenderTargetData",
        "GetFrontBufferData",
        "StretchRect",
        "ColorFill",
        "CreateOffscreenPlainSurface",
        "SetRenderTarget",
        "GetRenderTarget",
        "SetDepthStencilSurface",
        "GetDepthStencilSurface",
        "BeginScene",
        "EndScene",
        "Clear",
        "SetTransform",
        "GetTransform",
        "MultiplyTransform",
        "SetViewport",
        "GetViewport",
        "SetMaterial",
        "GetMaterial",
        "SetLight",
        "GetLight",
        "LightEnable",
        "GetLightEnable",
        "SetClipPlane",
        "GetClipPlane",
        "SetRenderState",
        "GetRenderState",
        "CreateStateBlock",
        "BeginStateBlock",
        "EndStateBlock",
        "SetClipStatus",
        "GetClipStatus",
        "GetTexture",
        "SetTexture",
        "GetTextureStageState",
        "SetTextureStageState",
        "GetSamplerState",
        "SetSamplerState",
        "ValidateDevice",
        "SetPaletteEntries",
        "GetPaletteEntries",
        "SetCurrentTexturePalette",
        "GetCurrentTexturePalette",
        "SetScissorRect",
        "GetScissorRect",
        "SetSoftwareVertexProcessing",
        "GetSoftwareVertexProcessing",
        "SetNPatchMode",
        "GetNPatchMode",
        "DrawPrimitive",
        "DrawIndexedPrimitive",
        "DrawPrimitiveUP",
        "DrawIndexedPrimitiveUP",
        "ProcessVertices",
        "CreateVertexDeclaration",
        "SetVertexDeclaration",
        "GetVertexDeclaration",
        "SetFVF",
        "GetFVF",
        "CreateVertexShader",
        "SetVertexShader",
        "GetVertexShader",
        "SetVertexShaderConstantF",
        "GetVertexShaderConstantF",
        "SetVertexShaderConstantI",
        "GetVertexShaderConstantI",
        "SetVertexShaderConstantB",
        "GetVertexShaderConstantB",
        "SetStreamSource",
        "GetStreamSource",
        "SetStreamSourceFreq",
        "GetStreamSourceFreq",
        "SetIndices",
        "GetIndices",
        "CreatePixelShader",
        "SetPixelShader",
        "GetPixelShader",
        "SetPixelShaderConstantF",
        "GetPixelShaderConstantF",
        "SetPixelShaderConstantI",
        "GetPixelShaderConstantI",
        "SetPixelShaderConstantB",
        "GetPixelShaderConstantB",
        "DrawRectPatch",
        "DrawTriPatch",
        "DeletePatch",
        "CreateQuery",
    ],
    "IDirect3DDevice9Ex": [
        # Extends IDirect3DDevice9 (slots 0..118) with Ex slots 119..133.
        "SetConvolutionMonoKernel",
        "ComposeRects",
        "PresentEx",
        "GetGPUThreadPriority",
        "SetGPUThreadPriority",
        "WaitForVBlank",
        "CheckResourceResidency",
        "SetMaximumFrameLatency",
        "GetMaximumFrameLatency",
        "CheckDeviceState",
        "CreateRenderTargetEx",
        "CreateOffscreenPlainSurfaceEx",
        "CreateDepthStencilSurfaceEx",
        "ResetEx",
        "GetDisplayModeEx",
    ],
    "IDirect3DSwapChain9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "Present",
        "GetFrontBufferData",
        "GetBackBuffer",
        "GetRasterStatus",
        "GetDisplayMode",
        "GetDevice",
        "GetPresentParameters",
    ],
    "IDirect3DStateBlock9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "GetDevice",
        "Capture",
        "Apply",
    ],
    "IDirect3DVertexBuffer9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "GetDevice",
        "SetPrivateData",
        "GetPrivateData",
        "FreePrivateData",
        "SetPriority",
        "GetPriority",
        "PreLoad",
        "GetType",
        "Lock",
        "Unlock",
        "GetDesc",
    ],
    "IDirect3DTexture9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "GetDevice",
        "SetPrivateData",
        "GetPrivateData",
        "FreePrivateData",
        "SetPriority",
        "GetPriority",
        "PreLoad",
        "GetType",
        "SetLOD",
        "GetLOD",
        "GetLevelCount",
        "SetAutoGenFilterType",
        "GetAutoGenFilterType",
        "GenerateMipSubLevels",
        "GetLevelDesc",
        "GetSurfaceLevel",
        "LockRect",
        "UnlockRect",
        "AddDirtyRect",
    ],
    "IDirect3DSurface9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "GetDevice",
        "SetPrivateData",
        "GetPrivateData",
        "FreePrivateData",
        "SetPriority",
        "GetPriority",
        "PreLoad",
        "GetType",
        "GetContainer",
        "GetDesc",
        "LockRect",
        "UnlockRect",
        "GetDC",
        "ReleaseDC",
    ],
    "IDirect3DQuery9": [
        "QueryInterface",
        "AddRef",
        "Release",
        "GetDevice",
        "GetType",
        "GetDataSize",
        "Issue",
        "GetData",
    ],
}
D3D9_VTABLES["IDirect3DDevice9Ex"] = (
    D3D9_VTABLES["IDirect3DDevice9"] + D3D9_VTABLES["IDirect3DDevice9Ex"]
)

# Common D3D9 enum names for inline disassembly annotation.
D3DRS_NAMES: dict[int, str] = {
    7: "D3DRS_ZENABLE",
    8: "D3DRS_FILLMODE",
    9: "D3DRS_SHADEMODE",
    14: "D3DRS_ZWRITEENABLE",
    15: "D3DRS_ALPHATESTENABLE",
    19: "D3DRS_SRCBLEND",
    20: "D3DRS_DESTBLEND",
    22: "D3DRS_CULLMODE",
    23: "D3DRS_ZFUNC",
    24: "D3DRS_ALPHAREF",
    25: "D3DRS_ALPHAFUNC",
    27: "D3DRS_ALPHABLENDENABLE",
    28: "D3DRS_FOGENABLE",
    29: "D3DRS_SPECULARENABLE",
    34: "D3DRS_FOGCOLOR",
    35: "D3DRS_FOGTABLEMODE",
    36: "D3DRS_FOGSTART",
    37: "D3DRS_FOGEND",
    38: "D3DRS_FOGDENSITY",
    48: "D3DRS_RANGEFOGENABLE",
    52: "D3DRS_STENCILENABLE",
    53: "D3DRS_STENCILFAIL",
    54: "D3DRS_STENCILZFAIL",
    55: "D3DRS_STENCILPASS",
    56: "D3DRS_STENCILFUNC",
    57: "D3DRS_STENCILREF",
    58: "D3DRS_STENCILMASK",
    59: "D3DRS_STENCILWRITEMASK",
    60: "D3DRS_TEXTUREFACTOR",
    136: "D3DRS_CLIPPING",
    137: "D3DRS_LIGHTING",
    139: "D3DRS_AMBIENT",
    140: "D3DRS_FOGVERTEXMODE",
    141: "D3DRS_COLORVERTEX",
    151: "D3DRS_VERTEXBLEND",
    152: "D3DRS_CLIPPLANEENABLE",
    154: "D3DRS_POINTSIZE",
    155: "D3DRS_POINTSIZE_MIN",
    156: "D3DRS_POINTSPRITEENABLE",
    157: "D3DRS_POINTSCALEENABLE",
    161: "D3DRS_MULTISAMPLEANTIALIAS",
    162: "D3DRS_MULTISAMPLEMASK",
    166: "D3DRS_POINTSIZE_MAX",
    167: "D3DRS_INDEXEDVERTEXBLENDENABLE",
    168: "D3DRS_COLORWRITEENABLE",
    171: "D3DRS_BLENDOP",
    174: "D3DRS_SCISSORTESTENABLE",
    175: "D3DRS_SLOPESCALEDEPTHBIAS",
    181: "D3DRS_ADAPTIVETESS_Y",
    185: "D3DRS_TWOSIDEDSTENCILMODE",
    186: "D3DRS_CCW_STENCILFAIL",
    187: "D3DRS_CCW_STENCILZFAIL",
    188: "D3DRS_CCW_STENCILPASS",
    189: "D3DRS_CCW_STENCILFUNC",
    190: "D3DRS_COLORWRITEENABLE1",
    191: "D3DRS_COLORWRITEENABLE2",
    192: "D3DRS_COLORWRITEENABLE3",
    193: "D3DRS_BLENDFACTOR",
    194: "D3DRS_SRGBWRITEENABLE",
    195: "D3DRS_DEPTHBIAS",
    206: "D3DRS_SEPARATEALPHABLENDENABLE",
    207: "D3DRS_SRCBLENDALPHA",
    208: "D3DRS_DESTBLENDALPHA",
    209: "D3DRS_BLENDOPALPHA",
}

D3DTS_NAMES: dict[int, str] = {
    2: "D3DTS_VIEW",
    3: "D3DTS_PROJECTION",
    16: "D3DTS_TEXTURE0",
    17: "D3DTS_TEXTURE1",
    18: "D3DTS_TEXTURE2",
    19: "D3DTS_TEXTURE3",
    20: "D3DTS_TEXTURE4",
    21: "D3DTS_TEXTURE5",
    22: "D3DTS_TEXTURE6",
    23: "D3DTS_TEXTURE7",
    256: "D3DTS_WORLD",
    257: "D3DTS_WORLD1",
    258: "D3DTS_WORLD2",
    259: "D3DTS_WORLD3",
}

D3DPT_NAMES: dict[int, str] = {
    1: "D3DPT_POINTLIST",
    2: "D3DPT_LINELIST",
    3: "D3DPT_LINESTRIP",
    4: "D3DPT_TRIANGLELIST",
    5: "D3DPT_TRIANGLESTRIP",
    6: "D3DPT_TRIANGLEFAN",
}

D3DQUERY_NAMES: dict[int, str] = {
    4: "D3DQUERYTYPE_VCACHE",
    5: "D3DQUERYTYPE_RESOURCEMANAGER",
    6: "D3DQUERYTYPE_VERTEXSTATS",
    8: "D3DQUERYTYPE_EVENT",
    9: "D3DQUERYTYPE_OCCLUSION",
    10: "D3DQUERYTYPE_TIMESTAMP",
    11: "D3DQUERYTYPE_TIMESTAMPDISJOINT",
    12: "D3DQUERYTYPE_TIMESTAMPFREQ",
    13: "D3DQUERYTYPE_PIPELINETIMINGS",
    14: "D3DQUERYTYPE_INTERFACETIMINGS",
    15: "D3DQUERYTYPE_VERTEXTIMINGS",
    16: "D3DQUERYTYPE_PIXELTIMINGS",
    17: "D3DQUERYTYPE_BANDWIDTHTIMINGS",
    18: "D3DQUERYTYPE_CACHEUTILIZATION",
}

KNOWN_FOURCCS: tuple[bytes, ...] = (
    b"DF24",
    b"DF16",
    b"INTZ",
    b"RAWZ",
    b"ATOC",
    b"RESZ",
    b"NULL",
    b"NVDB",
    b"GET4",
    b"GET1",
    b"R2VB",
    b"SSAA",
    b"NVCS",
    b"DXT1",
    b"DXT2",
    b"DXT3",
    b"DXT4",
    b"DXT5",
    b"ATI1",
    b"ATI2",
    b"UYVY",
    b"YUY2",
)


@dataclass(frozen=True)
class PESection:
    name: str
    vaddr: int
    vsize: int
    raw_ptr: int
    raw_size: int
    characteristics: int
    entropy: float

    @property
    def executable(self) -> bool:
        return bool(self.characteristics & 0x20000000)

    @property
    def readable(self) -> bool:
        return bool(self.characteristics & 0x40000000)

    @property
    def writable(self) -> bool:
        return bool(self.characteristics & 0x80000000)


@dataclass
class PEImage:
    path: pathlib.Path
    data: bytes
    sha256: str
    is_pe64: bool
    machine: int
    image_base: int
    entry_rva: int
    sections: list[PESection]
    import_dir_rva: int
    import_dir_size: int

    @property
    def ptr_size(self) -> int:
        return 8 if self.is_pe64 else 4

    @property
    def arch_name(self) -> str:
        if self.machine == 0x14C:
            return "x86"
        if self.machine == 0x8664:
            return "x64"
        if self.machine == 0xAA64:
            return "arm64"
        return f"0x{self.machine:x}"

    def rva_to_file(self, rva: int) -> int | None:
        for s in self.sections:
            span = max(s.vsize, s.raw_size)
            if s.vaddr <= rva < s.vaddr + span:
                off = rva - s.vaddr
                if off < s.raw_size:
                    return s.raw_ptr + off
                return None
        return None

    def va_to_file(self, va: int) -> int | None:
        if va < self.image_base:
            return None
        return self.rva_to_file(va - self.image_base)

    def file_to_va(self, file_off: int) -> int | None:
        for s in self.sections:
            if s.raw_ptr <= file_off < s.raw_ptr + s.raw_size:
                return self.image_base + s.vaddr + (file_off - s.raw_ptr)
        return None

    def section_for_va(self, va: int) -> PESection | None:
        if va < self.image_base:
            return None
        rva = va - self.image_base
        for s in self.sections:
            span = max(s.vsize, s.raw_size)
            if s.vaddr <= rva < s.vaddr + span:
                return s
        return None

    def read_cstr_rva(self, rva: int, limit: int = 256) -> str:
        off = self.rva_to_file(rva)
        if off is None or off >= len(self.data):
            return ""
        end = self.data.find(b"\x00", off, min(len(self.data), off + limit))
        if end < 0:
            end = min(len(self.data), off + limit)
        return self.data[off:end].decode("ascii", "replace")

    def parse_imports(self) -> dict[str, list[str]]:
        imports: dict[str, list[str]] = {}
        if self.import_dir_rva == 0:
            return imports
        desc_off = self.rva_to_file(self.import_dir_rva)
        if desc_off is None:
            return imports
        ptr_fmt = "<Q" if self.is_pe64 else "<I"
        ord_mask = 1 << 63 if self.is_pe64 else 1 << 31
        while desc_off + 20 <= len(self.data):
            orig_first, _, _, name_rva, first_thunk = struct.unpack_from(
                "<IIIII", self.data, desc_off
            )
            if orig_first == 0 and name_rva == 0 and first_thunk == 0:
                break
            dll_name = self.read_cstr_rva(name_rva)
            thunk_rva = orig_first or first_thunk
            thunk_off = self.rva_to_file(thunk_rva)
            funcs: list[str] = []
            if thunk_off is not None:
                while thunk_off + self.ptr_size <= len(self.data):
                    entry = struct.unpack_from(ptr_fmt, self.data, thunk_off)[0]
                    if entry == 0:
                        break
                    if entry & ord_mask:
                        funcs.append(f"ordinal#{entry & 0xFFFF}")
                    else:
                        hint_rva = entry & 0x7FFFFFFF
                        funcs.append(self.read_cstr_rva(hint_rva + 2))
                    thunk_off += self.ptr_size
            imports[dll_name] = funcs
            desc_off += 20
        return imports


def shannon_entropy(chunk: bytes) -> float:
    if not chunk:
        return 0.0
    counts = collections.Counter(chunk)
    total = float(len(chunk))
    ent = 0.0
    for c in counts.values():
        p = c / total
        ent -= p * math.log2(p)
    return ent


def load_pe(path: pathlib.Path) -> PEImage:
    data = path.read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError(f"{path}: not a PE file (missing MZ header)")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 24 > len(data) or data[pe_off : pe_off + 4] != b"PE\x00\x00":
        raise ValueError(f"{path}: missing PE signature at 0x{pe_off:x}")
    machine, num_sec, _, _, _, opt_size, _ = struct.unpack_from(
        "<HHIIIHH", data, pe_off + 4
    )
    opt_off = pe_off + 24
    if opt_off + opt_size > len(data):
        raise ValueError(f"{path}: truncated optional header")
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == 0x10B:
        is_pe64 = False
        entry_rva = struct.unpack_from("<I", data, opt_off + 16)[0]
        image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
        dd_off = opt_off + 96
        num_dd = struct.unpack_from("<I", data, opt_off + 92)[0]
    elif magic == 0x20B:
        is_pe64 = True
        entry_rva = struct.unpack_from("<I", data, opt_off + 16)[0]
        image_base = struct.unpack_from("<Q", data, opt_off + 24)[0]
        dd_off = opt_off + 112
        num_dd = struct.unpack_from("<I", data, opt_off + 108)[0]
    else:
        raise ValueError(f"{path}: unsupported PE optional header magic 0x{magic:x}")

    import_rva = 0
    import_size = 0
    if num_dd > 1 and dd_off + 16 <= opt_off + opt_size:
        import_rva, import_size = struct.unpack_from("<II", data, dd_off + 8)

    sec_off = opt_off + opt_size
    sections: list[PESection] = []
    for i in range(num_sec):
        o = sec_off + i * 40
        if o + 40 > len(data):
            break
        raw_name = data[o : o + 8].split(b"\x00", 1)[0].decode("ascii", "replace")
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, o + 8)
        chars = struct.unpack_from("<I", data, o + 36)[0]
        sec_bytes = data[raw_ptr : raw_ptr + raw_size] if raw_size else b""
        sections.append(
            PESection(
                name=raw_name,
                vaddr=vaddr,
                vsize=vsize,
                raw_ptr=raw_ptr,
                raw_size=raw_size,
                characteristics=chars,
                entropy=shannon_entropy(sec_bytes),
            )
        )
    return PEImage(
        path=path,
        data=data,
        sha256=hashlib.sha256(data).hexdigest(),
        is_pe64=is_pe64,
        machine=machine,
        image_base=image_base,
        entry_rva=entry_rva,
        sections=sections,
        import_dir_rva=import_rva,
        import_dir_size=import_size,
    )


def decode_vtable_offset(
    offset: int, ptr_size: int = 4, iface_filter: str = "all"
) -> list[tuple[str, int, str]]:
    if offset < 0 or offset % ptr_size != 0:
        return []
    slot = offset // ptr_size
    hits: list[tuple[str, int, str]] = []
    for iface, methods in D3D9_VTABLES.items():
        if iface_filter != "all":
            want = iface_filter.lower()
            if want == "device" and iface not in (
                "IDirect3DDevice9",
                "IDirect3DDevice9Ex",
            ):
                continue
            if want == "d3d9" and iface not in ("IDirect3D9", "IDirect3D9Ex"):
                continue
            if want not in ("device", "d3d9") and iface.lower() != want:
                continue
        if slot < len(methods):
            hits.append((iface, slot, methods[slot]))
    return hits


def find_objdump(explicit: str | None = None) -> str:
    candidates = []
    if explicit:
        candidates.append(explicit)
    env_tool = os.environ.get("LLVM_OBJDUMP")
    if env_tool:
        candidates.append(env_tool)
    candidates.extend(
        [
            "/Users/dididi/opt/llvm-mingw/bin/llvm-objdump",
            shutil.which("llvm-objdump") or "",
            shutil.which("objdump") or "",
        ]
    )
    for c in candidates:
        if c and pathlib.Path(c).is_file():
            return c
    raise FileNotFoundError(
        "llvm-objdump not found; pass --objdump or add llvm-mingw/bin to PATH"
    )


def scan_fourccs(pe: PEImage) -> dict[str, int]:
    """Count exact FourCC byte occurrences in executable/read-only sections."""
    hits: dict[str, int] = {}
    for code in KNOWN_FOURCCS:
        count = 0
        for s in pe.sections:
            if not (s.executable or s.readable) or s.raw_size == 0:
                continue
            blob = pe.data[s.raw_ptr : s.raw_ptr + s.raw_size]
            pos = 0
            while True:
                idx = blob.find(code, pos)
                if idx < 0:
                    break
                count += 1
                pos = idx + 1
        if count:
            hits[code.decode("ascii")] = count
    return hits


def find_xrefs_to_va(pe: PEImage, target_va: int) -> list[dict[str, object]]:
    results: list[dict[str, object]] = []
    if not pe.is_pe64:
        pat = struct.pack("<I", target_va)
        for s in pe.sections:
            if s.raw_size == 0:
                continue
            blob = pe.data[s.raw_ptr : s.raw_ptr + s.raw_size]
            pos = 0
            while True:
                idx = blob.find(pat, pos)
                if idx < 0:
                    break
                file_off = s.raw_ptr + idx
                va = pe.image_base + s.vaddr + idx
                results.append(
                    {
                        "section": s.name,
                        "kind": "abs32",
                        "file_offset": f"0x{file_off:x}",
                        "va": f"0x{va:x}",
                    }
                )
                pos = idx + 1
    else:
        # Check absolute 64-bit references in data/rdata tables and RIP-relative
        # 32-bit displacements in executable sections (common 7-byte lea/mov).
        pat64 = struct.pack("<Q", target_va)
        for s in pe.sections:
            if s.raw_size == 0:
                continue
            blob = pe.data[s.raw_ptr : s.raw_ptr + s.raw_size]
            pos = 0
            while True:
                idx = blob.find(pat64, pos)
                if idx < 0:
                    break
                file_off = s.raw_ptr + idx
                va = pe.image_base + s.vaddr + idx
                results.append(
                    {
                        "section": s.name,
                        "kind": "abs64",
                        "file_offset": f"0x{file_off:x}",
                        "va": f"0x{va:x}",
                    }
                )
                pos = idx + 1
            if s.executable:
                base_va = pe.image_base + s.vaddr
                # Match RIP-relative ModRM (mod=00, rm=101 -> (b & 0xC7) == 0x05)
                # preceded by lea (0x8D) or mov (0x8B).
                for i in range(1, len(blob) - 5):
                    op = blob[i - 1]
                    modrm = blob[i]
                    if op in (0x8B, 0x8D) and (modrm & 0xC7) == 0x05:
                        disp = struct.unpack_from("<i", blob, i + 1)[0]
                        next_rip = base_va + i + 5
                        if next_rip + disp == target_va:
                            inst_off = i - 1
                            if inst_off > 0 and 0x40 <= blob[inst_off - 1] <= 0x4F:
                                inst_off -= 1
                            results.append(
                                {
                                    "section": s.name,
                                    "kind": "rip_rel",
                                    "file_offset": f"0x{s.raw_ptr + inst_off:x}",
                                    "va": f"0x{base_va + inst_off:x}",
                                }
                            )
    return results


# Matches indirect displacement loads/calls in AT&T objdump syntax, e.g.:
#   movl 0x148(%ecx), %eax
#   calll *0xe4(%edx)
#   callq *0x290(%rax)
# Excludes stack/frame base registers (%esp/%rsp/%ebp/%rbp) to avoid stack-slot noise.
_VTBL_DISP_RE = re.compile(
    r"\b(?:mov[lq]|call[lq]?)\s+\*?0x([0-9a-fA-F]+)\(%(?![re]?[sb]p\b)[re]?[a-z0-9]+\)"
)
_PUSH_IMM_RE = re.compile(r"\bpush[lq]?\s+\$(0x[0-9a-fA-F]+|[0-9]+)\b")


def annotate_disasm_lines(lines: Iterable[str], ptr_size: int = 4) -> list[str]:
    """Annotate llvm-objdump lines with candidate D3D9 COM method & enum hints."""
    out: list[str] = []
    recent_pushes: list[int] = []
    for raw in lines:
        line = raw.rstrip("\r\n")
        notes: list[str] = []
        pm = _PUSH_IMM_RE.search(line)
        if pm:
            val = int(pm.group(1), 0)
            recent_pushes.append(val)
            if len(recent_pushes) > 8:
                recent_pushes.pop(0)

        m = _VTBL_DISP_RE.search(line)
        if m:
            off = int(m.group(1), 16)
            # Filter out tiny stack/struct offsets; keep valid vtable range.
            max_off = len(D3D9_VTABLES["IDirect3DDevice9Ex"]) * ptr_size
            if off >= 3 * ptr_size and off < max_off and off % ptr_size == 0:
                slot = off // ptr_size
                dev_m = (
                    D3D9_VTABLES["IDirect3DDevice9Ex"][slot]
                    if slot < len(D3D9_VTABLES["IDirect3DDevice9Ex"])
                    else None
                )
                d3d_m = (
                    D3D9_VTABLES["IDirect3D9Ex"][slot]
                    if slot < len(D3D9_VTABLES["IDirect3D9Ex"])
                    else None
                )
                parts = []
                if dev_m:
                    parts.append(f"Dev::{dev_m}")
                if d3d_m and d3d_m != dev_m:
                    parts.append(f"D3D9::{d3d_m}")
                if parts:
                    notes.append(f"slot {slot} (+0x{off:x}): {' | '.join(parts)}")
                # Add contextual enum hint from recently pushed immediates.
                if dev_m == "SetRenderState":
                    for v in reversed(recent_pushes[-4:]):
                        if v in D3DRS_NAMES:
                            notes.append(f"rs?={D3DRS_NAMES[v]}({v})")
                            break
                elif dev_m in ("SetTransform", "GetTransform", "MultiplyTransform"):
                    for v in reversed(recent_pushes[-4:]):
                        if v in D3DTS_NAMES:
                            notes.append(f"ts?={D3DTS_NAMES[v]}({v})")
                            break
                elif dev_m in (
                    "DrawPrimitive",
                    "DrawIndexedPrimitive",
                    "DrawPrimitiveUP",
                    "DrawIndexedPrimitiveUP",
                ):
                    for v in reversed(recent_pushes[-6:]):
                        if v in D3DPT_NAMES:
                            notes.append(f"pt?={D3DPT_NAMES[v]}({v})")
                            break
                elif dev_m == "CreateQuery":
                    for v in reversed(recent_pushes[-4:]):
                        if v in D3DQUERY_NAMES:
                            notes.append(f"query?={D3DQUERY_NAMES[v]}({v})")
                            break
        if notes:
            out.append(f"{line}   ;; {'; '.join(notes)}")
        else:
            out.append(line)
    return out


def cmd_preflight(args: argparse.Namespace) -> int:
    pe = load_pe(pathlib.Path(args.binary).resolve())
    imports = pe.parse_imports()
    fourccs = scan_fourccs(pe)
    d3d_dlls = {
        dll: funcs
        for dll, funcs in imports.items()
        if any(k in dll.lower() for k in ("d3d", "dxgi", "ddraw", "opengl"))
    }
    packed_sections = [s.name for s in pe.sections if s.entropy >= 7.2]
    report = {
        "binary": str(pe.path),
        "sha256": pe.sha256,
        "format": "PE32+" if pe.is_pe64 else "PE32",
        "arch": pe.arch_name,
        "image_base": f"0x{pe.image_base:x}",
        "entry_va": f"0x{pe.image_base + pe.entry_rva:x}",
        "packed_warning_sections": packed_sections,
        "sections": [
            {
                "name": s.name,
                "va": f"0x{pe.image_base + s.vaddr:x}",
                "vsize": f"0x{s.vsize:x}",
                "raw_ptr": f"0x{s.raw_ptr:x}",
                "raw_size": f"0x{s.raw_size:x}",
                "flags": (
                    ("R" if s.readable else "-")
                    + ("W" if s.writable else "-")
                    + ("X" if s.executable else "-")
                ),
                "entropy": round(s.entropy, 3),
            }
            for s in pe.sections
        ],
        "import_dll_count": len(imports),
        "import_dlls": sorted(imports.keys()),
        "d3d_imports": d3d_dlls,
        "fourcc_hits": fourccs,
    }
    if args.json:
        print(json.dumps(report, indent=2))
        return 0
    print(f"Binary:     {report['binary']}")
    print(f"SHA-256:    {report['sha256']}")
    print(
        f"Format:     {report['format']} ({report['arch']}), "
        f"imageBase={report['image_base']}, entry={report['entry_va']}"
    )
    if packed_sections:
        print(
            f"WARNING:    high-entropy sections (>=7.2, possibly packed): "
            f"{', '.join(packed_sections)}"
        )
    print("\nSections:")
    for s in report["sections"]:
        print(
            f"  {s['name']:8s} va={s['va']:>12s} vsize={s['vsize']:>10s} "
            f"raw={s['raw_ptr']:>10s} size={s['raw_size']:>10s} "
            f"{s['flags']} entropy={s['entropy']:.3f}"
        )
    print(f"\nImported DLLs ({len(imports)}): {', '.join(sorted(imports.keys()))}")
    if d3d_dlls:
        print("\nD3D/Graphics Imports:")
        for dll, funcs in d3d_dlls.items():
            print(f"  {dll}: {', '.join(funcs[:20])}" + (" ..." if len(funcs) > 20 else ""))
    if fourccs:
        print("\nFourCC literal hits (static):")
        print("  " + ", ".join(f"{k}={v}" for k, v in sorted(fourccs.items())))
    return 0


def cmd_xref(args: argparse.Namespace) -> int:
    pe = load_pe(pathlib.Path(args.binary).resolve())
    matches: list[dict[str, object]] = []
    if args.va is not None:
        target_va = int(args.va, 0)
        matches.append(
            {
                "label": f"va:0x{target_va:x}",
                "va": f"0x{target_va:x}",
                "xrefs": find_xrefs_to_va(pe, target_va),
            }
        )
    else:
        pat_bytes = args.pattern.encode("utf-8")
        rx = (
            re.compile(pat_bytes, re.IGNORECASE if args.ignore_case else 0)
            if args.regex
            else re.compile(
                re.escape(pat_bytes), re.IGNORECASE if args.ignore_case else 0
            )
        )
        for m in rx.finditer(pe.data):
            # Walk back to start of NUL-terminated string if inside one.
            start = m.start()
            if not args.exact_offset:
                nul = pe.data.rfind(b"\x00", max(0, start - 128), start)
                if nul >= 0 and start - (nul + 1) <= 128:
                    cand = pe.data[nul + 1 : m.end()]
                    if all(32 <= b < 127 for b in cand):
                        start = nul + 1
            va = pe.file_to_va(start)
            if va is None:
                continue
            end = pe.data.find(b"\x00", start, min(len(pe.data), start + 160))
            if end < 0:
                end = min(len(pe.data), start + 80)
            text = pe.data[start:end].decode("ascii", "replace")
            matches.append(
                {
                    "text": text,
                    "file_offset": f"0x{start:x}",
                    "va": f"0x{va:x}",
                    "xrefs": find_xrefs_to_va(pe, va),
                }
            )
            if len(matches) >= args.limit:
                break

    if args.json:
        print(json.dumps(matches, indent=2))
        return 0
    for item in matches:
        label = item.get("text", item.get("label"))
        print(f"Target {label!r} @ va={item['va']}")
        xrefs = item["xrefs"]
        if not xrefs:
            print("  (no direct xrefs found)")
        for x in xrefs:
            print(
                f"  xref [{x['kind']:7s}] sec={x['section']:8s} "
                f"va={x['va']} (file={x['file_offset']})"
            )
    return 0


def cmd_vtable(args: argparse.Namespace) -> int:
    pe = load_pe(pathlib.Path(args.binary).resolve())
    va = int(args.va, 0)
    off = pe.va_to_file(va)
    if off is None:
        raise ValueError(f"VA 0x{va:x} does not map to a file offset")
    fmt = "<Q" if pe.is_pe64 else "<I"
    rows = []
    for i in range(args.count):
        pos = off + i * pe.ptr_size
        if pos + pe.ptr_size > len(pe.data):
            break
        fn_va = struct.unpack_from(fmt, pe.data, pos)[0]
        sec = pe.section_for_va(fn_va)
        rows.append(
            {
                "slot": i,
                "offset": f"+0x{i * pe.ptr_size:x}",
                "target_va": f"0x{fn_va:x}",
                "section": sec.name if sec else "<outside>",
            }
        )
    if args.json:
        print(json.dumps(rows, indent=2))
        return 0
    for r in rows:
        print(
            f"  vtable[{r['slot']:2d}] ({r['offset']:>5s}) = "
            f"{r['target_va']:>12s}  [{r['section']}]"
        )
    return 0


def cmd_disasm(args: argparse.Namespace) -> int:
    pe = load_pe(pathlib.Path(args.binary).resolve())
    objdump = find_objdump(args.objdump)
    start_va = int(args.start, 0)
    stop_va = int(args.stop, 0) if args.stop else start_va + args.length
    cmd = [
        objdump,
        "-d",
        f"--start-address=0x{start_va:x}",
        f"--stop-address=0x{stop_va:x}",
        str(pe.path),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        return proc.returncode
    annotated = annotate_disasm_lines(proc.stdout.splitlines(), ptr_size=pe.ptr_size)
    for line in annotated[: args.max_lines]:
        print(line)
    if len(annotated) > args.max_lines:
        print(f"... ({len(annotated) - args.max_lines} more lines; increase --max-lines)")
    return 0


def cmd_scan_d3d9(args: argparse.Namespace) -> int:
    pe = load_pe(pathlib.Path(args.binary).resolve())
    objdump = find_objdump(args.objdump)
    proc = subprocess.run(
        [objdump, "-d", str(pe.path)], capture_output=True, text=True, check=False
    )
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        return proc.returncode

    counts: collections.Counter[int] = collections.Counter()
    max_off = len(D3D9_VTABLES["IDirect3DDevice9Ex"]) * pe.ptr_size
    for line in proc.stdout.splitlines():
        m = _VTBL_DISP_RE.search(line)
        if not m:
            continue
        off = int(m.group(1), 16)
        # Skip tiny struct offsets below slot 16 unless requested; slot >= 32
        # (+0x80 x86 / +0x100 x64) is heavily enriched for IDirect3DDevice9.
        if off >= args.min_slot * pe.ptr_size and off < max_off and off % pe.ptr_size == 0:
            counts[off] += 1

    slots = []
    for off, cnt in counts.most_common():
        slot = off // pe.ptr_size
        dev_name = D3D9_VTABLES["IDirect3DDevice9Ex"][slot]
        d3d_name = (
            D3D9_VTABLES["IDirect3D9Ex"][slot]
            if slot < len(D3D9_VTABLES["IDirect3D9Ex"])
            else None
        )
        slots.append(
            {
                "slot": slot,
                "offset": f"+0x{off:x}",
                "count": cnt,
                "device9_method": dev_name,
                "d3d9_method": d3d_name,
            }
        )

    summary = {
        "binary": str(pe.path),
        "arch": pe.arch_name,
        "min_slot": args.min_slot,
        "fourcc_hits": scan_fourccs(pe),
        "indirect_slot_counts": slots,
    }
    if args.json:
        print(json.dumps(summary, indent=2))
        return 0
    print(f"Static indirect-displacement scan for {pe.path.name} ({pe.arch_name}, slot >= {args.min_slot}):")
    print("Note: heuristic over all indirect displacements; verify specific call sites with `disasm` or `rea`.")
    for s in slots[: args.top]:
        alt = f" | D3D9::{s['d3d9_method']}" if s["d3d9_method"] else ""
        print(
            f"  slot {s['slot']:3d} ({s['offset']:>6s}) x{s['count']:4d}  "
            f"Dev::{s['device9_method']}{alt}"
        )
    if summary["fourcc_hits"]:
        print("\nFourCC hits:")
        print("  " + ", ".join(f"{k}={v}" for k, v in sorted(summary["fourcc_hits"].items())))
    return 0


def cmd_decode_slot(args: argparse.Namespace) -> int:
    val = int(args.value, 0)
    ptr_size = 8 if args.arch == "x64" else 4
    offset = val * ptr_size if args.slot else val
    hits = decode_vtable_offset(offset, ptr_size=ptr_size, iface_filter=args.iface)
    if not hits:
        print(
            f"No D3D9 COM method matches offset 0x{offset:x} "
            f"(arch={args.arch}, iface={args.iface})"
        )
        return 1
    for iface, slot, name in hits:
        print(
            f"  {iface:24s} slot={slot:3d}  x86=+0x{slot * 4:03x}  "
            f"x64=+0x{slot * 8:03x}  {name}"
        )
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="Tier 1 PE and D3D9 COM vtable probe helper (binprobe skill)."
    )
    sub = p.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("preflight", help="Inspect PE headers, entropy, imports, and FourCCs")
    sp.add_argument("binary", help="Path to target PE (.exe or .dll)")
    sp.add_argument("--json", action="store_true", help="Emit JSON output")
    sp.set_defaults(func=cmd_preflight)

    sp = sub.add_parser("xref", help="Find string/regex or VA xrefs inside a PE")
    sp.add_argument("binary", help="Path to target PE")
    sp.add_argument("pattern", nargs="?", default="", help="ASCII string or regex pattern")
    sp.add_argument("--va", default=None, help="Direct target VA (e.g. 0x100bf3c8) instead of pattern")
    sp.add_argument("--regex", action="store_true", help="Treat pattern as regex")
    sp.add_argument("-i", "--ignore-case", action="store_true", help="Case-insensitive match")
    sp.add_argument("--exact-offset", action="store_true", help="Do not walk back to string start")
    sp.add_argument("--limit", type=int, default=20, help="Max target matches")
    sp.add_argument("--json", action="store_true", help="Emit JSON output")
    sp.set_defaults(func=cmd_xref)

    sp = sub.add_parser("vtable", help="Dump function pointers from a PE vtable VA")
    sp.add_argument("binary", help="Path to target PE")
    sp.add_argument("--va", required=True, help="Virtual address of vtable")
    sp.add_argument("--count", type=int, default=12, help="Number of slots to read")
    sp.add_argument("--json", action="store_true", help="Emit JSON output")
    sp.set_defaults(func=cmd_vtable)

    sp = sub.add_parser("disasm", help="Disassemble a VA range with D3D9 COM annotations")
    sp.add_argument("binary", help="Path to target PE")
    sp.add_argument("--start", required=True, help="Start VA (hex or dec)")
    sp.add_argument("--stop", default=None, help="Stop VA (hex or dec)")
    sp.add_argument("--length", type=int, default=0x400, help="Byte length if --stop omitted")
    sp.add_argument("--objdump", default=None, help="Path to llvm-objdump")
    sp.add_argument("--max-lines", type=int, default=200, help="Max output lines")
    sp.set_defaults(func=cmd_disasm)

    sp = sub.add_parser("scan-d3d9", help="Tally indirect COM slot offsets and FourCCs in .text")
    sp.add_argument("binary", help="Path to target PE")
    sp.add_argument("--min-slot", type=int, default=16, help="Minimum COM slot index to report")
    sp.add_argument("--top", type=int, default=40, help="Top N slot offsets to print")
    sp.add_argument("--objdump", default=None, help="Path to llvm-objdump")
    sp.add_argument("--json", action="store_true", help="Emit JSON output")
    sp.set_defaults(func=cmd_scan_d3d9)

    sp = sub.add_parser("decode-slot", help="Decode a COM vtable byte offset or slot index")
    sp.add_argument("value", help="Byte offset (e.g. 0x148) or slot index with --slot")
    sp.add_argument("--slot", action="store_true", help="Interpret value as slot index")
    sp.add_argument("--arch", choices=("x86", "x64"), default="x86", help="Pointer width")
    sp.add_argument(
        "--iface",
        default="all",
        help="Interface filter: all, device, d3d9, or exact interface name",
    )
    sp.set_defaults(func=cmd_decode_slot)
    return p


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except Exception as exc:  # noqa: BLE001
        sys.stderr.write(f"error: {exc}\n")
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
