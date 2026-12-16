---
name: workload-hunt
description: Guide offline dxmt9 property fuzzing and temporal cost hunts with reviewed D3D9 renderer behavior. Use for CoP R2 query polling, dynamic vertex and index buffer locks, render target changes and depth/stencil clears.
---

# Workload-guided D3D9 hunting

Run from the dxmt9 root. Read the [test rules](../../rules/test.rules.md)
and use the [Ephyra build](../../../tests/ephyra/README.md#build-and-replay).
Start with an observable effect such as repeated per-issue requests after a
grouped cut. Keep the property oracle independent of the input profile.

## Run the portable CoP campaigns

Use all three for a general CoP hunt. For a targeted investigation, run
only the corresponding profile. The saved inputs run without the game,
REA, a capture, Wine or a GPU.

The [provenance manifest](assets/PROVENANCE.json) links each profile to
the reviewed module, procedure VAs and RVAs, tool settings, archived evidence
hashes, generator and optional calibration run. The runner checks bundled
profiles and records the manifest digest in each new report. Keep experimental
copies under `tests/ephyra/out/` so they do not inherit that attribution.

| Target | Evidence and question |
|---|---|
| [query](assets/cop-day.json) | CoP Day capture and R2 retry loop. Does a grouped publication add a second request while the result is pending? |
| [stream](assets/cop-stream.json) | Static R2 lock rules. Do delayed retirements force chunk seals or new backings at a wrap? |
| [pass](assets/cop-pass.json) | Static R2 attachment and clear branches. Does a chunk cut force a pass restart or prevent depth/stencil discard? |

```sh
mkdir -p tests/ephyra/out
work=$(mktemp -d tests/ephyra/out/workload-XXXXXXXX)
(
set -e
for target in query stream pass; do
  name=$target
  if [ "$target" = query ]; then name=day; fi
  bash scripts/run_python.sh scripts/run_suites/hunt_temporal.py \
    --target "$target" --seed 12345 --cases 1024 \
    --workload-profile "agents/skills/workload-hunt/assets/cop-$name.json" \
    --out "$work/$target"
  bash scripts/run_python.sh scripts/run_suites/hunt_temporal.py \
    --replay "$work/$target/report.json"
done
)
```

Inspect each projected input and its perturbation together. Compare
`counts.off` with `counts.grouped` for queries. For streams compare
`counts.eager` with `counts.scheduled` at equal lock and draw work. For
passes the eager lane keeps one chunk. Report the winning case's
source and parent chain separately. A feedback mutation or reduced witness
can leave the app's path. The [schedule guide](../../../tests/ephyra/README.md#workload-profiles)
explains sampling and the model's limits.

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
  using the [schedule grammar](../../../tests/ephyra/README.md#workload-profiles).
  Recheck both procedures and the native controls before binding another build.

## Check or refresh evidence

Run the portable check before promoting a profile. It needs only Git and the
project Python. The second command additionally requires the original private
DLL, five complete REA records under `experiments/output/rea/` and the probe
and diagnostic JSON under `experiments/output/<run>/`.

```sh
bash scripts/run_python.sh scripts/run_suites/workload_provenance.py --check-index
bash scripts/run_python.sh scripts/run_suites/workload_provenance.py --verify-local
```

The archive hashes identify a specific analysis. A different checkpoint,
export path or provider build can change them. Review the module digest,
VA, receiver, flags and branch behavior again before updating evidence IDs.
Check the query histogram against its recorded issue window. Never infer
renderer identity from the probe alone. Keep all provider JSON, snapshots,
disassembly, Ghidra projects and captures in ignored storage.

After reviewing changed inputs, use `--candidate` to print allowlisted
metadata into a new file under `tests/ephyra/out/`. Inspect the diff against
the manifest, update only the intended records and rerun both checks.
The two static templates need manual review. The local check regenerates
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
bash scripts/run_python.sh scripts/run_suites/query_profile.py \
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

Follow [graduation](../../../tests/ephyra/README.md#graduate-discoveries) for
reproducible failures. Validate performance candidates with a focused
benchmark and a qualified app run before claiming a timing or FPS change.
