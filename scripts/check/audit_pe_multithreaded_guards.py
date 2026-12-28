#!/usr/bin/env python3
"""Static structural audit for F-REC-1.3 (D3DCREATE_MULTITHREADED serialization).

Ensures that every non-exempt PE IDirect3DDevice9Ex and child COM method in
`src/d3d9/pe/d3d9_pe_device*.cpp` holds a recorder guard (`PeRecorderGuard` or
`D3D9PeChildOperationGuard`) or delegates directly to an explicitly verified
guarded helper, and that `include/dxmt9/core_objects.hpp` maintains Unix
CoreDevice registry serialization (`resourceRegistryMutex_` + atomic `nextHandle_`).
"""

from __future__ import annotations

import pathlib
import re
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
PE_DIR = REPO_ROOT / "src" / "d3d9" / "pe"
CORE_OBJECTS = REPO_ROOT / "include" / "dxmt9" / "core_objects.hpp"

# Methods that are verified thin wrappers delegating to a guarded internal helper
# or guarded sibling COM entry point.
VERIFIED_DELEGATES: dict[str, tuple[str, str]] = {
    "D3D9DeviceImpl::DrawPrimitive": ("drawPrimitiveCore(", "src/d3d9/pe/device/d3d9_pe_device.cpp"),
    "D3D9DeviceImpl::CreateRenderTargetEx": (
        "CreateRenderTarget(",
        "src/d3d9/pe/device/d3d9_pe_device_com_resources.cpp",
    ),
    "D3D9DeviceImpl::CreateOffscreenPlainSurfaceEx": (
        "CreateOffscreenPlainSurface(",
        "src/d3d9/pe/device/d3d9_pe_device_com_resources.cpp",
    ),
    "D3D9DeviceImpl::CreateDepthStencilSurfaceEx": (
        "CreateDepthStencilSurface(",
        "src/d3d9/pe/device/d3d9_pe_device_com_resources.cpp",
    ),
    "D3D9DeviceImpl::GetDisplayModeEx": (
        "GetDisplayMode(",
        "src/d3d9/pe/device/d3d9_pe_device_com_resources.cpp",
    ),
    "Lock": ("lockPeBuffer(", "src/d3d9/pe/resources/d3d9_pe_device_child_buffer.cpp"),
    "Unlock": ("unlockPeBuffer(", "src/d3d9/pe/resources/d3d9_pe_device_child_buffer.cpp"),
}

# Strictly justified stateless / COM-identity / atomic-only / immutable-metadata
# exemptions that never mutate recorder state or cross-thread Unix resource maps.
EXEMPT_METHODS: set[str] = {
    # IUnknown / COM identity
    "AddRef",
    "Release",
    "QueryInterface",
    "D3D9DeviceImpl::QueryInterface",
    "GetDevice",
    "D3D9DeviceImpl::GetDirect3D",
    "D3D9DeviceImpl::GetDeviceCaps",
    "D3D9DeviceImpl::GetCreationParameters",
    "D3D9DeviceImpl::GetNumberOfSwapChains",
    # Atomic-only vidmem shadow
    "D3D9DeviceImpl::GetAvailableTextureMem",
    # Immutable child metadata
    "GetType",
    "GetLevelCount",
    "GetLevelDesc",
    "GetDesc",
    "GetContainer",
    "GetDeclaration",
    "GetFunction",
    "GetDataSize",
    # Per-object private data / priority store
    "SetPrivateData",
    "GetPrivateData",
    "FreePrivateData",
    "SetPriority",
    "GetPriority",
    # Pure stateless no-op / constant stubs
    "PreLoad",
    "AddDirtyRect",
    "AddDirtyBox",
    "D3D9DeviceImpl::EvictManagedResources",
    "D3D9DeviceImpl::SetDialogBoxMode",
    "D3D9DeviceImpl::SetCursorPosition",
    "D3D9DeviceImpl::ValidateDevice",
    "D3D9DeviceImpl::SetClipStatus",
    "D3D9DeviceImpl::GetClipStatus",
    "D3D9DeviceImpl::GetNPatchMode",
    "D3D9DeviceImpl::DrawRectPatch",
    "D3D9DeviceImpl::DrawTriPatch",
    "D3D9DeviceImpl::DeletePatch",
    "D3D9DeviceImpl::SetConvolutionMonoKernel",
    "D3D9DeviceImpl::ComposeRects",
    "D3D9DeviceImpl::GetGPUThreadPriority",
    "D3D9DeviceImpl::SetGPUThreadPriority",
    "D3D9DeviceImpl::CheckResourceResidency",
}

GUARD_TOKENS = (
    "PeRecorderGuard",
    "D3D9PeChildOperationGuard",
    "recorderLock(",
)

METHOD_RE = re.compile(
    r"STDMETHODCALLTYPE\s+([A-Za-z0-9_:]+)\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept\s*)?(?:override\s*)?\{",
    re.S,
)


def extract_body(text: str, brace_end: int) -> str:
    depth = 1
    i = brace_end
    n = len(text)
    while i < n and depth > 0:
        c = text[i]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
        i += 1
    return text[brace_end : i - 1]


def verify_buffer_helpers(errors: list[str]) -> None:
    checks = [
        (PE_DIR / "resources" / "d3d9_pe_device_child_buffer.cpp", "lockPeBuffer("),
        (PE_DIR / "resources" / "d3d9_pe_device_child_buffer.cpp", "unlockPeBuffer("),
        (PE_DIR / "device" / "d3d9_pe_device_impl.hpp", "HRESULT drawPrimitiveCore("),
    ]
    for path, signature in checks:
        text = path.read_text(encoding="utf-8")
        idx = text.find(signature)
        if idx == -1:
            errors.append(f"missing helper {signature!r} in {path.relative_to(REPO_ROOT)}")
            continue
        brace = text.find("{", idx)
        body = extract_body(text, brace + 1)
        if not any(tok in body for tok in GUARD_TOKENS):
            errors.append(
                f"helper {signature!r} in {path.relative_to(REPO_ROOT)} lacks recorder guard"
            )


def verify_f_rec_1_4_no_nested_core_guards(errors: list[str]) -> None:
    checks = [
        (PE_DIR / "device" / "d3d9_pe_device_recorder_draw.cpp", "D3D9DeviceImpl::appendDrawRecordFast("),
        (PE_DIR / "device" / "d3d9_pe_device_impl.hpp", "HRESULT appendRecord("),
        (PE_DIR / "device" / "d3d9_pe_device.cpp", "D3D9DeviceImpl::presentRecordedChunkLocked("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder.cpp", "D3D9DeviceImpl::flushPendingCommandChunk("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder.cpp", "D3D9DeviceImpl::chunkBarrierFlush("),
        (PE_DIR / "device" / "d3d9_pe_device_com_cold.cpp", "D3D9DeviceImpl::EnsureStateBlockApplyCapacityForChild("),
        (PE_DIR / "device" / "d3d9_pe_device.cpp", "D3D9DeviceImpl::FlushPeRecorderForBufferHazardForChild("),
        (PE_DIR / "device" / "d3d9_pe_device.cpp", "D3D9DeviceImpl::FlushPeRecorderForTextureHazardForChild("),
        (PE_DIR / "device" / "d3d9_pe_device.cpp", "D3D9DeviceImpl::FlushPeRecorderForSurfaceHazardForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::RequestSharedRingFlushForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::CanUseStagedDynamicUploadForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::TryUploadStagedDynamicForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::TryAcquireStagedDynamicForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::CommitStagedDynamicForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::QueryDirectRingCommandSeqsForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::CommitDirectSlabSwitchForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::TryAcquirePeTextureUmaUploadForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::CommitPeTextureUmaUploadForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::AbortPeTextureUmaUploadForChild("),
        (PE_DIR / "device" / "d3d9_pe_device_recorder_upload.cpp", "D3D9DeviceImpl::FlushStagedBufferUploadsIfPendingForChild("),
    ]
    for path, signature in checks:
        text = path.read_text(encoding="utf-8")
        idx = text.find(signature)
        if idx == -1:
            errors.append(f"missing core helper {signature!r} in {path.relative_to(REPO_ROOT)}")
            continue
        brace = text.find("{", idx)
        body = extract_body(text, brace + 1)
        if "PeRecorderGuard" in body:
            errors.append(
                f"core helper {signature!r} in {path.relative_to(REPO_ROOT)} contains nested PeRecorderGuard (F-REC-1.4)"
            )


def _strip_line_comments(text: str) -> str:
    return re.sub(r"//[^\n]*", "", text)


def verify_f_rec_1_6_dual_vtable_selection(errors: list[str]) -> None:
    device_path = PE_DIR / "device" / "d3d9_pe_device.cpp"
    text = device_path.read_text(encoding="utf-8")
    for required in (
        "class D3D9DeviceStImpl final : public D3D9DeviceImpl",
        "static_assert(sizeof(D3D9DeviceStImpl) == sizeof(D3D9DeviceImpl));",
        "class Dxmt9InternalD3D9DeviceStTearOff final",
        "class Dxmt9InternalD3D9DeviceMtTearOff final",
        "if (lockRequired)",
    ):
        if required not in text:
            errors.append(
                f"src/d3d9/pe/device/d3d9_pe_device.cpp missing F-REC-1.6 dual-vtable anchor: {required!r}"
            )
    st_idx = text.find("class D3D9DeviceStImpl final : public D3D9DeviceImpl")
    qi_idx = text.find("HRESULT STDMETHODCALLTYPE D3D9DeviceImpl::QueryInterface(")
    if st_idx != -1 and qi_idx != -1 and qi_idx > st_idx:
        st_body = _strip_line_comments(text[st_idx:qi_idx])
        if "PeRecorderGuard" in st_body:
            errors.append(
                "src/d3d9/pe/device/d3d9_pe_device.cpp: D3D9DeviceStImpl must not acquire PeRecorderGuard (F-REC-1.6)"
            )
    st_to_idx = text.find("class Dxmt9InternalD3D9DeviceStTearOff final")
    mt_to_idx = text.find("class Dxmt9InternalD3D9DeviceMtTearOff final")
    if st_to_idx != -1 and mt_to_idx != -1 and mt_to_idx > st_to_idx:
        if "PeRecorderGuard" in _strip_line_comments(text[st_to_idx:mt_to_idx]):
            errors.append(
                "src/d3d9/pe/device/d3d9_pe_device.cpp: Dxmt9InternalD3D9DeviceStTearOff must not acquire PeRecorderGuard (F-REC-1.6)"
            )
    d3d8_device = (REPO_ROOT / "src" / "d3d8" / "d3d8_device.cpp").read_text(encoding="utf-8")
    for required in (
        "class D3D8DeviceStImpl final : public D3D8Device",
        "static_assert(sizeof(D3D8DeviceStImpl) == sizeof(D3D8Device));",
        "D3D8Device* createD3D8Device(",
    ):
        if required not in d3d8_device:
            errors.append(
                f"src/d3d8/d3d8_device.cpp missing F-REC-1.6 dual-vtable anchor: {required!r}"
            )


def verify_core_device_registry(errors: list[str]) -> None:
    text = CORE_OBJECTS.read_text(encoding="utf-8")
    if "resourceRegistryMutex_" not in text:
        errors.append("include/dxmt9/core_objects.hpp missing resourceRegistryMutex_")
    if "std::atomic<u64> nextHandle_" not in text:
        errors.append("include/dxmt9/core_objects.hpp missing std::atomic<u64> nextHandle_")


def _is_st_dual_vtable_method(text: str, pos: int) -> bool:
    """True when `pos` lies inside an ST-only dual-vtable class body (F-REC-1.6)."""
    for marker in (
        "class D3D9DeviceStImpl final : public D3D9DeviceImpl",
        "class Dxmt9InternalD3D9DeviceStTearOff final",
    ):
        start = text.find(marker)
        if start == -1 or pos < start:
            continue
        brace = text.find("{", start)
        if brace == -1 or pos < brace:
            continue
        end = brace + 1
        depth = 1
        n = len(text)
        while end < n and depth > 0:
            c = text[end]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
            end += 1
        if pos < end:
            return True
    return False


def main() -> int:
    errors: list[str] = []
    guarded_count = 0
    delegated_count = 0
    exempt_count = 0

    verify_buffer_helpers(errors)
    verify_f_rec_1_4_no_nested_core_guards(errors)
    verify_f_rec_1_6_dual_vtable_selection(errors)
    verify_core_device_registry(errors)

    target_files = sorted(PE_DIR.rglob("d3d9_pe_device*.cpp")) + [
        PE_DIR / "device" / "d3d9_pe_device_impl.hpp",
    ]
    for path in target_files:
        text = path.read_text(encoding="utf-8")
        rel = path.relative_to(REPO_ROOT).as_posix()
        for match in METHOD_RE.finditer(text):
            name = match.group(1)
            body = extract_body(text, match.end())
            line = text[: match.start()].count("\n") + 1
            if _is_st_dual_vtable_method(text, match.start()):
                if "PeRecorderGuard" in _strip_line_comments(body):
                    errors.append(
                        f"{rel}:{line}: ST dual-vtable {name} must not contain PeRecorderGuard (F-REC-1.6)"
                    )
                else:
                    exempt_count += 1
                continue
            if any(tok in body for tok in GUARD_TOKENS):
                guarded_count += 1
                continue
            if name in VERIFIED_DELEGATES:
                callee, expected_rel = VERIFIED_DELEGATES[name]
                if rel == expected_rel and callee in body:
                    delegated_count += 1
                    continue
                errors.append(
                    f"{rel}:{line}: {name} expected to delegate to {callee!r} (F-REC-1.3)"
                )
                continue
            if name in EXEMPT_METHODS:
                exempt_count += 1
                continue
            errors.append(
                f"{rel}:{line}: {name} missing PeRecorderGuard / D3D9PeChildOperationGuard (F-REC-1.3)"
            )

    if errors:
        print("audit_pe_multithreaded_guards: FAIL", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print(
        f"audit_pe_multithreaded_guards: PASS "
        f"(guarded={guarded_count}, delegated={delegated_count}, exempt={exempt_count})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
