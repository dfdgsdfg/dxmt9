---
type: "Spec Requirements"
title: "Runtime Configuration Requirements"
description: "Normative contracts for dxmt9.conf discovery, DXMT9_CONFIG inline overrides, strict precedence, built-in per-app profiles, immutable POD cold snapshots across PE/unix, and user diagnostic log/cache interfaces (R-CFG-1.x–2.x)."
tags: [specs, configuration, requirements]
---

# Runtime Configuration Requirements (`R-CFG-*`)

Companions: [spec.md](spec.md), [gap.md](gap.md), [log.md](log.md).

These requirements govern the cross-cutting runtime configuration layer shared by
the PE frontend (`d3d9.dll`), the unix provider (`winemetal_dxmt9.so`), and the
Metal 4 backend. Feature-specific behavior for individual keys lives in the owning
domain specifications (`backend`, `d3d9`, `d3d9/wsi`, `d3d9/caps`, and `deploy`).

---

## 1. Configuration Layer & Per-App Profiles

**R-CFG-1.1 (Configuration file discovery and syntax)**
`dxmt9` must support an INI-like text configuration file (`dxmt9.conf`) resolved
at process startup in the following order:
1. Explicit path from `DXMT9_CONFIG_FILE`, if non-empty.
2. Application-local `dxmt9.conf` in the directory of the host executable
   (`GetModuleFileNameW(nullptr)`), if present.

The parser must support `#` full-line and trailing comments (outside quoted
strings), `key = value` pairs (case-insensitive boolean values `True`/`False`
and `1`/`0`), and optional `[executable.exe]` sections matched
case-insensitively against the host executable basename.

**R-CFG-1.2 (Inline override and strict precedence)**
`dxmt9` must support `DXMT9_CONFIG="key=value; ..."` (semicolon-separated
overrides using the same key syntax as `dxmt9.conf`). Resolved configuration
must obey strict precedence from highest to lowest:
1. Explicit individual `DXMT*` / `DXMT9_*` environment variable (where an
   individual env alias exists).
2. `DXMT9_CONFIG` inline overrides.
3. `[executable.exe]` section, then global entries, in `DXMT9_CONFIG_FILE` or
   app-local `dxmt9.conf`.
4. Built-in per-application compatibility profile (`R-CFG-1.4`).
5. Hardcoded runtime defaults.

**R-CFG-1.3 (Immutable cold snapshot across PE and unix)**
Configuration files and environment variables must be parsed once at cold
initialization into an immutable POD `Dxmt9RuntimeConfig` snapshot. Hot-path
`Set*`, `Draw*`, and `Present` execution must never re-parse files or call
`getenv()`. The PE side (`d3d9.dll`) and the unix provider
(`winemetal_dxmt9.so`) must observe identical resolved values via a single cold
bridge transfer at factory or device creation, with zero per-draw bridge calls.

**R-CFG-1.4 (Built-in per-application profiles)**
`dxmt9` may ship a table of built-in per-application default overrides matched
case-insensitively on the Windows executable basename (`Game.exe`). Built-in
profile entries must always remain overridable by `dxmt9.conf`,
`DXMT9_CONFIG_FILE`, `DXMT9_CONFIG`, and individual environment variables.

**R-CFG-1.5 (Malformed config isolation)**
Malformed lines, unknown keys, or out-of-range values must log one `Warn`
diagnostic and fall back to the default for that key. A missing, unreadable, or
corrupted `dxmt9.conf` must never crash the process or fail
`Direct3DCreate9*`.

**R-CFG-1.6 (Key namespace isolation)**
User configuration keys must live under `d3d9.*` (frontend, sampler, and D3D9
compatibility overrides) and `dxmt9.*` (Metal 4, HUD, presenter, archive, and
MetalFX controls). `dxmt9` must not read upstream DXMT's `dxmt.conf` or
`DXMT_CONFIG` so both products can coexist in the same Wine prefix without
colliding.

---

## 2. Diagnostic Log & Cache Environment Contracts

**R-CFG-2.1 (Diagnostic log and cache discoverability)**
`DXMT9_LOG_LEVEL`, `DXMT9_LOG_PATH`, and `DXMT9_CACHE_DIR` must remain stable
user-facing diagnostic interfaces. When `DXMT9_LOG_PATH` points to an existing
directory, `dxmt9` must create `<exe_basename>_dxmt9.log` inside that directory
so multi-process launchers do not overwrite each other's logs.
