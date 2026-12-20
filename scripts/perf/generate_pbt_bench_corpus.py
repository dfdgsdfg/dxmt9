#!/usr/bin/env python3
"""Deterministic property-fuzz generator for native CPU DirectWire V2 benchmarks."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from hashlib import sha256
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import sys

NULL_HANDLE = 0xFFFFFFFF

# Handle kind enum (include/dxmt9/device_c.h)
KIND_TEXTURE = 0
KIND_SURFACE = 1
KIND_BUFFER = 2
KIND_SHADER = 3
KIND_VERTEX_DECL = 4
KIND_QUERY = 5

# Record opcodes (include/dxmt9/device_c.h)
OP_DRAW_PRIMITIVE = 1
OP_DRAW_INDEXED_PRIMITIVE = 2
OP_DRAW_PRIMITIVE_UP = 3
OP_DRAW_INDEXED_PRIMITIVE_UP = 4
OP_SET_VS_CONST_F = 14
OP_SET_VS_CONST_I = 15
OP_SET_VS_CONST_B = 16
OP_SET_PS_CONST_F = 17
OP_SET_PS_CONST_I = 18
OP_SET_PS_CONST_B = 19
OP_CLEAR = 20
OP_QUERY_ISSUE = 26
OP_APPLY_STATE = 28

QUERY_ISSUE_FLAG_END = 1
QUERY_ISSUE_FLAG_BEGIN = 2

REPO_ROOT = Path(__file__).resolve().parents[2]
WORKLOAD_ASSETS_DIR = REPO_ROOT / "tests/verification/seeds/profiles"
VS_PSO_IDS = (16, 20, 60, 62, 64, 66, 68, 70)
PS_PSO_IDS = (18, 22, 80, 82, 84, 86, 88, 90)

# Section kinds (include/dxmt9/device_c.h)
SEC_RENDER_STATE = 1
SEC_TEXTURE = 2
SEC_STREAM = 3
SEC_SHADER = 4
SEC_VERTEX_INPUT = 5
SEC_INDEX_BUFFER = 6
SEC_RENDER_TARGET = 7
SEC_DEPTH_STENCIL = 8
SEC_VIEWPORT = 9
SEC_SCISSOR = 10
SEC_TEXTURE_STAGE_STATE = 13
SEC_SAMPLER_STATE = 14
SEC_VS_CONST_F = 18
SEC_VS_CONST_I = 19
SEC_VS_CONST_B = 20
SEC_PS_CONST_F = 21
SEC_PS_CONST_I = 22
SEC_PS_CONST_B = 23
SEC_UP_INDEX_DATA = 24
SEC_UP_VERTEX_DATA = 25
SEC_UMA_CONST_BANK = 26

UMA_FLAT_BANK = 0xFFFF
UMA_PS_FLAT_REGS = 224

# Synthetic object IDs aligned with resolveOwningTextureId(h) = h / 2.
HANDLE_DEFS = {
    2: (KIND_SURFACE, 1, 2),       # RT0 surface (owner 1)
    4: (KIND_SURFACE, 1, 4),       # RT1 surface (owner 2)
    6: (KIND_SURFACE, 1, 6),       # RT2 surface (owner 3)
    8: (KIND_SURFACE, 1, 8),       # DS surface (owner 4)
    3: (KIND_TEXTURE, 1, 3),       # Texture aliasing RT0 (owner 1)
    5: (KIND_TEXTURE, 1, 5),       # Texture aliasing RT1 (owner 2)
    7: (KIND_TEXTURE, 1, 7),       # Texture aliasing RT2 (owner 3)
    9: (KIND_TEXTURE, 1, 9),       # Texture aliasing DS (owner 4)
    11: (KIND_TEXTURE, 1, 11),     # Distinct texture (owner 5)
    13: (KIND_TEXTURE, 1, 13),     # Distinct texture (owner 6)
    10: (KIND_BUFFER, 1, 10),      # VB 0
    12: (KIND_BUFFER, 1, 12),      # VB 1
    14: (KIND_BUFFER, 1, 14),      # IB 0
    15: (KIND_BUFFER, 1, 15),      # IB 1
    16: (KIND_SHADER, 1, 16),      # VS 0
    18: (KIND_SHADER, 1, 18),      # PS 0
    20: (KIND_SHADER, 1, 20),      # VS 1
    22: (KIND_SHADER, 1, 22),      # PS 1
    24: (KIND_VERTEX_DECL, 1, 24), # VertexDecl 0
    26: (KIND_VERTEX_DECL, 1, 26), # VertexDecl 1
    28: (KIND_SURFACE, 1, 28),     # DS 1 (owner 14)
    30: (KIND_SURFACE, 1, 30),     # RT3 surface (owner 15)
    31: (KIND_TEXTURE, 1, 31),     # Texture aliasing RT3 (owner 15)
    40: (KIND_QUERY, 1, 40),       # Occlusion query 0
    42: (KIND_QUERY, 1, 42),       # Occlusion query 1
    60: (KIND_SHADER, 1, 60),      # VS variant 2
    62: (KIND_SHADER, 1, 62),      # VS variant 3
    64: (KIND_SHADER, 1, 64),      # VS variant 4
    66: (KIND_SHADER, 1, 66),      # VS variant 5
    68: (KIND_SHADER, 1, 68),      # VS variant 6
    70: (KIND_SHADER, 1, 70),      # VS variant 7
    80: (KIND_SHADER, 1, 80),      # PS variant 2
    82: (KIND_SHADER, 1, 82),      # PS variant 3
    84: (KIND_SHADER, 1, 84),      # PS variant 4
    86: (KIND_SHADER, 1, 86),      # PS variant 5
    88: (KIND_SHADER, 1, 88),      # PS variant 6
    90: (KIND_SHADER, 1, 90),      # PS variant 7
    92: (KIND_SHADER, 1, 92),      # CoP deferred G-Buffer ps_3_0
    94: (KIND_SHADER, 1, 94),      # CoP deferred lighting ps_3_0
    96: (KIND_SHADER, 1, 96),      # CoP deferred tonemap ps_3_0
}


def align4(n: int) -> int:
    return (n + 3) & ~3


def pad4(buf: bytearray) -> None:
    rem = len(buf) & 3
    if rem:
        buf.extend(b"\x00" * (4 - rem))


@dataclass(frozen=True)
class SectionSpec:
    kind: int
    element_size: int
    count: int
    payload: bytes
    handle_slots: tuple[tuple[int, int], ...] = ()  # (byte_offset_in_payload, object_id)


def sec_render_states(pairs: list[tuple[int, int]]) -> SectionSpec:
    payload = b"".join(struct.pack("<2I", st, val) for st, val in pairs)
    return SectionSpec(SEC_RENDER_STATE, 8, len(pairs), payload)


def sec_uma_const_bank(entries: list[tuple[int, int, int, int]]) -> SectionSpec:
    # (ring_cursor, stage, bank, reg_count) -> D9CCommandChunkWireUmaConstBank (<QHHHH)
    payload = b"".join(
        struct.pack("<QHHHH", cursor, stage, bank, reg_count, 0)
        for cursor, stage, bank, reg_count in entries
    )
    return SectionSpec(SEC_UMA_CONST_BANK, 16, len(entries), payload)


def sec_textures(entries: list[tuple[int, int | None]], *, explicit_unbind: bool = False) -> SectionSpec:
    entries = sorted(entries, key=lambda x: x[0])
    payload = bytearray()
    refs = []
    for i, (slot, oid) in enumerate(entries):
        valid = 1 if (oid is not None or explicit_unbind) else 0
        refs.append((i * 16 + 8, oid))
        payload.extend(struct.pack("<4I", slot, valid, NULL_HANDLE, 0))
    return SectionSpec(SEC_TEXTURE, 16, len(entries), bytes(payload), tuple(refs))


def sec_streams(entries: list[tuple[int, int | None, int, int, int]]) -> SectionSpec:
    entries = sorted(entries, key=lambda x: x[0])
    payload = bytearray()
    refs = []
    for i, (slot, oid, offset, stride, freq) in enumerate(entries):
        valid = 1 if oid is not None else 0
        refs.append((i * 28 + 8, oid))
        payload.extend(struct.pack("<7I", slot, valid, NULL_HANDLE, offset, stride, freq, 0))
    return SectionSpec(SEC_STREAM, 28, len(entries), bytes(payload), tuple(refs))


def sec_shaders(entries: list[tuple[int, int | None]], *, explicit_unbind: bool = False) -> SectionSpec:
    entries = sorted(entries, key=lambda x: x[0])
    payload = bytearray()
    refs = []
    for i, (stage, oid) in enumerate(entries):
        valid = 1 if (oid is not None or explicit_unbind) else 0
        refs.append((i * 16 + 8, oid))
        payload.extend(struct.pack("<4I", stage, valid, NULL_HANDLE, 0))
    return SectionSpec(SEC_SHADER, 16, len(entries), bytes(payload), tuple(refs))


def sec_vertex_input(kind: int, value: int, oid: int | None) -> SectionSpec:
    payload = struct.pack("<4I", 1, kind, value, NULL_HANDLE)
    refs = ((12, oid),) if (kind == 1 and oid is not None) else ()
    return SectionSpec(SEC_VERTEX_INPUT, 16, 1, payload, refs)


def sec_index_buffer(oid: int | None) -> SectionSpec:
    valid = 1 if oid is not None else 0
    payload = struct.pack("<2I", valid, NULL_HANDLE)
    return SectionSpec(SEC_INDEX_BUFFER, 8, 1, payload, ((4, oid),))


def sec_render_targets(entries: list[tuple[int, int | None]], *, explicit_unbind: bool = False) -> SectionSpec:
    entries = sorted(entries, key=lambda x: x[0])
    payload = bytearray()
    refs = []
    for i, (slot, oid) in enumerate(entries):
        valid = 1 if (oid is not None or explicit_unbind) else 0
        refs.append((i * 16 + 8, oid))
        payload.extend(struct.pack("<4I", slot, valid, NULL_HANDLE, 0))
    return SectionSpec(SEC_RENDER_TARGET, 16, len(entries), bytes(payload), tuple(refs))


def sec_depth_stencil(oid: int | None, *, explicit_unbind: bool = False) -> SectionSpec:
    valid = 1 if (oid is not None or explicit_unbind) else 0
    payload = struct.pack("<2I", valid, NULL_HANDLE)
    return SectionSpec(SEC_DEPTH_STENCIL, 8, 1, payload, ((4, oid),))


def sec_viewport(x: int, y: int, w: int, h: int) -> SectionSpec:
    return SectionSpec(SEC_VIEWPORT, 24, 1, struct.pack("<4I2f", x, y, w, h, 0.0, 1.0))


def sec_scissor(left: int, top: int, right: int, bottom: int) -> SectionSpec:
    return SectionSpec(SEC_SCISSOR, 16, 1, struct.pack("<4i", left, top, right, bottom))


def sec_tss(entries: list[tuple[int, int, int]]) -> SectionSpec:
    payload = b"".join(struct.pack("<3I", st, tp, val) for st, tp, val in entries)
    return SectionSpec(SEC_TEXTURE_STAGE_STATE, 12, len(entries), payload)


def sec_samplers(entries: list[tuple[int, int, int]]) -> SectionSpec:
    payload = b"".join(struct.pack("<3I", smp, tp, val) for smp, tp, val in entries)
    return SectionSpec(SEC_SAMPLER_STATE, 12, len(entries), payload)


def sec_const(kind: int, start_reg: int, reg_count: int, seed_val: int) -> SectionSpec:
    is_bool = kind in (SEC_VS_CONST_B, SEC_PS_CONST_B)
    elem = 4 if is_bool else 16
    if is_bool:
        data = b"".join(struct.pack("<I", (seed_val + r) & 1) for r in range(reg_count))
    elif kind in (SEC_VS_CONST_I, SEC_PS_CONST_I):
        data = b"".join(
            struct.pack("<4i", seed_val + r, seed_val + r + 1, seed_val + r + 2, seed_val + r + 3)
            for r in range(reg_count)
        )
    else:
        data = b"".join(
            struct.pack(
                "<4f",
                float((seed_val + r) & 0xFF) * 0.25,
                float((seed_val + r + 1) & 0xFF) * 0.5,
                1.0,
                0.0,
            )
            for r in range(reg_count)
        )
    payload = struct.pack("<2I", start_reg, reg_count) + data
    return SectionSpec(kind, elem, reg_count, payload)


def sec_up_index(seed_val: int) -> SectionSpec:
    # Keep all 3 indices strictly within [0, 2] for the 3-vertex UP buffer.
    rot = seed_val % 3
    idx = struct.pack("<3H", rot, (rot + 1) % 3, (rot + 2) % 3)
    return SectionSpec(SEC_UP_INDEX_DATA, 1, 6, idx)


def sec_up_vertex(seed_val: int) -> SectionSpec:
    # 3 finite NDC float3 triangle vertices (36 bytes = 3 * 12B stride).
    jitter = float(seed_val & 0xF) * 0.01
    verts = struct.pack(
        "<9f",
        -0.75 + jitter,
        -0.75,
        0.5,
        0.75 - jitter,
        -0.75,
        0.5,
        0.0,
        0.75 - jitter,
        0.5,
    )
    return SectionSpec(SEC_UP_VERTEX_DATA, 1, 36, verts)


def sec_up_quad_pos_color(x0: float, y0: float, x1: float, y1: float, color: int) -> SectionSpec:
    # 6 vertices matching D3DFVF_XYZRHW | D3DFVF_DIFFUSE (0x44), stride 20B.
    pts = ((x0, y0), (x1, y0), (x0, y1), (x1, y0), (x1, y1), (x0, y1))
    verts = b"".join(struct.pack("<4fI", px, py, 0.5, 1.0, color) for px, py in pts)
    return SectionSpec(SEC_UP_VERTEX_DATA, 1, len(verts), verts)


def sec_up_fullscreen_quad_uv(width: int = 1280, height: int = 720, color: int = 0xFFFFFFFF) -> SectionSpec:
    # 6 vertices matching D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 (0x144), stride 28B.
    x0, y0 = -0.5, -0.5
    x1, y1 = float(width) - 0.5, float(height) - 0.5
    pts = (
        (x0, y0, 0.0, 0.0),
        (x1, y0, 1.0, 0.0),
        (x0, y1, 0.0, 1.0),
        (x1, y0, 1.0, 0.0),
        (x1, y1, 1.0, 1.0),
        (x0, y1, 0.0, 1.0),
    )
    verts = b"".join(struct.pack("<4fI2f", px, py, 0.5, 1.0, color, u, v) for px, py, u, v in pts)
    return SectionSpec(SEC_UP_VERTEX_DATA, 1, len(verts), verts)


class ChunkBuilder:
    """Packs canonical little-endian D9C V2 command chunks."""

    def __init__(self) -> None:
        self.records: list[tuple[int, int, int, int, int]] = []  # (type, flags, off, size, first_h, count_h)
        self.handles: list[tuple[int, int, int]] = []
        self.arena = bytearray()

    def _alloc_handles(self, object_ids: list[int]) -> tuple[int, dict[int, int]]:
        first = len(self.handles)
        mapping: dict[int, int] = {}
        for oid in object_ids:
            if oid not in mapping:
                kind, gen, obj_id = HANDLE_DEFS[oid]
                mapping[oid] = len(self.handles)
                self.handles.append((kind, gen, obj_id))
        return first, mapping

    def add_sparse(
        self,
        opcode: int,
        sections: list[SectionSpec],
        *,
        prim_type: int = 4,
        base_vertex: int = 0,
        min_vertex: int = 0,
        num_vertices: int = 0,
        start_vertex: int = 0,
        start_index: int = 0,
        prim_count: int = 1,
        stride: int = 0,
        index_format: int = 0,
    ) -> None:
        sections = sorted(sections, key=lambda s: s.kind)
        if opcode == OP_APPLY_STATE:
            prim_type = base_vertex = min_vertex = num_vertices = 0
            start_vertex = start_index = prim_count = stride = index_format = 0
        elif opcode == OP_DRAW_PRIMITIVE:
            base_vertex = min_vertex = num_vertices = start_index = stride = index_format = 0
        elif opcode == OP_DRAW_INDEXED_PRIMITIVE:
            start_vertex = stride = index_format = 0
        elif opcode == OP_DRAW_PRIMITIVE_UP:
            base_vertex = min_vertex = num_vertices = start_vertex = start_index = index_format = 0
        elif opcode == OP_DRAW_INDEXED_PRIMITIVE_UP:
            base_vertex = start_vertex = start_index = 0

        # Collect unique handle object IDs referenced by this record.
        oids: list[int] = []
        for sec in sections:
            for _, oid in sec.handle_slots:
                if oid is not None and oid not in oids:
                    oids.append(oid)
        first_handle, hmap = self._alloc_handles(oids)
        handle_count = len(self.handles) - first_handle

        header_size = 56
        sec_table_off = header_size
        sec_payload_off = align4(sec_table_off + len(sections) * 16)
        buf = bytearray(sec_payload_off)
        sec_descs = bytearray()
        for sec in sections:
            pad4(buf)
            off = len(buf)
            sec_data = bytearray(sec.payload)
            for byte_off, oid in sec.handle_slots:
                idx = NULL_HANDLE if oid is None else hmap[oid]
                struct.pack_into("<I", sec_data, byte_off, idx)
            buf.extend(sec_data)
            sec_descs.extend(struct.pack("<2H3I", sec.kind, sec.element_size, sec.count, off, len(sec_data)))
        pad4(buf)
        struct.pack_into(
            "<2Ii11I",
            buf,
            0,
            0,
            prim_type,
            base_vertex,
            min_vertex,
            num_vertices,
            start_vertex,
            start_index,
            prim_count,
            stride,
            index_format,
            len(sections),
            sec_table_off,
            sec_payload_off,
            0,
        )
        if sec_descs:
            buf[sec_table_off : sec_table_off + len(sec_descs)] = sec_descs
        self._append_record(opcode, bytes(buf), first_handle, handle_count)

    def add_const(self, bank_opcode: int, start_reg: int, reg_count: int, seed_val: int) -> None:
        is_bool = bank_opcode in (OP_SET_VS_CONST_B, OP_SET_PS_CONST_B)
        if is_bool:
            data = b"".join(struct.pack("<I", (seed_val + r) & 1) for r in range(reg_count))
        elif bank_opcode in (OP_SET_VS_CONST_I, OP_SET_PS_CONST_I):
            data = b"".join(
                struct.pack("<4i", seed_val + r, seed_val + r + 1, seed_val + r + 2, seed_val + r + 3)
                for r in range(reg_count)
            )
        else:
            data = b"".join(
                struct.pack(
                    "<4f",
                    float((seed_val + r) & 0xFF) * 0.25,
                    float((seed_val + r + 1) & 0xFF) * 0.5,
                    1.0,
                    0.0,
                )
                for r in range(reg_count)
            )
        payload = struct.pack("<2I", start_reg, reg_count) + data
        self._append_record(bank_opcode, payload, len(self.handles), 0)

    def add_clear(
        self,
        flags: int,
        color: int,
        z: float = 1.0,
        stencil: int = 0,
        rects: list[tuple[int, int, int, int]] | None = None,
    ) -> None:
        rects = rects or []
        payload = bytearray(struct.pack("<2If3I", flags, color, z, stencil, len(rects), 24))
        for l, t, r, b in rects:
            payload.extend(struct.pack("<4i", l, t, r, b))
        self._append_record(OP_CLEAR, bytes(payload), len(self.handles), 0)

    def add_query_issue(self, query_oid: int, flags: int) -> None:
        first_handle, hmap = self._alloc_handles([query_oid])
        payload = struct.pack("<2I", hmap[query_oid], flags)
        self._append_record(OP_QUERY_ISSUE, payload, first_handle, 1)

    def _append_record(self, opcode: int, payload: bytes, first_handle: int, handle_count: int) -> None:
        pad4(self.arena)
        off = len(self.arena)
        self.arena.extend(payload)
        self.records.append((opcode, 0, off, len(payload), first_handle, handle_count))

    def build(self) -> tuple[bytes, int, int]:
        pad4(self.arena)
        rec_count = len(self.records)
        hdl_count = len(self.handles)
        rec_table_off = 48
        hdl_table_off = rec_table_off + rec_count * 32
        # hdl_table_off is already 8-byte aligned (48 + 32*N is multiple of 16)
        arena_off = hdl_table_off + hdl_count * 16
        header = struct.pack(
            "<12I",
            2,
            48,
            32,
            16,
            rec_table_off,
            rec_count,
            hdl_table_off,
            hdl_count,
            arena_off,
            len(self.arena),
            0,
            0,
        )
        rec_table = b"".join(struct.pack("<8I", tp, fl, off, sz, fh, hc, 0, 0) for tp, fl, off, sz, fh, hc in self.records)
        hdl_table = b"".join(struct.pack("<2IQ", k, g, oid) for k, g, oid in self.handles)
        draws = sum(1 for tp, *_ in self.records if tp in (1, 2, 3, 4))
        return header + rec_table + hdl_table + bytes(self.arena), rec_count, draws


def base_init_record(cb: ChunkBuilder, *, rt: int = 2, ds: int = 8, indexed: bool = False) -> None:
    sections = [
        sec_render_states([(7, 1), (14, 1), (22, 2), (174, 0)]),
        sec_textures([(0, 11)]),
        sec_streams([(0, 10, 0, 12, 1)]),
        sec_shaders([(0, 16), (1, 18)]),
        sec_vertex_input(0, 0x002, None),
        sec_render_targets([(0, rt)]),
        sec_depth_stencil(ds),
        sec_viewport(0, 0, 1280, 720),
        sec_scissor(0, 0, 1280, 720),
    ]
    if indexed:
        sections.append(sec_index_buffer(14))
    cb.add_sparse(OP_APPLY_STATE, sections)


# --- Cost-guided search over structured domain motifs ---

def search_steady(rng: random.Random, cases: int, target_draws: int):
    # Control baseline: steady triangle draws with zero per-draw state churn.
    best_motif = [("DRAW", 4)] * 8
    best_score = 1.0
    for c in range(cases):
        prim_type = 4 if c == 0 else rng.choice((4, 5))
        motif = [("DRAW", prim_type)] * 8
        # Prefer pure triangle list as canonical steady baseline.
        score = 1.0 if prim_type == 4 else 0.9
        if score > best_score:
            best_score = score
            best_motif = motif

    cb = ChunkBuilder()
    base_init_record(cb)
    for step in range(target_draws):
        _, prim = best_motif[step % len(best_motif)]
        cb.add_sparse(OP_DRAW_PRIMITIVE, [], prim_type=prim, prim_count=1)
    blob, recs, draws = cb.build()
    return blob, recs, draws, {"motif": best_motif[:4], "score": best_score}


def search_const_churn(rng: random.Random, cases: int, target_draws: int):
    # Each motif step chooses constant banks/ranges and A/B/A transitions before a draw.
    banks = (
        OP_SET_VS_CONST_F,
        OP_SET_VS_CONST_I,
        OP_SET_VS_CONST_B,
        OP_SET_PS_CONST_F,
        OP_SET_PS_CONST_I,
        OP_SET_PS_CONST_B,
    )
    def bank_limit(op: int) -> int:
        if op == OP_SET_VS_CONST_F:
            return 256
        if op == OP_SET_PS_CONST_F:
            return 224
        return 16

    def random_const_op() -> tuple[int, int, int, str]:
        op = rng.choice(banks)
        limit = bank_limit(op)
        count = rng.choice((1, 4, 8))
        max_start = max(0, min(12, limit - count))
        start = rng.choice([s for s in (0, 4, 8, 12) if s <= max_start])
        pat = rng.choice(("aba", "seq"))
        return (op, start, count, pat)

    def score_motif(motif) -> float:
        # Score span widening, bank diversity, and non-redundant A/B/A churn.
        bank_seen = set()
        span_cost = 0
        for op, start, count, pat in motif:
            bank_seen.add(op)
            span_cost += count + (start % 16) + (2 if pat == "aba" else 1)
        return float(span_cost) + 10.0 * len(bank_seen)

    best_motif = [(op, 0, 4, "aba") for op in banks]
    best_score = score_motif(best_motif)
    for _ in range(cases):
        cand = list(best_motif) if rng.random() < 0.7 else [random_const_op() for _ in range(8)]
        if len(cand) < 8:
            cand.extend((rng.choice(banks), 0, 4, "aba") for _ in range(8 - len(cand)))
        idx = rng.randrange(len(cand))
        cand[idx] = random_const_op()
        sc = score_motif(cand)
        if sc > best_score:
            best_score = sc
            best_motif = cand

    cb = ChunkBuilder()
    base_init_record(cb)
    for d in range(target_draws):
        # Emit multiple bank uploads before each draw to stress span widening + A/B/A cache behavior.
        val_seed = (d % 3) if (d % 3 != 2) else 0  # 0, 1, 0 A/B/A
        for m_idx in range(4):
            op, start, count, pat = best_motif[(d + m_idx) % len(best_motif)]
            sval = (val_seed + m_idx) if pat == "aba" else (d + m_idx)
            cb.add_const(op, start, count, sval + 1)
        cb.add_sparse(OP_DRAW_PRIMITIVE, [], prim_type=4, prim_count=1)
    blob, recs, draws = cb.build()
    return blob, recs, draws, {"motif": best_motif, "score": best_score}


def search_state_thrash(rng: random.Random, cases: int, target_draws: int):
    # Mutate per-draw sparse sections to maximize dirty-mask fanout and section dispatch cost.
    all_tags = ("rs", "tex", "stream", "shader", "vinput", "ib", "vp", "scissor", "tss", "sampler")

    def score_motif(motif) -> float:
        total_domains = sum(len(set(tags)) for tags in motif)
        return float(total_domains) + 2.0 * len(set().union(*motif))

    best_motif = [tuple(all_tags[:6]) for _ in range(8)]
    best_score = score_motif(best_motif)
    for _ in range(cases):
        cand = list(best_motif) if rng.random() < 0.7 else [
            tuple(sorted(rng.sample(all_tags, k=rng.randint(4, len(all_tags)))))
            for _ in range(8)
        ]
        i = rng.randrange(len(cand))
        k = rng.randint(5, len(all_tags))
        cand[i] = tuple(sorted(rng.sample(all_tags, k=k)))
        sc = score_motif(cand)
        if sc > best_score:
            best_score = sc
            best_motif = cand

    cb = ChunkBuilder()
    base_init_record(cb, indexed=True)
    for d in range(target_draws):
        tags = set(best_motif[d % len(best_motif)])
        sections: list[SectionSpec] = []
        flip = d & 1
        if "rs" in tags:
            sections.append(sec_render_states([(8, 2 + flip), (15, flip), (22, 2 + flip), (174, flip)]))
        if "tex" in tags:
            sections.append(sec_textures([(0, 11 if flip == 0 else 13), (1, 13 if flip == 0 else 11)]))
        if "stream" in tags:
            sections.append(sec_streams([(0, 10 if flip == 0 else 12, (d % 4) * 16, 12 + 4 * flip, 1)]))
        if "shader" in tags:
            sections.append(sec_shaders([(0, 16 if flip == 0 else 20), (1, 18 if flip == 0 else 22)]))
        if "vinput" in tags:
            sections.append(sec_vertex_input(1, 0x002, 24 if flip == 0 else 26))
        if "ib" in tags:
            sections.append(sec_index_buffer(14 if flip == 0 else 15))
        if "vp" in tags:
            sections.append(sec_viewport(flip * 4, 0, 1280 - flip * 8, 720))
        if "scissor" in tags:
            sections.append(sec_scissor(flip * 8, flip * 8, 640, 480))
        if "tss" in tags:
            sections.append(sec_tss([(0, 1, 2 + flip), (0, 4, 2 + flip)]))
        if "sampler" in tags:
            sections.append(sec_samplers([(0, 5, 1 + flip), (0, 6, 1 + flip)]))
        cb.add_sparse(OP_DRAW_PRIMITIVE, sections, prim_type=4, prim_count=1)
    blob, recs, draws = cb.build()
    return blob, recs, draws, {"motif": best_motif, "score": best_score}


def search_raw_alias(rng: random.Random, cases: int, target_draws: int):
    # Maximize RAW hazard splits (texture 3 aliases RT0 2).
    alphabet = ("A", "D", "CA", "PA")

    def eval_motif(motif) -> tuple[int, int]:
        splits = 0
        prior_draw = False
        for op in motif:
            if op[0] in ("C", "P"):
                prior_draw = False
            if op[-1] == "A":
                if prior_draw:
                    splits += 1
                prior_draw = True
            else:
                prior_draw = True
        return splits, len(motif)

    best_motif = ("A", "A", "D", "A", "CA", "A", "A", "A")
    best_score = eval_motif(best_motif)[0] / len(best_motif)
    for _ in range(cases):
        if rng.random() < 0.7:
            cand = list(best_motif)
            idx = rng.randrange(len(cand))
            cand[idx] = rng.choice(alphabet)
            cand = tuple(cand)
        else:
            cand = tuple(rng.choices(alphabet, k=8))
        splits, length = eval_motif(cand)
        sc = splits / length
        # Require at least one distinct texture read and one clear in the motif if tied,
        # or pick pure highest RAW split density.
        if sc > best_score:
            best_score = sc
            best_motif = cand

    cb = ChunkBuilder()
    base_init_record(cb)
    for d in range(target_draws):
        op = best_motif[d % len(best_motif)]
        if op[0] == "C":
            cb.add_clear(1, 0xFF102030)
        elif op[0] == "P":
            cb.add_clear(1, 0xFF302010, rects=[(0, 0, 16, 16)])
        tex = 3 if op[-1] == "A" else 11
        cb.add_sparse(OP_DRAW_PRIMITIVE, [sec_textures([(0, tex)])], prim_type=4, prim_count=1)
    blob, recs, draws = cb.build()
    return blob, recs, draws, {"motif": best_motif, "score": best_score}


def search_pass_elision(rng: random.Random, cases: int, target_draws: int):
    # Maximize TBDR discardable color & depth stores while keeping DAG events <= 200 (< 256).
    # Pattern: multiple passes over (RT0=2, DS=8) separated by full color+depth+stencil clears
    # without intervening reads of RT0/DS.
    def eval_cfg(draws_per_pass: int, clear_flags: int, flip_rs: bool) -> float:
        passes = target_draws // draws_per_pass
        if passes < 4 or passes > 96:
            return -1.0
        # Full overwrite clear (color=1, depth=2, stencil=4) discards prior pass stores.
        aspects = 0
        if clear_flags & 1:
            aspects += 1
        if clear_flags & 2:
            aspects += 1
        if clear_flags & 4:
            aspects += 1
        return float((passes - 1) * aspects)

    best_cfg = (8, 7, True)
    best_score = eval_cfg(*best_cfg)
    for _ in range(cases):
        dpp = rng.choice((6, 8, 10, 12, 16))
        flags = rng.choice((1, 3, 6, 7))
        flip = rng.choice((False, True))
        sc = eval_cfg(dpp, flags, flip)
        if sc > best_score:
            best_score = sc
            best_cfg = (dpp, flags, flip)

    draws_per_pass, clear_flags, flip_rs = best_cfg
    cb = ChunkBuilder()
    base_init_record(cb, rt=2, ds=8)
    for d in range(target_draws):
        if d % draws_per_pass == 0:
            cb.add_clear(clear_flags, 0xFF224466 + (d & 0xFF), z=1.0, stencil=0)
        secs = [sec_render_states([(14, 1), (22, 2 + (d & 1))])] if flip_rs else []
        cb.add_sparse(OP_DRAW_PRIMITIVE, secs, prim_type=4, prim_count=1)
    blob, recs, draws = cb.build()
    return blob, recs, draws, {
        "draws_per_pass": draws_per_pass,
        "clear_flags": clear_flags,
        "flip_rs": flip_rs,
        "score": best_score,
    }


def search_clear_mix(rng: random.Random, cases: int, target_draws: int):
    # Maximize transitions between full fused clears and partial immediate clears.
    clear_kinds = ("full_cds", "full_c", "partial_c", "partial_cds")

    def score_motif(motif) -> float:
        transitions = sum(1 for i in range(1, len(motif)) if motif[i] != motif[i - 1])
        return float(transitions) + 2.0 * len(set(motif))

    best_motif = ("full_cds", "partial_c", "full_c", "partial_cds", "full_cds", "partial_c", "full_c", "partial_cds")
    best_score = score_motif(best_motif)
    for _ in range(cases):
        cand = list(best_motif) if rng.random() < 0.7 else [rng.choice(clear_kinds) for _ in range(8)]
        cand[rng.randrange(len(cand))] = rng.choice(clear_kinds)
        cand = tuple(cand)
        sc = score_motif(cand)
        if sc > best_score:
            best_score = sc
            best_motif = cand

    cb = ChunkBuilder()
    base_init_record(cb, rt=2, ds=8)
    for d in range(target_draws):
        ck = best_motif[d % len(best_motif)]
        if ck == "full_cds":
            cb.add_clear(7, 0xFF112233)
        elif ck == "full_c":
            cb.add_clear(1, 0xFF445566)
        elif ck == "partial_c":
            cb.add_clear(1, 0xFF778899, rects=[(0, 0, 16, 16)])
        else:
            cb.add_clear(7, 0xFFAABBCC, rects=[(4, 4, 24, 24)])
        cb.add_sparse(OP_DRAW_PRIMITIVE, [], prim_type=4, prim_count=1)
    blob, recs, draws = cb.build()
    return blob, recs, draws, {"motif": best_motif, "score": best_score}


def search_up_mixed(rng: random.Random, cases: int, target_draws: int):
    # Mix DrawPrimitive, DrawIndexedPrimitive, DrawPrimitiveUP (list+fan), DrawIndexedPrimitiveUP.
    draw_kinds = ("dp", "dip", "up_list", "up_fan", "iup")

    def score_motif(motif) -> float:
        transitions = sum(1 for i in range(1, len(motif)) if motif[i] != motif[i - 1])
        return float(transitions) + 3.0 * len(set(motif))

    best_motif = ("dp", "up_fan", "dip", "iup", "up_list", "dip", "up_fan", "dp")
    best_score = score_motif(best_motif)
    for _ in range(cases):
        cand = list(best_motif) if rng.random() < 0.7 else [rng.choice(draw_kinds) for _ in range(8)]
        cand[rng.randrange(len(cand))] = rng.choice(draw_kinds)
        cand = tuple(cand)
        sc = score_motif(cand)
        if sc > best_score:
            best_score = sc
            best_motif = cand

    cb = ChunkBuilder()
    base_init_record(cb, indexed=True)
    prev_was_up = False
    for d in range(target_draws):
        dk = best_motif[d % len(best_motif)]
        if dk == "dp":
            secs = [sec_streams([(0, 10, 0, 12, 1)])] if prev_was_up else []
            cb.add_sparse(OP_DRAW_PRIMITIVE, secs, prim_type=4, prim_count=1)
            prev_was_up = False
        elif dk == "dip":
            secs = []
            if prev_was_up:
                secs.append(sec_streams([(0, 10, 0, 12, 1)]))
                secs.append(sec_index_buffer(14))
            cb.add_sparse(OP_DRAW_INDEXED_PRIMITIVE, secs, prim_type=4, num_vertices=3, prim_count=1)
            prev_was_up = False
        elif dk == "up_list":
            cb.add_sparse(OP_DRAW_PRIMITIVE_UP, [sec_up_vertex(d)], prim_type=4, prim_count=1, stride=12)
            prev_was_up = True
        elif dk == "up_fan":
            cb.add_sparse(OP_DRAW_PRIMITIVE_UP, [sec_up_vertex(d)], prim_type=6, prim_count=1, stride=12)
            prev_was_up = True
        else:
            cb.add_sparse(
                OP_DRAW_INDEXED_PRIMITIVE_UP,
                [sec_up_index(d), sec_up_vertex(d)],
                prim_type=4,
                num_vertices=3,
                prim_count=1,
                stride=12,
                index_format=101,
            )
            prev_was_up = True
    blob, recs, draws = cb.build()
    return blob, recs, draws, {"motif": best_motif, "score": best_score}


def search_stream_indexed(rng: random.Random, cases: int, target_draws: int):
    # Mix repeated indexed draws (tryRepeatIndexed eligible) with stream offset/stride/IB churn.
    ops = ("repeat", "offset_churn", "ib_switch", "base_vertex")

    def score_motif(motif) -> float:
        repeats = sum(1 for x in motif if x == "repeat")
        churns = len(motif) - repeats
        # Reward balanced mix of repeat fast-path and stream/IB rebind churn.
        return float(min(repeats, churns) * 4 + len(set(motif)) * 3)

    best_motif = ("offset_churn", "repeat", "repeat", "base_vertex", "ib_switch", "repeat", "repeat", "offset_churn")
    best_score = score_motif(best_motif)
    for _ in range(cases):
        cand = list(best_motif) if rng.random() < 0.7 else [rng.choice(ops) for _ in range(8)]
        cand[rng.randrange(len(cand))] = rng.choice(ops)
        cand = tuple(cand)
        sc = score_motif(cand)
        if sc > best_score:
            best_score = sc
            best_motif = cand

    cb = ChunkBuilder()
    base_init_record(cb, indexed=True)
    for d in range(target_draws):
        op = best_motif[d % len(best_motif)]
        if op == "repeat":
            cb.add_sparse(
                OP_DRAW_INDEXED_PRIMITIVE,
                [],
                prim_type=4,
                base_vertex=0,
                min_vertex=0,
                num_vertices=6,
                start_index=0,
                prim_count=2,
            )
        elif op == "offset_churn":
            cb.add_sparse(
                OP_DRAW_INDEXED_PRIMITIVE,
                [sec_streams([(0, 10, (d % 4) * 32, 16, 1), (1, 12, (d % 2) * 16, 8, 1)])],
                prim_type=4,
                base_vertex=0,
                min_vertex=0,
                num_vertices=6,
                start_index=(d % 3) * 3,
                prim_count=2,
            )
        elif op == "ib_switch":
            cb.add_sparse(
                OP_DRAW_INDEXED_PRIMITIVE,
                [sec_index_buffer(14 if (d & 1) == 0 else 15)],
                prim_type=4,
                base_vertex=0,
                min_vertex=0,
                num_vertices=6,
                start_index=0,
                prim_count=2,
            )
        else:
            cb.add_sparse(
                OP_DRAW_INDEXED_PRIMITIVE,
                [],
                prim_type=4,
                base_vertex=(d % 5) * 4,
                min_vertex=0,
                num_vertices=6,
                start_index=3,
                prim_count=2,
            )
    blob, recs, draws = cb.build()
    return blob, recs, draws, {"motif": best_motif, "score": best_score}


def load_profile_patterns(asset_name: str) -> tuple[list[list[str]], str]:
    asset_path = WORKLOAD_ASSETS_DIR / asset_name
    raw = asset_path.read_bytes()
    data = json.loads(raw.decode("utf-8"))
    patterns = data.get("patterns", [])
    if not patterns:
        raise RuntimeError(f"missing patterns in {asset_path}")
    return patterns, sha256(raw).hexdigest()


def sample_profile_ops(patterns: list[list[str]], rng: random.Random, draw_budget: int) -> list[str]:
    ops: list[str] = []
    while len(ops) < draw_budget:
        seq = rng.choice(patterns)
        if not seq:
            continue
        ops.extend(seq)
    return ops[:draw_budget]


def search_cop_deferred_subpass(rng: random.Random, cases: int, draws: int) -> tuple[bytes, int, int, dict]:
    # Mirror CoP deferred MRT G-Buffer -> Lighting -> ToneMap pass chains using explicit unbinds
    # so backward liveness fuses intermediates (4, 6, 30) into TBDR tile memory while keeping
    # total DAG events strictly under ChunkPassDag::kMaxEvents (256).
    patterns, asset_sha = load_profile_patterns("cop-pass.json")
    offscreen_groups = 32
    if draws % offscreen_groups != 0 or (draws // offscreen_groups) < 4:
        raise RuntimeError(f"cop_deferred_subpass expects draws divisible into 32 groups >= 4, got {draws}")
    draws_per_group = draws // offscreen_groups
    gbuf_draws = draws_per_group - 2  # e.g. 14 G-Buffer + 1 Lighting + 1 ToneMap = 16 draws/group

    best_score = -1.0
    best_group_bias = 0
    for _ in range(cases):
        seq = sample_profile_ops(patterns, rng, draws)
        score = sum(1.0 for op in seq if op in ("Offscreen", "Draw")) / float(len(seq))
        if score > best_score:
            best_score = score
            best_group_bias = rng.randrange(0, 64)

    cb = ChunkBuilder()
    cb.add_sparse(
        OP_APPLY_STATE,
        [
            sec_render_states([(7, 0), (22, 1), (52, 0), (137, 0), (194, 0)]),
            sec_viewport(0, 0, 1280, 720),
            sec_scissor(0, 0, 1280, 720),
        ],
    )
    for g in range(offscreen_groups):
        # Kill dead G-Buffer (4, 6) before opening G-Buffer pass so TBDR load/store elide.
        cb.add_sparse(
            OP_APPLY_STATE,
            [
                sec_render_targets([(0, 4), (1, 6), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(None, explicit_unbind=True),
            ],
        )
        cb.add_clear(1, 0xFF000000)

        for d in range(gbuf_draws):
            tx = ((g * gbuf_draws + d + best_group_bias) % 16) * 80.0
            ty = ((g + d) % 9) * 80.0
            secs = [sec_up_quad_pos_color(tx - 0.5, ty - 0.5, tx + 79.5, ty + 79.5, 0xFF8040C0)]
            if d == 0:
                secs.extend(
                    [
                        sec_textures([(0, None), (1, None), (2, None), (3, None)], explicit_unbind=True),
                        sec_shaders([(0, None), (1, 92)], explicit_unbind=True),
                        sec_vertex_input(0, 0x44, None),
                    ]
                )
            cb.add_sparse(OP_DRAW_PRIMITIVE_UP, secs, prim_type=4, prim_count=2, stride=20)

        # Subpass 2: Lighting (samples G-Buffer aliases 5, 7 -> writes transient RT3 30).
        cb.add_sparse(
            OP_DRAW_PRIMITIVE_UP,
            [
                sec_render_targets([(0, 30), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(None, explicit_unbind=True),
                sec_textures([(0, 5), (1, 7), (2, None), (3, None)], explicit_unbind=True),
                sec_shaders([(0, None), (1, 94)], explicit_unbind=True),
                sec_vertex_input(0, 0x144, None),
                sec_up_fullscreen_quad_uv(1280, 720),
            ],
            prim_type=4,
            prim_count=2,
            stride=28,
        )

        # Subpass 3: ToneMap (samples transient alias 31 -> writes final RT0 2).
        cb.add_sparse(
            OP_DRAW_PRIMITIVE_UP,
            [
                sec_render_targets([(0, 2), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(None, explicit_unbind=True),
                sec_textures([(0, 31), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_shaders([(0, None), (1, 96)], explicit_unbind=True),
                sec_vertex_input(0, 0x144, None),
                sec_up_fullscreen_quad_uv(1280, 720),
            ],
            prim_type=4,
            prim_count=2,
            stride=28,
        )

    # Trailing clear proves intermediate RTs (4, 6, 30) are dead at chunk end.
    cb.add_sparse(
        OP_APPLY_STATE,
        [
            sec_render_targets([(0, 4), (1, 6), (2, 30), (3, None)], explicit_unbind=True),
            sec_depth_stencil(None, explicit_unbind=True),
        ],
    )
    cb.add_clear(1, 0xFF000000)
    blob, recs, draws_out = cb.build()
    meta = {
        "asset": "cop-pass.json",
        "asset_sha256": asset_sha,
        "groups": offscreen_groups,
        "draws_per_group": draws_per_group,
        "dag_events": offscreen_groups * 4 + 1,
        "score": best_score,
    }
    return blob, recs, draws_out, meta


def search_cop_uma_deferred_subpass(rng: random.Random, cases: int, draws: int) -> tuple[bytes, int, int, dict]:
    # Mirror real CoP Day deferred MRT chains WITH flat PS UMA constant bank
    # bindings (SEC_UMA_CONST_BANK) on G-Buffer/Lighting draws. Reproduces CoP
    # Day's PreflightUmaConstIslands subpass-fusion blocker at 1280x720.
    patterns, asset_sha = load_profile_patterns("cop-pass.json")
    offscreen_groups = 32
    if draws % offscreen_groups != 0 or (draws // offscreen_groups) < 4:
        raise RuntimeError(f"cop_uma_deferred_subpass expects draws divisible into 32 groups >= 4, got {draws}")
    draws_per_group = draws // offscreen_groups
    gbuf_draws = draws_per_group - 2

    best_score = -1.0
    best_group_bias = 0
    for _ in range(cases):
        seq = sample_profile_ops(patterns, rng, draws)
        score = sum(1.0 for op in seq if op in ("Offscreen", "Draw")) / float(len(seq))
        if score > best_score:
            best_score = score
            best_group_bias = rng.randrange(0, 64)

    cb = ChunkBuilder()
    cb.add_sparse(
        OP_APPLY_STATE,
        [
            sec_render_states([(7, 0), (22, 1), (52, 0), (137, 0), (194, 0)]),
            sec_viewport(0, 0, 1280, 720),
            sec_scissor(0, 0, 1280, 720),
        ],
    )
    uma_binds = 0
    for g in range(offscreen_groups):
        cb.add_sparse(
            OP_APPLY_STATE,
            [
                sec_render_targets([(0, 4), (1, 6), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(None, explicit_unbind=True),
            ],
        )
        cb.add_clear(1, 0xFF000000)

        for d in range(gbuf_draws):
            tx = ((g * gbuf_draws + d + best_group_bias) % 4) * 320.0
            ty = ((g + d) % 3) * 240.0
            secs = [sec_up_quad_pos_color(tx - 0.5, ty - 0.5, tx + 319.5, ty + 239.5, 0xFF8040C0)]
            if d == 0:
                cursor = ((g * 3) % 12) * 4096
                secs.extend(
                    [
                        sec_textures([(0, None), (1, None), (2, None), (3, None)], explicit_unbind=True),
                        sec_shaders([(0, None), (1, 92)], explicit_unbind=True),
                        sec_vertex_input(0, 0x44, None),
                        sec_uma_const_bank([(cursor, 1, UMA_FLAT_BANK, UMA_PS_FLAT_REGS)]),
                    ]
                )
                uma_binds += 1
            cb.add_sparse(OP_DRAW_PRIMITIVE_UP, secs, prim_type=4, prim_count=2, stride=20)

        # Subpass 2: Lighting (samples G-Buffer aliases 5, 7 -> writes transient RT3 30) with UMA consts.
        light_cursor = ((g * 3 + 1) % 12) * 4096
        cb.add_sparse(
            OP_DRAW_PRIMITIVE_UP,
            [
                sec_render_targets([(0, 30), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(None, explicit_unbind=True),
                sec_textures([(0, 5), (1, 7), (2, None), (3, None)], explicit_unbind=True),
                sec_shaders([(0, None), (1, 94)], explicit_unbind=True),
                sec_vertex_input(0, 0x144, None),
                sec_uma_const_bank([(light_cursor, 1, UMA_FLAT_BANK, UMA_PS_FLAT_REGS)]),
                sec_up_fullscreen_quad_uv(1280, 720),
            ],
            prim_type=4,
            prim_count=2,
            stride=28,
        )
        uma_binds += 1

        # Subpass 3: ToneMap (samples transient alias 31 -> writes final RT0 2).
        cb.add_sparse(
            OP_DRAW_PRIMITIVE_UP,
            [
                sec_render_targets([(0, 2), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(None, explicit_unbind=True),
                sec_textures([(0, 31), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_shaders([(0, None), (1, 96)], explicit_unbind=True),
                sec_vertex_input(0, 0x144, None),
                sec_up_fullscreen_quad_uv(1280, 720),
            ],
            prim_type=4,
            prim_count=2,
            stride=28,
        )

    # Trailing clear proves intermediate RTs (4, 6, 30) are dead at chunk end.
    cb.add_sparse(
        OP_APPLY_STATE,
        [
            sec_render_targets([(0, 4), (1, 6), (2, 30), (3, None)], explicit_unbind=True),
            sec_depth_stencil(None, explicit_unbind=True),
        ],
    )
    cb.add_clear(1, 0xFF000000)
    blob, recs, draws_out = cb.build()
    meta = {
        "asset": "cop-pass.json",
        "asset_sha256": asset_sha,
        "groups": offscreen_groups,
        "draws_per_group": draws_per_group,
        "uma_const_binds": uma_binds,
        "dag_events": offscreen_groups * 4 + 1,
        "score": best_score,
    }
    return blob, recs, draws_out, meta


def search_cop_tbdr_depth_store_churn(rng: random.Random, cases: int, draws: int) -> tuple[bytes, int, int, dict]:
    # Mirror CoP Day's ~24-pass / heavy D24S8 depth-stencil & MRT color store
    # traffic at 1280x720 with large screen-space quads so GPU DRAM load/store
    # cost is directly observable in dxmt9-bench-gpu gpu_ns.
    patterns, asset_sha = load_profile_patterns("cop-pass.json")
    cycles = 8
    passes_per_cycle = 4
    total_passes = cycles * passes_per_cycle
    if draws % total_passes != 0 or (draws // total_passes) < 4:
        raise RuntimeError(f"cop_tbdr_depth_store_churn expects draws divisible by {total_passes}, got {draws}")
    draws_per_pass = draws // total_passes

    best_score = -1.0
    best_bias = 0
    for _ in range(cases):
        seq = sample_profile_ops(patterns, rng, draws)
        score = sum(1.0 for op in seq if op in ("Offscreen", "Clear", "Draw")) / float(len(seq))
        if score > best_score:
            best_score = score
            best_bias = rng.randrange(0, 32)

    cb = ChunkBuilder()
    cb.add_sparse(
        OP_APPLY_STATE,
        [
            sec_render_states([(7, 1), (14, 1), (22, 1), (52, 0), (137, 0), (194, 0)]),
            sec_viewport(0, 0, 1280, 720),
            sec_scissor(0, 0, 1280, 720),
        ],
    )
    clears_emitted = 0
    for c in range(cycles):
        # Pass 1: Z-prepass / shadow write into RT1 (4) + DS0 (8) with full clear.
        cb.add_sparse(
            OP_APPLY_STATE,
            [
                sec_render_targets([(0, 4), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(8, explicit_unbind=True),
                sec_textures([(0, None), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_shaders([(0, None), (1, 92)], explicit_unbind=True),
                sec_render_states([(7, 1), (14, 1)]),
                sec_vertex_input(0, 0x44, None),
            ],
        )
        cb.add_clear(7, 0xFF102030)
        clears_emitted += 1
        for d in range(draws_per_pass):
            tx = ((c + d + best_bias) % 2) * 640.0
            ty = ((c + d) % 2) * 360.0
            cb.add_sparse(
                OP_DRAW_PRIMITIVE_UP,
                [sec_up_quad_pos_color(tx - 0.5, ty - 0.5, tx + 639.5, ty + 359.5, 0xFF406080)],
                prim_type=4,
                prim_count=2,
                stride=20,
            )

        # Pass 2: MRT G-Buffer (4, 6) reusing DS0 (8) — forces DS0 reload then dead after pass.
        cb.add_sparse(
            OP_APPLY_STATE,
            [
                sec_render_targets([(0, 4), (1, 6), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(8, explicit_unbind=True),
                sec_render_states([(7, 1), (14, 1)]),
            ],
        )
        for d in range(draws_per_pass):
            tx = ((c * 3 + d + best_bias) % 2) * 640.0
            ty = ((d >> 1) % 2) * 360.0
            cb.add_sparse(
                OP_DRAW_PRIMITIVE_UP,
                [sec_up_quad_pos_color(tx - 0.5, ty - 0.5, tx + 639.5, ty + 359.5, 0xFF7050A0)],
                prim_type=4,
                prim_count=2,
                stride=20,
            )

        # Pass 3: Secondary depth/shadow pass on RT3 (30) + DS1 (28) with full clear.
        cb.add_sparse(
            OP_APPLY_STATE,
            [
                sec_render_targets([(0, 30), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(28, explicit_unbind=True),
                sec_textures([(0, 5), (1, 7), (2, None), (3, None)], explicit_unbind=True),
                sec_shaders([(0, None), (1, 94)], explicit_unbind=True),
                sec_render_states([(7, 1), (14, 1)]),
                sec_vertex_input(0, 0x144, None),
            ],
        )
        cb.add_clear(7, 0xFF203040)
        clears_emitted += 1
        for d in range(draws_per_pass):
            cb.add_sparse(
                OP_DRAW_PRIMITIVE_UP,
                [sec_up_fullscreen_quad_uv(1280, 720)],
                prim_type=4,
                prim_count=2,
                stride=28,
            )

        # Pass 4: Composite to RT0 (2) sampling RT3 alias (31), no DS.
        cb.add_sparse(
            OP_APPLY_STATE,
            [
                sec_render_targets([(0, 2), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_depth_stencil(None, explicit_unbind=True),
                sec_textures([(0, 31), (1, None), (2, None), (3, None)], explicit_unbind=True),
                sec_shaders([(0, None), (1, 96)], explicit_unbind=True),
                sec_render_states([(7, 0), (14, 0)]),
                sec_vertex_input(0, 0x144, None),
            ],
        )
        for d in range(draws_per_pass):
            cb.add_sparse(
                OP_DRAW_PRIMITIVE_UP,
                [sec_up_fullscreen_quad_uv(1280, 720)],
                prim_type=4,
                prim_count=2,
                stride=28,
            )

    # Trailing full clears prove transient RTs (4, 6, 30) and both DS (8, 28) are dead at chunk end.
    cb.add_sparse(
        OP_APPLY_STATE,
        [
            sec_render_targets([(0, 4), (1, 6), (2, 30), (3, None)], explicit_unbind=True),
            sec_depth_stencil(8, explicit_unbind=True),
        ],
    )
    cb.add_clear(7, 0xFF000000)
    cb.add_sparse(
        OP_APPLY_STATE,
        [
            sec_render_targets([(0, 4), (1, None), (2, None), (3, None)], explicit_unbind=True),
            sec_depth_stencil(28, explicit_unbind=True),
        ],
    )
    cb.add_clear(6, 0xFF000000)
    clears_emitted += 2

    blob, recs, draws_out = cb.build()
    meta = {
        "asset": "cop-pass.json",
        "asset_sha256": asset_sha,
        "cycles": cycles,
        "passes_per_cycle": passes_per_cycle,
        "draws_per_pass": draws_per_pass,
        "clears": clears_emitted,
        "score": best_score,
    }
    return blob, recs, draws_out, meta


def search_cop_r2_pass_query(rng: random.Random, cases: int, draws: int) -> tuple[bytes, int, int, dict]:
    patterns, asset_sha = load_profile_patterns("cop-pass.json")
    best_ops: list[str] = []
    best_score = -1.0
    for _ in range(cases):
        ops = sample_profile_ops(patterns, rng, draws)
        switches = sum(1 for a, b in zip(ops, ops[1:]) if a != b)
        off_frac = sum(1 for op in ops if op == "Offscreen") / float(len(ops))
        score = switches + off_frac * 64.0
        if score > best_score:
            best_score = score
            best_ops = ops

    cb = ChunkBuilder()
    base_init_record(cb, rt=4, ds=8, indexed=False)
    cb.add_clear(3, 0xFF102030)

    offscreen_rts = (4, 6, 30)
    alias_tex = (5, 7, 31)
    active_rt = 4
    active_ds = 8
    switches_emitted = 0
    queries_emitted = 0
    pass_budget = 64  # Keep total passes + clears strictly < 256.

    for d, op in enumerate(best_ops):
        is_final_slice = d >= draws - 16
        secs: list[SectionSpec] = []
        want_rt = active_rt
        want_ds = active_ds
        if is_final_slice and active_rt != 2:
            want_rt = 2
            want_ds = 8
        elif not is_final_slice and (d % 10) == 0 and switches_emitted < pass_budget:
            if op == "Offscreen":
                want_rt = offscreen_rts[(d // 10) % len(offscreen_rts)]
                want_ds = 28 if ((d // 20) & 1) else 8
            elif op == "Back":
                want_rt = 2
                want_ds = 8

        if want_rt != active_rt or want_ds != active_ds:
            active_rt = want_rt
            active_ds = want_ds
            switches_emitted += 1
            secs.append(sec_render_targets([(0, active_rt), (1, None), (2, None), (3, None)], explicit_unbind=True))
            secs.append(sec_depth_stencil(active_ds))
            if active_rt == 2:
                src_tex = alias_tex[(d // 10) % len(alias_tex)]
            else:
                src_tex = 11 if (d & 1) == 0 else 13
            secs.append(sec_textures([(0, src_tex)]))

        if (d % 8) == 0:
            q_oid = 40 if ((d // 8) & 1) == 0 else 42
            cb.add_query_issue(q_oid, QUERY_ISSUE_FLAG_BEGIN)
            queries_emitted += 1

        secs.append(sec_shaders([(0, VS_PSO_IDS[d & 1]), (1, PS_PSO_IDS[d & 1])]))
        secs.append(sec_render_states([(7, 1), (14, 1), (22, 1 if (d & 1) else 2), (23, 4)]))
        cb.add_sparse(OP_DRAW_PRIMITIVE, secs, start_vertex=(d % 8) * 3, prim_count=1)
        if active_rt != 2 and want_rt != 2 and (d % 40) == 0 and d > 0:
            cb.add_clear(3, 0xFF182432)

        if (d % 8) == 3 or d == draws - 1:
            if (d % 8) >= 0 and ((d - (d % 8)) % 8) == 0 and (d % 8) <= 3:
                q_oid = 40 if (((d // 8) & 1) == 0) else 42
                cb.add_query_issue(q_oid, QUERY_ISSUE_FLAG_END)

    blob, recs, draws_out = cb.build()
    meta = {
        "asset": "cop-pass.json",
        "asset_sha256": asset_sha,
        "pass_switches": switches_emitted,
        "queries_issued": queries_emitted,
        "score": best_score,
    }
    return blob, recs, draws_out, meta


def search_sfiv_up_pso_churn(rng: random.Random, cases: int, draws: int) -> tuple[bytes, int, int, dict]:
    patterns, asset_sha = load_profile_patterns("sfiv.json")
    best_ops: list[str] = []
    best_score = -1.0
    for _ in range(cases):
        ops = sample_profile_ops(patterns, rng, draws)
        up_count = sum(1 for op in ops if op == "UP")
        off_count = sum(1 for op in ops if op == "StreamOffset")
        score = float(min(up_count, off_count)) + sum(1 for a, b in zip(ops, ops[1:]) if a != b)
        if score > best_score:
            best_score = score
            best_ops = ops

    cb = ChunkBuilder()
    base_init_record(cb, rt=2, ds=8, indexed=True)
    cb.add_clear(3, 0xFF0E141C)

    for d, op in enumerate(best_ops):
        vs_oid = VS_PSO_IDS[(d * 3 + (d >> 3)) & 7]
        ps_oid = PS_PSO_IDS[(d + (d >> 3)) & 7]
        secs = [
            sec_shaders([(0, vs_oid), (1, ps_oid)]),
            sec_render_states([(22, 1 + (d % 3)), (7, 1), (14, 1 if (d & 1) else 0)]),
            sec_textures([(0, 11 if (d & 1) == 0 else 13)]),
            sec_samplers([(0, 1, 1 + (d & 1)), (0, 2, 1 + (d & 1))]),
        ]
        if (d & 3) == 0:
            cb.add_const(OP_SET_VS_CONST_F, 0, 2, d + 1)
            cb.add_const(OP_SET_PS_CONST_F, 0, 2, d + 17)
        if op == "UP":
            if (d & 1) == 0:
                cb.add_sparse(
                    OP_DRAW_PRIMITIVE_UP,
                    secs + [sec_up_vertex(d)],
                    prim_type=4,
                    prim_count=1,
                    stride=12,
                )
            else:
                cb.add_sparse(
                    OP_DRAW_INDEXED_PRIMITIVE_UP,
                    secs + [sec_up_index(d), sec_up_vertex(d)],
                    prim_type=4,
                    min_vertex=0,
                    num_vertices=3,
                    prim_count=1,
                    stride=12,
                    index_format=101,
                )
        elif op == "StreamOffset":
            secs.append(sec_streams([(0, 10 if (d & 1) == 0 else 12, (d % 6) * 36, 12, 1)]))
            cb.add_sparse(OP_DRAW_PRIMITIVE, secs, start_vertex=(d % 3) * 3, prim_count=1)
        else:  # Stream
            secs.append(sec_streams([(0, 10 if (d & 1) == 0 else 12, 0, 12, 1)]))
            cb.add_sparse(OP_DRAW_PRIMITIVE, secs, start_vertex=(d % 4) * 3, prim_count=1)

    blob, recs, draws_out = cb.build()
    meta = {
        "asset": "sfiv.json",
        "asset_sha256": asset_sha,
        "pso_pairs": len(VS_PSO_IDS) * len(PS_PSO_IDS),
        "score": best_score,
    }
    return blob, recs, draws_out, meta


def search_d3dmark_profile_mix(rng: random.Random, cases: int, draws: int) -> tuple[bytes, int, int, dict]:
    p05, sha05 = load_profile_patterns("3dmark05.json")
    p06, sha06 = load_profile_patterns("3dmark06.json")
    best_05: list[str] = []
    best_06: list[str] = []
    best_score = -1.0
    for _ in range(cases):
        ops05 = sample_profile_ops(p05, rng, draws)
        ops06 = sample_profile_ops(p06, rng, draws)
        score = len(set(ops05)) * 10.0 + len(set(ops06)) * 10.0 + sum(
            1 for a, b in zip(ops06, ops06[1:]) if a != b
        )
        if score > best_score:
            best_score = score
            best_05 = ops05
            best_06 = ops06

    cb = ChunkBuilder()
    base_init_record(cb, rt=4, ds=8, indexed=True)
    cb.add_clear(3, 0xFF1A222C)

    rts = (4, 6, 30, 2)
    dss = (8, 28)
    cur_rt = 4
    cur_ds = 8
    rt_idx = 0
    ds_idx = 0
    pass_changes = 0
    clears_emitted = 1
    pass_limit = 56  # Strictly below kMaxEvents (256).

    for d, (op05, op06) in enumerate(zip(best_05, best_06)):
        secs: list[SectionSpec] = []
        is_tail = d >= draws - 16
        if is_tail:
            want_rt, want_ds = 2, 8
        elif (d % 10) == 0 and pass_changes < pass_limit:
            if op06 in ("SwitchRT", "Color", "ColorDepth"):
                rt_idx = (rt_idx + 1) % len(rts)
            if op06 in ("SwitchDS", "ColorDepth"):
                ds_idx = (ds_idx + 1) % len(dss)
            want_rt = rts[rt_idx]
            want_ds = dss[ds_idx]
        else:
            want_rt, want_ds = cur_rt, cur_ds

        if want_rt != cur_rt or want_ds != cur_ds:
            cur_rt, cur_ds = want_rt, want_ds
            pass_changes += 1
            secs.append(sec_render_targets([(0, cur_rt), (1, None), (2, None), (3, None)], explicit_unbind=True))
            secs.append(sec_depth_stencil(cur_ds))
            if (pass_changes % 6) == 0 and clears_emitted < 16 and not is_tail:
                cb.add_sparse(OP_APPLY_STATE, secs)
                secs = []
                cb.add_clear(3, 0xFF141C24)
                clears_emitted += 1

        if op05 == "IndexedOther":
            secs.append(sec_index_buffer(14 if (d & 1) == 0 else 15))
            start_idx = 0
            base_vtx = 0
        elif op05 == "IndexedPair":
            secs.append(sec_streams([(0, 12 if (d & 1) == 0 else 10, (d & 1) * 36, 12, 1)]))
            secs.append(sec_index_buffer(15 if (d & 1) == 0 else 14))
            start_idx = 0
            base_vtx = 0
        elif op05 == "IndexedOffset":
            start_idx = (d % 4) * 3
            base_vtx = (d % 5) * 3
        else:  # Indexed
            start_idx = 0
            base_vtx = 0

        secs.append(sec_shaders([(0, VS_PSO_IDS[d % 4]), (1, PS_PSO_IDS[d % 4])]))
        secs.append(sec_textures([(0, 11 if (d & 1) == 0 else 9)]))
        cb.add_sparse(
            OP_DRAW_INDEXED_PRIMITIVE,
            secs,
            prim_type=4,
            base_vertex=base_vtx,
            min_vertex=0,
            num_vertices=12,
            start_index=start_idx,
            prim_count=2,
        )

    blob, recs, draws_out = cb.build()
    meta = {
        "assets": ["3dmark05.json", "3dmark06.json"],
        "asset_sha256": {"3dmark05.json": sha05, "3dmark06.json": sha06},
        "pass_changes": pass_changes,
        "clears": clears_emitted,
        "score": best_score,
    }
    return blob, recs, draws_out, meta


WORKLOADS = (
    ("steady_512", "steady", search_steady),
    ("const_churn_512", "const_churn", search_const_churn),
    ("state_thrash_512", "state_thrash", search_state_thrash),
    ("raw_alias_512", "raw_alias", search_raw_alias),
    ("pass_elision_tbdr", "pass_elision", search_pass_elision),
    ("clear_mix_512", "clear_mix", search_clear_mix),
    ("up_mixed_512", "up_mixed", search_up_mixed),
    ("stream_indexed_512", "stream_indexed", search_stream_indexed),
    ("cop_deferred_subpass", "cop_deferred", search_cop_deferred_subpass),
    ("cop_r2_pass_query", "cop_r2_pass_query", search_cop_r2_pass_query),
    ("sfiv_up_pso_churn", "sfiv_up_pso_churn", search_sfiv_up_pso_churn),
    ("d3dmark_profile_mix", "d3dmark_profile_mix", search_d3dmark_profile_mix),
    ("cop_uma_deferred_subpass", "cop_uma_deferred", search_cop_uma_deferred_subpass),
    ("cop_tbdr_depth_store_churn", "cop_depth_store", search_cop_tbdr_depth_store_churn),
)


def verify_with_bench(bench_bin: Path, manifest_path: Path) -> None:
    by_lowering: dict[str, dict[str, dict]] = {}
    for lowering in ("tbdr", "conservative"):
        out = subprocess.check_output(
            [
                str(bench_bin),
                "--manifest",
                str(manifest_path),
                "--lane",
                "direct-wire",
                "--pass-lowering",
                lowering,
                "--warmup",
                "1",
                "--iters",
                "1",
                "--rounds",
                "1",
            ],
            text=True,
        )
        rows = [json.loads(line) for line in out.splitlines() if line.strip()]
        by_lowering[lowering] = {row["seed_id"]: row for row in rows}
        if len(by_lowering[lowering]) != len(WORKLOADS):
            raise RuntimeError(f"{lowering}: expected {len(WORKLOADS)} seeds, got {len(by_lowering[lowering])}")
        for seed_id, row in by_lowering[lowering].items():
            if row["post_warmup_allocs"] != 0:
                raise RuntimeError(f"{lowering}/{seed_id}: nonzero post_warmup_allocs={row['post_warmup_allocs']}")

    elision_tbdr = by_lowering["tbdr"]["pass_elision_tbdr"]
    elision_cons = by_lowering["conservative"]["pass_elision_tbdr"]
    if elision_tbdr["discarded_color_stores"] <= 0 or elision_tbdr["discarded_depth_stores"] <= 0:
        raise RuntimeError(f"pass_elision_tbdr under tbdr expected discarded stores > 0, got {elision_tbdr}")
    if elision_cons["discarded_color_stores"] != 0 or elision_cons["discarded_depth_stores"] != 0:
        raise RuntimeError(f"pass_elision_tbdr under conservative expected 0 discarded stores, got {elision_cons}")

    raw_row = by_lowering["tbdr"]["raw_alias_512"]
    if raw_row["raw_hazard_splits"] <= 0:
        raise RuntimeError(f"raw_alias_512 expected raw_hazard_splits > 0, got {raw_row}")

    cop_tbdr = by_lowering["tbdr"]["cop_deferred_subpass"]
    if cop_tbdr["raw_hazard_splits"] <= 0:
        raise RuntimeError(f"cop_deferred_subpass expected raw_hazard_splits > 0, got {cop_tbdr}")


def verify_with_gpu_bench(gpu_bench_bin: Path, manifest_path: Path) -> None:
    env = os.environ.copy()
    env["MTL_DEBUG_LAYER"] = "1"
    env.setdefault("DXMT9_PREWARM", "disabled")
    out = subprocess.check_output(
        [
            str(gpu_bench_bin),
            "--manifest",
            str(manifest_path),
            "--compare",
            "lowering",
            "--warmup",
            "1",
            "--iters",
            "1",
            "--rounds",
            "4",
            "--rt-width",
            "1280",
            "--rt-height",
            "720",
        ],
        text=True,
        env=env,
    )
    rows = [json.loads(line) for line in out.splitlines() if line.strip()]
    by_lane: dict[str, dict[str, dict]] = {"conservative": {}, "tbdr": {}}
    for row in rows:
        lane = row["lane"]
        if lane not in by_lane:
            raise RuntimeError(f"unexpected GPU lane {lane!r}")
        if row["gpu_errors"] != 0:
            raise RuntimeError(f"{lane}/{row['seed_id']}: nonzero gpu_errors={row['gpu_errors']}")
        if not row.get("pixel_parity_checked"):
            raise RuntimeError(f"{lane}/{row['seed_id']}: missing pixel_parity_checked")
        if float(row.get("gpu_ns", 0.0)) <= 0.0 or int(row.get("gpu_samples", 0)) <= 0:
            raise RuntimeError(f"{lane}/{row['seed_id']}: missing positive gpu_ns/gpu_samples: {row}")
        by_lane[lane][row["seed_id"]] = row

    for lane in ("conservative", "tbdr"):
        if len(by_lane[lane]) != len(WORKLOADS):
            raise RuntimeError(f"GPU {lane}: expected {len(WORKLOADS)} seeds, got {len(by_lane[lane])}")

    elision_tbdr = by_lane["tbdr"]["pass_elision_tbdr"]
    elision_cons = by_lane["conservative"]["pass_elision_tbdr"]
    if elision_tbdr["discarded_color_stores"] <= 0 or elision_tbdr["discarded_depth_stores"] <= 0:
        raise RuntimeError(f"GPU pass_elision_tbdr under tbdr expected discarded stores > 0, got {elision_tbdr}")
    if elision_cons["discarded_color_stores"] != 0 or elision_cons["discarded_depth_stores"] != 0:
        raise RuntimeError(f"GPU pass_elision_tbdr under conservative expected 0 discarded stores, got {elision_cons}")

    cop_tbdr = by_lane["tbdr"]["cop_deferred_subpass"]
    cop_cons = by_lane["conservative"]["cop_deferred_subpass"]
    if cop_tbdr["fused_subpasses"] <= 0 or cop_tbdr["elided_subpass_stores"] <= 0:
        raise RuntimeError(f"GPU cop_deferred_subpass under tbdr expected subpass fusion > 0, got {cop_tbdr}")
    if cop_tbdr["opened_passes"] >= cop_cons["opened_passes"]:
        raise RuntimeError(
            f"GPU cop_deferred_subpass expected fewer opened passes under tbdr ({cop_tbdr}) than conservative ({cop_cons})"
        )
    if cop_cons["fused_subpasses"] != 0 or cop_cons["elided_subpass_stores"] != 0:
        raise RuntimeError(f"GPU cop_deferred_subpass under conservative expected 0 fused subpasses, got {cop_cons}")

    cop_uma_tbdr = by_lane["tbdr"]["cop_uma_deferred_subpass"]
    if cop_uma_tbdr.get("subpass_blocked_uma_const_islands", 0) <= 0 and cop_uma_tbdr["fused_subpasses"] <= 0:
        raise RuntimeError(
            f"GPU cop_uma_deferred_subpass under tbdr expected UMA-const blocker or fusion > 0, got {cop_uma_tbdr}"
        )

    depth_tbdr = by_lane["tbdr"]["cop_tbdr_depth_store_churn"]
    depth_cons = by_lane["conservative"]["cop_tbdr_depth_store_churn"]
    if depth_tbdr["discarded_depth_stores"] <= 0 or depth_tbdr["discarded_color_stores"] <= 0:
        raise RuntimeError(f"GPU cop_tbdr_depth_store_churn under tbdr expected discarded stores > 0, got {depth_tbdr}")
    if depth_cons["discarded_depth_stores"] != 0 or depth_cons["discarded_color_stores"] != 0:
        raise RuntimeError(
            f"GPU cop_tbdr_depth_store_churn under conservative expected 0 discarded stores, got {depth_cons}"
        )


def collect_source_assets() -> dict[str, str]:
    out: dict[str, str] = {}
    for name in ("cop-pass.json", "sfiv.json", "3dmark05.json", "3dmark06.json"):
        asset = WORKLOAD_ASSETS_DIR / name
        if asset.is_file():
            out[str(asset.relative_to(REPO_ROOT))] = sha256(asset.read_bytes()).hexdigest()
    return out


def generate_corpus(out_dir: Path, seed: int, cases: int, draws: int) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    campaign_id = "pbt-bench-v1"
    source = "LGPL-2.1-or-later deterministic property-fuzz V2 benchmark generator"
    manifest_rows = [
        f"# Property-fuzz-driven native CPU DirectWire V2 benchmark corpus (seed={seed}, cases={cases}, draws={draws}).\n"
    ]
    recipes_summary = {
        "schema": 1,
        "campaign_id": campaign_id,
        "generator_seed": seed,
        "cases_per_workload": cases,
        "target_draws": draws,
        "source_assets": collect_source_assets(),
        "workloads": {},
    }

    for idx, (seed_id, workload_class, fn) in enumerate(WORKLOADS):
        rng = random.Random(seed + idx * 1009)
        blob, rec_count, draw_count, meta = fn(rng, cases, draws)
        if draw_count != draws:
            raise RuntimeError(f"{seed_id}: expected {draws} draws, got {draw_count}")
        digest = sha256(blob).hexdigest()
        filename = f"{seed_id}.bin"
        (out_dir / filename).write_bytes(blob)
        manifest_rows.append(
            f'''[[seed]]
seed_id = "{seed_id}"
file = "{filename}"
sha256 = "{digest}"
campaign_id = "{campaign_id}"
source = "{source}"
workload_class = "{workload_class}"
record_count = "{rec_count}"
draw_count = "{draw_count}"
perf_corpus = true
'''
        )
        recipes_summary["workloads"][seed_id] = {
            "file": filename,
            "sha256": digest,
            "workload_class": workload_class,
            "record_count": rec_count,
            "draw_count": draw_count,
            "byte_size": len(blob),
            "meta": meta,
        }

    manifest_path = out_dir / "MANIFEST.toml"
    manifest_path.write_text("\n".join(manifest_rows), encoding="utf-8")
    (out_dir / "recipes.json").write_text(json.dumps(recipes_summary, indent=2) + "\n", encoding="utf-8")
    return recipes_summary


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("benchmarks/seeds/pbt"))
    parser.add_argument("--seed", type=int, default=20261218)
    parser.add_argument("--cases", type=int, default=64)
    parser.add_argument("--draws", type=int, default=512)
    parser.add_argument("--verify-bench", type=Path, help="Optional dxmt9-bench binary to verify all generated seeds")
    parser.add_argument("--verify-gpu-bench", type=Path, help="Optional dxmt9-bench-gpu binary to verify with MTL_DEBUG_LAYER=1")
    args = parser.parse_args()

    summary = generate_corpus(args.out, args.seed, args.cases, args.draws)
    manifest_path = args.out / "MANIFEST.toml"
    if args.verify_bench:
        verify_with_bench(args.verify_bench.resolve(), manifest_path.resolve())
        print(f"Verified {len(WORKLOADS)} PBT benchmark seeds with {args.verify_bench}")
    if args.verify_gpu_bench:
        verify_with_gpu_bench(args.verify_gpu_bench.resolve(), manifest_path.resolve())
        print(f"Verified {len(WORKLOADS)} PBT benchmark seeds on Metal 4 GPU with {args.verify_gpu_bench}")
    if not args.verify_bench and not args.verify_gpu_bench:
        print(f"Generated {len(WORKLOADS)} PBT benchmark seeds in {args.out}")
    for seed_id, info in summary["workloads"].items():
        print(f"  {seed_id}: records={info['record_count']} draws={info['draw_count']} bytes={info['byte_size']} sha256={info['sha256'][:12]}...")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
