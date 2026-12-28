#!/usr/bin/env python3
"""Audit unidirectional directory layer boundaries across src/d3d9/pe/ and src/d3d8/.

Enforces the 7-layer strictly unidirectional PE hierarchy:
  L0: src/d3d9/pe/abi/        (shared with d3d8 + pure ABI/section/knob/algebra primitives)
  L1: src/d3d9/pe/lifetime/   (COM lifetime, handle retainer, wire types, ST binding pins)
  L2: src/d3d9/pe/state/      (state tables, shadows, const shadows, light bank, StateBlock)
  L3: src/d3d9/pe/recorder/   (recorder lock/FSM, commit transition, semantic owner/producer)
  L4: src/d3d9/pe/resources/  (child COM wrappers, subresource lock, buffer/texture/WSI)
  L5: src/d3d9/pe/swvp/       (standalone ProcessVertices CPU pipeline)
  L6: src/d3d9/pe/device/     (D3D9DeviceImpl TUs, child_context adapter, factory, exports)

Also enforces:
  - Zero stray source/header files directly inside flat src/d3d9/pe/.
  - Zero textual `.inc.hpp` fragments inside src/d3d9/pe/.
  - Zero upward #include edges (dst_layer > src_layer) and zero #include cycles.
  - src/d3d8/ may only include src/d3d9/pe/abi/ (never higher PE layers).
  - src/d3d9/pe/resources/ never includes src/d3d9/pe/device/.
  - Every domain="pe" model in formal/tla/MANIFEST.toml declares a valid
    boundary `axis`, non-empty `scope`, and acyclic same-axis `refines` chain.
"""

from __future__ import annotations

import pathlib
import re
import sys
import tomllib

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
PE_DIR = REPO_ROOT / "src" / "d3d9" / "pe"
D3D8_DIR = REPO_ROOT / "src" / "d3d8"
TLA_MANIFEST = REPO_ROOT / "formal" / "tla" / "MANIFEST.toml"

PE_TLA_AXES = ("sync", "plane", "lifetime", "recorder", "stateblock", "upload")
PE_TLA_AXIS_SET = set(PE_TLA_AXES)

LAYER_ORDER = (
    "abi",
    "lifetime",
    "state",
    "recorder",
    "resources",
    "swvp",
    "device",
)
LAYER_INDEX = {name: idx for idx, name in enumerate(LAYER_ORDER)}
ALLOWED_SUBDIRS = set(LAYER_ORDER) | {"generated"}

SOURCE_SUFFIXES = {".hpp", ".h", ".cpp", ".c", ".inc"}
INC_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"')


def main() -> int:
    errors: list[str] = []

    # 1. No stray source files directly in flat src/d3d9/pe/ or unknown subdirs.
    for entry in sorted(PE_DIR.iterdir()):
        if entry.is_file() and entry.suffix in SOURCE_SUFFIXES:
            errors.append(
                f"stray file in flat src/d3d9/pe/ (must live in a layer subdir): {entry.name}"
            )
        elif entry.is_dir() and entry.name not in ALLOWED_SUBDIRS:
            errors.append(f"unexpected subdirectory in src/d3d9/pe/: {entry.name}")

    # Build filename -> layer index map across the 7 layers.
    file_layer: dict[str, str] = {}
    all_pe_files: list[tuple[str, pathlib.Path]] = []
    for layer in LAYER_ORDER:
        layer_dir = PE_DIR / layer
        if not layer_dir.is_dir():
            errors.append(f"missing PE layer directory: src/d3d9/pe/{layer}")
            continue
        for p in sorted(layer_dir.iterdir()):
            if p.is_file() and p.suffix in SOURCE_SUFFIXES:
                if p.name.endswith(".inc.hpp"):
                    errors.append(
                        f"textual .inc.hpp fragment forbidden in src/d3d9/pe/: {layer}/{p.name}"
                    )
                if p.name in file_layer:
                    errors.append(
                        f"duplicate PE filename across layers: {p.name} "
                        f"({file_layer[p.name]} and {layer})"
                    )
                file_layer[p.name] = layer
                all_pe_files.append((layer, p))

    # 2. Enforce strictly unidirectional layer DAG inside src/d3d9/pe/.
    edges: dict[str, set[str]] = {p.name: set() for _, p in all_pe_files}
    for src_layer, path in all_pe_files:
        src_idx = LAYER_INDEX[src_layer]
        text = path.read_text(encoding="utf-8", errors="ignore")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INC_RE.match(line)
            if not m:
                continue
            inc = m.group(1)
            base = pathlib.Path(inc).name
            if base in file_layer:
                dst_layer = file_layer[base]
                dst_idx = LAYER_INDEX[dst_layer]
                edges[path.name].add(base)
                if dst_idx > src_idx:
                    errors.append(
                        f"upward PE layer include: {src_layer}/{path.name}:{lineno} "
                        f"(L{src_idx}) -> {dst_layer}/{base} (L{dst_idx})"
                    )

    # 3. Tarjan SCC check: zero #include cycles inside src/d3d9/pe/.
    index = 0
    stack: list[str] = []
    on_stack: set[str] = set()
    indices: dict[str, int] = {}
    lowlink: dict[str, int] = {}

    def strongconnect(v: str) -> None:
        nonlocal index
        indices[v] = lowlink[v] = index
        index += 1
        stack.append(v)
        on_stack.add(v)
        for w in sorted(edges.get(v, ())):
            if w not in indices:
                strongconnect(w)
                lowlink[v] = min(lowlink[v], lowlink[w])
            elif w in on_stack:
                lowlink[v] = min(lowlink[v], indices[w])
        if lowlink[v] == indices[v]:
            comp: list[str] = []
            while True:
                w = stack.pop()
                on_stack.remove(w)
                comp.append(w)
                if w == v:
                    break
            if len(comp) > 1:
                errors.append(f"PE #include cycle detected: {' -> '.join(comp)}")

    for node in sorted(edges):
        if node not in indices:
            strongconnect(node)

    # 4. src/d3d8/ may ONLY include src/d3d9/pe/abi/.
    for p in sorted(D3D8_DIR.rglob("*")):
        if not p.is_file() or p.suffix not in SOURCE_SUFFIXES:
            continue
        text = p.read_text(encoding="utf-8", errors="ignore")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INC_RE.match(line)
            if not m:
                continue
            inc = m.group(1)
            base = pathlib.Path(inc).name
            if "pe/" in inc or base in file_layer:
                dst_layer = file_layer.get(base)
                if dst_layer != "abi" or not inc.startswith(("pe/abi/", "d3d9/pe/abi/")):
                    errors.append(
                        f"d3d8 must only include pe/abi/: "
                        f"{p.relative_to(REPO_ROOT)}:{lineno} -> {inc}"
                    )

    # 5. Every domain="pe" model in formal/tla/MANIFEST.toml must carry a valid
    #    boundary axis, non-empty scope, and acyclic same-axis refines edge.
    tla_data = tomllib.loads(TLA_MANIFEST.read_text(encoding="utf-8"))
    pe_models = [m for m in tla_data.get("model", []) if m.get("domain") == "pe"]
    pe_model_by_name = {m["name"]: m for m in pe_models}
    for m in pe_models:
        name = m["name"]
        axis = m.get("axis", "")
        scope = m.get("scope", "")
        if axis not in PE_TLA_AXIS_SET:
            errors.append(
                f"PE TLA+ model '{name}' has missing or invalid axis '{axis}' "
                f"(expected one of {sorted(PE_TLA_AXIS_SET)})"
            )
        if not isinstance(scope, str) or not scope.strip():
            errors.append(f"PE TLA+ model '{name}' is missing a non-empty scope in formal/tla/MANIFEST.toml")
        refines = m.get("refines")
        if refines is not None:
            if refines not in pe_model_by_name:
                errors.append(f"PE TLA+ model '{name}' refines unknown PE model '{refines}'")
            elif refines == name:
                errors.append(f"PE TLA+ model '{name}' refines itself")
            elif pe_model_by_name[refines].get("axis") != axis:
                errors.append(
                    f"PE TLA+ model '{name}' (axis={axis}) refines '{refines}' "
                    f"on different axis ({pe_model_by_name[refines].get('axis')})"
                )
    # Check refines acyclicity.
    for name in pe_model_by_name:
        seen: set[str] = set()
        cur: str | None = name
        while cur is not None and cur in pe_model_by_name:
            if cur in seen:
                errors.append(f"PE TLA+ refines cycle detected involving '{name}'")
                break
            seen.add(cur)
            cur = pe_model_by_name[cur].get("refines")

    if errors:
        for err in errors:
            print(f"audit_pe_layer_boundaries: {err}", file=sys.stderr)
        return 1

    counts = {l: sum(1 for la, _ in all_pe_files if la == l) for l in LAYER_ORDER}
    summary = ", ".join(f"{l}={counts[l]}" for l in LAYER_ORDER)
    axis_counts = {a: sum(1 for m in pe_models if m.get("axis") == a) for a in PE_TLA_AXES}
    axis_summary = ", ".join(f"{a}={axis_counts[a]}" for a in PE_TLA_AXES)
    print(
        f"audit_pe_layer_boundaries: OK ({len(all_pe_files)} files across 7 layers: {summary}; "
        f"0 upward edges, 0 cycles; {len(pe_models)} PE TLA+ models across 6 axes: {axis_summary})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
