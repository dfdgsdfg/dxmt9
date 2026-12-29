---
type: "Spec Requirements"
title: "Deployment Requirements"
description: "Deploy requirements and compatibility contracts."
tags: [specs, deploy, requirements]
---

# Deployment Requirements

dxmt9 must support two deployment modes:

- **Wine runtime install:** the current dxmt-style installation where
  `d3d9.dll`, `winemetal_dxmt9.dll`, and `winemetal_dxmt9.so` are installed into
  a Wine runtime/prefix.
- **Application-local install:** a DXVK-style layout where placing dxmt9's
  `d3d9.dll` next to a game's `.exe` makes Wine load that DLL through normal
  native DLL search rules, without modifying the Wine runtime.

The two modes must ship the same D3D9 frontend and Metal provider behavior.
They differ only in how Wine discovers the PE DLLs and the unix provider. A
deployment is supported only when its unixlib-loader capability and its Wine
Metal-surface capability are both qualified; satisfying either capability alone
is insufficient.

---

## 1. Deployment Modes

**R-DEPLOY-1.1** Runtime install must continue to support the current artifact
set:

- `d3d9.dll` in the Wine Windows runtime directory for the target PE
  architecture, e.g. `lib/wine/x86_64-windows/`, `lib/wine/i386-windows/`, or
  `lib/wine/aarch64-windows/` for ARM64EC Wine.
- `winemetal_dxmt9.dll` in the matching Wine Windows runtime directory.
- `winemetal_dxmt9.so` in the Wine unix runtime directory, e.g.
  `lib/wine/x86_64-unix/` or `lib/wine/aarch64-unix/`.

**R-DEPLOY-1.2** Runtime install may also mirror `d3d9.dll` and
`winemetal_dxmt9.dll` into the prefix Windows directories (`system32` and, for
WoW64, `syswow64`) to match the existing installer workflow.

**R-DEPLOY-1.3** Runtime install must work with the builtin Wine load order,
for example `WINEDLLOVERRIDES="d3d9=b"`. It must not require files next to the
application executable.

**R-DEPLOY-1.4** Application-local install must work when the correct PE
architecture artifacts are placed in the same directory as the application
executable:

```text
Game.exe
d3d9.dll
winemetal_dxmt9.dll
winemetal_dxmt9.so
```

Additional PE runtime dependency DLLs, if any, must also be staged in this
directory or linked away.

**R-DEPLOY-1.5** Application-local install must rely on Wine's normal native
DLL search behavior for `d3d9.dll`. A user must not need to edit the Wine
runtime, copy files into `system32`, or set a builtin `d3d9` override for the
normal app-local path.

**R-DEPLOY-1.6** Application-local install must be scoped to the application
directory. If `d3d9.dll` is removed from that directory, the same Wine prefix
must fall back to its previous D3D9 behavior.

**R-DEPLOY-1.7** *(Standalone per-prefix install.)* `packaging/install.sh
--wine-prefix <dir>` (without `<game-dir>`) MUST support standalone per-prefix
installation for runtimes providing `by-name-v1` (`MemoryWineLoadUnixLibByName`):
it stages the native PE DLLs (`d3d9.dll`, optional `d3d8.dll`,
`winemetal_dxmt9.dll`, and required MinGW runtime DLLs) alongside
`winemetal_dxmt9.so` into `<prefix>/drive_c/windows/system32` and/or
`syswow64` (preserving originals as `.dxmt9-bak`, tracking managed paths and
prior registry state in `.dxmt9-prefix`, and never touching upstream DXMT
`winemetal.{dll,so}`), configures `DllOverrides` (`native,builtin`),
`RetinaMode`, and FEX x87 reduced precision (using `wine reg` when available or
atomic offline `.reg` updates otherwise), and restores prior files and managed
registry entries on `--uninstall`.

---

## 2. Artifact Requirements

**R-DEPLOY-2.1** The PE `d3d9.dll` must be built in two variants:

- a Wine-builtin variant suitable for runtime installation and `winebuild
  --builtin` post-processing;
- a native PE variant suitable for application-local loading.

**R-DEPLOY-2.2** Both PE `d3d9.dll` variants must export a Windows
D3D9-compatible entry-point surface, validated against Wine/Windows export
profiles. The required exports include:

- `Direct3DCreate9`, `Direct3DCreate9Ex`, and
  `Direct3DShaderValidatorCreate9`;
- `D3DPERF_BeginEvent`, `D3DPERF_EndEvent`, `D3DPERF_GetStatus`,
  `D3DPERF_QueryRepeatFrame`, `D3DPERF_SetMarker`, `D3DPERF_SetOptions`,
  and `D3DPERF_SetRegion`;
- `DebugSetMute`;
- a loader-safe `Direct3DCreate9On12` stub.

If the selected import-library/export-table compatibility profile includes
`PSGPError` or `PSGPSampleTexture`, those exports may be loader-safe stubs. A
missing auxiliary export is a deployment failure because statically importing
applications can fail during PE import resolution before `Direct3DCreate9` is
called.

**R-DEPLOY-2.3** The native PE `d3d9.dll` must not depend on Wine builtin module
metadata. It must be loadable as an ordinary PE DLL from the application
directory.

**R-DEPLOY-2.4** `winemetal_dxmt9.dll` must also be built in two variants:

- a Wine-builtin variant paired with runtime `winemetal_dxmt9.so`;
- a native PE variant that can be loaded from the application directory.

**R-DEPLOY-2.5** In application-local mode, `d3d9.dll` must resolve
`winemetal_dxmt9.dll` from the application-local directory by controlled dynamic
loading (`LoadLibrary` / `GetProcAddress`) or an equivalent delay-load path with
a failure hook. It must not statically import `winemetal_dxmt9.dll` in a way that
turns a missing bridge DLL into a process loader failure before
`Direct3DCreate9`. The app-local bridge DLL path must be derived from the
loaded `d3d9.dll` module path (`GetModuleFileNameW(d3d9_hmodule)`), not from
the process current working directory. The load must use an absolute sibling
path with `LoadLibraryExW` and flags that allow dependent PE DLLs to resolve
from that sibling directory, such as `LOAD_WITH_ALTERED_SEARCH_PATH` or
`LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR` plus default directories.

**R-DEPLOY-2.6** `winemetal_dxmt9.so` must remain a Wine unixlib provider exporting
`__wine_unix_call_funcs` and, where supported, `__wine_unix_call_wow64_funcs`.

**R-DEPLOY-2.7** The same unix provider must be usable by both the runtime
install path and the application-local path. Runtime install may locate it
through Wine builtin metadata. Application-local install must locate it from an
explicit path or package-local path by default.

**R-DEPLOY-2.8** The package must distinguish PE architecture from unix provider
architecture:

| Application | PE DLLs | Unix provider |
|---|---|---|
| 64-bit Windows process | `x86_64-windows` | host Wine unix arch |
| 32-bit Windows process under WoW64 | `i386-windows` | host Wine unix arch with wow64 unix-call table |
| 64-bit `x86_64` Windows process under ARM64EC Wine | `aarch64-windows` (`arm64ec` PE DLLs) | `aarch64-unix` (native `arm64` host unix provider) |

A 32-bit Windows process under ARM64EC Wine's WoW64 (`libwow64fex.dll`)
continues to pair `i386-windows` PE DLLs with `aarch64-unix/winemetal_dxmt9.so`
through `__wine_unix_call_wow64_funcs`.

**R-DEPLOY-2.9** Any non-Wine PE runtime dependency of `d3d9.dll` or
`winemetal_dxmt9.dll` must be either statically linked or included in the
deployment manifest. Hidden dependencies on a local developer toolchain
directory are not allowed.

**R-DEPLOY-2.10** Any unix-side dynamic dependency of `winemetal_dxmt9.so` must be
declared in the deployment manifest. Wine runtime dependencies such as
`winemac.so` and `ntdll.so` may be provided by the target Wine runtime, but the
provider must not retain absolute references to a developer build tree that are
not valid on the target machine.

**R-DEPLOY-2.11** dxmt9 owns the qualified module basenames
`winemetal_dxmt9.dll` and `winemetal_dxmt9.so`. A dxmt9 package must not install
or overwrite the unqualified `winemetal.dll` or `winemetal.so` basenames owned
by upstream DXMT. The distinct PE and unix module identities, dispatch tables,
and ABI handshakes must permit both products to be installed in one Wine
runtime and loaded in one process without binding one product to the other's
provider.

**R-DEPLOY-2.12** When targeting an ARM64EC Wine runtime (`aarch64-unix`), the
64-bit PE DLLs (`d3d9.dll` and `winemetal_dxmt9.dll`) must be built for the
`arm64ec` ABI (not pure `aarch64`) so emulated `x86_64` Windows applications
can invoke them through ARM64EC thunks, while 32-bit WoW64 applications pair
`i386-windows` PE DLLs with the same `aarch64-unix/winemetal_dxmt9.so` under
one shared `DXMT9_WINEMETAL_CALL_ABI_HASH` (`R-ARCH-8.4`, `R-ARCH-8.5`).

---

## 3. Unix Provider Discovery

**R-DEPLOY-3.1** The PE `winemetal_dxmt9.dll` bridge must support the current builtin
unixlib discovery path for runtime install.

**R-DEPLOY-3.2** The PE `winemetal_dxmt9.dll` bridge must support application-local
unix provider discovery. It must not rely solely on the Wine builtin module's
stored unixlib path.

**R-DEPLOY-3.3** Runtime install and application-local install must use separate
locator modes. The builtin bridge mode may try Wine builtin unixlib metadata
first. The native app-local bridge mode must not try builtin unixlib metadata
before package-local candidates.

**R-DEPLOY-3.4** Application-local unix provider discovery must use a stable
default search order:

1. An explicit override path from `DXMT9_WINEMETAL_SO`.
2. `winemetal_dxmt9.so` next to the loaded `winemetal_dxmt9.dll`.
3. `winemetal_dxmt9.so` next to the process executable.

**R-DEPLOY-3.5** Wine runtime provider fallback by unixlib name is allowed only
when explicitly enabled, for example with
`DXMT9_ALLOW_RUNTIME_PROVIDER_FALLBACK=1`. In app-local mode this fallback must
run after all package-local candidates fail and must be logged as a fallback.

**R-DEPLOY-3.6** When a candidate `winemetal_dxmt9.so` is found, the bridge must load
it through Wine's unixlib loader, not by directly calling provider functions
from PE code.

**R-DEPLOY-3.7** The bridge must cache the loaded unixlib module and call handle
for the process lifetime. Every generated `dxmt9c_*` client call must dispatch
through that handle.

**R-DEPLOY-3.8** If no usable `winemetal_dxmt9.so` can be found, D3D9 creation must
fail cleanly with diagnostic logging that includes the candidate paths and
Wine status codes.

**R-DEPLOY-3.9** Wine unixlib loading must be isolated behind one cold bridge
adapter. The rest of `winemetal_dxmt9.dll` must request either builtin-module
pairing or by-name/path loading without depending on raw
`NtQueryVirtualMemory` information-class values, Wine CRT globals, or a
particular Wine helper-export location.

**R-DEPLOY-3.10** The adapter may use Wine's builtin module pairing,
`MemoryWineLoadUnixLibByName`, or `__wine_load_unix_lib` when that helper is
actually linked or exported by the target runtime. It must not assume that
`__wine_load_unix_lib` is dynamically resolvable from `ntdll.dll`. Raw Wine
information classes such as 1000 and 1002, when required for native PE
compatibility, must remain private to this adapter and be guarded by a runtime
probe and explicit failure status.

**R-DEPLOY-3.11** A deployment/runtime manifest must describe unixlib loading
as a capability set, not infer it from a Wine version string. The initial
capability names are:

- `builtin-pair-v1`: pair a loaded Wine builtin PE module with its unixlib;
- `by-name-v1`: load a unixlib by qualified name or explicit path and return an
  independent module/call handle.

Runtime install requires `builtin-pair-v1`. Application-local install requires
`by-name-v1`. A runtime may provide both.

**R-DEPLOY-3.12** Successful unixlib loading proves only provider discovery and
dispatch. It does not qualify Wine Metal presentation. Windowed D3D9 support
also requires one independently qualified `metal_surface_protocol` from
`R-WMB-13.3` and `R-WMB-15.1`.

---

## 4. Loader and Override Behavior

**R-DEPLOY-4.1** Application-local mode must not require
`WINEDLLOVERRIDES="d3d9=b"`, because that would force Wine's builtin `d3d9`
path instead of the application-local native DLL.

**R-DEPLOY-4.2** `WINEDLLOVERRIDES="d3d9=n,b"` may be documented as a
diagnostic or compatibility override, but it must not be required for the
normal application-local path.

**R-DEPLOY-4.3** Runtime install and application-local install must be mutually
safe. An application-local `d3d9.dll` must take precedence for that one
application, while other applications in the same prefix continue using the
runtime-installed or Wine-provided D3D9 path.

**R-DEPLOY-4.4** The package must not require users to rename the D3D9 entry
DLL. The user-facing file name is always `d3d9.dll`.

**R-DEPLOY-4.5** Any bridge-specific loader override or diagnostic instruction
must name `winemetal_dxmt9`, never the unqualified `winemetal` module. A dxmt9
install must not require a global override that changes how upstream DXMT's
bridge is selected.

---

## 5. Packaging and Installation

**R-DEPLOY-5.1** The build must produce packageable app-local artifacts with PE
architecture and unix provider architecture represented separately. A flat
directory is acceptable only for a final single-application staging directory.
Mixed-architecture distribution packages must keep PE DLLs and unix providers
in separate architecture-keyed paths, for example `pe/x64/`, `pe/x86/`,
`pe/arm64ec/`, `unix/x86_64-unix/`, and `unix/aarch64-unix/`.

**R-DEPLOY-5.2** The runtime installer must remain idempotent. Re-running it
with the same artifacts must not corrupt the Wine runtime or prefix.

**R-DEPLOY-5.3** Installers must preserve the current backup behavior for files
they overwrite in a Wine runtime or prefix.

**R-DEPLOY-5.4** A deployment manifest must record:

- artifact names and architectures;
- source build directory or version string;
- checksum of each staged binary;
- bridge ABI hash shared by `d3d9.dll`, `winemetal_dxmt9.dll`, and
  `winemetal_dxmt9.so`;
- provider schema/version identifier;
- required Wine Metal-surface protocol and, for a legacy or WineHQ owned-layer
  protocol, the exact qualified runtime identity;
- whether `__wine_unix_call_wow64_funcs` is present;
- required unixlib-loader capability for each deployment mode;
- required Wine unix architecture;
- required PE runtime dependency DLLs;
- required unix-side dependencies and whether they are packaged or expected
  from the target Wine runtime.

**R-DEPLOY-5.5** Compatibility selection must evaluate loader and Metal-surface
capabilities independently and accept the deployment only when both match the
package requirements. A successful `by-name-v1` probe must not turn stock Wine
without a qualified Metal-surface protocol into a supported runtime. A visible
legacy macdrv symbol must not compensate for a missing loader capability.
The `winehq-owned-layer:<runtime-id>` capability additionally requires the
exact-runtime and adapter evidence in R-WMB-19. A package must not advertise
generic unpatched WineHQ support or require Wine bundle patching/resigning to
satisfy that capability.

**R-DEPLOY-5.6** Packages and installers must contain no unqualified
`winemetal.dll` or `winemetal.so` artifact owned by dxmt9. Upgrade from a legacy
dxmt9 install may remove or restore an old dxmt9-owned unqualified artifact only
after proving its provenance; it must never delete or replace an upstream DXMT
artifact by basename alone.

**R-DEPLOY-5.7** *(Release archive user bundle.)*
`scripts/tools/package_app_local.py` and `.github/workflows/release.yml` must
include in every `dxmt9-app-local-<version>.tar.gz` archive:
- `pe/x64/` and `pe/x86/` PE DLLs (`d3d9.dll`, `winemetal_dxmt9.dll`, and
  required runtime DLLs);
- `unix/x86_64-unix/winemetal_dxmt9.so`;
- an annotated `dxmt9.conf` template with all keys commented out and defaults
  documented;
- a standalone POSIX `install.sh` helper;
- `manifest.json` (SHA-256 digests and `DXMT9_WINEMETAL_CALL_ABI_HASH`);
- a concise `README.txt` quick-start note.

**R-DEPLOY-5.8** *(User install, uninstall, and offline shader-cache-clear
helper.)* The bundled `install.sh` must support
`./install.sh <game-dir> [--arch auto|x64|x86] [--backup] [--uninstall]` and
`./install.sh --clear-cache [--cache-dir <dir>]`:
- When `--arch auto` is used, inspect PE headers (`PE32` `0x10b` vs `PE32+`
  `0x20b`) of `.exe` files in `<game-dir>`; if ambiguous, fail with a clear
  message asking for `--arch x64` or `--arch x86`.
- Refuse to overwrite existing non-dxmt9 files (such as an existing `d3d9.dll`)
  unless `--backup` is passed (preserving `.dxmt9-bak` backups).
- On `--uninstall`, remove only dxmt9-owned artifacts (`d3d9.dll`,
  `winemetal_dxmt9.dll`, `winemetal_dxmt9.so`, `libc++.dll`, `libunwind.dll`,
  restoring backups if present), and never touch upstream unqualified
  `winemetal.dll` or `winemetal.so` (`R-DEPLOY-5.6`).
- On `--clear-cache`, delete only dxmt9-owned shader archive files matching
  `dxmt9-shaders-v*.metallib-archive*` under the resolved cache root
  (`$DXMT9_CACHE_DIR` → `$XDG_CACHE_HOME/dxmt9` → `$HOME/Library/Caches/dxmt9`
  or `--cache-dir`), print the deleted count and reclaimed bytes, and never
  delete unrelated files in a shared cache directory.

**R-DEPLOY-5.9** *(Embedded version metadata.)* A build-derived `DXMT9_VERSION`
string (from `meson.build` project version plus git tag / short commit SHA) must
be embedded into both PE DLLs and `winemetal_dxmt9.so`, logged once at `Info`
on device creation, recorded in `manifest.json`, and displayed in the Metal HUD
label (`R-BACK-6.16`).

**R-DEPLOY-5.10** *(User-facing configuration and troubleshooting
documentation.)* A user-facing `docs/configuration.md` guide (linked from
`README.md`) must document only supported user-facing runtime knobs,
`dxmt9.conf` syntax, `MTL_HUD_ENABLED=1`, `DXMT9_CACHE_DIR`, shader cache
clearing (`install.sh --clear-cache` / `DXMT9_CLEAR_SHADER_CACHE=1`, noting not
to leave `dxmt9.clearShaderCache = True` enabled permanently in `dxmt9.conf`),
`DXMT9_LOG_LEVEL` / `DXMT9_LOG_PATH`, and common Wine troubleshooting — kept
separate from internal developer / diagnostic flags in
`docs/env/*.md`.

---

## 6. Verification

**R-DEPLOY-6.1** Runtime install verification must run at least one D3D9 smoke
application through the builtin runtime path and confirm that
`Direct3DCreate9` returns a dxmt9-backed object.

**R-DEPLOY-6.2** Application-local verification must use a temporary prefix with
no dxmt9 runtime installation, stage the app-local artifacts next to a D3D9
smoke executable, and run without a builtin `d3d9` override.

**R-DEPLOY-6.3** Application-local verification must prove that the loaded
`d3d9.dll`, `winemetal_dxmt9.dll`, and `winemetal_dxmt9.so` came from the
intended application-local package.

**R-DEPLOY-6.4** Missing-provider verification must remove
`winemetal_dxmt9.so` from the app-local package and run with runtime provider
fallback disabled. The result must be an explicit diagnostic failure, not a
crash or silent fallback to an unrelated provider.

**R-DEPLOY-6.5** WoW64 verification must run a 32-bit D3D9 smoke executable
with the 32-bit PE app-local DLLs and the host unix provider when the target
Wine runtime supports WoW64.

**R-DEPLOY-6.6** Application-local verification must confirm that
`winemetal_dxmt9.so` resolves its unix-side dependencies from the intended
package or target Wine runtime. It must not resolve `winemac.so`, `ntdll.so`, or
equivalent Wine runtime libraries from a developer build directory unless that
build directory is explicitly the target Wine runtime under test.

**R-DEPLOY-6.7** Coexistence verification must install upstream DXMT's
`winemetal.dll` / `winemetal.so` beside dxmt9's qualified bridge/provider pair,
then prove loaded module paths and ABI handshakes for both products. The test
must exercise a DXMT-backed D3D10/11 application and a dxmt9-backed D3D9
application sequentially in the same prefix and, where a combined fixture is
available, in the same process.

**R-DEPLOY-6.8** Loader verification must exercise each declared capability
independently. It must distinguish provider-load failure from Metal-surface
acquisition failure in both diagnostics and machine-readable results.

**R-DEPLOY-6.9** Compatibility verification must include the mixed case where
`by-name-v1` succeeds but no qualified Metal-surface protocol exists. Device or
swap-chain creation must fail with the WSI unsupported result required by
`R-WMB-16.2`; it must not report a unixlib-loader failure or present a black
window as success.

**R-DEPLOY-6.10** Coexistence installation evidence must record checksums before
and after dxmt9 installation for upstream DXMT's unqualified
`winemetal.dll` / `winemetal.so`. The checksums must remain unchanged, and the
dxmt9 package inventory must contain only the suffix-qualified bridge/provider
pair.
