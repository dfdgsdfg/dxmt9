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
OP_APPLY_STATE = 28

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


def sec_textures(entries: list[tuple[int, int | None]]) -> SectionSpec:
    entries = sorted(entries, key=lambda x: x[0])
    payload = bytearray()
    refs = []
    for i, (slot, oid) in enumerate(entries):
        valid = 1 if oid is not None else 0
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


def sec_shaders(entries: list[tuple[int, int | None]]) -> SectionSpec:
    entries = sorted(entries, key=lambda x: x[0])
    payload = bytearray()
    refs = []
    for i, (stage, oid) in enumerate(entries):
        valid = 1 if oid is not None else 0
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


def sec_render_targets(entries: list[tuple[int, int | None]]) -> SectionSpec:
    entries = sorted(entries, key=lambda x: x[0])
    payload = bytearray()
    refs = []
    for i, (slot, oid) in enumerate(entries):
        valid = 1 if oid is not None else 0
        refs.append((i * 16 + 8, oid))
        payload.extend(struct.pack("<4I", slot, valid, NULL_HANDLE, 0))
    return SectionSpec(SEC_RENDER_TARGET, 16, len(entries), bytes(payload), tuple(refs))


def sec_depth_stencil(oid: int | None) -> SectionSpec:
    valid = 1 if oid is not None else 0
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


WORKLOADS = (
    ("steady_512", "steady", search_steady),
    ("const_churn_512", "const_churn", search_const_churn),
    ("state_thrash_512", "state_thrash", search_state_thrash),
    ("raw_alias_512", "raw_alias", search_raw_alias),
    ("pass_elision_tbdr", "pass_elision", search_pass_elision),
    ("clear_mix_512", "clear_mix", search_clear_mix),
    ("up_mixed_512", "up_mixed", search_up_mixed),
    ("stream_indexed_512", "stream_indexed", search_stream_indexed),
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


def generate_corpus(out_dir: Path, seed: int, cases: int, draws: int) -> dict:
    out_dir.mkdir(parents=True, exist_ok=True)
    campaign_id = "pbt-bench-v1"
    source = "MIT-owned deterministic property-fuzz V2 benchmark generator"
    manifest_rows = [
        f"# Property-fuzz-driven native CPU DirectWire V2 benchmark corpus (seed={seed}, cases={cases}, draws={draws}).\n"
    ]
    recipes_summary = {
        "schema": 1,
        "campaign_id": campaign_id,
        "generator_seed": seed,
        "cases_per_workload": cases,
        "target_draws": draws,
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
