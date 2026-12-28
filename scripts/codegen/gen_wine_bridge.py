#!/usr/bin/env python3

from __future__ import annotations

import argparse
import pathlib
import re
from dataclasses import dataclass


# Schema-content version tag. Bump when the canonical schema string format
# below changes (e.g. addition of new fields / record-schema emission). Bumping
# the tag forces a hash mismatch between previously-built winemetal_dxmt9.dll /
# winemetal_dxmt9.so even when the underlying device_c.h prototypes are unchanged,
# so old binaries are caught instead of silently misbehaving.
ABI_HASH_VERSION_TAG = "dxmt9-bridge-abi-v8-includes-and-enums"  # v8: include/ resolution + enum hashing

# 64-bit FNV-1a constants. Chosen because the implementation is trivially
# deterministic across Python versions and does not depend on hashlib's
# digest behavior. Output is rendered as a 16-hex-digit literal that fits
# in a constexpr uint64_t.
_FNV_OFFSET_BASIS_64 = 0xCBF29CE484222325
_FNV_PRIME_64 = 0x100000001B3
_U64_MASK = 0xFFFFFFFFFFFFFFFF


def fnv1a_64(data: bytes) -> int:
  hash_value = _FNV_OFFSET_BASIS_64
  for byte in data:
    hash_value ^= byte
    hash_value = (hash_value * _FNV_PRIME_64) & _U64_MASK
  # FNV-1a never produces 0 for non-empty input given the chosen offset
  # basis, but guard explicitly so kBridgeAbiHash != 0 is enforceable as a
  # static_assert on the consuming side.
  return hash_value or 1


REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
DEVICE_C_HEADER = REPO_ROOT / "include" / "dxmt9" / "device_c.h"
WINEMETAL_THUNKS_HEADER = REPO_ROOT / "src" / "winemetal" / "winemetal_thunks.hpp"

OPAQUE_HANDLE_TYPES = {
    "D9CFactory",
    "D9CDevice",
    "D9CSwapChain",
    "D9CTexture",
    "D9CBuffer",
    "D9CSurface",
    "D9CQuery",
    "D9CStateBlock",
    "D9CVertexDecl",
    "D9CShader",
}


@dataclass
class TypeInfo:
    original: str
    base_type: str
    pointer_depth: int


@dataclass
class Param:
    signature_decl: str
    field_decl: str
    field_type: str
    name: str
    type_info: TypeInfo


@dataclass
class Proto:
    return_type: str
    return_info: TypeInfo
    name: str
    params: list[Param]


@dataclass(frozen=True)
class RecordSchema:
    """Pointer-width-independent schema for a cross-boundary POD record."""

    name: str
    fields: tuple[str, ...]
    layout_context: tuple[str, ...] = ()


@dataclass(frozen=True)
class EnumSchema:
    """Pointer-width-independent schema for a C enum definition."""

    name: str
    enumerators: tuple[str, ...]


PROTOTYPE_RE = re.compile(
    r"^(?P<ret>.+?)\s+(?P<name>dxmt9c_[A-Za-z0-9_]+)\s*\((?P<params>.*)\)$",
    re.S,
)


def normalize_whitespace(value: str) -> str:
    return re.sub(r"\s+", " ", value.strip())


def split_params(raw: str) -> list[str]:
    if not raw or raw == "void":
        return []
    depth = 0
    current: list[str] = []
    result: list[str] = []
    for ch in raw:
        if ch == "," and depth == 0:
            piece = "".join(current).strip()
            if piece:
                result.append(piece)
            current = []
            continue
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        current.append(ch)
    piece = "".join(current).strip()
    if piece:
        result.append(piece)
    return result


def analyze_type(type_part: str, *, extra_pointer_depth: int = 0) -> TypeInfo:
    normalized = normalize_whitespace(type_part)
    pointer_depth = normalized.count("*") + extra_pointer_depth
    base = normalized.replace("*", " ")
    tokens = [token for token in base.split() if token not in {"const", "volatile", "struct", "enum", "class"}]
    base_type = tokens[-1] if tokens else normalized
    return TypeInfo(original=normalized, base_type=base_type, pointer_depth=pointer_depth)


def is_pointer_like(type_info: TypeInfo) -> bool:
    return type_info.pointer_depth > 0


def is_opaque_handle_pointer(type_info: TypeInfo) -> bool:
    return type_info.base_type in OPAQUE_HANDLE_TYPES and type_info.pointer_depth > 0


def parse_param(raw: str, index: int) -> Param:
    raw = normalize_whitespace(raw)
    array = ""
    array_match = re.search(r"(\[[^\]]+\])$", raw)
    body = raw
    if array_match:
        array = array_match.group(1)
        body = raw[: array_match.start()].rstrip()

    name_match = re.search(r"([A-Za-z_][A-Za-z0-9_]*)$", body)
    name = None
    type_part = body
    if name_match:
        candidate = name_match.group(1)
        prefix = body[: name_match.start()].rstrip()
        if prefix:
            name = candidate
            type_part = prefix
    if name is None:
        name = f"arg{index}"
        type_part = raw

    type_part = normalize_whitespace(type_part)
    field_type = type_part
    extra_pointer_depth = 0
    if array:
        field_type = f"{field_type}*"
        extra_pointer_depth = 1
    field_decl = f"{field_type} {name}"
    signature_decl = f"{type_part} {name}{array}".strip()
    return Param(
        signature_decl=signature_decl,
        field_decl=field_decl,
        field_type=field_type,
        name=name,
        type_info=analyze_type(type_part, extra_pointer_depth=extra_pointer_depth),
    )


def parse_prototype(raw: str) -> Proto:
    raw = normalize_whitespace(raw)
    match = PROTOTYPE_RE.match(raw)
    if not match:
        raise ValueError(f"unsupported prototype: {raw!r}")
    return_type = normalize_whitespace(match.group("ret"))
    params = [parse_param(param, index) for index, param in enumerate(split_params(match.group("params")))]
    return Proto(
        return_type=return_type,
        return_info=analyze_type(return_type),
        name=match.group("name"),
        params=params,
    )


def load_schema_text(path: pathlib.Path, visited: set[pathlib.Path] | None = None) -> str:
    if visited is None:
        visited = set()
    path = path.resolve()
    if path in visited:
        return ""
    visited.add(path)

    lines: list[str] = []
    include_re = re.compile(r'^\s*#\s*include\s+"([^"]+)"')
    for raw_line in path.read_text().splitlines():
        match = include_re.match(raw_line)
        if not match:
            lines.append(raw_line)
            continue

        include_path = match.group(1)
        resolved = (path.parent / include_path).resolve()
        if not resolved.exists():
            resolved = (REPO_ROOT / include_path).resolve()
        if not resolved.exists():
            resolved = (REPO_ROOT / "include" / include_path).resolve()
        if not resolved.exists():
            raise FileNotFoundError(
                f"unresolved bridge schema include {include_path!r} from {path}"
            )

        lines.append(load_schema_text(resolved, visited))

    return "\n".join(lines)


def collect_device_c_prototypes(schema_header: pathlib.Path) -> list[Proto]:
    text = load_schema_text(schema_header)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"^\s*#.*$", "", text, flags=re.M)
    # Strip the DXMT9_NODISCARD attribute macro before matching prototypes —
    # otherwise the regex would absorb it into the return type and the bridge
    # generator would emit it on struct fields too.
    text = re.sub(r"\bDXMT9_NODISCARD\b", "", text)
    matches = re.finditer(
        r"([A-Za-z_][A-Za-z0-9_\s\*]*?\s+dxmt9c_[A-Za-z0-9_]+\s*\([^;]*?\)\s*;)",
        text,
        flags=re.S,
    )
    return [parse_prototype(match.group(1)[:-1]) for match in matches]


def collect_prototypes(schema_headers: list[pathlib.Path]) -> list[Proto]:
    ordered: dict[str, Proto] = {}
    for schema_header in schema_headers:
        for proto in collect_device_c_prototypes(schema_header):
            ordered.setdefault(proto.name, proto)
    return list(ordered.values())


def collect_record_schemas(schema_headers: list[pathlib.Path]) -> list[RecordSchema]:
    """Collect typedef-struct records from the generator's schema inputs.

    The extracted device schema contains prototypes only, so callers that need
    pointed record definitions should also provide the original device_c.h.
    Field declarations and layout-affecting preprocessor context are retained
    in source order as a complete deterministic schema fingerprint; unlike host
    sizeof/offsetof values this remains equal for the PE and unix builds
    despite their different pointer widths.
    """
    records: dict[str, RecordSchema] = {}
    struct_re = re.compile(
        r"typedef\s+struct(?:\s+[A-Za-z_][A-Za-z0-9_]*)?\s*\{(?P<body>.*?)\}\s*"
        r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*;",
        re.S,
    )
    for schema_header in schema_headers:
        text = load_schema_text(schema_header)
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"//.*$", "", text, flags=re.M)
        layout_context = _collect_layout_context(text)
        for match in struct_re.finditer(text):
            fields = tuple(
                normalize_whitespace(field)
                for field in match.group("body").split(";")
                if normalize_whitespace(field)
            )
            record = RecordSchema(match.group("name"), fields, layout_context)
            previous = records.get(record.name)
            if previous is not None and previous != record:
                raise ValueError(
                    f"conflicting bridge record definitions for {record.name}"
                )
            records[record.name] = record
    return [records[name] for name in sorted(records)]


def collect_enum_schemas(schema_headers: list[pathlib.Path]) -> list[EnumSchema]:
    """Collect named and anonymous C enum definitions from schema inputs."""
    enums: dict[str, EnumSchema] = {}
    enum_re = re.compile(
        r"(?:typedef\s+)?enum(?:\s+(?P<tag>[A-Za-z_][A-Za-z0-9_]*))?\s*"
        r"\{(?P<body>.*?)\}\s*(?P<alias>[A-Za-z_][A-Za-z0-9_]*)?\s*;",
        re.S,
    )
    for schema_header in schema_headers:
        text = load_schema_text(schema_header)
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"//.*$", "", text, flags=re.M)
        for match in enum_re.finditer(text):
            entries = tuple(
                normalize_whitespace(entry)
                for entry in match.group("body").split(",")
                if normalize_whitespace(entry)
            )
            if not entries:
                continue
            name = match.group("alias") or match.group("tag")
            if not name:
                first_name = entries[0].split("=", 1)[0].strip()
                name = f"anon:{first_name}"
            schema = EnumSchema(name, entries)
            previous = enums.get(name)
            if previous is not None and previous != schema:
                raise ValueError(f"conflicting bridge enum definitions for {name}")
            enums[name] = schema
    return [enums[name] for name in sorted(enums)]


def _collect_layout_context(text: str) -> tuple[str, ...]:
    """Return preprocessor directives that can alter a C record layout.

    This deliberately keeps the contract source-level and pointer-width
    independent.  In particular, `#pragma pack` and macro definitions used by
    array extents are hashed as written; host compiler sizeof/offsetof values
    are not injected into the PE32/unix64 shared fingerprint.
    """
    logical_lines: list[str] = []
    pending = ""
    for raw_line in text.splitlines():
        line = raw_line.rstrip()
        if pending:
            line = pending + line.lstrip()
        if line.endswith("\\"):
            pending = line[:-1]
            continue
        logical_lines.append(line)
        pending = ""
    if pending:
        logical_lines.append(pending)

    context: list[str] = []
    directive_re = re.compile(
        r"^\s*#\s*(?:pragma\s+pack|define|undef|if|ifdef|ifndef|elif|else|endif)\b"
    )
    for line in logical_lines:
        if directive_re.match(line):
            context.append(normalize_whitespace(line))
    return tuple(context)


def _canonical_type(type_info: TypeInfo) -> str:
  # Collapse "T*" / "T **" / "const T*" into a stable canonical form so two
  # builds that whitespace-differently spell the same C type produce
  # identical hash input. Pointer depth and base type are the load-bearing
  # bits for ABI compatibility; const/volatile are intentionally dropped
  # because they never alter the marshalled record layout.
  base = type_info.base_type
  return base + ("*" * type_info.pointer_depth)


def canonicalize_schema(
    protos: list[Proto],
    records: list[RecordSchema] | None = None,
    enums: list[EnumSchema] | None = None,
) -> str:
  # Declaration order is the dispatch order: BridgeOpcode is emitted from this
  # exact list and the unix handler table indexes it positionally. Do not sort
  # operations here. The ABI-hash slot itself is not part of the dxmt9c_*
  # prototype set, so it is intentionally excluded — adding or removing the
  # reserved slot itself remains a separate, deliberate compat break.
  lines: list[str] = [f"version:{ABI_HASH_VERSION_TAG}"]
  lines.append(f"opcount:{len(protos)}")
  for ordinal, proto in enumerate(protos):
    parts = [
      "op",
      f"ordinal={ordinal}",
      proto.name,
      _canonical_type(proto.return_info),
    ]
    for param in proto.params:
      parts.append(_canonical_type(param.type_info))
    lines.append("|".join(parts))
    # Args_<op> is the actual record passed to wine_unix_call. Include its
    # ordered fields explicitly so generated record layout is covered even if
    # the generator's implementation changes independently of the prototype.
    arg_fields = [
      f"arg{index}={_canonical_type(param.type_info)}"
      for index, param in enumerate(proto.params)
    ]
    if proto.return_type != "void":
      arg_fields.append(f"ret={_canonical_type(proto.return_info)}")
    lines.append("arg-record|" + proto.name + "|" + "|".join(arg_fields))
  if records:
    lines.append(f"recordcount:{len(records)}")
    context: list[str] = []
    for record in sorted(records, key=lambda item: item.name):
      for directive in record.layout_context:
        if directive not in context:
          context.append(directive)
    lines.append(f"layout-context-count:{len(context)}")
    for ordinal, directive in enumerate(context):
      lines.append(f"layout-context|ordinal={ordinal}|{directive}")
    for record in sorted(records, key=lambda item: item.name):
      lines.append(
        "record|" + record.name + "|fieldcount=" + str(len(record.fields))
      )
      for offset, field in enumerate(record.fields):
        # Keep names and array extents: they make declaration/offset mutations
        # visible without baking in PE pointer width or host compiler padding.
        lines.append(f"record-field|{record.name}|ordinal={offset}|{field}")
  if enums:
    lines.append(f"enumcount:{len(enums)}")
    for enum in sorted(enums, key=lambda item: item.name):
      lines.append(f"enum|{enum.name}|count={len(enum.enumerators)}")
      for ordinal, entry in enumerate(enum.enumerators):
        lines.append(f"enum-value|{enum.name}|ordinal={ordinal}|{entry}")
  return "\n".join(lines) + "\n"


def compute_bridge_abi_hash(
    protos: list[Proto],
    records: list[RecordSchema] | None = None,
    enums: list[EnumSchema] | None = None,
) -> int:
  return fnv1a_64(canonicalize_schema(protos, records, enums).encode("utf-8"))


def wow64_field_decl(param: Param) -> str:
    if is_pointer_like(param.type_info):
        return f"uint32_t {param.name}"
    return param.field_decl


def wow64_return_decl(proto: Proto) -> str:
    if is_pointer_like(proto.return_info):
        return "uint32_t ret"
    return f"{proto.return_type} ret"


BRIDGE_CLASSES = (
    "Factory",
    "Lifecycle",
    "State",
    "Draw",
    "Surface",
    "Present",
    "FrameWait",
    "Resource",
    "Shader",
    "Query",
    "Other",
)

BRIDGE_DETAILS = (
    "CommitChunk",
    "Present",
    "SwapchainPresent",
    "ResourceCreate",
    "ResourceLock",
    "ResourceUnlock",
    "QueryGetData",
    "FrameWait",
)

# Exhaustive bridge opcode telemetry classification (fail-closed at codegen time).
BRIDGE_OPCODE_CLASS: dict[str, str] = {
    # Factory
    "dxmt9c_factory_create": "Factory",
    "dxmt9c_factory_release": "Factory",
    "dxmt9c_factory_adapter_count": "Factory",
    "dxmt9c_factory_get_adapter_identifier": "Factory",
    "dxmt9c_factory_get_adapter_mode_count": "Factory",
    "dxmt9c_factory_enum_adapter_modes": "Factory",
    "dxmt9c_factory_get_adapter_display_mode": "Factory",
    "dxmt9c_factory_get_adapter_monitor": "Factory",
    "dxmt9c_factory_check_device_type": "Factory",
    "dxmt9c_factory_check_device_format2": "Factory",
    "dxmt9c_factory_check_device_multisample": "Factory",
    "dxmt9c_factory_get_caps": "Factory",
    "dxmt9c_factory_get_adapter_luid": "Factory",
    "dxmt9c_factory_create_device2": "Factory",
    "dxmt9c_set_runtime_config": "Factory",
    # Lifecycle
    "dxmt9c_device_release": "Lifecycle",
    "dxmt9c_device_get_caps": "Lifecycle",
    "dxmt9c_device_test_cooperative_level": "Lifecycle",
    "dxmt9c_device_check_device_state": "Lifecycle",
    "dxmt9c_device_reset_transaction": "Lifecycle",
    "dxmt9c_device_reset": "Lifecycle",
    "dxmt9c_device_reset_ex": "Lifecycle",
    "dxmt9c_device_set_gamma_ramp": "Lifecycle",
    "dxmt9c_device_get_shared_progress": "Lifecycle",
    # State
    "dxmt9c_device_get_render_target": "State",
    "dxmt9c_device_get_depth_stencil": "State",
    # Draw
    "dxmt9c_device_commit_chunk": "Draw",
    "dxmt9c_device_ring_doorbell": "Draw",
    # Surface
    "dxmt9c_device_update_surface": "Surface",
    "dxmt9c_device_update_texture": "Surface",
    # Present
    "dxmt9c_device_present": "Present",
    "dxmt9c_swapchain_present": "Present",
    "dxmt9c_device_get_swap_chain": "Present",
    "dxmt9c_device_get_swap_chain_count": "Present",
    "dxmt9c_device_create_additional_swap_chain": "Present",
    "dxmt9c_swapchain_adopt_wsi_surface": "Present",
    "dxmt9c_swapchain_teardown_wsi_surface": "Present",
    "dxmt9c_swapchain_release": "Present",
    "dxmt9c_swapchain_get_back_buffer": "Present",
    "dxmt9c_swapchain_get_present_params": "Present",
    # FrameWait
    "dxmt9c_device_set_maximum_frame_latency": "FrameWait",
    "dxmt9c_device_wait_for_vblank": "FrameWait",
    # Resource
    "dxmt9c_device_create_texture_shared": "Resource",
    "dxmt9c_device_create_texture_shared_mach": "Resource",
    "dxmt9c_device_create_cube_texture_shared": "Resource",
    "dxmt9c_device_create_volume_texture_shared": "Resource",
    "dxmt9c_device_create_vertex_buffer_shared": "Resource",
    "dxmt9c_device_create_index_buffer_shared": "Resource",
    "dxmt9c_device_create_render_target": "Resource",
    "dxmt9c_device_create_depth_stencil": "Resource",
    "dxmt9c_device_create_offscreen_surface": "Resource",
    "dxmt9c_texture_addref": "Resource",
    "dxmt9c_texture_release": "Resource",
    "dxmt9c_texture_lock_rect": "Resource",
    "dxmt9c_texture_unlock_rect": "Resource",
    "dxmt9c_texture_get_surface_level": "Resource",
    "dxmt9c_texture_get_level_count": "Resource",
    "dxmt9c_texture_get_level_desc": "Resource",
    "dxmt9c_texture_generate_mip_sublevels": "Resource",
    "dxmt9c_texture_set_lod": "Resource",
    "dxmt9c_texture_add_dirty_box": "Resource",
    "dxmt9c_texture_add_dirty_subresource_box": "Resource",
    "dxmt9c_texture_sample_2d": "Resource",
    "dxmt9c_texture_set_palette": "Resource",
    "dxmt9c_texture_get_wire_identity": "Resource",
    "dxmt9c_buffer_addref": "Resource",
    "dxmt9c_buffer_release": "Resource",
    "dxmt9c_buffer_lock": "Resource",
    "dxmt9c_buffer_read_subrange": "Resource",
    "dxmt9c_buffer_unlock": "Resource",
    "dxmt9c_device_upload_shared_ring_ranges": "Resource",
    "dxmt9c_buffer_get_desc": "Resource",
    "dxmt9c_buffer_try_enable_direct_ring": "Resource",
    "dxmt9c_buffer_get_wire_identity": "Resource",
    "dxmt9c_surface_addref": "Resource",
    "dxmt9c_surface_release": "Resource",
    "dxmt9c_surface_lock_rect": "Resource",
    "dxmt9c_surface_unlock_rect": "Resource",
    "dxmt9c_surface_get_desc": "Resource",
    "dxmt9c_surface_get_wire_identity": "Resource",
    # Shader
    "dxmt9c_device_create_vertex_shader": "Shader",
    "dxmt9c_device_create_pixel_shader": "Shader",
    "dxmt9c_device_create_vertex_declaration": "Shader",
    "dxmt9c_shader_addref": "Shader",
    "dxmt9c_shader_release": "Shader",
    "dxmt9c_shader_get_bytecode": "Shader",
    "dxmt9c_shader_get_wire_identity": "Shader",
    "dxmt9c_vdecl_addref": "Shader",
    "dxmt9c_vdecl_release": "Shader",
    "dxmt9c_vdecl_get_declaration": "Shader",
    "dxmt9c_vdecl_get_wire_identity": "Shader",
    # Query
    "dxmt9c_device_create_query": "Query",
    "dxmt9c_query_addref": "Query",
    "dxmt9c_query_release": "Query",
    "dxmt9c_query_get_data_wait_hint": "Query",
    "dxmt9c_query_get_shared_slot": "Query",
    "dxmt9c_query_get_data_size": "Query",
    "dxmt9c_query_get_type": "Query",
    "dxmt9c_query_get_wire_identity": "Query",
    # Other
    "dxmt9c_trace_clock_probe": "Other",
    "dxmt9c_device_trace_batch": "Other",
    "dxmt9c_device_diagnostic_report": "Other",
}

BRIDGE_OPCODE_DETAIL: dict[str, str] = {
    "dxmt9c_device_commit_chunk": "CommitChunk",
    "dxmt9c_device_ring_doorbell": "CommitChunk",
    "dxmt9c_device_present": "Present",
    "dxmt9c_swapchain_present": "SwapchainPresent",
    "dxmt9c_device_create_texture_shared": "ResourceCreate",
    "dxmt9c_device_create_texture_shared_mach": "ResourceCreate",
    "dxmt9c_device_create_cube_texture_shared": "ResourceCreate",
    "dxmt9c_device_create_volume_texture_shared": "ResourceCreate",
    "dxmt9c_device_create_vertex_buffer_shared": "ResourceCreate",
    "dxmt9c_device_create_index_buffer_shared": "ResourceCreate",
    "dxmt9c_device_create_render_target": "ResourceCreate",
    "dxmt9c_device_create_depth_stencil": "ResourceCreate",
    "dxmt9c_device_create_offscreen_surface": "ResourceCreate",
    "dxmt9c_texture_lock_rect": "ResourceLock",
    "dxmt9c_texture_sample_2d": "ResourceLock",
    "dxmt9c_buffer_lock": "ResourceLock",
    "dxmt9c_surface_lock_rect": "ResourceLock",
    "dxmt9c_texture_unlock_rect": "ResourceUnlock",
    "dxmt9c_buffer_unlock": "ResourceUnlock",
    "dxmt9c_device_upload_shared_ring_ranges": "ResourceUnlock",
    "dxmt9c_surface_unlock_rect": "ResourceUnlock",
    "dxmt9c_query_get_data_wait_hint": "QueryGetData",
    "dxmt9c_device_set_maximum_frame_latency": "FrameWait",
    "dxmt9c_device_wait_for_vblank": "FrameWait",
}


def write_ops_header(
    path: pathlib.Path,
    protos: list[Proto],
    records: list[RecordSchema] | None = None,
    enums: list[EnumSchema] | None = None,
) -> None:
    missing_classes = [p.name for p in protos if p.name not in BRIDGE_OPCODE_CLASS]
    if missing_classes:
        raise ValueError(
            "unclassified bridge opcodes (add to BRIDGE_OPCODE_CLASS): "
            + ", ".join(missing_classes)
        )
    invalid_classes = [
        f"{p.name}={BRIDGE_OPCODE_CLASS[p.name]}"
        for p in protos
        if BRIDGE_OPCODE_CLASS[p.name] not in BRIDGE_CLASSES
    ]
    if invalid_classes:
        raise ValueError("invalid BRIDGE_OPCODE_CLASS entries: " + ", ".join(invalid_classes))
    invalid_details = [
        f"{p.name}={BRIDGE_OPCODE_DETAIL[p.name]}"
        for p in protos
        if p.name in BRIDGE_OPCODE_DETAIL and BRIDGE_OPCODE_DETAIL[p.name] not in BRIDGE_DETAILS
    ]
    if invalid_details:
        raise ValueError("invalid BRIDGE_OPCODE_DETAIL entries: " + ", ".join(invalid_details))

    abi_hash = compute_bridge_abi_hash(protos, records, enums)
    lines: list[str] = []
    lines.append("// Generated by scripts/codegen/gen_wine_bridge.py. Do not edit by hand.")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#include <array>")
    lines.append("#include <stdint.h>")
    lines.append("#include <type_traits>")
    lines.append('#include "dxmt9/device_c.h"')
    # Pulls in DXMT9_WINEMETAL_BRIDGE_OP_BASE — first slot consumed by the
    # device_c bridge. Slots 0..BASE-1 are owned by the shader unix-call IDs
    # in the same dispatch table; renumbering BridgeOpcode here keeps the
    # two ID spaces from colliding when winemetal_dxmt9.so unifies them.
    lines.append('#include "winemetal_thunks.hpp"')
    lines.append("")
    lines.append("namespace dxmt9::bridge {")
    # Runtime ABI-handshake constant. Computed at codegen time over the
    # canonicalized schema (declaration-order ordinals, generated argument
    # records, source POD record fields, and layout-affecting preprocessor
    # context) so two builds of the same device_c.h + winemetal schema produce
    # identical hashes. The PE-side DllMain calls
    # DXMT9_WINEMETAL_CALL_ABI_HASH and refuses to load on mismatch.
    # Schema canonicalization version: ABI_HASH_VERSION_TAG in
    # scripts/gen_wine_bridge.py. The reserved ABI-hash slot is NOT part
    # of the hashed input — adding or removing the slot itself is a
    # separate, deliberate compat break.
    lines.append(f"constexpr uint64_t kBridgeAbiHash = 0x{abi_hash:016x}ULL;")
    lines.append("static_assert(kBridgeAbiHash != 0,")
    lines.append('              "bridge ABI hash must be non-zero");')
    lines.append("")
    lines.append("enum class BridgeOpcode : unsigned int {")
    for index, proto in enumerate(protos):
        if index == 0:
            lines.append(f"  {proto.name} = DXMT9_WINEMETAL_BRIDGE_OP_BASE,")
        else:
            lines.append(f"  {proto.name},")
    # Sentinel — must be last. Takes the value of the previous enumerator + 1,
    # giving (DXMT9_WINEMETAL_BRIDGE_OP_BASE + kBridgeOpcodeCount). The unix-side
    # __wine_unix_call_funcs[] dispatch table static_asserts its size against
    # this sentinel so codegen drift between the PE-side opcode set and the
    # unix-side handler array is caught at build time.
    lines.append("  dxmt9c_bridge_op_count,")
    lines.append("};")
    lines.append("")
    lines.append("inline const char* bridgeOpcodeName(unsigned int code) {")
    lines.append("  switch (code) {")
    lines.append("  case DXMT9_WINEMETAL_CALL_ABI_HASH: return \"abi_hash\";")
    for proto in protos:
        lines.append(
            f"  case static_cast<unsigned int>(BridgeOpcode::{proto.name}): return \"{proto.name}\";"
        )
    lines.append("  case static_cast<unsigned int>(BridgeOpcode::dxmt9c_bridge_op_count):")
    lines.append("    return \"dxmt9c_bridge_op_count\";")
    lines.append("  default:")
    lines.append("    return \"unknown\";")
    lines.append("  }")
    lines.append("}")
    lines.append("")
    for proto in protos:
        lines.append(f"struct Args_{proto.name} {{")
        for param in proto.params:
            lines.append(f"  {param.field_decl};")
        if proto.return_type != "void":
            lines.append(f"  {proto.return_type} ret;")
        lines.append("};")
        lines.append("")
        lines.append(f"struct Args32_{proto.name} {{")
        for param in proto.params:
            lines.append(f"  {wow64_field_decl(param)};")
        if proto.return_type != "void":
            lines.append(f"  {wow64_return_decl(proto)};")
        lines.append("};")
        lines.append("")
        lines.append(
            f"static_assert(std::is_standard_layout_v<Args_{proto.name}>);"
        )
        lines.append(
            f"static_assert(std::is_trivially_copyable_v<Args_{proto.name}>);"
        )
        lines.append(
            f"static_assert(std::is_standard_layout_v<Args32_{proto.name}>);"
        )
        lines.append(
            f"static_assert(std::is_trivially_copyable_v<Args32_{proto.name}>);"
        )
        lines.append("")
    lines.append(f"constexpr unsigned int kBridgeOpcodeCount = {len(protos)};")
    lines.append("")
    lines.append("enum class BridgeClass : uint8_t {")
    for cls in BRIDGE_CLASSES:
        lines.append(f"  {cls},")
    lines.append("  Count,")
    lines.append("};")
    lines.append("")
    lines.append("enum class BridgeDetail : uint8_t {")
    for det in BRIDGE_DETAILS:
        lines.append(f"  {det},")
    lines.append("  None,")
    lines.append("  Count,")
    lines.append("};")
    lines.append("")
    lines.append(
        "inline constexpr std::array<BridgeClass, kBridgeOpcodeCount> kBridgeOpcodeClassTable = {{"
    )
    for proto in protos:
        lines.append(f"    BridgeClass::{BRIDGE_OPCODE_CLASS[proto.name]},  // {proto.name}")
    lines.append("}};")
    lines.append(
        "static_assert(kBridgeOpcodeClassTable.size() == kBridgeOpcodeCount,"
    )
    lines.append('              "kBridgeOpcodeClassTable must cover every bridge opcode");')
    lines.append("")
    lines.append(
        "inline constexpr std::array<BridgeDetail, kBridgeOpcodeCount> kBridgeOpcodeDetailTable = {{"
    )
    for proto in protos:
        detail = BRIDGE_OPCODE_DETAIL.get(proto.name, "None")
        lines.append(f"    BridgeDetail::{detail},  // {proto.name}")
    lines.append("}};")
    lines.append(
        "static_assert(kBridgeOpcodeDetailTable.size() == kBridgeOpcodeCount,"
    )
    lines.append('              "kBridgeOpcodeDetailTable must cover every bridge opcode");')
    lines.append("")
    lines.append("inline constexpr BridgeClass classifyBridgeOpcodeClass(unsigned int code) noexcept {")
    lines.append("  if (code < DXMT9_WINEMETAL_BRIDGE_OP_BASE) return BridgeClass::Other;")
    lines.append("  const unsigned int idx = code - DXMT9_WINEMETAL_BRIDGE_OP_BASE;")
    lines.append(
        "  return idx < kBridgeOpcodeCount ? kBridgeOpcodeClassTable[idx] : BridgeClass::Other;"
    )
    lines.append("}")
    lines.append("")
    lines.append("inline constexpr BridgeDetail classifyBridgeOpcodeDetail(unsigned int code) noexcept {")
    lines.append("  if (code < DXMT9_WINEMETAL_BRIDGE_OP_BASE) return BridgeDetail::None;")
    lines.append("  const unsigned int idx = code - DXMT9_WINEMETAL_BRIDGE_OP_BASE;")
    lines.append(
        "  return idx < kBridgeOpcodeCount ? kBridgeOpcodeDetailTable[idx] : BridgeDetail::None;"
    )
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace dxmt9::bridge")
    lines.append("")
    path.write_text("\n".join(lines))


def failure_return_expr(return_type: str) -> str:
    return f"dxmt9::bridge::bridgeFailure<{return_type}>(status)"


def write_client_cpp(path: pathlib.Path, ops_header_name: str, protos: list[Proto]) -> None:
    lines: list[str] = []
    lines.append("// Generated by scripts/codegen/gen_wine_bridge.py. Do not edit by hand.")
    lines.append("#define WIN32_LEAN_AND_MEAN")
    lines.append('#include <windows.h>')
    lines.append("#include <cwchar>")
    lines.append("#include <mutex>")
    lines.append("#include <string>")
    lines.append("#include <type_traits>")
    lines.append("")
    lines.append('#include "dxmt9/device_c.h"')
    lines.append('#include "dxmt9/wineunixlib.h"')
    lines.append(f'#include "{ops_header_name}"')
    lines.append("")
    lines.append("#if defined(DXMT9_DYNAMIC_WINEMETAL_BRIDGE)")
    lines.append("namespace {")
    lines.append("using WinemetalUnixCallFn = NTSTATUS (*)(unsigned int code, void *args);")
    lines.append("extern \"C\" IMAGE_DOS_HEADER __ImageBase;")
    lines.append("std::once_flag g_winemetal_bridge_once;")
    lines.append("NTSTATUS g_winemetal_bridge_status = DXMT9_STATUS_DLL_NOT_FOUND;")
    lines.append("HMODULE g_winemetal_bridge_module = nullptr;")
    lines.append("WinemetalUnixCallFn g_winemetal_unix_call = nullptr;")
    lines.append("")
    lines.append("std::wstring moduleSiblingPath(HMODULE module, const wchar_t *leaf) {")
    lines.append("  constexpr DWORD kBufferLength = 32768;")
    lines.append("  wchar_t buffer[kBufferLength] = {};")
    lines.append("  const DWORD len = GetModuleFileNameW(module, buffer, kBufferLength);")
    lines.append("  if (len == 0 || len >= kBufferLength) return {};")
    lines.append("  std::wstring path(buffer, len);")
    lines.append("  const auto slash = path.find_last_of(L\"\\\\/\");")
    lines.append("  if (slash == std::wstring::npos) return leaf;")
    lines.append("  path.resize(slash + 1);")
    lines.append("  path += leaf;")
    lines.append("  return path;")
    lines.append("}")
    lines.append("")
    lines.append("void initializeWinemetalBridge() {")
    lines.append("  const std::wstring path = moduleSiblingPath(reinterpret_cast<HMODULE>(&__ImageBase), L\"winemetal_dxmt9.dll\");")
    lines.append("  if (path.empty()) {")
    lines.append("    g_winemetal_bridge_status = DXMT9_STATUS_DLL_NOT_FOUND;")
    lines.append("    return;")
    lines.append("  }")
    lines.append("  HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);")
    lines.append("  if (!module) {")
    lines.append("    module = LoadLibraryExW(path.c_str(), nullptr,")
    lines.append("                            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);")
    lines.append("  }")
    lines.append("  if (!module) {")
    lines.append("    g_winemetal_bridge_status = DXMT9_STATUS_DLL_NOT_FOUND;")
    lines.append("    return;")
    lines.append("  }")
    lines.append("  const auto call = reinterpret_cast<WinemetalUnixCallFn>(")
    lines.append("      GetProcAddress(module, \"dxmt9_winemetal_unix_call\"));")
    lines.append("  if (!call) {")
    lines.append("    g_winemetal_bridge_status = DXMT9_STATUS_ENTRYPOINT_NOT_FOUND;")
    lines.append("    return;")
    lines.append("  }")
    lines.append("  g_winemetal_bridge_module = module;")
    lines.append("  g_winemetal_unix_call = call;")
    lines.append("  g_winemetal_bridge_status = DXMT9_STATUS_SUCCESS;")
    lines.append("}")
    lines.append("")
    lines.append("NTSTATUS bridgeUnixCall(unsigned int code, void *args) {")
    lines.append("  std::call_once(g_winemetal_bridge_once, initializeWinemetalBridge);")
    lines.append("  if (g_winemetal_bridge_status != DXMT9_STATUS_SUCCESS) return g_winemetal_bridge_status;")
    lines.append("  return g_winemetal_unix_call(code, args);")
    lines.append("}")
    lines.append("}  // namespace")
    lines.append("#else")
    lines.append('extern "C" NTSTATUS dxmt9_winemetal_unix_call(unsigned int code, void *args);')
    lines.append("namespace {")
    lines.append("NTSTATUS bridgeUnixCall(unsigned int code, void *args) {")
    lines.append("  return dxmt9_winemetal_unix_call(code, args);")
    lines.append("}")
    lines.append("}  // namespace")
    lines.append("#endif")
    lines.append("")
    lines.append("namespace dxmt9::bridge {")
    lines.append("template <typename T>")
    lines.append("T bridgeFailure(NTSTATUS status) {")
    lines.append("  if constexpr (std::is_pointer_v<T>) {")
    lines.append("    return nullptr;")
    lines.append("  } else {")
    lines.append("    return static_cast<T>(status);")
    lines.append("  }")
    lines.append("}")
    lines.append("}  // namespace dxmt9::bridge")
    lines.append("")
    for proto in protos:
        param_decl = ", ".join(param.signature_decl for param in proto.params)
        lines.append(f'extern "C" {proto.return_type} {proto.name}({param_decl}) {{')
        lines.append(f"  dxmt9::bridge::Args_{proto.name} args{{}};")
        for param in proto.params:
            lines.append(f"  args.{param.name} = {param.name};")
        lines.append(
            f"  const NTSTATUS status = bridgeUnixCall(static_cast<unsigned int>(dxmt9::bridge::BridgeOpcode::{proto.name}), &args);"
        )
        if proto.return_type == "void":
            lines.append("  (void)status;")
        else:
            lines.append(f"  if (status != DXMT9_STATUS_SUCCESS) return {failure_return_expr(proto.return_type)};")
            lines.append("  return args.ret;")
        lines.append("}")
        lines.append("")
    path.write_text("\n".join(lines))


def wow64_param_call_expr(param: Param, lines: list[str], post_lines: list[str]) -> str:
    info = param.type_info
    if is_opaque_handle_pointer(info) and info.pointer_depth == 1:
        return f"dxmt9::util::marshal::wow64::decodeHandle<{param.field_type}>(args->{param.name})"
    if is_opaque_handle_pointer(info) and info.pointer_depth == 2:
        lines.append(
            f"  auto wow64_{param.name} = dxmt9::util::marshal::wow64::decodePtr<uint32_t *>(args->{param.name});"
        )
        lines.append(f"  {info.base_type} *native_{param.name} = nullptr;")
        post_lines.append(
            f"  if (wow64_{param.name}) *wow64_{param.name} = dxmt9::util::marshal::wow64::encodeHandle(native_{param.name});"
        )
        return f"&native_{param.name}"
    if is_pointer_like(info):
        return f"dxmt9::util::marshal::wow64::decodePtr<{param.field_type}>(args->{param.name})"
    return f"args->{param.name}"


def emit_custom_wow64_thunk(proto: Proto, lines: list[str]) -> bool:
    if proto.name == "dxmt9c_texture_lock_rect":
        lines.append(f"extern \"C\" NTSTATUS thunk_wow64_{proto.name}(void *opaque) {{")
        lines.append(
            f"  auto *args = dxmt9::util::marshal::decodeOpaque<dxmt9::bridge::Args32_{proto.name}>(opaque);"
        )
        lines.append("  if (!args) return DXMT9_STATUS_INVALID_PARAMETER;")
        lines.append("  dxmt9::d3d9::devicec::ScopedWow64ClientCall wow64_client_call;")
        lines.append(
            "  auto *wow64_out = dxmt9::util::marshal::wow64::decodePtr<dxmt9::util::marshal::wow64::LockedRect32 *>(args->out);"
        )
        lines.append("  D9CLockedRect native_out{};")
        lines.append(
            "  args->ret = dxmt9c_texture_lock_rect("
            "dxmt9::util::marshal::wow64::decodeHandle<D9CTexture*>(args->arg0), "
            "args->level, wow64_out ? &native_out : nullptr, "
            "dxmt9::util::marshal::wow64::decodePtr<const D9CRect*>(args->arg3), "
            "args->flags);"
        )
        lines.append("  if (wow64_out) dxmt9::util::marshal::wow64::storeLockedRect(wow64_out, native_out);")
        lines.append("  return DXMT9_STATUS_SUCCESS;")
        lines.append("}")
        lines.append("")
        return True

    if proto.name == "dxmt9c_surface_lock_rect":
        lines.append(f"extern \"C\" NTSTATUS thunk_wow64_{proto.name}(void *opaque) {{")
        lines.append(
            f"  auto *args = dxmt9::util::marshal::decodeOpaque<dxmt9::bridge::Args32_{proto.name}>(opaque);"
        )
        lines.append("  if (!args) return DXMT9_STATUS_INVALID_PARAMETER;")
        lines.append("  dxmt9::d3d9::devicec::ScopedWow64ClientCall wow64_client_call;")
        lines.append(
            "  auto *wow64_out = dxmt9::util::marshal::wow64::decodePtr<dxmt9::util::marshal::wow64::LockedRect32 *>(args->arg1);"
        )
        lines.append("  D9CLockedRect native_out{};")
        lines.append(
            "  args->ret = dxmt9c_surface_lock_rect("
            "dxmt9::util::marshal::wow64::decodeHandle<D9CSurface*>(args->arg0), "
            "wow64_out ? &native_out : nullptr, "
            "dxmt9::util::marshal::wow64::decodePtr<const D9CRect*>(args->arg2), "
            "args->flags);"
        )
        lines.append("  if (wow64_out) dxmt9::util::marshal::wow64::storeLockedRect(wow64_out, native_out);")
        lines.append("  return DXMT9_STATUS_SUCCESS;")
        lines.append("}")
        lines.append("")
        return True

    if proto.name == "dxmt9c_buffer_lock":
        lines.append(f"extern \"C\" NTSTATUS thunk_wow64_{proto.name}(void *opaque) {{")
        lines.append(
            f"  auto *args = dxmt9::util::marshal::decodeOpaque<dxmt9::bridge::Args32_{proto.name}>(opaque);"
        )
        lines.append("  if (!args) return DXMT9_STATUS_INVALID_PARAMETER;")
        lines.append("  dxmt9::d3d9::devicec::ScopedWow64ClientCall wow64_client_call;")
        lines.append("  void *native_data = nullptr;")
        lines.append(
            "  args->ret = dxmt9c_buffer_lock("
            "dxmt9::util::marshal::wow64::decodeHandle<D9CBuffer*>(args->arg0), "
            "args->offset, args->size, "
            "args->data ? &native_data : nullptr, "
            "args->flags);"
        )
        lines.append("  dxmt9::util::marshal::wow64::storeEncodedPointer(args->data, native_data);")
        lines.append("  return DXMT9_STATUS_SUCCESS;")
        lines.append("}")
        lines.append("")
        return True

    if proto.name == "dxmt9c_device_commit_chunk":
        lines.append(f"extern \"C\" NTSTATUS thunk_wow64_{proto.name}(void *opaque) {{")
        lines.append("  dxmt9::d3d9::devicec::ScopedWow64ClientCall wow64_client_call;")
        lines.append(
            f"  auto *args = dxmt9::util::marshal::decodeOpaque<dxmt9::bridge::Args32_{proto.name}>(opaque);"
        )
        lines.append("  if (!args) return DXMT9_STATUS_INVALID_PARAMETER;")
        lines.append(
            "  auto *client_chunk = dxmt9::util::marshal::wow64::decodePtr<const D9CCommandChunk *>(args->arg1);"
        )
        lines.append("  if (!client_chunk) {")
        lines.append(
            "    args->ret = dxmt9c_device_commit_chunk("
            "dxmt9::util::marshal::wow64::decodeHandle<D9CDevice*>(args->arg0), nullptr);"
        )
        lines.append("    return DXMT9_STATUS_SUCCESS;")
        lines.append("  }")
        lines.append("  D9CCommandChunk native_chunk = *client_chunk;")
        lines.append("  std::vector<std::uint8_t> native_records;")
        lines.append("  std::unique_ptr<dxmt9::d3d9::devicec::ScopedWow64NativePointerAllowance> native_records_allowance;")
        lines.append("  if (native_chunk.recordBytes != 0) {")
        lines.append("    constexpr std::uint32_t kMaxWow64CommitChunkBytes = 16u * 1024u * 1024u;")
        lines.append("    if (native_chunk.recordBytes > kMaxWow64CommitChunkBytes) {")
        lines.append("      args->ret = dxmt9::core::D3DERR_INVALIDCALL;")
        lines.append("      return DXMT9_STATUS_SUCCESS;")
        lines.append("    }")
        lines.append(
            "    if (native_chunk.records.hi != 0u || native_chunk.records.lo == 0u ||"
        )
        lines.append(
            "        static_cast<std::uint64_t>(native_chunk.records.lo) >"
        )
        lines.append(
            "            0x100000000ull - native_chunk.recordBytes) {"
        )
        lines.append("      args->ret = dxmt9::core::D3DERR_INVALIDCALL;")
        lines.append("      return DXMT9_STATUS_SUCCESS;")
        lines.append("    }")
        lines.append(
            "    const std::uint64_t client_record_ptr = "
            "static_cast<std::uint64_t>(native_chunk.records.lo);"
        )
        lines.append(
            "    const auto *client_records = reinterpret_cast<const std::uint8_t *>("
            "static_cast<std::uintptr_t>(client_record_ptr));"
        )
        lines.append("    native_records.resize(native_chunk.recordBytes);")
        lines.append("    std::memcpy(native_records.data(), client_records, native_records.size());")
        lines.append("    native_records_allowance = std::make_unique<dxmt9::d3d9::devicec::ScopedWow64NativePointerAllowance>(")
        lines.append("        native_records.data(), native_records.size());")
        lines.append("    const auto native_record_ptr = reinterpret_cast<std::uintptr_t>(native_records.data());")
        lines.append("    native_chunk.records.lo = static_cast<std::uint32_t>(native_record_ptr & 0xffffffffull);")
        lines.append("    native_chunk.records.hi = static_cast<std::uint32_t>(native_record_ptr >> 32);")
        lines.append("  }")
        lines.append(
            "  args->ret = dxmt9c_device_commit_chunk("
            "dxmt9::util::marshal::wow64::decodeHandle<D9CDevice*>(args->arg0), &native_chunk);"
        )
        lines.append("  return DXMT9_STATUS_SUCCESS;")
        lines.append("}")
        lines.append("")
        return True

    return False


def write_server_cpp(path: pathlib.Path, ops_header_name: str, protos: list[Proto]) -> None:
    lines: list[str] = []
    lines.append("// Generated by scripts/codegen/gen_wine_bridge.py. Do not edit by hand.")
    lines.append("#define WINE_UNIX_LIB 1")
    lines.append("")
    lines.append('#include "dxmt9/device_c.h"')
    lines.append('#include "dxmt9/wineunixlib.h"')
    lines.append(f'#include "{ops_header_name}"')
    lines.append('#include "provider/wire/device_c_common.hpp"')
    lines.append('#include "util_unixcall_marshal.hpp"')
    lines.append("")
    lines.append("#include <cstdint>")
    lines.append("#include <cstring>")
    lines.append("#include <limits>")
    lines.append("#include <memory>")
    lines.append("#include <vector>")
    lines.append("")

    for proto in protos:
        lines.append(f"extern \"C\" NTSTATUS thunk_{proto.name}(void *opaque) {{")
        lines.append(f"  auto *args = dxmt9::util::marshal::decodeOpaque<dxmt9::bridge::Args_{proto.name}>(opaque);")
        lines.append("  if (!args) return DXMT9_STATUS_INVALID_PARAMETER;")
        call_args = ", ".join(f"args->{param.name}" for param in proto.params)
        if proto.return_type == "void":
            lines.append(f"  {proto.name}({call_args});")
        else:
            lines.append(f"  args->ret = {proto.name}({call_args});")
        lines.append("  return DXMT9_STATUS_SUCCESS;")
        lines.append("}")
        lines.append("")
        if emit_custom_wow64_thunk(proto, lines):
            continue
        lines.append(f"extern \"C\" NTSTATUS thunk_wow64_{proto.name}(void *opaque) {{")
        lines.append("  dxmt9::d3d9::devicec::ScopedWow64ClientCall wow64_client_call;")
        lines.append(f"  auto *args = dxmt9::util::marshal::decodeOpaque<dxmt9::bridge::Args32_{proto.name}>(opaque);")
        lines.append("  if (!args) return DXMT9_STATUS_INVALID_PARAMETER;")
        wow64_prelude: list[str] = []
        wow64_post: list[str] = []
        wow64_args = [wow64_param_call_expr(param, wow64_prelude, wow64_post) for param in proto.params]
        lines.extend(wow64_prelude)
        call_expr = f"{proto.name}({', '.join(wow64_args)})"
        if proto.return_type == "void":
            lines.append(f"  {call_expr};")
        elif is_opaque_handle_pointer(proto.return_info):
            lines.append(f"  args->ret = dxmt9::util::marshal::wow64::encodeHandle({call_expr});")
        elif is_pointer_like(proto.return_info):
            lines.append(f"  args->ret = dxmt9::util::marshal::wow64::encodePtr({call_expr});")
        else:
            lines.append(f"  args->ret = {call_expr};")
        lines.extend(wow64_post)
        if proto.name.endswith("_addref") and proto.params and is_opaque_handle_pointer(proto.params[0].type_info):
            lines.append(f"  dxmt9::util::marshal::wow64::retainHandle(args->{proto.params[0].name});")
        if proto.name.endswith("_release") and proto.params and is_opaque_handle_pointer(proto.params[0].type_info):
            lines.append(f"  dxmt9::util::marshal::wow64::releaseHandle(args->{proto.params[0].name});")
        lines.append("  return DXMT9_STATUS_SUCCESS;")
        lines.append("}")
        lines.append("")
    path.write_text("\n".join(lines))


def write_server_entries(path: pathlib.Path, protos: list[Proto]) -> None:
    lines: list[str] = []
    lines.append("// Generated by scripts/codegen/gen_wine_bridge.py. Do not edit by hand.")
    for proto in protos:
        lines.append(f"DXMT9_BRIDGE_UNIX_ENTRY(thunk_{proto.name}, thunk_wow64_{proto.name})")
    lines.append("")
    path.write_text("\n".join(lines))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--schema-header", dest="schema_headers", action="append")
    parser.add_argument("--ops-header", required=True)
    parser.add_argument("--client-cpp", required=True)
    parser.add_argument("--server-cpp", required=True)
    parser.add_argument("--server-entries", required=True)
    args = parser.parse_args()

    schema_headers = (
        [pathlib.Path(path) for path in args.schema_headers]
        if args.schema_headers
        else [DEVICE_C_HEADER]
    )
    protos = collect_prototypes(schema_headers)
    # Keep the original device header in the record inputs because the
    # extracted schema is intentionally prototypes-only.
    record_inputs = list(schema_headers)
    if DEVICE_C_HEADER not in record_inputs:
        record_inputs.append(DEVICE_C_HEADER)
    if WINEMETAL_THUNKS_HEADER not in record_inputs:
        record_inputs.append(WINEMETAL_THUNKS_HEADER)
    records = collect_record_schemas(record_inputs)
    enums = collect_enum_schemas(record_inputs)

    ops_header = pathlib.Path(args.ops_header)
    client_cpp = pathlib.Path(args.client_cpp)
    server_cpp = pathlib.Path(args.server_cpp)
    server_entries = pathlib.Path(args.server_entries)

    write_ops_header(ops_header, protos, records, enums)
    write_client_cpp(client_cpp, ops_header.name, protos)
    write_server_cpp(server_cpp, ops_header.name, protos)
    write_server_entries(server_entries, protos)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
