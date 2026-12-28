#!/usr/bin/env python3
"""Audit unidirectional directory layer boundaries across Unix dxmt9 domains.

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
  3. 6-layer strictly unidirectional src/dxmt9/metal/ hierarchy:
       L0: abi/         (pure C++ policies, adapters, ledger, error/predicate types)
       L1: state/       (pure C++ encode state, queue, storage, binding shadow, PSO memo)
       L2: tbdr/        (pure C++ DAG, store elision, fusion, validator clients, lowering trace)
       L3: hal/         (Metal 4 backend, blit encoders, initializer, low-level CommandQueue)
       L4: encoder/     (concrete MetalDirectBackendOps pass/draw/ops/prefetch/rings)
       L5: runtime/     (encode worker, Device, anchor TU)
     Plus generated/ for Lean-generated lookup tables.
  4. Zero stray files, unexpected subdirs, .inc.hpp fragments, duplicate filenames,
     upward #include edges, or #include cycles inside layered domains.
  5. Pure-C++ enforcement:
       - All of src/dxmt9/shader/ forbids .mm/.m and Apple/Metal/ObjC++ includes.
       - src/dxmt9/metal/{abi,state,tbdr}/ forbid .mm/.m, Apple/Metal/ObjC++ includes,
         and non-generated runtime Metal handle headers from metal_base/.
"""

from __future__ import annotations

import pathlib
import re
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC_DIR = REPO_ROOT / "src"
SHADER_DIR = SRC_DIR / "dxmt9" / "shader"
METAL_DIR = SRC_DIR / "dxmt9" / "metal"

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

METAL_LAYER_RANK = {
    "abi": 0,
    "state": 1,
    "tbdr": 2,
    "hal": 3,
    "encoder": 4,
    "runtime": 5,
}
METAL_PURE_CPP_LAYERS = {"abi", "state", "tbdr"}

SOURCE_SUFFIXES = {".hpp", ".h", ".cpp", ".mm", ".m", ".c", ".inc"}
INC_QUOTED_RE = re.compile(r'^\s*#\s*(?:include|import)\s*"([^"]+)"')
INC_ANY_RE = re.compile(r'^\s*#\s*(?:include|import)\s*[<"]([^">]+)[">]')
APPLE_FRAMEWORK_RE = re.compile(
    r"^(Metal|Foundation|AppKit|QuartzCore|CoreGraphics|CoreVideo|IOSurface|objc)/"
)
METAL_RUNTIME_BASE_HEADERS = {
    "metal_base/dxmt9_objc_handle.hpp",
    "metal_base/dxmt9_metal_direct.hpp",
    "metal_base/dxmt9_metal4_recording.hpp",
    "metal_base/dxmt9_metal_labels.hpp",
    "metal_base/dxmt9_metal_types.hpp",
}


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


def audit_layered_domain(
    label: str,
    domain_dir: pathlib.Path,
    layer_rank: dict[str, int],
    *,
    pure_cpp_layers: set[str],
    forbid_metal_base_runtime: bool,
    isolated_pairs: tuple[tuple[str, str], ...] = (),
    errors: list[str],
) -> tuple[int, dict[str, int]]:
    layers = tuple(layer_rank.keys())
    allowed_subdirs = set(layers) | {"generated"}
    rel_dir = domain_dir.relative_to(REPO_ROOT).as_posix()

    for entry in sorted(domain_dir.iterdir()):
        if entry.is_file() and entry.suffix in SOURCE_SUFFIXES:
            errors.append(
                f"stray file in flat {rel_dir}/ (must live in a layer subdir): {entry.name}"
            )
        elif entry.is_dir() and entry.name not in allowed_subdirs:
            errors.append(f"unexpected subdirectory in {rel_dir}/: {entry.name}")

    file_layer: dict[str, str] = {}
    all_files: list[tuple[str, pathlib.Path]] = []
    for layer in layers:
        layer_dir = domain_dir / layer
        if not layer_dir.is_dir():
            errors.append(f"missing {label} layer directory: {rel_dir}/{layer}")
            continue
        for p in sorted(layer_dir.iterdir()):
            if not p.is_file() or p.suffix not in SOURCE_SUFFIXES:
                continue
            if layer in pure_cpp_layers and p.suffix in {".mm", ".m"}:
                errors.append(
                    f"Objective-C++ file forbidden in {rel_dir}/{layer}/: {p.name}"
                )
            if p.name.endswith(".inc.hpp"):
                errors.append(
                    f"textual .inc.hpp fragment forbidden in {rel_dir}/: {layer}/{p.name}"
                )
            if p.name in file_layer:
                errors.append(
                    f"duplicate {label} filename across layers: {p.name} "
                    f"({file_layer[p.name]} and {layer})"
                )
            file_layer[p.name] = layer
            all_files.append((layer, p))

    edges: dict[str, set[str]] = {p.name: set() for _, p in all_files}
    isolated_set = {(a, b) for a, b in isolated_pairs} | {(b, a) for a, b in isolated_pairs}
    for src_layer, path in all_files:
        src_rank = layer_rank[src_layer]
        is_pure = src_layer in pure_cpp_layers
        text = path.read_text(encoding="utf-8", errors="ignore")
        for lineno, line in enumerate(text.splitlines(), 1):
            m_any = INC_ANY_RE.match(line)
            if m_any and is_pure:
                inc_any = m_any.group(1)
                if APPLE_FRAMEWORK_RE.search(inc_any):
                    errors.append(
                        f"forbidden Apple/Metal include in pure-C++ {rel_dir}/{src_layer}/"
                        f"{path.name}:{lineno} -> {inc_any}"
                    )
                    continue
                if forbid_metal_base_runtime and inc_any in METAL_RUNTIME_BASE_HEADERS:
                    errors.append(
                        f"forbidden runtime Metal handle header in pure-C++ {rel_dir}/{src_layer}/"
                        f"{path.name}:{lineno} -> {inc_any}"
                    )
                    continue
            m = INC_QUOTED_RE.match(line)
            if not m:
                continue
            inc = m.group(1)
            base = pathlib.Path(inc).name
            if base in file_layer:
                dst_layer = file_layer[base]
                dst_rank = layer_rank[dst_layer]
                edges[path.name].add(base)
                if (src_layer, dst_layer) in isolated_set:
                    errors.append(
                        f"{src_layer} <-> {dst_layer} isolation violation in {rel_dir}/: "
                        f"{src_layer}/{path.name}:{lineno} -> {dst_layer}/{base} ({inc})"
                    )
                elif dst_rank > src_rank:
                    errors.append(
                        f"upward {label} layer include: {rel_dir}/{src_layer}/{path.name}:{lineno} "
                        f"(L{src_rank}) -> {dst_layer}/{base} (L{dst_rank})"
                    )

    for comp in tarjan_cycles(edges):
        errors.append(f"{label} #include cycle detected: {' -> '.join(comp)}")

    counts = {layer: sum(1 for la, _ in all_files if la == layer) for layer in layers}
    return len(all_files), counts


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
                m = INC_QUOTED_RE.match(line)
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

    # 2. src/dxmt9/shader/ 6-layer DAG + msl <-> air isolation + pure C++.
    shader_total, shader_counts = audit_layered_domain(
        "shader",
        SHADER_DIR,
        SHADER_LAYER_RANK,
        pure_cpp_layers=set(SHADER_LAYER_RANK.keys()),
        forbid_metal_base_runtime=False,
        isolated_pairs=(("msl", "air"),),
        errors=errors,
    )

    # 3. src/dxmt9/metal/ 6-layer DAG + pure-C++ abi/state/tbdr.
    metal_total, metal_counts = audit_layered_domain(
        "metal",
        METAL_DIR,
        METAL_LAYER_RANK,
        pure_cpp_layers=METAL_PURE_CPP_LAYERS,
        forbid_metal_base_runtime=True,
        errors=errors,
    )

    if errors:
        for err in errors:
            print(f"audit_dxmt9_layer_boundaries: {err}", file=sys.stderr)
        return 1

    edge_count = sum(len(dsts) for dsts in domain_edges.values())
    shader_summary = ", ".join(f"{k}={shader_counts[k]}" for k in SHADER_LAYER_RANK)
    metal_summary = ", ".join(f"{k}={metal_counts[k]}" for k in METAL_LAYER_RANK)
    print(
        f"audit_dxmt9_layer_boundaries: OK ({len(UNIX_DOMAIN_ORDER)} Unix domains, "
        f"{edge_count} cross-domain edges, 0 upward, 0 cycles; "
        f"{shader_total} shader files across 6 layers: {shader_summary}; "
        f"{metal_total} metal files across 6 layers: {metal_summary}; "
        f"0 upward edges, 0 msl<->air edges, 0 pure-C++ violations, 0 cycles)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
