---
name: workload-hunt
description: Guide offline dxmt9 property fuzzing and temporal cost hunts with reviewed D3D9 renderer behavior. Use for SFIV UP draws, 3DMark05 indexed stream bindings, 3DMark06 attachment clears and CoP R2 query, buffer and pass histories.
---

# Workload-guided D3D9 hunting

Run from the dxmt9 root. Read the [test rules](../../rules/test.rules.md)
and use the [Ephyra build](../../../tests/verification/fuzz/README.md#build-and-replay).
Start with an observable effect such as repeated per-issue requests after a
grouped cut. Keep the property oracle independent of the input profile.

## Run the portable campaigns

Select the target matching the question. Use query, stream and pass together
for a general CoP hunt. The saved inputs run without the game,
REA, a capture, Wine or a GPU.

The [CoP](../../../tests/verification/generators/profiles/PROVENANCE.json) and [benchmark](../../../tests/verification/generators/profiles/BENCHMARKS.json)
manifests link each profile to
the reviewed module, procedure VAs and RVAs, tool settings, archived evidence
hashes, generator and optional calibration run. The runner checks bundled
profiles and records the manifest digest in each new report. Keep experimental
copies under `tests/verification/fuzz/out/` so they do not inherit that attribution.

| Target | Evidence and question |
|---|---|
| [query](../../../tests/verification/generators/profiles/cop-day.json) | CoP Day capture and R2 retry loop. Does a grouped publication add a second request while the result is pending? |
| [stream](../../../tests/verification/generators/profiles/cop-stream.json) | Static R2 lock rules. Do delayed retirements force chunk seals or new backings at a wrap? |
| [pass](../../../tests/verification/generators/profiles/cop-pass.json) | Static R2 attachment and clear branches. Does a chunk cut force a pass restart or prevent depth/stencil discard? |
| [sfiv](../../../tests/verification/generators/profiles/sfiv.json) | Do UP slices replace stream zero correctly when a normal stream returns or an encoder restarts? |
| [3dmark05](../../../tests/verification/generators/profiles/3dmark05.json) | Do offset changes and repeated indexed bindings use the right stream slot across a pass restart? |
| [3dmark06](../../../tests/verification/generators/profiles/3dmark06.json) | Does a color-only clear preserve depth and stencil? Can a color and depth clear discard just depth before a chunk cut? |

```sh
mkdir -p tests/verification/fuzz/out
work=$(mktemp -d tests/verification/fuzz/out/workload-XXXXXXXX)
(
set -e
for target in sfiv 3dmark05 3dmark06 query stream pass; do
  case "$target" in
    query) name=cop-day ;;
    stream|pass) name=cop-$target ;;
    *) name=$target ;;
  esac
  bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py \
    --target "$target" --seed 12345 --cases 1024 \
    --workload-profile "tests/verification/generators/profiles/$name.json" \
    --out "$work/$target"
  bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py \
    --replay "$work/$target/report.json"
done
)
```

Inspect each projected input and its perturbation together. Compare
`counts.off` with `counts.grouped` for queries. For streams compare
`counts.eager` with `counts.scheduled` at equal lock and draw work. For
passes the eager lane keeps one chunk. Report the winning case's
source and parent chain separately. A feedback mutation or reduced witness
can leave the app's path. The [schedule guide](../../../tests/verification/fuzz/README.md#workload-profiles)
explains sampling and the model's limits.

For `pass` and `3dmark06`, use [queued pass replay](../../../tests/verification/fuzz/README.md#queued-pass-replay)
to test whether a later clear hides a discarded reload. Build the native
cross-chunk property test and add `--queued-encoder` to the new campaign.
Compare the per-input stores under forced close, late close and carry.
The independent budget also catches missed discards. For a surplus at a
middle close, inspect the current suffix for a full overwrite before the
next load. A prior peek alone cannot justify a discard. Blind lanes can
legitimately retain stores across cuts. Replay checks each retained row.

## Review the benchmark executables

Match the catalogue executable and SHA-256 in [BENCHMARKS.json](../../../tests/verification/generators/profiles/BENCHMARKS.json).
Use [binprobe](../binprobe/SKILL.md) to review x86 device dispatch and argument
order at the recorded VAs. These profiles carry no measured frequencies.

- SFIV uses DrawPrimitiveUP at slot 83 and SetStreamSource at slot 100 with
  stream zero. Check the packed vertex data offset and the stream argument.
  Shared upload slices and the order of rebinds are synthetic.
- 3DMark05 uses DrawIndexedPrimitive at slot 82 and SetStreamSource at slot
  100. Ghidra did not identify the latter wrapper as a procedure. Review
  the 36-byte range at `0x0042d860` against the disassembly. Archive the
  complete REA `read_bytes` record as `*.instructions.json`. Repeated handles,
  the second stream and specific offsets are stress cases.
- 3DMark06 uses device slots 37, 39 and 43. Check the two zero-rectangle
  calls in `0x0045d000` with flags 1 and 3. Independently vary RT0, depth
  and chunk cuts. The order does not identify a particular benchmark scene.

Keep only reviewed actions and evidence identifiers in each profile. To try
other sequences, copy a profile outside the asset directory, keep all action
kinds represented and edit only `patterns`.

## Review R2 stream and pass inputs

Use [binprobe](../binprobe/SKILL.md) and the [REA rules](../../rules/debug_rea.rules.md)
on the owning renderer. Check the DLL digest against the profile. Addresses
below are x86 VAs for the reviewed R2 build. Keep raw output local.

- Vertex lock at `0x100783f0` skips one stride before append. Index lock at
  `0x100786b0` uses consecutive 16-bit indices. Both discard on exact fit
  or overflow. Check Lock slot 11, NOOVERWRITE and DISCARD on both branches.
- At `0x10071830`, both branches call the binding helper at `0x10058ac0`
  before Clear. Verify device slots 37, 39 and 43. The two RT0 choices share
  depth. Clear uses flags 6 or 7 and zero rectangles. The harness models the
  selected RT0 and depth. Secondary MRT unbinds and color pixels are outside it.
- Treat sizes, branch order, draw counts, retirement and cuts as hypotheses.
  The CoP Day command-stream capture has only aggregate counters for these
  paths. They cannot supply lock or pass histories.
  To vary an experiment, copy the static profile and edit only `patterns`
  using the [schedule grammar](../../../tests/verification/fuzz/README.md#workload-profiles).
  Recheck both procedures and the native controls before binding another build.

## Check or refresh evidence

Run the portable check before promoting a profile. It needs only Git and the
project Python. The second command also requires the three benchmark executables,
the R2 DLL, thirteen complete records under `experiments/output/rea/` and
the CoP probe and diagnostic JSON under `experiments/output/<run>/`.

```sh
bash scripts/run_python.sh tests/verification/generators/workload_provenance.py --check-index
bash scripts/run_python.sh tests/verification/generators/workload_provenance.py --verify-local
```

The archive hashes identify a specific analysis. A different checkpoint,
export path or provider build can change them. Review the module digest,
VA, receiver, flags and branch behavior again before updating evidence IDs.
Check the query histogram against its recorded issue window. Never infer
renderer identity from the probe alone. Keep all provider JSON, snapshots,
disassembly, Ghidra projects and captures in ignored storage.

After reviewing changed inputs, use `--candidate` for CoP or
`--candidate --benchmarks` for the other three titles to print allowlisted
metadata into a new file under `tests/verification/fuzz/out/`. Inspect the diff against
the manifest, update only the intended records and rerun both checks.
All static templates need manual review. The local check regenerates
the query profile and verifies the static sources by identity and hash.

## Derive a query profile

1. Use [binprobe](../binprobe/SKILL.md) on the owning renderer. Retain the
   module hash, architecture, procedure VA and REA provider version. Use
   [REA](../../rules/debug_rea.rules.md) with complete JSON for the selected
   procedure. Keep proprietary material under ignored `experiments/output/rea/`.
2. Verify the receiver, result size, flags and pending back edge manually.
   For CoP R2 x86, the reviewed procedure at `ram:0x10024bb0` calls query
   slot 7 with four bytes and FLUSH, then retries on S_FALSE subject to a
   timeout. Recheck the VA on any hash change. Only the successful path is
   modeled. Do not apply this mapping to EVENT, mixed flags or another API.
3. Set `renderer` and `evidence` to the DLL and complete REA JSON. The helper
   verifies their identity. Passing `--reviewed-flush-loop` records your
   interpretation of the loop. The helper never executes decompiler output
   or infers timing. Use a new scratch directory as above.

```sh
bash scripts/run_python.sh tests/verification/generators/query_profile.py \
  --renderer "$renderer" --reviewed-flush-loop "$evidence" --out "$work/static.json"
```

4. Without a capture, label the four equally weighted retry counts 0, 1, 2
   and 20 as static hypotheses. To calibrate, add `--probe "$probe"` and use
   a distinct output. The supported format is the
   [CoP query-policy archive](../../../docs/performance/baselines/baselines-cop-query-submission-20261215.md)
   with a 24-byte PE header, 240-byte rows and adjacent `.diag.json`.
   The bundled example uses `cop-query-policy-20261215-1946/00-probe.pe`.
   Confirm the run and renderer separately. The probe contains no app DLL hash.
   Never attribute its full distribution to a single static call site.
5. Pass the new JSON to the hunt. Report eligible and clipped counts, action
   assumptions, seed, property status, paired costs and replay result. For a
   different behavior, define a matching grammar, independent oracle, coverage
   controls and replay tests before mapping it.

Follow [graduation](../../../tests/verification/fuzz/README.md#graduate-discoveries) for
reproducible failures. Validate performance candidates with a focused
benchmark and a qualified app run before claiming a timing or FPS change.
