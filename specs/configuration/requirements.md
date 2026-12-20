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
`dxmt9` may ship a table of built-in per-application default overrides keyed by
canonical profile ID aligned with DXVK's D3D9 compatibility catalog (plus
`dxmt9`'s pre-existing `gta-sa` profile). Built-in profile entries must always
remain overridable by `dxmt9.conf` (`global`, `[profile:<id>]`,
`[executable.exe]`), `DXMT9_CONFIG_FILE`, `DXMT9_CONFIG`, and individual
environment variables.

**R-CFG-1.7 (Steam-Optional Multi-Signal Application Detection & Explicit Profile Control)**
Built-in profile selection must NOT depend on Steam being installed or running.
At cold initialization, PE builds a `ProcessIdentity` snapshot and resolves
`AppProfileId` strictly in priority order:
1. Explicit `dxmt9.appProfile` / `DXMT9_APP_PROFILE` (`auto`, `none`, or a
   canonical profile ID / documented alias). `none` always disables auto-detection.
2. Optional Steam AppID (`SteamAppId` / `SteamGameId` env or `<exe-dir>/steam_appid.txt`).
   Absence or parse failure is silent and never warns.
3. Executable basename (`GetModuleFileNameW(nullptr)` / `_NSGetExecutablePath`,
   case-insensitive).
4. Command-line `-game <mod>` token (supporting generic Source launchers such as
   `hl2.exe`).
5. O(1) directory marker file probes relative to the executable directory
   (supporting renamed non-Steam or private-server executables):
   `WTF/Config.wtf` / `Data/common.MPQ` / `Data/dbc.MPQ` (`wow`),
   `csgo/gameinfo.txt` (`csgo`), `left4dead/gameinfo.txt` /
   `left4dead2/gameinfo.txt` (`left4dead`), `common/data/gta.dat` (`gta-iv`),
   and `maps/mainmenu.map` paired with `halo` in exe/parent name (`halo2`).
6. Parent directory name substring fallback (`world of warcraft`,
   `grand theft auto iv` / `gta iv`, `counter-strike global offensive`,
   `left 4 dead`, `halo 2`).

In `dxmt9.conf`, `[profile:<id>]` sections apply to the resolved profile with
strict precedence `global < [profile:<id>] < [executable.exe]`. Built-in profile
definitions live in a zero-regex data-driven catalog
(`src/util/config/app_profiles.{hpp,cpp}`) combining dxmt9's core profiles with
DXVK's D3D9 compatibility catalog (matched by lowercase executable basename,
optional parent directory disambiguator for generic launchers, and optional
Steam AppID).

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

---

## 3. Formal Verification Contracts (Domain-Owned)

### 3.1 Option-Override Monoid & Namespace Isolation (`F-CFG-1`, implemented — F7)

Traceability: `R-CFG-1.1`–`1.6`,
`formal/lean/Dxmt9Semantics/ConfigPrecedenceSemantics.lean` (8 core-only theorems),
`src/util/config/generated/dxmt9_config_policy_tables.generated.hpp`,
`src/util/config/runtime_config.{hpp,cpp}`,
`tests/native/core/runtime_config_spec.cpp`.

- **F-CFG-1.1 (Option-Override Monoid & Five-Tier Precedence Algebra)**:
  Configuration layer merging (`Default < BuiltInProfile < ConfGlobal <
  ConfAppSection < InlineConfig < EnvOverride`) MUST be formalized in Lean 4 as
  an associative option-override monoid with identity `None`, proving strict
  higher-tier dominance, idempotence of re-applying identical layers, and
  deterministic order-independent resolution per key (`R-CFG-1.2`, `1.4`).
- **F-CFG-1.2 (Malformed-Input Isolation, Namespace Partition & Snapshot Immutability)**:
  The formal model MUST prove that:
  1. Any malformed or out-of-range entry maps to `None` (falling back to the
     lower tier / default) without mutating any sibling key (`R-CFG-1.5`).
  2. Key parsing strictly partitions accepted `d3d9.*`/`dxmt9.*` keys from
     excluded `dxmt.*` keys (`R-CFG-1.6`).
  3. The resolved cold `D9CRuntimeConfig` snapshot is immutable and identical
     across PE and Unix once published (`R-CFG-1.3`). *Exclusions:* Filesystem
     I/O errors and Win32/POSIX environment encoding remain in native tests.
- **F-CFG-1.3 (Multi-Signal App Detection Priority & Compat-Key Bounds)**:
  `ConfigPrecedenceSemantics.lean` MUST formalize `AppProfileId`,
  `resolveAppProfilePriority` (explicit disable dominance, Steam-absent
  fallback through exe/cmdline/marker/parent signals),
  `effectiveBufferLockSize` (with overflow negative control),
  `usesDrawTimeUpload`, `DepthAliasBucket` / `classifyDepthAliasBucket`
  (disjoint 16-bit vs 24/32-bit buckets), `isValidMaxDisplayResolutions`, and
  `effectiveDisplayModeLimit`, reflected into
  `dxmt9_config_policy_tables.generated.hpp`.
- **F-CFG-1.4 (DXVK D3D9 Compatibility Policy Predicates)**:
  `ConfigPrecedenceSemantics.lean` MUST formalize `FloatEmulationMode` /
  `usesStrictFloatEmulation`, `viewportCoversAttachment` (exact default vs
  8-pixel `lenientClear` tolerance), `resetBlockedWithPolicy`
  (`countLosableResources`), `effectiveBufferLockFlags` (`allowDiscard`), and
  `effectiveModeCapWithCompat` (`modeCountCompatibility`), reflected into
  `dxmt9_config_policy_tables.generated.hpp`.
