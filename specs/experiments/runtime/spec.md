---
type: "Spec"
title: "Experiments Runtime Spec — Wine, Prefix, External Apps"
description: "Experiments / Runtime spec, ownership, ordering, and evidence mapping."
tags: [specs, experiments, runtime, spec]
---

# Experiments Runtime Spec — Wine, Prefix, External Apps

Implements the requirements in `specs/experiments/runtime/requirements.md`.
Defines directory layout, manifest schema, prefix↔install junction, and
harness flow.

Cross-references:
- Schema example: `specs/experiments/assets/wine-manifest.schema.toml`
- CATALOGUE additions: `specs/experiments/assets/catalogue-runtime-fields.toml`
- Operational rule: `agents/rules/test_wild.rules.md`

---

## 1. Directory Layout

```
experiments/
├── apps/                  # existing — committed fixture EXEs (D9VK, BasicHLSL)
├── apps_3rd/              # NEW   — gitignored, externally-installed apps
│   ├── sfiv/              #          (one subdir per [[app]].name in CATALOGUE)
│   └── app-d3d9-3dmark05/
├── prefixs/               # NEW   — gitignored, per-experiment Wine prefixes
│   ├── _base-<wine-id>/   #          clean x86_64 CoW base template
│   ├── sfiv/              #          x86_64 Wine prefix
│   └── hadron-0.4.1/      #          ARM64 Wine host namespace
│       ├── _base/         #          clean ARM64 CoW base template
│       └── app-d3d9-3dmark05/
├── wine/                  # NEW   — manifest committed; wine bundles gitignored
│   ├── manifest.toml      #          committed (Wine root catalogue)
│   ├── README.md          #          committed (workflow doc)
│   └── Wine-11.7-local/   # ←       optional manually-downloaded bundle (gitignored)
├── CATALOGUE.toml         # existing — extended with runtime fields
├── launchers/             # existing
├── output/                # existing — gitignored
└── references/            # existing
```

`.gitignore` adds:

```
experiments/apps_3rd/
experiments/prefixs/
experiments/wine/*
!experiments/wine/manifest.toml
!experiments/wine/README.md
!experiments/wine/.gitkeep
```

---

## 2. Wine Manifest

The manifest is a single TOML document at `experiments/wine/manifest.toml`.
Schema example: `specs/experiments/assets/wine-manifest.schema.toml`.

Each entry registers a Wine *root directory* — the directory that contains
`bin/wine` (or `bin/wine64`) and `lib/wine/...`. The harness never invokes
a bare `wine` binary on `$PATH`; it always resolves through this manifest.

Variant taxonomy:

| `variant` | Meaning | Used as default? |
|---|---|---|
| `vanilla` | Pristine upstream Wine (Heroic vanilla, brew wine-stable, GPTK base) | Only when the selected runtime has a qualified surface protocol |
| `dxmt` | Patched for DXMT D3D11 (carries macdriver / wow64 patches) | no — exception only |
| `vk` | Vulkan-substituted d3d9 (Proton-style) | no — different surface area |
| `kegworks` | Wineskin / Sikarugir bundle | no — different lifecycle |
| `patched` | CrossOver, Hadron, and other forks | Hadron 0.4.1 for x86 external benchmarks |

`host_arch` identifies the Wine process architecture independently of the guest. It defaults to
`x86_64` for compatibility with existing entries. The Hadron 0.4.1 manifest
entry pins `source = "hadron"`, `host_arch = "arm64"`, ID
`hadron-0.4.1`, root `experiments/wine/hadron-0.4.1/dist`, and protocol
`legacy-macdrv-symbols:hadron-0.4.1`. The ARM64 host uses FEX for x86 PE
benchmarks. This path rejects x64 PE guests.

Path resolution at load time:
- `$HOME` → user home dir
- `$REPO_ROOT` → repo top-level (computed from script location)
- Anything else is treated as an absolute path; relative paths are rejected.

The resolver checks required fields, unique runtime IDs, valid host
architectures and exact legacy protocol suffixes when reading the manifest.
It looks for the loader in the selected root. Other registered roots may
be absent on this machine.

---

## 3. CATALOGUE Extension

CATALOGUE additions example: `specs/experiments/assets/catalogue-runtime-fields.toml`.

Wild experiments gain four optional fields on top of the existing schema:

| Field | Default | Purpose |
|---|---|---|
| `wine_id` | (required when `requires_wine = true`) | Manifest ID for the default Wine root. |
| `wine_alternatives` | `[]` | Manifest IDs explicitly accepted for A/B runs without warning. |
| `install_drive_letter` | `"d"` | Drive letter the prefix surfaces `apps_3rd/<name>/` under. |
| `binary` | (existing) | Wild apps may use a `<drive_letter>:` path through the prefix junction or a repo-relative POSIX path under `experiments/apps_3rd/<name>/`. |

Existing non-wild apps (project-authored fixtures with
`requires_wine = true` but binaries inside the repo) remain unchanged: no
`wine_id` is added, the harness keeps the legacy injection path.

ARM64 prefixes use `experiments/prefixs/<wine-id>/<app-name>/`, while the
x86_64 fallback remains `experiments/prefixs/<app-name>/`. This prevents a
prefix initialized by native ARM64 Wine/FEX from being reused by an x86_64
Wine host. The benchmark payload remains in
`experiments/apps_3rd/<app-name>/`, outside either prefix.

---

## 4. Prefix ↔ Install Junction

The bootstrap computes the profile with `prefix_for(name, wine)` in
`scripts/wine/bootstrap_prefix.py`. On macOS APFS volumes, `bootstrap`
defaults to APFS Copy-on-Write cloning (`clone_dir_apfs_cow`, backed by
`/bin/cp -c -R -P -p` / `clonefile(2)`) from a clean per-runtime base template
returned by `base_prefix_for(wine)`:
`experiments/prefixs/<wine-id>/_base/` for ARM64 runtimes and
`experiments/prefixs/_base-<wine-id>/` for x86_64 runtimes.

`ensure_base_prefix` creates the template once on demand (or when refreshed
via `setup_prefix.py init-base`, `--rebuild-base`, or `--rebuild-base-prefix`)
inside a sibling temporary directory, runs `wineboot --init`, flushes Wine
state with `wineserver -w`, sets `RetinaMode=N`, writes
`BASE_PREFIX_MARKER` (`.dxmt9-base-prefix.json`) recording `wine_id`,
`host_arch`, and `wine_version`, and renames the directory into place. Each
cloned experiment prefix strips `BASE_PREFIX_MARKER`, receives a fresh
directory inode so Wine's `(st_dev, st_ino)`-keyed `wineserver` socket remains
isolated per prefix, preserves symlinks without dereferencing them, and wires
the configured drive using a relative path from `dosdevices/`. When
`use_cow=False` (`--no-cow` / `--no-cow-prefix`) or the destination is not on
APFS, `bootstrap` falls back to direct `wineboot --init`. For write-isolated
game copies, `setup_prefix.py create --clone-game` invokes
`clone_dir_apfs_cow` with copy fallback disabled so cross-volume copies fail
closed. For example, the 3DMark05 layout is

```text
experiments/
├── apps_3rd/app-d3d9-3dmark05/3DMark05/3DMark05.exe
└── prefixs/hadron-0.4.1/
    ├── _base/
    └── app-d3d9-3dmark05/
        ├── drive_c/
        └── dosdevices/
            ├── c: → ../drive_c
            └── d: → ../../../../apps_3rd/app-d3d9-3dmark05
```

`--rebuild-prefix` recreates the selected Wine profile (cloning from `_base`
on APFS), including the registry. It leaves `apps_3rd/<name>/` untouched.

The bootstrap creates the configured drive junction. On macOS Wine,
`wineboot` can rewrite drive links during startup, so the current external
benchmark catalogue also permits the launcher to pass the POSIX executable
path under `experiments/apps_3rd/` directly. The install payload is never
copied into the per-runtime prefix unless the caller explicitly requests
`--clone-game`.

---

## 5. Harness Flow

Run sequence for a wild experiment:

```dot
digraph wild_run {
  cli[shape=box, label="run_experiment.py run <name>\n[--wine-id X | --rebuild-prefix]"];
  resolve[shape=box, label="resolve wine_id\n(CLI > env > CATALOGUE)"];
  validate[shape=diamond, label="manifest entry valid?"];
  err[shape=box, label="hard error;\n  precise diagnostic"];
  warn[shape=diamond, label="variant != vanilla\nand id outside default and alternatives?"];
  emit_warn[shape=box, label="warn unless --allow-non-vanilla"];
  prefix[shape=diamond, label="prefix exists?"];
  bootstrap[shape=box, label="bootstrap_prefix\n(see §4)"];
  install_check[shape=diamond, label="apps_3rd/<name>/<binary>\nexists?"];
  install_err[shape=box, label="error: 'install game into\n   experiments/apps_3rd/<name>/'"];
  stage[shape=box, label="stage PE + Unix files for this host"];
  run[shape=box, label="start catalogue launcher"];
  result[shape=box, label="record result.json:\n  wine, prefix_bootstrap, …"];

  cli -> resolve -> validate;
  validate -> err [label=no];
  validate -> warn [label=yes];
  warn -> emit_warn [label=yes];
  warn -> prefix [label=no];
  emit_warn -> prefix;
  prefix -> bootstrap [label=no];
  prefix -> install_check [label=yes];
  bootstrap -> install_check;
  install_check -> install_err [label=no];
  install_check -> stage [label=yes];
  stage -> run -> result;
}
```

`result.json` gains a `wine` block:

```json
{
  "wine": {
    "id": "hadron-0.4.1",
    "source": "hadron",
    "variant": "patched",
    "host_arch": "arm64",
    "guest_arch": "x86",
    "metal_surface_protocol": "legacy-macdrv-symbols:hadron-0.4.1",
    "path": "/repo/experiments/wine/hadron-0.4.1/dist"
  },
  "prefix_bootstrap": {
    "ran": false,
    "method": "apfs-cow",
    "cloned_from": "/repo/experiments/prefixs/hadron-0.4.1/_base",
    "base_created": false,
    "mmap_errors": 0,
    "degraded": false
  }
}
```

---

## 6. Wine Root Resolution

Resolution algorithm (R-RT-6.1) implemented in
`scripts/wine/resolve.py::resolve_wine_id`:

```python
def resolve_wine_id(catalogue_app, cli_arg, env_var, manifest):
    candidates = [
        ("--wine-id",                   cli_arg),
        ("DXMT9_EXPERIMENT_WINE_ID",     env_var),
        (f"CATALOGUE [[{name}]].wine_id", catalogue_app.get("wine_id")),
    ]
    for source, value in candidates:
        if not value:
            continue
        entry = manifest.get(value)
        if not entry:
            raise ManifestError(
              f"{source}={value} not found in experiments/wine/manifest.toml"
            )
        return entry, source
    raise ManifestError(
      f"app {name}: no wine_id resolved (CLI/env/CATALOGUE all empty)"
    )
```

Manifest-managed wild experiments use this resolver as their source of truth.
Legacy fixture runs without a manifest entry keep the explicit Wine-root and
Heroic auto-detection fallback described by R-RT-6.1.

### Host Architecture, Staging, and Environment

`host_arch` is optional in a manifest entry and defaults to `x86_64` so older
Sikarugir CX and legacy entries keep their existing behavior. The Hadron entry
uses `host_arch = "arm64"`. For that host, the experiment runner selects the
ARM64 Unix build and x86 PE build, validates that the benchmark PE is x86,
and rejects x64 before Wine starts. It does not stage the x64 PE pair.

| Wine host | PE guest | dxmt9 artifacts staged under the Wine root |
|---|---|---|
| x86_64 | x64 and x86 | x86_64 `d3d9.dll`, x86_64 `winemetal_dxmt9.dll`, x86_64 Unix `winemetal_dxmt9.so`, plus the i386 PE pair. |
| ARM64 Hadron | x86 only | ARM64 Unix `winemetal_dxmt9.so` plus the i386 PE pair. |

These counts cover the `dxmt9` artifacts resolved from Wine's runtime tree.
The ARM64 installer also stages the x86 `libc++.dll` and `libunwind.dll`
dependencies into the prefix's `syswow64/`. The three-file Wine-root set excludes those dependencies.

The ARM64 environment binds `WINELOADER`, `WINESERVER`, `WINEARCH=win64`,
and `DYLD_LIBRARY_PATH` / `DYLD_FALLBACK_LIBRARY_PATH` to the selected
Hadron root. Defaults for `WINEESYNC`, `WINEMSYNC`, `FEX_DISKCACHE`,
`FEX_DISKCACHEMAXFILESIZE`, and `WINEDLLOVERRIDES` preserve caller-supplied
values. Experiment-specific `wine_dll_overrides`, `DXMT9_EXPERIMENT_WINE_DLLOVERRIDES`,
and `DXMT9_CONFORMANCE_DLLOVERRIDES` remain override points for the experiment
and conformance runners. Explicit build and prefix arguments remain available.

If a caller uses a direct unregistered Wine path, the conformance runner
selects `aarch64-unix` only when that directory exists and `x86_64-unix` does
not. Otherwise the existing x86_64 fallback remains. Manifest `--wine-id`
selection must identify the same lexical root as `--wine`. A mismatch fails
before staging.

### External benchmark qualification

For `R-RT-3.9`, the suite removes inherited `FEX_*` values and applies
`--fex-l1 fixed` (default, `FEX_DYNAMICL1CACHE=0`), `adaptive` (`1`) or
`default` (variable absent). Preflight verifies that both Hadron FEX
modules expose the configuration strings. The catalogue runner checks
the request against the effective child environment, consumes the internal
request marker and records the value in `launcher_env` and `fex_l1_control`.
The suite cross-checks both against its plan. An explicit JSON null records
absence. A missing field cannot establish delivery. The evidence covers
configuration and launch only. Comparing two runs with different requests
cannot isolate a renderer change.

The [single-pass suite](../../../scripts/run_suites/run_d3d9_benchmarks.py)
delegates each selected scene to the catalogue runner. Repeatable `--scene`
arguments limit planning, preflight and launch to one ordered subset.
Reject duplicate names and combining a subset with `--start-at`.
Planning and input checks
do not launch Wine. Each benchmark logs one `-nojit` process argument.
This option has a verified Lua effect only when the CoP hook actually
reports `jit=nil`. FEX still translates x86 instructions.

The runner publishes `benchmark_conditions` with argument delivery,
renderer dimensions and observed sync messages. CoP also records the Lua
global types. 3DMark06 autorun requires a visible 1280×800 selection and
a confirmed start. An explicit GUI result request must produce a newly
captured archive. A permitted timeout never overrides those checks.

The suite qualifies each 3DMark scene against its own `Result.xml`,
checks CoP's reloaded scene command and official result, and keeps SFIV
renderer intervals separate from the game score. Both SFIV and 3DMark06
require 1280×800 renderer evidence. An x86 display-mode or command-stream
probe alone does not establish benchmark completion.

---

## 7. Migration Plan

Stepwise, one app at a time. SFIV first (driving case for this spec).

```dot
digraph migrate_sfiv {
  s1[shape=box, label="add experiments/wine/manifest.toml\nwith heroic-11.7 + heroic-11.7-dxmt"];
  s2[shape=box, label="add experiments/wine/README.md"];
  s3[shape=box, label="extend CATALOGUE.toml entry\nfor app-d3d9-sfiv-benchmark"];
  s4[shape=box, label="add to .gitignore"];
  s5[shape=box, label="implement scripts/wine/resolve.py\n+ scripts/wine/bootstrap_prefix.sh"];
  s6[shape=box, label="run SFIV through run_experiment.py\n(resolve + bootstrap; per-app wrapper removed 2026-07-29)"];
  s7[shape=box, label="user: install SFIV into\nexperiments/apps_3rd/sfiv"];
  s8[shape=box, label="run --rebuild-prefix"];
  s9[shape=box, label="verify: actual.png shows render,\nperf-frame lines emitted"];

  s1 -> s2 -> s3 -> s4 -> s5 -> s6 -> s7 -> s8 -> s9;
}
```

The existing prefix at `~/Games/_Prefixes/Street Fighter IV Benchmark/` was
already deleted (per current session). The user re-installs SFIV directly
into `experiments/apps_3rd/sfiv/` rather than into Heroic.

---

## 8. Test Plan

Tests for the runtime layer itself:

| Test | What | Where |
|---|---|---|
| `manifest_load_spec` | Parse known-good and known-bad `manifest.toml` examples | `tests/native/runtime/manifest_load_spec.cpp` (or python; pick one location) |
| `resolve_wine_id_spec` | Priority order CLI > env > CATALOGUE; missing-id error | same dir |
| `bootstrap_prefix_smoke` | Create a throwaway prefix, junction, verify `D:` mount | `tests/integration/` (skipped if no wine root present) |
| `gitignore_audit` | Static check that `apps_3rd/`, `prefixs/`, etc. are matched and that committed files (`manifest.toml`, README) are not | `scripts/check/audit_gitignore_runtime.py` |

Pass criteria for the spec as a whole:
1. `experiments/wine/manifest.toml` lints clean (validation §3 passes).
2. `CATALOGUE.toml` lints clean (every wild app has `wine_id` resolvable).
3. SFIV migrates end-to-end and the experiment runs to completion under
   the configured `wine_id`.
4. `agents/rules/test_wild.rules.md` is updated to point at this spec for
   the manifest mechanics; the rule itself stays focused on operational
   guidance.

---

## 9. Open Questions (deferred)

- **Auto-discovery helper** (`scripts/wine/discover.py`) is mentioned but
  optional. Implement only if manual maintenance proves painful.
- **Multi-display window placement** (the macOS Spaces issue surfaced in
  the driving session) is *not* in scope here — it's a separate harness
  concern that this spec leaves to a follow-up.
- **Snapshot/restore** of a prefix (for fast iteration on
  reproducible-state experiments) is out of scope; rebuild-from-scratch is
  cheap enough today.
