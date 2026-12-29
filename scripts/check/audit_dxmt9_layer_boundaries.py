#!/usr/bin/env python3
"""Audit unidirectional directory layer boundaries across Unix dxmt9/d3d9 domains and TLA+ manifest axes.

Enforces:
  1. Top-level Unix domain DAG (0 upward edges, 0 cross-domain #include cycles):
       util -> tracing -> observations -> perf -> metal_base -> resources ->
       shader -> pipeline -> present -> metal -> d3d9/core -> d3d9/provider
  2. Strictly unidirectional layer DAGs across all 6 layered Unix domains:
       - src/dxmt9/shader/    (abi -> d3dbc -> ir -> runtime_abi -> {msl | air} -> service)
       - src/dxmt9/metal/     (abi -> state -> tbdr -> hal -> encoder -> runtime)
       - src/dxmt9/resources/ (policy -> heap -> pool)
       - src/dxmt9/pipeline/  (policy -> archive -> cache)
       - src/dxmt9/present/   (policy -> {async | hud} -> wsi)
       - src/d3d9/provider/   (wire -> ingress -> api)
  3. Zero stray files, unexpected subdirs, .inc.hpp fragments, duplicate filenames,
     upward #include edges, or #include cycles inside layered domains.
  4. Pure-C++ enforcement:
       - All of src/dxmt9/shader/ and src/d3d9/provider/ forbid .mm/.m and Apple/Metal includes.
       - src/dxmt9/metal/{abi,state,tbdr}/, src/dxmt9/resources/policy/, and
         src/dxmt9/present/policy/ forbid .mm/.m, Apple/Metal/ObjC++ includes, and
         non-generated runtime Metal handle headers from metal_base/.
  5. Every non-PE model in formal/tla/MANIFEST.toml (all 8 remaining domains) declares a
     valid domain-registered `axis`, non-empty `scope`, and acyclic same-domain same-axis
     `refines` chain.
"""

from __future__ import annotations

import pathlib
import re
import sys
import tomllib

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC_DIR = REPO_ROOT / "src"
TLA_MANIFEST = REPO_ROOT / "formal" / "tla" / "MANIFEST.toml"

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

LAYERED_DOMAINS: tuple[dict[str, object], ...] = (
    {
        "label": "shader",
        "dir": SRC_DIR / "dxmt9" / "shader",
        "ranks": {"abi": 0, "d3dbc": 1, "ir": 2, "runtime_abi": 3, "msl": 4, "air": 4, "service": 5},
        "pure_cpp": {"abi", "d3dbc", "ir", "runtime_abi", "msl", "air", "service"},
        "forbid_metal_base_runtime": False,
        "isolated_pairs": (("msl", "air"),),
    },
    {
        "label": "metal",
        "dir": SRC_DIR / "dxmt9" / "metal",
        "ranks": {"abi": 0, "state": 1, "tbdr": 2, "hal": 3, "encoder": 4, "runtime": 5},
        "pure_cpp": {"abi", "state", "tbdr"},
        "forbid_metal_base_runtime": True,
        "isolated_pairs": (),
    },
    {
        "label": "resources",
        "dir": SRC_DIR / "dxmt9" / "resources",
        "ranks": {"policy": 0, "heap": 1, "pool": 2},
        "pure_cpp": {"policy"},
        "forbid_metal_base_runtime": True,
        "isolated_pairs": (),
    },
    {
        "label": "pipeline",
        "dir": SRC_DIR / "dxmt9" / "pipeline",
        "ranks": {"policy": 0, "archive": 1, "cache": 2},
        "pure_cpp": set(),
        "forbid_metal_base_runtime": False,
        "isolated_pairs": (),
    },
    {
        "label": "present",
        "dir": SRC_DIR / "dxmt9" / "present",
        "ranks": {"policy": 0, "async": 1, "hud": 1, "wsi": 2},
        "pure_cpp": {"policy"},
        "forbid_metal_base_runtime": True,
        "isolated_pairs": (("async", "hud"),),
    },
    {
        "label": "provider",
        "dir": SRC_DIR / "d3d9" / "provider",
        "ranks": {"wire": 0, "ingress": 1, "api": 2},
        "pure_cpp": {"wire", "ingress", "api"},
        "forbid_metal_base_runtime": True,
        "isolated_pairs": (),
    },
)

NON_PE_TLA_AXES: dict[str, set[str]] = {
    "d3d8": {"wrapper", "stateblock"},
    "direct_wire": {"lifecycle", "state", "pass_dag", "tbdr_opt", "sync_fence"},
    "pipeline": {"pso_key", "shader_backend", "archive", "metal4_exec"},
    "present": {"pacing", "wsi_lifecycle"},
    "queries": {"fence", "occlusion", "transport"},
    "resources": {"lifetime", "buffer_lock", "texture_heap", "registry"},
    "rings": {"queue", "command_ring", "upload_ring", "const_ring"},
    "tracing": {"lifecycle", "transport"},
}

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


def audit_non_pe_tla_manifest(errors: list[str]) -> tuple[int, dict[str, int]]:
    tla_data = tomllib.loads(TLA_MANIFEST.read_text(encoding="utf-8"))
    models = tla_data.get("model", [])
    by_domain: dict[str, dict[str, dict[str, object]]] = {}
    non_pe_count = 0
    domain_counts: dict[str, int] = {d: 0 for d in NON_PE_TLA_AXES}

    for m in models:
        dom = m.get("domain", "")
        if dom == "pe":
            continue
        non_pe_count += 1
        name = m["name"]
        if dom not in NON_PE_TLA_AXES:
            errors.append(
                f"TLA+ model '{name}' has unregistered non-PE domain '{dom}' "
                f"(add axis table in audit_dxmt9_layer_boundaries.py)"
            )
            continue
        domain_counts[dom] += 1
        by_domain.setdefault(dom, {})[name] = m
        axis = m.get("axis", "")
        scope = m.get("scope", "")
        if axis not in NON_PE_TLA_AXES[dom]:
            errors.append(
                f"TLA+ model '{name}' (domain={dom}) has missing or invalid axis '{axis}' "
                f"(expected one of {sorted(NON_PE_TLA_AXES[dom])})"
            )
        if not isinstance(scope, str) or not scope.strip():
            errors.append(
                f"TLA+ model '{name}' (domain={dom}) is missing a non-empty scope in formal/tla/MANIFEST.toml"
            )

    for dom, dom_models in by_domain.items():
        for name, m in dom_models.items():
            refines = m.get("refines")
            if refines is None:
                continue
            if refines not in dom_models:
                errors.append(
                    f"TLA+ model '{name}' (domain={dom}) refines unknown or cross-domain model '{refines}'"
                )
            elif refines == name:
                errors.append(f"TLA+ model '{name}' (domain={dom}) refines itself")
            elif dom_models[refines].get("axis") != m.get("axis"):
                errors.append(
                    f"TLA+ model '{name}' (domain={dom}, axis={m.get('axis')}) refines "
                    f"'{refines}' on different axis ({dom_models[refines].get('axis')})"
                )
        for name in dom_models:
            seen: set[str] = set()
            cur: str | None = name
            while cur is not None and cur in dom_models:
                if cur in seen:
                    errors.append(
                        f"TLA+ refines cycle detected in domain={dom} involving '{name}'"
                    )
                    break
                seen.add(cur)
                nxt = dom_models[cur].get("refines")
                cur = nxt if isinstance(nxt, str) else None

    return non_pe_count, domain_counts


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

    # 2. All 6 layered Unix domains.
    domain_summaries: list[str] = []
    for cfg in LAYERED_DOMAINS:
        label = str(cfg["label"])
        ranks = cfg["ranks"]
        assert isinstance(ranks, dict)
        total, counts = audit_layered_domain(
            label,
            cfg["dir"],  # type: ignore[arg-type]
            ranks,
            pure_cpp_layers=cfg["pure_cpp"],  # type: ignore[arg-type]
            forbid_metal_base_runtime=bool(cfg["forbid_metal_base_runtime"]),
            isolated_pairs=cfg["isolated_pairs"],  # type: ignore[arg-type]
            errors=errors,
        )
        per_layer = ", ".join(f"{k}={counts[k]}" for k in ranks)
        domain_summaries.append(f"{label}({total}: {per_layer})")

    # 3. Non-PE TLA+ manifest axes, scopes, and acyclic same-axis refines.
    tla_total, tla_counts = audit_non_pe_tla_manifest(errors)

    if errors:
        for err in errors:
            print(f"audit_dxmt9_layer_boundaries: {err}", file=sys.stderr)
        return 1

    edge_count = sum(len(dsts) for dsts in domain_edges.values())
    tla_summary = ", ".join(f"{d}={tla_counts[d]}" for d in sorted(NON_PE_TLA_AXES))
    print(
        f"audit_dxmt9_layer_boundaries: OK ({len(UNIX_DOMAIN_ORDER)} Unix domains, "
        f"{edge_count} cross-domain edges, 0 upward, 0 cycles; "
        f"{'; '.join(domain_summaries)}; "
        f"0 upward edges, 0 msl<->air edges, 0 pure-C++ violations, 0 cycles; "
        f"{tla_total} non-PE TLA+ models across {len(NON_PE_TLA_AXES)} domains: {tla_summary})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
