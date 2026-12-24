# Fast Tier 1 Binary Probing (`probe_pe_d3d9.py`)

Use Tier 1 before launching Ghidra/REA whenever you need to answer a focused
question about a PE32 (x86) or PE32+ (x64) D3D9 binary in seconds.

All commands run from the repository root through `scripts/run_python.sh`.

## 1. Preflight the binary

Check architecture, image base, section entropy (packing warning at `>= 7.2`),
D3D/D3DX imports, and static FourCC literals:

```sh
./scripts/run_python.sh agents/skills/binprobe/scripts/probe_pe_d3d9.py \
  preflight <path-to-exe-or-dll>
```

Use `--json` to save machine-readable provenance alongside an investigation.
If the EXE has no D3D9/D3DX9 imports or has high-entropy packed sections, check
sibling DLLs in the application directory (for example `xrRender_R2.dll` for
S.T.A.L.K.E.R. CoP) before assuming the EXE contains the renderer.

## 2. Jump from an effect, shader, or RTTI name to code

Find the exact VA of a shader name, texture name, FourCC, or C++ RTTI symbol and
all static xrefs pointing to it:

```sh
./scripts/run_python.sh agents/skills/binprobe/scripts/probe_pe_d3d9.py \
  xref <binary> 'effects\rain'

./scripts/run_python.sh agents/skills/binprobe/scripts/probe_pe_d3d9.py \
  xref <binary> 'dxRainRender' --regex -i
```

If an xref lands inside a constructor that writes a vtable pointer into `this`,
dump the vtable slots directly:

```sh
./scripts/run_python.sh agents/skills/binprobe/scripts/probe_pe_d3d9.py \
  vtable <binary> --va 0x100bf3f0 --count 8
```

## 3. Disassemble with inline D3D9 COM annotations

Inspect the relevant function VA range with `llvm-objdump`, automatically
annotating indirect COM vtable offsets and nearby D3D9 enum pushes:

```sh
./scripts/run_python.sh agents/skills/binprobe/scripts/probe_pe_d3d9.py \
  disasm <binary> --start 0x100aa8f0 --stop 0x100aaa40
```

Look for `;; slot N (+0x...): Dev::<Method>` annotations, then confirm the
receiver register really holds an `IDirect3DDevice9*` (or `IDirect3D9*`) and
check the pushed arguments on the preceding instructions:
- `x86` (`__stdcall`): arguments are pushed right-to-left, `this` pushed last.
- `x64` (Windows x64 ABI): `rcx = this`, `rdx = arg1`, `r8 = arg2`, `r9 = arg3`,
  remaining args on stack.

Decode any single vtable offset or slot index directly:

```sh
./scripts/run_python.sh agents/skills/binprobe/scripts/probe_pe_d3d9.py \
  decode-slot 0x148 --arch x86 --iface device
```

## 4. Correlate with dxmt9 runtime diagnostics

Static call sites show what the app *can* submit; confirm what dxmt9 *actually*
received and compiled:

1. **Shader / FFP correlation**: run the target with
   `DXMT9_DUMP_SHADER_DIR=<scratch-dir>` and `DXMT9_PERF_PSO_CACHE_DIAGNOSTICS=1`
   to verify whether the draw hit FFP (`ffp-vs-*` / `ffp-fs-*`) or bytecode
   (`translated-*`), what `VSIn` layout was decoded, and what render/stage ops
   were generated.
2. **Backend A/B**: test `DXMT9_SHADER_AIR_BACKEND=0` vs default Direct AIR to
   immediately separate Direct AIR emission issues from shared PE/DirectWire/FFP
   state bugs.
3. **Bridge / counter check**: inspect `dxmt9-bridge-perf-opcodes` and
   `result.json` (`dxmt9_perf_counters`) for query counts, lock paths,
   `pipeline_build_fail_*`, or `gpu_command_buffer_errors`.
4. **Escalation**: if you need full decompiled control flow across large
   capability-probe or scene-setup functions, switch to Tier 2 (`rea` + Ghidra)
   per [REA rules](../../../rules/debug_rea.rules.md).
