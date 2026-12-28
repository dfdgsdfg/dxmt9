#!/usr/bin/env python3
"""Audit unidirectional directory layer boundaries across Unix dxmt9 domains and src/dxmt9/shader/.

Enforces:
  1. Top-level Unix domain DAG (0 upward edges, 0 cross-domain #include cycles):
       util -> tracing -> observations -> perf -> metal_base -> resources ->
       shader -> pipeline -> present -> metal -> d3d9/core -> d3d9/provider
  2. 6-layer strictly unidirectional src/dxmt9/shader/ hierarchy:
       L0: abi/         (bytecode, draw state, vertex layout, varying linkage, vsout/context)
       L1: d3dbc/       (D3D9 bytecode decoder)
       L2: ir/          (SSA IR, lower, opt, FFP IR lower, d3dbc/opt trace & validator client)
       L3: runtime_abi/ (runtime ABI lowering, ABI/MSL trace & validator client)
       L4: msl/ | air/  (mutually isolated MSL and Direct AIR backends)
       L5: service/     (draw shader dispatch, translator, request, compile service)
     Plus generated/ for Lean-generated lookup tables.
  3. Zero stray source/header files in flat src/dxmt9/shader/, zero unexpected subdirs,
     zero .inc.hpp fragments, zero duplicate filenames across shader layers.
  4. Zero Objective-C++ (.mm/.m) files and zero Apple/Metal/ObjC++ includes in src/dxmt9/shader/.
  5. Zero upward #include edges, strict msl <-> air mutual isolation, and zero #include cycles
     inside src/dxmt9/shader/.
"""

from __future__ import annotations

import pathlib
import re
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC_DIR = REPO_ROOT / "src"
SHADER_DIR = SRC_DIR / "dxmt9" / "shader"

UNIX_DOMAIN_ORDER = (
    "dxmt9/util",
    "dxmt9/tracing",
    "dxmt9/observations",
    "dxmt9/perf",
    "dxmt9/metal_base",
    "dxmt9/resources",
    "dxmt9/shader",
    "dxmt9/pipeline",
    "dxmt9/present",
    "dxmt9/metal",
    "d3d9/core",
    "d3d9/provider",
)
UNIX_DOMAIN_RANK = {name: idx for idx, name in enumerate(UNIX_DOMAIN_ORDER)}
UNIX_DOMAIN_PATHS = {name: SRC_DIR / name for name in UNIX_DOMAIN_ORDER}

SHADER_LAYER_RANK = {
    "abi": 0,
    "d3dbc": 1,
    "ir": 2,
    "runtime_abi": 3,
    "msl": 4,
    "air": 4,
    "service": 5,
}
SHADER_LAYERS = tuple(SHADER_LAYER_RANK.keys())
SHADER_ALLOWED_SUBDIRS = set(SHADER_LAYERS) | {"generated"}

SOURCE_SUFFIXES = {".hpp", ".h", ".cpp", ".mm", ".m", ".c", ".inc"}
INC_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"')
SHADER_FORBIDDEN_INCLUDE_RE = re.compile(
    r"^(Metal|Foundation|AppKit|QuartzCore|CoreGraphics|CoreVideo|IOSurface|objc)/"
)


def tarjan_cycles(edges: dict[str, set[str]]) -> list[list[str]]:
    index = 0
    stack: list[str] = []
    on_stack: set[str] = set()
    indices: dict[str, int] = {}
    lowlink: dict[str, int] = {}
    cycles: list[list[str]] = []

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
                cycles.append(comp)

    for node in sorted(edges):
        if node not in indices:
            strongconnect(node)
    return cycles


def resolve_include_domain(inc: str) -> str | None:
    """Map a quoted #include path to a Unix domain only if that file exists there."""
    for dom in UNIX_DOMAIN_ORDER:
        dom_path = UNIX_DOMAIN_PATHS[dom]
        short_prefix = dom.split("/", 1)[1] + "/"
        if inc.startswith(dom + "/"):
            suffix = inc[len(dom) + 1 :]
            if (dom_path / suffix).is_file():
                return dom
        elif inc.startswith(short_prefix):
            suffix = inc[len(short_prefix) :]
            if (dom_path / suffix).is_file():
                return dom
    return None


def main() -> int:
    errors: list[str] = []

    # 1. Top-level Unix domain DAG.
    domain_edges: dict[str, set[str]] = {d: set() for d in UNIX_DOMAIN_ORDER}
    for src_dom in UNIX_DOMAIN_ORDER:
        src_rank = UNIX_DOMAIN_RANK[src_dom]
        dom_path = UNIX_DOMAIN_PATHS[src_dom]
        if not dom_path.is_dir():
            errors.append(f"missing Unix domain directory: src/{src_dom}")
            continue
        for path in sorted(dom_path.rglob("*")):
            if not path.is_file() or path.suffix not in SOURCE_SUFFIXES:
                continue
            rel = path.relative_to(REPO_ROOT).as_posix()
            text = path.read_text(encoding="utf-8", errors="ignore")
            for lineno, line in enumerate(text.splitlines(), 1):
                m = INC_RE.match(line)
                if not m:
                    continue
                inc = m.group(1)
                dst_dom = resolve_include_domain(inc)
                if dst_dom is None or dst_dom == src_dom:
                    continue
                domain_edges[src_dom].add(dst_dom)
                dst_rank = UNIX_DOMAIN_RANK[dst_dom]
                if dst_rank > src_rank:
                    errors.append(
                        f"upward Unix domain include: {rel}:{lineno} "
                        f"({src_dom} [D{src_rank}]) -> {dst_dom} [D{dst_rank}] ({inc})"
                    )

    for comp in tarjan_cycles(domain_edges):
        errors.append(f"Unix domain #include cycle detected: {' -> '.join(comp)}")

    # 2. src/dxmt9/shader/ layout hygiene.
    for entry in sorted(SHADER_DIR.iterdir()):
        if entry.is_file() and entry.suffix in SOURCE_SUFFIXES:
            errors.append(
                f"stray file in flat src/dxmt9/shader/ (must live in a layer subdir): {entry.name}"
            )
        elif entry.is_dir() and entry.name not in SHADER_ALLOWED_SUBDIRS:
            errors.append(f"unexpected subdirectory in src/dxmt9/shader/: {entry.name}")

    shader_file_layer: dict[str, str] = {}
    all_shader_files: list[tuple[str, pathlib.Path]] = []
    for layer in SHADER_LAYERS:
        layer_dir = SHADER_DIR / layer
        if not layer_dir.is_dir():
            errors.append(f"missing shader layer directory: src/dxmt9/shader/{layer}")
            continue
        for p in sorted(layer_dir.iterdir()):
            if not p.is_file() or p.suffix not in SOURCE_SUFFIXES:
                continue
            if p.suffix in {".mm", ".m"}:
                errors.append(
                    f"Objective-C++ file forbidden in src/dxmt9/shader/: {layer}/{p.name}"
                )
            if p.name.endswith(".inc.hpp"):
                errors.append(
                    f"textual .inc.hpp fragment forbidden in src/dxmt9/shader/: {layer}/{p.name}"
                )
            if p.name in shader_file_layer:
                errors.append(
                    f"duplicate shader filename across layers: {p.name} "
                    f"({shader_file_layer[p.name]} and {layer})"
                )
            shader_file_layer[p.name] = layer
            all_shader_files.append((layer, p))

    # 3. Shader layer DAG, msl <-> air isolation, and Apple/Metal include ban.
    shader_edges: dict[str, set[str]] = {p.name: set() for _, p in all_shader_files}
    for src_layer, path in all_shader_files:
        src_rank = SHADER_LAYER_RANK[src_layer]
        text = path.read_text(encoding="utf-8", errors="ignore")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INC_RE.match(line)
            if not m:
                continue
            inc = m.group(1)
            if SHADER_FORBIDDEN_INCLUDE_RE.search(inc):
                errors.append(
                    f"forbidden Apple/Metal include in src/dxmt9/shader/: "
                    f"{src_layer}/{path.name}:{lineno} -> {inc}"
                )
                continue
            base = pathlib.Path(inc).name
            if base in shader_file_layer:
                dst_layer = shader_file_layer[base]
                dst_rank = SHADER_LAYER_RANK[dst_layer]
                shader_edges[path.name].add(base)
                if (src_layer == "msl" and dst_layer == "air") or (
                    src_layer == "air" and dst_layer == "msl"
                ):
                    errors.append(
                        f"msl <-> air isolation violation: {src_layer}/{path.name}:{lineno} "
                        f"-> {dst_layer}/{base} ({inc})"
                    )
                elif dst_rank > src_rank:
                    errors.append(
                        f"upward shader layer include: {src_layer}/{path.name}:{lineno} "
                        f"(L{src_rank}) -> {dst_layer}/{base} (L{dst_rank})"
                    )

    for comp in tarjan_cycles(shader_edges):
        errors.append(f"shader #include cycle detected: {' -> '.join(comp)}")

    if errors:
        for err in errors:
            print(f"audit_dxmt9_layer_boundaries: {err}", file=sys.stderr)
        return 1

    counts = {layer: sum(1 for la, _ in all_shader_files if la == layer) for layer in SHADER_LAYERS}
    summary = ", ".join(f"{layer}={counts[layer]}" for layer in SHADER_LAYERS)
    edge_count = sum(len(dsts) for dsts in domain_edges.values())
    print(
        f"audit_dxmt9_layer_boundaries: OK ({len(UNIX_DOMAIN_ORDER)} Unix domains, "
        f"{edge_count} cross-domain edges, 0 upward, 0 cycles; "
        f"{len(all_shader_files)} shader files across 6 layers: {summary}; "
        f"0 upward edges, 0 msl<->air edges, 0 cycles)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
