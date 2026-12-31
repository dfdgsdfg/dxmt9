#!/usr/bin/env python3
"""Audit formal/MANIFEST.toml integrity and @formal-binding anchors (R-VERIF-41.5)."""

from __future__ import annotations

from pathlib import Path
import json
import re
import shlex
import sys

from .manifest import DEFAULT_REPO_ROOT, lean_module_to_path, load_formal_manifest, load_tla_manifest


BINDING_RE = re.compile(r"@formal-binding:\s*(.+)$")
KV_RE = re.compile(r"([a-z_]+)=([^\s]+)")
F_OBLIGATION_DEF_RE = re.compile(r"^\s*-\s+\*\*(F-[A-Z0-9]+-[0-9]+\.[0-9]+)\b")
INCLUDE_RE = re.compile(r'#include\s+"([^"]+)"')
SOURCE_EXTS = {".h", ".hpp", ".c", ".cpp", ".mm", ".m"}
_CPP_COMMENT_OR_STR_RE = re.compile(
    r'(R"([^\s()\\]*)\([\s\S]*?\)\2"|"(?:\\.|[^"\\\n])*"|(?<![0-9A-Za-f_])\'(?:\\.|[^\'\\\n]){1,4}\'(?![0-9A-Za-f_]))|(//[^\n]*|/\*[\s\S]*?\*/)',
)
_DEFAULT_KNOWN_MACROS = frozenset({
    "_WIN32", "_WIN64", "__WIN32__", "__MINGW32__", "__MINGW64__",
    "__APPLE__", "__MACH__", "__clang__", "__GNUC__", "__cplusplus",
    "__x86_64__", "__aarch64__", "__i386__", "NDEBUG", "DEBUG", "_DEBUG",
    "__OBJC__", "_MSC_VER", "WIN32", "DXMT9_NATIVE_HOST",
})
_NON_TYPE_PREFIX_WORDS = frozenset({
    "return", "co_return", "co_await", "co_yield", "else", "do", "throw",
    "case", "new", "delete", "and", "or", "not", "bitand", "bitor", "xor",
    "if", "for", "while", "switch",
})
_POST_PAREN_DECL_RE = re.compile(r"^\s*(?:\{|->|const\b|noexcept\b|override\b|final\b|=\s*(?:0|default|delete)\b)")
_IDENT_START_RE = re.compile(r"(?<!\.)(?<!->)(?<![A-Za-z0-9_])([A-Za-z_][A-Za-z0-9_]*)")
_ADDR_TAKEN_RE = re.compile(
    r"(?:^|[=(,{\[?:;]|(?:\breturn\s))[\s]*&[\s]*(?:[A-Za-z_][A-Za-z0-9_]*::)*([A-Za-z_][A-Za-z0-9_]*)(?![A-Za-z0-9_:])"
)
_DEFINE_LINE_RE = re.compile(r"^([ \t]*#[ \t]*define[ \t]+([A-Za-z_][A-Za-z0-9_]*)(?:\([^)]*\))?[ \t]*)(.*)$")


def _skip_ws(s: str, i: int) -> int:
    n = len(s)
    while i < n and s[i].isspace():
        i += 1
    return i


def _skip_balanced(s: str, i: int, open_ch: str, close_ch: str) -> int:
    """Return index right after the matching close_ch, or -1 if unmatched/invalid."""
    n = len(s)
    if i >= n or s[i] != open_ch:
        return -1
    depth = 0
    j = i
    while j < n:
        ch = s[j]
        if ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return j + 1
        elif open_ch == "<" and ch in ";{}":
            return -1
        j += 1
    return -1


def _preceded_by_template_return_type(corpus: str, gt_pos: int) -> bool:
    """Return True if '>' at gt_pos closes a template return type like 'std::optional<X>'."""
    if gt_pos > 0 and corpus[gt_pos - 1] in "-><=":
        return False
    depth = 0
    j = gt_pos
    while j >= 0:
        ch = corpus[j]
        if ch == ">":
            depth += 1
        elif ch == "<":
            depth -= 1
            if depth == 0:
                k = j - 1
                while k >= 0 and corpus[k].isspace():
                    k -= 1
                return k >= 0 and (corpus[k].isalnum() or corpus[k] == "_")
        elif ch in ";{}":
            return False
        j -= 1
    return False


def _prev_token_is_type(corpus: str, start_pos: int) -> bool:
    """Return True if the token immediately preceding start_pos looks like a return type."""
    j = start_pos - 1
    while j >= 0 and corpus[j].isspace():
        j -= 1
    if j < 0:
        return False
    # Walk backward over pointer/reference qualifiers only for declaration detection.
    if corpus[j] == ">":
        return _preceded_by_template_return_type(corpus, j)
    if corpus[j].isalnum() or corpus[j] == "_":
        end = j + 1
        while j >= 0 and (corpus[j].isalnum() or corpus[j] == "_"):
            j -= 1
        word = corpus[j + 1 : end]
        return word not in _NON_TYPE_PREFIX_WORDS
    return False


def _is_qualified_decl_or_def(corpus: str, name_start: int) -> bool:
    """If name is preceded by 'Qual::', return True when 'Qual::name' starts with a return type."""
    j = name_start - 1
    while j >= 0 and corpus[j].isspace():
        j -= 1
    if j < 1 or corpus[j - 1 : j + 1] != "::":
        return False
    # Walk left over qualified namespace/class prefix `A::B::`.
    pos = name_start
    while True:
        k = pos - 1
        while k >= 0 and corpus[k].isspace():
            k -= 1
        if k < 1 or corpus[k - 1 : k + 1] != "::":
            break
        k -= 2
        while k >= 0 and corpus[k].isspace():
            k -= 1
        while k >= 0 and (corpus[k].isalnum() or corpus[k] == "_"):
            k -= 1
        pos = k + 1
    return _prev_token_is_type(corpus, pos)


def _is_direct_decl_or_def(corpus: str, name_start: int, close_paren_end: int) -> bool:
    if _POST_PAREN_DECL_RE.match(corpus, close_paren_end):
        return True
    if _is_qualified_decl_or_def(corpus, name_start):
        return True
    j = name_start - 1
    while j >= 0 and corpus[j].isspace():
        j -= 1
    if j >= 1 and corpus[j - 1 : j + 1] == "::":
        return False
    return _prev_token_is_type(corpus, name_start)


def _collect_non_member_calls(corpus: str) -> set[str]:
    found: set[str] = set()
    n = len(corpus)
    for m in _IDENT_START_RE.finditer(corpus):
        name = m.group(1)
        if name in _CPP_KEYWORDS:
            continue
        pos = _skip_ws(corpus, m.end())
        if pos < n and corpus[pos] == "<":
            after_tpl = _skip_balanced(corpus, pos, "<", ">")
            if after_tpl == -1:
                continue
            pos = _skip_ws(corpus, after_tpl)
        if pos >= n or corpus[pos] != "(":
            continue
        close_end = _skip_balanced(corpus, pos, "(", ")")
        if close_end == -1:
            continue
        if _is_direct_decl_or_def(corpus, m.start(1), close_end):
            continue
        found.add(name)
    for m in _ADDR_TAKEN_RE.finditer(corpus):
        name = m.group(1)
        if name not in _CPP_KEYWORDS:
            found.add(name)
    return found


def _strip_cpp_comments(text: str) -> str:
    return _CPP_COMMENT_OR_STR_RE.sub(
        lambda m: m.group(1) if m.group(1) is not None else ("\n" * m.group(0).count("\n")),
        text,
    )


def _strip_cpp_comments_and_strings(text: str) -> str:
    return _CPP_COMMENT_OR_STR_RE.sub(
        lambda m: "\n" * m.group(0).count("\n"),
        text,
    )


def _blank_preserving_newlines(s: str) -> str:
    return "".join("\n" if ch == "\n" else " " for ch in s)


def _strip_unevaluated_and_dead_constexpr(text: str) -> str:
    """Blank out decltype/sizeof/alignof/noexcept(...) arguments and dead `if constexpr (false)`."""
    chars = list(text)
    n = len(text)
    uneval_re = re.compile(r"\b(?:decltype|sizeof|alignof|noexcept)\s*\(")
    for m in uneval_re.finditer(text):
        open_idx = m.end() - 1
        close_end = _skip_balanced(text, open_idx, "(", ")")
        if close_end != -1:
            for k in range(open_idx + 1, close_end - 1):
                if chars[k] != "\n":
                    chars[k] = " "
    out = "".join(chars)
    dead_if_re = re.compile(r"\bif\s+constexpr\s*\(\s*(?:false|0)\s*\)")
    chars2 = list(out)
    for m in dead_if_re.finditer(out):
        pos = _skip_ws(out, m.end())
        if pos >= n:
            continue
        if out[pos] == "{":
            close_end = _skip_balanced(out, pos, "{", "}")
            if close_end != -1:
                for k in range(pos + 1, close_end - 1):
                    if chars2[k] != "\n":
                        chars2[k] = " "
        else:
            semi = out.find(";", pos)
            if semi != -1:
                for k in range(pos, semi):
                    if chars2[k] != "\n":
                        chars2[k] = " "
    return "".join(chars2)


def _extract_define_macros(text: str) -> tuple[str, dict[str, str]]:
    """Replace #define directives (with line continuations) with blank lines and return macro map."""
    lines = text.splitlines(keepends=True)
    out: list[str] = []
    macros: dict[str, str] = {}
    i = 0
    while i < len(lines):
        line = lines[i]
        m = _DEFINE_LINE_RE.match(line.rstrip("\r\n"))
        if not m:
            out.append(line)
            i += 1
            continue
        name = m.group(2)
        body_parts = [m.group(3)]
        out.append("\n" if line.endswith("\n") else "")
        cont = m.group(3).rstrip().endswith("\\")
        if cont:
            body_parts[-1] = body_parts[-1].rstrip()[:-1]
        i += 1
        while cont and i < len(lines):
            nxt = lines[i]
            stripped = nxt.rstrip("\r\n")
            out.append("\n" if nxt.endswith("\n") else "")
            cont = stripped.rstrip().endswith("\\")
            body_parts.append(stripped.rstrip()[:-1] if cont else stripped)
            i += 1
        body = " ".join(body_parts).strip()
        if body:
            macros[name] = macros.get(name, "") + " " + body
    return "".join(out), macros


def _expand_used_macros(base_corpus: str, macros: dict[str, str]) -> str:
    """Append bodies of macros referenced directly or transitively from base_corpus."""
    if not macros:
        return base_corpus
    ident_re = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\b")
    used: set[str] = set()
    frontier = {tok for tok in ident_re.findall(base_corpus) if tok in macros}
    while frontier:
        cur = frontier.pop()
        if cur in used:
            continue
        used.add(cur)
        for tok in ident_re.findall(macros[cur]):
            if tok in macros and tok not in used:
                frontier.add(tok)
    if not used:
        return base_corpus
    return base_corpus + "\n" + "\n".join(macros[name] for name in sorted(used))


def _eval_pp_if_expr(expr: str) -> bool | None:
    """Return False/True for trivially constant #if/#elif expressions, else None (unknown)."""
    s = expr.strip()
    while s.startswith("(") and s.endswith(")"):
        if _skip_balanced(s, 0, "(", ")") == len(s):
            s = s[1:-1].strip()
        else:
            break
    if s in ("0", "false"):
        return False
    if s in ("1", "true"):
        return True
    if "&&" in s:
        parts = [_eval_pp_if_expr(p) for p in s.split("&&")]
        if any(p is False for p in parts):
            return False
        if all(p is True for p in parts):
            return True
    if "||" in s:
        parts = [_eval_pp_if_expr(p) for p in s.split("||")]
        if any(p is True for p in parts):
            return True
        if all(p is False for p in parts):
            return False
    return None


def _strip_preprocessor_if0(text: str, known_defined_macros: set[str] | None = None) -> str:
    """Drop inactive preprocessor branches while preserving line count.

    Tracks known #if 0 / #if false / #if 0 && ..., #if 1 / #if true, and
    #ifdef/#ifndef against known_defined_macros (when provided, or default
    standard compiler/OS macros). Unknown conditions stay conservatively active.
    """
    effective_macros = set(_DEFAULT_KNOWN_MACROS)
    if known_defined_macros is not None:
        effective_macros.update(known_defined_macros)
    out: list[str] = []
    # Stack entries: [parent_active, branch_taken, cur_active]
    # branch_taken: True if some earlier branch was definitely True,
    #               False if all earlier branches were definitely False,
    #               None if an earlier branch was unknown.
    stack: list[list[bool | None]] = []
    if_re = re.compile(r"^\s*#\s*if\b(.*)$")
    ifdef_re = re.compile(r"^\s*#\s*ifdef\s+([A-Za-z_][A-Za-z0-9_]*)\b")
    ifndef_re = re.compile(r"^\s*#\s*ifndef\s+([A-Za-z_][A-Za-z0-9_]*)\b")
    elif_re = re.compile(r"^\s*#\s*elif\b(.*)$")
    else_re = re.compile(r"^\s*#\s*else\b")
    endif_re = re.compile(r"^\s*#\s*endif\b")
    def_re = re.compile(r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\b")

    def parent_active() -> bool:
        return all(bool(frame[2]) for frame in stack)

    for line in text.splitlines(keepends=True):
        nl = "\n" if line.endswith("\n") else ""
        if m := ifdef_re.match(line):
            p_act = parent_active()
            if not p_act:
                stack.append([False, True, False])
            else:
                val = m.group(1) in effective_macros
                stack.append([True, val, val])
            out.append(nl)
        elif m := ifndef_re.match(line):
            p_act = parent_active()
            if not p_act:
                stack.append([False, True, False])
            else:
                val = m.group(1) not in effective_macros
                stack.append([True, val, val])
            out.append(nl)
        elif m := if_re.match(line):
            p_act = parent_active()
            if not p_act:
                stack.append([False, True, False])
            else:
                cond = _eval_pp_if_expr(m.group(1))
                if cond is True:
                    stack.append([True, True, True])
                elif cond is False:
                    stack.append([True, False, False])
                else:
                    stack.append([True, None, True])
            out.append(nl)
        elif (m := elif_re.match(line)) and stack:
            frame = stack[-1]
            if not frame[0] or frame[1] is True:
                frame[2] = False
            else:
                cond = _eval_pp_if_expr(m.group(1))
                if cond is True:
                    frame[2] = True
                    frame[1] = True if frame[1] is False else None
                elif cond is False:
                    frame[2] = False
                else:
                    frame[2] = True
                    frame[1] = None
            out.append(nl)
        elif else_re.match(line) and stack:
            frame = stack[-1]
            if not frame[0] or frame[1] is True:
                frame[2] = False
            else:
                frame[2] = True
                frame[1] = True
            out.append(nl)
        elif endif_re.match(line) and stack:
            stack.pop()
            out.append(nl)
        else:
            if parent_active():
                if md := def_re.match(line):
                    effective_macros.add(md.group(1))
                out.append(line)
            else:
                out.append(nl)
    return "".join(out)


def _preprocess_for_include_scan(text: str, known_defined_macros: set[str] | None = None) -> str:
    return _strip_preprocessor_if0(_strip_cpp_comments(text), known_defined_macros)


def _preprocess_for_call_scan(text: str, known_defined_macros: set[str] | None = None) -> str:
    cleaned = _strip_preprocessor_if0(_strip_cpp_comments_and_strings(text), known_defined_macros)
    no_defs, macros = _extract_define_macros(cleaned)
    no_uneval = _strip_unevaluated_and_dead_constexpr(no_defs)
    return _expand_used_macros(no_uneval, macros)


def _collect_known_defined_macros(repo_root: Path, reachable_files: set[Path] | None) -> set[str]:
    macros = set(_DEFAULT_KNOWN_MACROS)
    for cc_path in sorted(repo_root.glob("build*/compile_commands.json")):
        try:
            entries = json.loads(cc_path.read_text(encoding="utf-8", errors="ignore"))
        except (OSError, ValueError):
            continue
        if not isinstance(entries, list):
            continue
        for entry in entries:
            if not isinstance(entry, dict):
                continue
            cmd = entry.get("command", "")
            if not isinstance(cmd, str):
                continue
            try:
                toks = shlex.split(cmd)
            except ValueError:
                continue
            for tok in toks:
                if tok.startswith("-D") and len(tok) > 2:
                    macros.add(tok[2:].split("=", 1)[0])
    def_re = re.compile(r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\b", re.M)
    for root_name in ("src", "include"):
        root = repo_root / root_name
        if not root.is_dir():
            continue
        for p in root.rglob("*"):
            if not p.is_file() or p.suffix not in SOURCE_EXTS or "generated" in p.parts:
                continue
            if reachable_files is not None and p.resolve() not in reachable_files:
                continue
            txt = p.read_text(encoding="utf-8", errors="ignore")
            for m in def_re.finditer(txt):
                macros.add(m.group(1))
    return macros


_TU_EXTS = {".c", ".cpp", ".mm", ".m"}
_CPP_KEYWORDS = {
    "if", "for", "while", "switch", "return", "sizeof", "alignof",
    "static_assert", "decltype", "noexcept", "catch", "operator",
}


def _collect_reachable_source_files(repo_root: Path) -> set[Path] | None:
    """Return built TUs + transitively included src/include headers if compile_commands.json exists."""
    cc_files = sorted(repo_root.glob("build*/compile_commands.json"))
    if not cc_files:
        return None
    repo_resolved = repo_root.resolve()
    built_tus: set[Path] = set()
    for cc_path in cc_files:
        try:
            entries = json.loads(cc_path.read_text(encoding="utf-8", errors="ignore"))
        except (OSError, ValueError):
            continue
        if not isinstance(entries, list):
            continue
        for entry in entries:
            if not isinstance(entry, dict):
                continue
            raw_file = entry.get("file")
            raw_dir = entry.get("directory")
            if not isinstance(raw_file, str):
                continue
            cand = Path(raw_file)
            if not cand.is_absolute() and isinstance(raw_dir, str):
                cand = Path(raw_dir) / cand
            try:
                resolved = cand.resolve()
            except OSError:
                continue
            if not resolved.is_file() or resolved.suffix not in _TU_EXTS:
                continue
            try:
                rel = resolved.relative_to(repo_resolved)
            except ValueError:
                continue
            if rel.parts and rel.parts[0] in ("src", "include") and "generated" not in rel.parts:
                built_tus.add(resolved)
    if not built_tus:
        return None

    headers_by_name: dict[str, list[Path]] = {}
    for root_name in ("src", "include"):
        root = repo_resolved / root_name
        if not root.is_dir():
            continue
        for p in root.rglob("*"):
            if p.is_file() and p.suffix in {".h", ".hpp"} and "generated" not in p.parts:
                headers_by_name.setdefault(p.name, []).append(p)

    reachable: set[Path] = set(built_tus)
    queue: list[Path] = list(built_tus)
    while queue:
        cur = queue.pop()
        text = _preprocess_for_include_scan(cur.read_text(encoding="utf-8", errors="replace"))
        for match in INCLUDE_RE.finditer(text):
            inc_name = Path(match.group(1)).name
            for hdr in headers_by_name.get(inc_name, ()):
                if hdr not in reachable:
                    reachable.add(hdr)
                    queue.append(hdr)
    return reachable


def _collect_qualified_lean_defs(lean_root: Path, proof_modules: list[str]) -> set[str]:
    defs: set[str] = set()
    for rel in proof_modules:
        p = lean_root / rel
        if not p.is_file():
            continue
        cur_ns: list[str] = []
        for ln in p.read_text(encoding="utf-8", errors="ignore").splitlines():
            m_ns = re.match(r"^\s*namespace\s+([A-Za-z0-9_.]+)", ln)
            if m_ns:
                cur_ns.extend(m_ns.group(1).split("."))
                continue
            m_end = re.match(r"^\s*end\s+([A-Za-z0-9_.]+)", ln)
            if m_end:
                parts = m_end.group(1).split(".")
                if parts and cur_ns[-len(parts):] == parts:
                    del cur_ns[-len(parts):]
                continue
            m_def = re.match(r"^\s*(?:private\s+|protected\s+)?def\s+([A-Za-z0-9_.]+)\b", ln)
            if m_def:
                defs.add(".".join(cur_ns + [m_def.group(1)]))
    return defs


def _collect_qualified_lean_types(lean_root: Path, proof_modules: list[str]) -> set[str]:
    types: set[str] = set()
    for rel in proof_modules:
        p = lean_root / rel
        if not p.is_file():
            continue
        cur_ns: list[str] = []
        for ln in p.read_text(encoding="utf-8", errors="ignore").splitlines():
            m_ns = re.match(r"^\s*namespace\s+([A-Za-z0-9_.]+)", ln)
            if m_ns:
                cur_ns.extend(m_ns.group(1).split("."))
                continue
            m_end = re.match(r"^\s*end\s+([A-Za-z0-9_.]+)", ln)
            if m_end:
                parts = m_end.group(1).split(".")
                if parts and cur_ns[-len(parts):] == parts:
                    del cur_ns[-len(parts):]
                continue
            m_ty = re.match(
                r"^\s*(?:private\s+|protected\s+)?(?:inductive|structure)\s+([A-Za-z0-9_.]+)\b",
                ln,
            )
            if m_ty:
                types.add(".".join(cur_ns + [m_ty.group(1)]))
    return types


_LITERAL_ARG_RE = re.compile(
    r"^(?:true|false|nullptr|0[xX][0-9a-fA-F]+[uUlL]*|\d+[uUlL]*|(?:[A-Za-z_][A-Za-z0-9_]*::)+[A-Za-z_][A-Za-z0-9_]*)$"
)
_CAST_WRAPPER_RE = re.compile(r"^(?:static_cast|reinterpret_cast|const_cast|bit_cast)\s*<[^>]+>\s*\((.+)\)$")
_PHASE_POLICY_FNS = frozenset({"queryCooperativeLevel", "queryCheckDeviceState"})
# Pure constant-slot index resolvers and value/lattice constructors where
# all-literal arguments are intentional compile-time encodings rather than
# bypassed runtime policy checks.
_EXCLUDED_CONST_CALL_FNS = frozenset({"canonicalBufferSlot", "mkVlk"})
# Explicit tiny allowlist for pre-existing constant-literal decision calls pending
# Wave 2 DeviceHealth unification or living inside preserved files.
_CONST_LITERAL_CALL_ALLOWLIST: frozenset[tuple[str, str]] = frozenset({
    ("src/d3d9/pe/device/d3d9_pe_device_com_cold.cpp", "queryCooperativeLevel"),
})


def _strip_cpp_casts(expr: str) -> str:
    cur = expr.strip()
    while True:
        while cur.startswith("(") and _skip_balanced(cur, 0, "(", ")") == len(cur):
            cur = cur[1:-1].strip()
        m = _CAST_WRAPPER_RE.match(cur)
        if not m:
            break
        cur = m.group(1).strip()
    return cur


def _split_top_level_args(arg_str: str) -> list[str]:
    args: list[str] = []
    cur: list[str] = []
    paren = 0
    angle = 0
    brace = 0
    for ch in arg_str:
        if ch == "," and paren == 0 and angle == 0 and brace == 0:
            piece = "".join(cur).strip()
            if piece:
                args.append(piece)
            cur = []
            continue
        if ch == "(":
            paren += 1
        elif ch == ")":
            paren = max(0, paren - 1)
        elif ch == "{":
            brace += 1
        elif ch == "}":
            brace = max(0, brace - 1)
        elif ch == "<":
            angle += 1
        elif ch == ">":
            angle = max(0, angle - 1)
        cur.append(ch)
    piece = "".join(cur).strip()
    if piece:
        args.append(piece)
    return args


def _collect_extracted_fn_arities(repo_root: Path, manifest: dict) -> dict[str, int]:
    lean_extract_fn_re = re.compile(
        r"//\s*@lean-extracted:\s*[A-Za-z0-9_.]+\s*\n"
        r"(?:\[\[[^\]]+\]\]\s*)?(?:static\s+)?(?:inline\s+constexpr|constexpr\s+inline|inline|constexpr)\s+"
        r"[^\(\n;=]+?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\)"
    )
    arities: dict[str, int] = {}
    for entry in manifest.get("generated_header", []):
        hdr_path = repo_root / entry["target"]
        if not hdr_path.is_file():
            continue
        text = hdr_path.read_text(encoding="utf-8", errors="ignore")
        for m in lean_extract_fn_re.finditer(text):
            fn_name = m.group(1)
            params = m.group(2).strip()
            if not params or params == "void":
                continue
            count = len(_split_top_level_args(params))
            if count >= 2 and fn_name not in _EXCLUDED_CONST_CALL_FNS:
                arities[fn_name] = count
    return arities


def _audit_constant_literal_calls(
    repo_root: Path,
    manifest: dict,
    reachable_files: set[Path] | None,
    known_macros: set[str],
) -> list[str]:
    errors: list[str] = []
    arities = _collect_extracted_fn_arities(repo_root, manifest)
    if not arities:
        return errors
    names_alt = "|".join(re.escape(n) for n in sorted(arities))
    call_re = re.compile(rf"(?<!\.)(?<!->)(?<![A-Za-z0-9_])({names_alt})\s*\(")
    for root_name in ("src", "include"):
        root = repo_root / root_name
        if not root.is_dir():
            continue
        for path in sorted(root.rglob("*")):
            if not path.is_file() or path.suffix not in SOURCE_EXTS:
                continue
            if "generated" in path.parts:
                continue
            if reachable_files is not None and path.resolve() not in reachable_files:
                continue
            rel = path.relative_to(repo_root).as_posix()
            cleaned = _strip_preprocessor_if0(
                _strip_cpp_comments_and_strings(path.read_text(encoding="utf-8", errors="ignore")),
                known_macros,
            )
            for m in call_re.finditer(cleaned):
                fn_name = m.group(1)
                if _prev_token_is_type(cleaned, m.start(1)):
                    continue
                open_idx = m.end() - 1
                close_idx = _skip_balanced(cleaned, open_idx, "(", ")")
                if close_idx < 0:
                    continue
                raw_args = cleaned[open_idx + 1 : close_idx - 1]
                args = _split_top_level_args(raw_args)
                if len(args) != arities[fn_name]:
                    continue
                stripped_args = [_strip_cpp_casts(a) for a in args]
                all_const = all(_LITERAL_ARG_RE.match(a) for a in stripped_args)
                hardcoded_phase = fn_name in _PHASE_POLICY_FNS and any(
                    "DevicePhase::" in a for a in stripped_args
                )
                if (all_const or hardcoded_phase) and (rel, fn_name) not in _CONST_LITERAL_CALL_ALLOWLIST:
                    kind = "hardcoded DevicePhase literal" if hardcoded_phase else "all-literal arguments"
                    errors.append(
                        f"{rel}: call to @lean-extracted '{fn_name}({raw_args.strip()})' uses {kind}"
                    )
    return errors


def scan_spec_formal_obligations(repo_root: Path) -> dict[str, tuple[str, str]]:
    """Collect every F-<DOMAIN>-<N>.<M> obligation declared in specs/**/requirements.md.

    Returns mapping: obligation_id -> (relative_spec_path, "active" | "planned").
    """
    obligations: dict[str, tuple[str, str]] = {}
    specs_root = repo_root / "specs"
    if not specs_root.is_dir():
        return obligations
    for path in sorted(specs_root.rglob("requirements.md")):
        rel = path.relative_to(repo_root).as_posix()
        # specs/verification/requirements.md is a cross-domain index, not an owner.
        if rel == "specs/verification/requirements.md":
            continue
        section_planned = False
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("#"):
                lower = line.lower()
                section_planned = "planned" in lower and "implemented" not in lower
                continue
            match = F_OBLIGATION_DEF_RE.match(line)
            if match:
                fid = match.group(1)
                obligations[fid] = (rel, "planned" if section_planned else "active")
    return obligations


def scan_included_header_basenames(
    repo_root: Path, reachable_files: set[Path] | None = None
) -> set[str]:
    included: set[str] = set()
    for root_name in ("src", "include"):
        root = repo_root / root_name
        if not root.is_dir():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.suffix not in SOURCE_EXTS:
                continue
            if "generated" in path.parts:
                continue
            if reachable_files is not None and path.resolve() not in reachable_files:
                continue
            text = _preprocess_for_include_scan(path.read_text(encoding="utf-8", errors="replace"))
            for match in INCLUDE_RE.finditer(text):
                included.add(Path(match.group(1)).name)
    return included


def parse_binding_line(line: str) -> dict[str, str] | None:
    match = BINDING_RE.search(line)
    if not match:
        return None
    fields = dict(KV_RE.findall(match.group(1)))
    return fields


def scan_formal_bindings(repo_root: Path) -> list[tuple[str, int, dict[str, str]]]:
    found: list[tuple[str, int, dict[str, str]]] = []
    src_root = repo_root / "src"
    if not src_root.is_dir():
        return found
    for path in sorted(src_root.rglob("*")):
        if not path.is_file() or path.suffix not in SOURCE_EXTS:
            continue
        if "generated" in path.parts:
            continue
        rel = path.relative_to(repo_root).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        for idx, line in enumerate(text.splitlines(), start=1):
            parsed = parse_binding_line(line)
            if parsed is not None:
                found.append((rel, idx, parsed))
    return found


def audit(repo_root: Path = DEFAULT_REPO_ROOT) -> list[str]:
    errors: list[str] = []
    manifest = load_formal_manifest(repo_root)
    tla_manifest = load_tla_manifest(repo_root)
    lean_dir = manifest["meta"]["lean_dir"]
    tla_dir = repo_root / manifest["meta"]["tla_dir"]

    # 1. Generated headers & TLA generator entries exist (+ orphan checks per R-VERIF-41.5)
    registered_gen_headers: set[str] = set()
    for entry in manifest.get("generated_header", []):
        target = repo_root / entry["target"]
        registered_gen_headers.add(entry["target"])
        if not target.is_file():
            errors.append(f"missing generated header: {entry['target']}")
        mod_path = lean_module_to_path(repo_root, lean_dir, entry["lean_module"])
        if not mod_path.is_file():
            errors.append(f"generated header {entry['key']} references missing Lean module: {entry['lean_module']}")

    src_root = repo_root / "src"
    registered_lean_files: set[str] = set()
    for suite in manifest.get("lean_suite", []):
        for rel in suite.get("required_files", []):
            registered_lean_files.add(rel)
    lean_root = repo_root / lean_dir
    if lean_root.is_dir():
        for lean_path in sorted(lean_root.rglob("*.lean")):
            if ".lake" in lean_path.parts:
                continue
            rel = lean_path.relative_to(lean_root).as_posix()
            if rel not in registered_lean_files:
                errors.append(f"unregistered Lean file on disk: {lean_dir}/{rel}")

    registered_gen_incs: set[str] = set()
    for entry in manifest.get("tla_generated_table", []):
        if not (repo_root / entry["generator"]).is_file():
            errors.append(f"missing TLA generator script: {entry['generator']}")
        if not (repo_root / entry["target"]).is_file():
            errors.append(f"missing generated TLA table: {entry['target']}")
        cpp_target = entry.get("cpp_target", "")
        if cpp_target:
            registered_gen_incs.add(cpp_target)
            if not (repo_root / cpp_target).is_file():
                errors.append(f"missing generated C++ table: {cpp_target}")
        for src_rel in entry.get("sources", []):
            if not (repo_root / src_rel).is_file():
                errors.append(f"TLA table {entry['target']} references missing source: {src_rel}")

    registered_api_gen_headers: set[str] = set()
    for entry in manifest.get("api_constants_generated", []):
        if not (repo_root / entry["spec"]).is_file():
            errors.append(f"missing API constants spec: {entry['spec']}")
        if not (repo_root / entry["generator"]).is_file():
            errors.append(f"missing API constants generator: {entry['generator']}")
        target_rel = entry["target"]
        if not (repo_root / target_rel).is_file():
            errors.append(f"missing generated API constants output: {target_rel}")
        if target_rel.endswith(".generated.inc"):
            registered_gen_incs.add(target_rel)
        elif target_rel.endswith(".generated.hpp"):
            registered_api_gen_headers.add(target_rel)

    all_registered_gen_headers = registered_gen_headers | registered_api_gen_headers
    for root_name in ("src", "include"):
        scan_root = repo_root / root_name
        if scan_root.is_dir():
            for gen_path in sorted(scan_root.rglob("*.generated.hpp")):
                rel = gen_path.relative_to(repo_root).as_posix()
                if rel not in all_registered_gen_headers:
                    errors.append(f"unregistered generated header on disk: {rel}")

    if src_root.is_dir():
        for gen_inc in sorted(src_root.rglob("*.generated.inc")):
            rel = gen_inc.relative_to(repo_root).as_posix()
            if rel not in registered_gen_incs:
                errors.append(f"unregistered generated .inc on disk: {rel}")

    # 2. TLA domains & models exist
    tla_domains = {m["domain"] for m in tla_manifest.get("model", [])}
    tla_files = {
        p.relative_to(repo_root).as_posix()
        for p in tla_dir.rglob("*.tla")
    }

    # 3. Domain entries reference real specs, Lean modules, TLA domains, headers, and bound_sources
    domains: dict[str, dict] = {}
    declared_bound_sources: dict[str, str] = {}
    for dom in manifest.get("domain", []):
        name = dom["name"]
        if name in domains:
            errors.append(f"duplicate domain in formal/MANIFEST.toml: {name}")
            continue
        domains[name] = dom
        if not (repo_root / dom["spec"]).is_file():
            errors.append(f"domain '{name}': missing spec {dom['spec']}")
        for mod in dom.get("lean_modules", []):
            mod_path = lean_module_to_path(repo_root, lean_dir, mod)
            if not mod_path.is_file():
                errors.append(f"domain '{name}': missing Lean module {mod} ({mod_path.relative_to(repo_root)})")
        tdom = dom.get("tla_domain", "")
        if tdom and tdom not in tla_domains:
            errors.append(f"domain '{name}': unknown tla_domain '{tdom}'")
        for hdr in dom.get("generated_headers", []):
            if not (repo_root / hdr).is_file():
                errors.append(f"domain '{name}': missing generated header {hdr}")
        for src_rel in dom.get("bound_sources", []):
            src_path = repo_root / src_rel
            if not src_path.is_file():
                errors.append(f"domain '{name}': missing bound_source {src_rel}")
            declared_bound_sources[src_rel] = name

    # 4. Scan @formal-binding anchors across src/
    anchors = scan_formal_bindings(repo_root)
    seen_anchor_files: set[str] = set()
    for rel, lineno, fields in anchors:
        seen_anchor_files.add(rel)
        dom_name = fields.get("domain", "")
        if not dom_name:
            errors.append(f"{rel}:{lineno}: @formal-binding missing domain=<name>")
            continue
        if dom_name not in domains:
            errors.append(f"{rel}:{lineno}: @formal-binding references unknown domain '{dom_name}'")
        lean_mod = fields.get("lean")
        if lean_mod:
            mod_path = lean_module_to_path(repo_root, lean_dir, lean_mod)
            if not mod_path.is_file():
                errors.append(f"{rel}:{lineno}: @formal-binding references missing Lean module '{lean_mod}'")
            elif dom_name in domains and lean_mod not in domains[dom_name].get("lean_modules", []):
                errors.append(
                    f"{rel}:{lineno}: @formal-binding lean module '{lean_mod}' is not registered under domain '{dom_name}'"
                )
        tla_ref = fields.get("tla")
        if tla_ref:
            if tla_ref not in tla_files:
                errors.append(f"{rel}:{lineno}: @formal-binding references missing TLA model '{tla_ref}'")
            elif dom_name in domains:
                tdom = domains[dom_name].get("tla_domain", "")
                if tdom and not tla_ref.startswith(f"formal/tla/{tdom}/"):
                    errors.append(
                        f"{rel}:{lineno}: @formal-binding TLA model '{tla_ref}' does not belong to domain '{dom_name}' tla_domain '{tdom}'"
                    )
        if not lean_mod and not tla_ref:
            errors.append(f"{rel}:{lineno}: @formal-binding must specify lean=<mod> and/or tla=<path>")
        if rel not in declared_bound_sources:
            errors.append(f"{rel}:{lineno}: @formal-binding file is not registered in formal/MANIFEST.toml bound_sources")

    for src_rel, dom_name in sorted(declared_bound_sources.items()):
        if src_rel not in seen_anchor_files:
            errors.append(f"domain '{dom_name}': bound_source {src_rel} lacks @formal-binding annotation")

    # 4b. Every [[model]] in formal/tla/MANIFEST.toml must either have >=1
    # @formal-binding tla=<path> anchor or declare a non-empty unbound_reason.
    bound_tla_refs = {
        fields["tla"]
        for _, _, fields in anchors
        if fields.get("tla")
    }
    for model in tla_manifest.get("model", []):
        model_rel = f"formal/tla/{model['domain']}/{model['name']}.tla"
        reason = model.get("unbound_reason", "")
        if model_rel not in bound_tla_refs and (not isinstance(reason, str) or not reason.strip()):
            errors.append(
                f"TLA model '{model_rel}' lacks both @formal-binding tla= anchor and unbound_reason in formal/tla/MANIFEST.toml"
            )

    # 5. Every domain must have >=1 @formal-binding anchor, and every generated header must be included in src/.
    for name, dom in sorted(domains.items()):
        if not dom.get("bound_sources"):
            errors.append(
                f"domain '{name}': bound_sources is empty (every active formal domain requires >=1 @formal-binding source)"
            )

    reachable_files = _collect_reachable_source_files(repo_root)
    included_basenames = scan_included_header_basenames(repo_root, reachable_files)
    for entry in manifest.get("generated_header", []):
        hdr_name = Path(entry["target"]).name
        if hdr_name not in included_basenames:
            errors.append(
                f"generated header {entry['target']} is not #include'd by any non-generated file in src/"
            )
    for hdr_rel in sorted(registered_api_gen_headers):
        hdr_name = Path(hdr_rel).name
        if hdr_name not in included_basenames:
            errors.append(
                f"generated API constants header {hdr_rel} is not #include'd by any non-generated file in src/ or include/"
            )
    for cpp_rel in sorted(registered_gen_incs):
        inc_name = Path(cpp_rel).name
        if inc_name not in included_basenames:
            errors.append(
                f"generated C++ table {cpp_rel} is not #include'd by any non-generated file in src/"
            )

    # 5b. Every exported free function in every generated header must be
    # transitively reachable from >= 1 built/reachable comment-, string-, and inactive-pp-stripped
    # non-member call site in non-generated src/ or include/.
    known_macros = _collect_known_defined_macros(repo_root, reachable_files)
    non_gen_src_chunks: list[str] = []
    repo_macros: dict[str, str] = {}
    for root_name in ("src", "include"):
        root = repo_root / root_name
        if not root.is_dir():
            continue
        for path in sorted(root.rglob("*")):
            if (
                path.is_file()
                and path.suffix in {".hpp", ".h", ".cpp", ".mm", ".c"}
                and "generated" not in path.parts
            ):
                if reachable_files is not None and path.resolve() not in reachable_files:
                    continue
                cleaned = _strip_preprocessor_if0(
                    _strip_cpp_comments_and_strings(path.read_text(encoding="utf-8", errors="ignore")),
                    known_macros,
                )
                no_defs, file_macros = _extract_define_macros(cleaned)
                for mk, mv in file_macros.items():
                    repo_macros[mk] = (repo_macros[mk] + " " + mv) if mk in repo_macros else mv
                non_gen_src_chunks.append(_strip_unevaluated_and_dead_constexpr(no_defs))
    non_gen_src_corpus = _expand_used_macros("\n".join(non_gen_src_chunks), repo_macros)
    direct_calls = _collect_non_member_calls(non_gen_src_corpus)
    fn_decl_re = re.compile(
        r"(?:static\s+)?(?:inline\s+constexpr|constexpr\s+inline|inline|constexpr|static\s+inline)"
        r"\s+[^\(\n;=]+?\b([A-Za-z_][A-Za-z0-9_]*)\s*\("
    )
    fn_split_re = re.compile(
        r"(?=(?:static\s+)?(?:inline\s+constexpr|constexpr\s+inline|inline|constexpr|static\s+inline)\s+)"
    )
    for entry in manifest.get("generated_header", []):
        hdr_path = repo_root / entry["target"]
        if not hdr_path.is_file():
            continue
        hdr_text = _strip_cpp_comments_and_strings(hdr_path.read_text(encoding="utf-8", errors="ignore"))
        fns = [name for name in fn_decl_re.findall(hdr_text) if name not in _CPP_KEYWORDS]
        fn_set = set(fns)
        direct: set[str] = fn_set & direct_calls
        blocks = fn_split_re.split(hdr_text)
        fn_body_calls: dict[str, set[str]] = {}
        for block in blocks:
            m = fn_decl_re.search(block)
            if m and m.group(1) not in _CPP_KEYWORDS:
                fn_body_calls[m.group(1)] = _collect_non_member_calls(block) & fn_set
        reachable = set(direct)
        changed = True
        while changed:
            changed = False
            for caller in list(reachable):
                for callee in fn_body_calls.get(caller, ()):
                    if callee not in reachable and callee != caller:
                        reachable.add(callee)
                        changed = True
        for fn_name in fns:
            if fn_name not in reachable:
                errors.append(
                    f"generated function {entry['target']}::{fn_name} has 0 callers in src/"
                )

    # 5c. Audit `// @lean-extracted: <LeanConst>` and `// @lean-extracted-type: <LeanType>` markers.
    lean_extract_re = re.compile(r"^//\s*@lean-extracted:\s*([A-Za-z0-9_.]+)\s*$", re.MULTILINE)
    lean_extract_type_re = re.compile(
        r"^//\s*@lean-extracted-type:\s*([A-Za-z0-9_.]+)\s*$", re.MULTILINE
    )
    all_proof_modules: list[str] = []
    for suite in manifest.get("lean_suite", []):
        all_proof_modules.extend(suite.get("proof_modules", []))
    qualified_defs = _collect_qualified_lean_defs(repo_root / lean_dir, all_proof_modules)
    qualified_types = _collect_qualified_lean_types(repo_root / lean_dir, all_proof_modules)
    lean_extracted_count = 0
    for entry in manifest.get("generated_header", []):
        hdr_path = repo_root / entry["target"]
        if not hdr_path.is_file():
            continue
        hdr_text = hdr_path.read_text(encoding="utf-8", errors="ignore")
        for full_name in lean_extract_re.findall(hdr_text):
            lean_extracted_count += 1
            if full_name not in qualified_defs:
                errors.append(
                    f"generated header {entry['target']} cites @lean-extracted '{full_name}' "
                    f"whose qualified def was not found in formal/lean proof_modules"
                )
        for full_type in lean_extract_type_re.findall(hdr_text):
            if full_type not in qualified_types:
                errors.append(
                    f"generated header {entry['target']} cites @lean-extracted-type '{full_type}' "
                    f"whose inductive/structure was not found in formal/lean proof_modules"
                )
    if lean_extracted_count == 0:
        errors.append("no @lean-extracted kernel-compiled functions found across generated headers")

    # 5d. Constant-literal-arg gate on Lean-extracted decision functions (>= 2 params).
    errors.extend(_audit_constant_literal_calls(repo_root, manifest, reachable_files, known_macros))

    # 6. 2-Tier F-<DOMAIN>-<N>.<M> obligation enforcement (active -> manifest+binding; planned -> domain gap.md).
    spec_obligations = scan_spec_formal_obligations(repo_root)
    manifest_f_reqs: set[str] = set()
    for entry in manifest.get("generated_header", []):
        for req in entry.get("requirements", []):
            if req.startswith("F-"):
                manifest_f_reqs.add(req)
    for dom in manifest.get("domain", []):
        for req in dom.get("requirements", []):
            if req.startswith("F-"):
                manifest_f_reqs.add(req)

    for fid, (spec_rel, tier) in sorted(spec_obligations.items()):
        if tier == "active":
            if fid not in manifest_f_reqs:
                errors.append(
                    f"active formal obligation {fid} ({spec_rel}) is not registered in formal/MANIFEST.toml"
                )
        else:
            gap_path = (repo_root / spec_rel).parent / "gap.md"
            gap_text = gap_path.read_text(encoding="utf-8", errors="replace") if gap_path.is_file() else ""
            if fid not in gap_text:
                errors.append(
                    f"planned formal obligation {fid} ({spec_rel}) is not tracked in {gap_path.relative_to(repo_root)}"
                )

    for fid in sorted(manifest_f_reqs - set(spec_obligations)):
        errors.append(
            f"formal/MANIFEST.toml references unknown formal obligation {fid} not defined in specs/**/requirements.md"
        )

    return errors


def main() -> int:
    errors = audit(DEFAULT_REPO_ROOT)
    if errors:
        for err in errors:
            print(f"formal binding audit: {err}", file=sys.stderr)
        return 1
    manifest = load_formal_manifest(DEFAULT_REPO_ROOT)
    anchors = scan_formal_bindings(DEFAULT_REPO_ROOT)
    lean_extract_re = re.compile(r"^//\s*@lean-extracted:\s*([A-Za-z0-9_.]+)\s*$", re.MULTILINE)
    lean_extract_type_re = re.compile(
        r"^//\s*@lean-extracted-type:\s*([A-Za-z0-9_.]+)\s*$", re.MULTILINE
    )
    extracted_total = 0
    extracted_types_total = 0
    for entry in manifest.get("generated_header", []):
        hdr_path = DEFAULT_REPO_ROOT / entry["target"]
        if hdr_path.is_file():
            hdr_text = hdr_path.read_text(encoding="utf-8", errors="ignore")
            extracted_total += len(lean_extract_re.findall(hdr_text))
            extracted_types_total += len(lean_extract_type_re.findall(hdr_text))
    print(
        f"formal binding audit ok: {len(manifest['domain'])} domains, "
        f"{len(manifest['generated_header'])} generated headers, "
        f"{len(manifest['tla_generated_table'])} TLA tables, "
        f"{len(manifest.get('api_constants_generated', []))} API constant outputs, "
        f"{len(anchors)} @formal-binding anchors, "
        f"{extracted_total} @lean-extracted functions, "
        f"{extracted_types_total} @lean-extracted-type declarations"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
