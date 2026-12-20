# Third-Party Notices and Disclaimers

**dxmt9** project code is licensed under the **GNU Lesser General Public License
v2.1 or later** (`LGPL-2.1-or-later`); see [LICENSE](LICENSE).

All third-party libraries, tools, and reference projects listed below remain the
property of their respective copyright holders and are governed by their own
upstream licenses. Inclusion or mention of a project here does **not** imply
sponsorship, endorsement, or affiliation with dxmt9.

---

## 1. Vendored Third-Party Subprojects (In-Tree)

### Perfetto SDK (`subprojects/perfetto`)
- **Upstream:** `https://github.com/google/perfetto` (pinned at `v49.0`,
  commit `33a4fd07897a9a648664926ea27769278a19ff13`)
- **Copyright:** Copyright (C) 2019 The Android Open Source Project and upstream
  contributors
- **License:** Apache License, Version 2.0
  ([`subprojects/perfetto/LICENSE`](subprojects/perfetto/LICENSE))
- **Notice / Scope:** Unmodified amalgamation SDK; optional unix-side tracing
  only and never linked into Windows PE binaries (`d3d9.dll`,
  `winemetal_dxmt9.dll`). See
  [`subprojects/perfetto/NOTICE.dxmt9`](subprojects/perfetto/NOTICE.dxmt9) and
  [`subprojects/perfetto/PINNED.md`](subprojects/perfetto/PINNED.md).

### applegpu (`subprojects/applegpu`)
- **Upstream:** `https://github.com/dougallj/applegpu` (pinned at commit
  `28dd80468d4a6c94fa4dac34ed488196f5fedc5f`)
- **Copyright:** Copyright (c) 2021 Dougall Johnson (`fma.py`: Copyright (c)
  2009–2019 The Go Authors)
- **License:** BSD 3-Clause License
  ([`subprojects/applegpu/LICENSE`](subprojects/applegpu/LICENSE))
- **Notice / Scope:** Unmodified native macOS dev/test shader verification
  tooling only; never linked into PE or unix runtime binaries. See
  [`subprojects/applegpu/NOTICE.dxmt9`](subprojects/applegpu/NOTICE.dxmt9) and
  [`subprojects/applegpu/PINNED.md`](subprojects/applegpu/PINNED.md).

---

## 2. Optional External Development, Verification & Fuzzing Tools

None of the external tools below are vendored into or linked with dxmt9 runtime
binaries (`d3d9.dll`, `winemetal_dxmt9.dll`, `winemetal_dxmt9.so`).

### GenMC
- **Upstream:** `https://github.com/MPI-SWS/genmc`
- **License:** GNU General Public License v3.0 (GPL-3.0)
- **Scope:** Optional external C11/RC11 stateless model checker invoked solely
  by developer test scripts under
  [`tests/verification/genmc/`](tests/verification/genmc/README.md). No GenMC
  source code or binary is vendored, distributed, or linked into dxmt9.

### Ephyra
- **Scope:** Optional external coverage-guided / property-based fuzzing
  workflow and campaign runner. The in-tree zero-dependency Rust harness crate
  under [`tests/verification/fuzz/`](tests/verification/fuzz/Cargo.toml)
  (`dxmt9-ephyra`, `LGPL-2.1-or-later`) is strictly dev/test-only and is never
  linked into dxmt9 runtime binaries.

### Lean 4 and TLA+ / TLC
- **Lean 4:** Apache License, Version 2.0 (`https://github.com/leanprover/lean4`)
- **TLA+ / TLC:** MIT License (`https://github.com/tlaplus/tlaplus`)
- **Scope:** Optional external formal-verification toolchains executed offline
  under `formal/`. Finite `constexpr` C++23 tables emitted by
  `formal/generator/` into `src/*/generated/` are dxmt9-owned generated code
  with no runtime dependency on Lean or Java/TLC.

---

## 3. Design Inspiration & Interoperability References (Non-Vendored)

### HedgehogWSI
- **Upstream:** `https://github.com/masterhej/HedgehogWSI`
- **Copyright:** Copyright (c) Aleksandr Oreshkin
- **License:** MIT License
- **Scope:** Architectural inspiration for dxmt9's opt-in decoupled
  latest-completed-frame asynchronous presenter (`dxmt9.asyncPresent`) and
  closed-loop low-latency VSync JIT frame pacer (`dxmt9.lowLatencyPacer`).
  Implemented cleanly from scratch in C++23 / Objective-C++ for dxmt9's Metal 4
  pipeline and formally modeled in Lean 4 and TLA+; no HedgehogWSI source code
  is vendored or redistributed.

### DXVK
- **Upstream:** `https://github.com/doitsujin/dxvk`
- **Copyright:** Copyright (c) 2017 Philip Rebohle, Copyright (c) 2019 Joshua
  Ashton, Copyright (c) 2019 Robin Kertels, Copyright (c) 2023 Jeffrey Ellison
- **License:** zlib/libpng License
- **Scope:** Built-in D3D9 per-application compatibility profile catalog
  (`src/util/config/app_profiles.{hpp,cpp}`) and `d3d9.*` configuration option
  naming/semantics derived from DXVK's D3D9 application configuration database.
  Implemented independently in dxmt9 without `std::regex` and without importing
  DXVK's Vulkan/D3D9 source code.

### DXMT
- **Upstream:** `https://github.com/3Shain/dxmt`
- **License:** GNU LGPL v2.1 or later (MIT for releases up to v0.80)
- **Scope:** Architectural reference and cross-API interoperability target for
  D3D11 ↔ D3D9Ex shared 2D textures (112-byte D3DKMT `SharedResourceData`
  layout, Mach bootstrap port naming, and byte-swapped Metal `registryID` LUID
  convention).

### Wine
- **Wine** (`LGPL-2.1-or-later`): Runtime host ecosystem and behavioral
  conformance oracle.
- No GPL-only (non-LGPL) or proprietary upstream source code is imported into
  dxmt9.

---

## 4. Non-Affiliation, Trademarks & Warranty Disclaimer

- **Non-affiliation:** dxmt9 is an independent community project. It is **not**
  affiliated with, sponsored by, authorized by, or endorsed by Microsoft
  Corporation, Apple Inc., Google LLC, MPI-SWS, WineHQ, CodeWeavers Inc.,
  DXMT, DXVK, HedgehogWSI (`masterhej`), or any other referenced
  project or copyright holder.
- **Trademarks:** DirectX, Direct3D, and Windows are trademarks of Microsoft
  Corporation. macOS, Apple Silicon, Metal, and MetalFX are trademarks of Apple
  Inc. Perfetto is a project of Google LLC. All other product names, logos, and
  brands are the property of their respective owners and are used solely for
  identification, interoperability, and attribution.
- **No warranty ("AS IS"):** dxmt9 is distributed in the hope that it will be
  useful, **WITHOUT ANY WARRANTY**; without even the implied warranty of
  **MERCHANTABILITY** or **FITNESS FOR A PARTICULAR PURPOSE**. See
  [LICENSE](LICENSE) for full terms governing dxmt9, and the respective upstream
  license files for every third-party component.
