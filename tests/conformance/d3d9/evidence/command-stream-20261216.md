---
type: evidence
title: "Public D3D9 command stream parity"
status: passing
updated: 2026-12-17
---

# Public D3D9 command stream parity

## Indexed overlay follow-up on 2026-12-17

Hadron 0.4.1 on ARM64 with the x86 FEX guest passed all nine grids with
counters and frame sampling on, then with both off. Both runs reported
zero mismatches, zero final references and ABI `0x7ac34a8330f528ff`.
The same public wide snapshot and three inline writes now produced two
direct binds and 8,192 bytes of local uploads. Returning to the original
address reused the immutable UMA file. Later materialization copied
4,080 bytes into the shadow, preserving the 16-byte patch. There were
zero flat hash bytes, one memo hit in three probes and zero GPU or
pipeline errors. The first Present precedes the constant grid, so its
per-Present row excludes that later work. Totals use the exit counters.

The logs and staged-build records are under
`experiments/output/indexed-followup-20261217/command-{0,1}.*`.
The x64 DLLs were built. This follow-up exercised the x86 guest only.

## Hadron 0.4.1 x86

The ARM64 host and x86 FEX guest passed all nine 16×16 readbacks with
performance counters enabled and disabled. Both runs reported
`COMMAND_STREAM:pass=1 refs=0` and ABI `0x7ac34a8330f528ff`. The new
`indexed-constants` grid sets VS c200 before the first programmable VS,
then performs a wide write and three address changes. Four scissored
draws produce red, green, red and blue bands. The second draw selects
the c64 pixel shader. The third restores the interpolated color pipeline.
The final draw reads VS c200 by relative address.

The instrumented run sent one 4,096-byte flat snapshot and three 16-byte
inline updates. It recorded one direct flat binding, 4,096 bytes copied
from a flat alias, 12,288 bytes uploaded to local slices, no flat hash
work and one pipeline memo hit in three probes. GPU command-buffer and
pipeline build error counts were zero. The local evidence is in
`experiments/output/mtld3d-p0-p4-20261216/command-final-{0,1}.log` with
matching staged-build records. The x64 fixture was built. The previous
eight-grid x64 observations below predate this added check.

## Sikarugir 11 historical matrix

The builtin Sikarugir 11.0 r1 Wine lane passed **48 of 48 checks** on
Apple Silicon with the five command stream paths, adaptive EVENT and
grouped OCCLUSION built in. The command mask and query overrides have
been removed. Eight configurations each ran the dxmt9-authored command
stream, occlusion and query executables. The 24 ABI handshakes reported
`0x7ac34a8330f528ff`. ESYNC and MSYNC were disabled. No game was launched.

Use the conformance runner with the architecture's
`d3d9_command_stream_{x86,x64}.exe`, `d3d9_occlusion_x64.exe` and
`d3d9_queries_x64.exe` auxiliary cases, `DXMT9_PERF_COUNTERS=1` and info
logging. The last two executable names are shared across build directories.
`DXMT9_TEST_QUERY_SUBMISSION` selects fixture coverage only.

| Configurations | Fixture setting | Additional observation |
|---|---|---|
| x86 and x64 | 1 | Serial submission, non-FLUSH polling, fallback and visibility |
| x86 locked, 16 records per chunk | 1 | Present filled the writer and rearmed the budget. No prefix check occurred. |
| x64 with `MTL_DEBUG_LAYER=1` | 1 | Wine logged Metal API Validation Enabled. |
| x86 and x64 | 2 | Both EVENT readers succeeded and another thread issued an adjacent occlusion BEGIN. |
| x86 and x64 | 3 | Grouping covered indexed and unindexed software vertex processing. |

Each lane returned `COMMAND_STREAM:pass=1 refs=0` after Reset and final
Release. All eight readback grids had zero mismatched pixels.

| Readback | Public observation |
|---|---|
| indexed | 1,025 ordered indexed triangle lists after Present cover the target in red. |
| constants | A StateBlock selects the shader reading c8 after a shader reading c64. Intervening writes remain visible in the correct columns. |
| slabs | Sub-256-byte dynamic vertex and index buffers retain the correct stripes across DISCARD and disjoint NOOVERWRITE. |
| up | Caller storage changes immediately after return. The live stream-0 tuple clears and the old index binding survives. |
| indexed-up | Nonzero minimum vertex, overwritten caller arrays and implicit stream and index clears produce the expected green target. |
| rebound | Applying the block recorded around the UP call preserves explicit rebindings and the indexed draw is red. |
| inline-pressure | 107 indexed snapshots of 4,096 vertices exceed the 8 MiB arena. The last blue snapshot survives caller overwrite. |
| wrapped | An additional draw after readback uses the green input. |

The two serial configurations each observed one early
publication, 1,023 repeated indexed draws, 1,536 bytes of bank writes,
1,024 filtered bank bytes, two adaptive buffers, 105 shared UP calls and five
inline UP calls. The 16-record case recorded 956 repeated draws. Consumer
timing and retirement can change these counts. Each configuration observed
adaptive EVENT expiry and resumption, grouped visibility of 256 and 0
samples, nested visibility of 256 inner and 768 outer samples, and 256
samples in the no-subsequent-draw case. All 24 final reports had zero GPU
command-buffer errors, failed pipeline builds on draw and skipped Presents.
The 970 pass endings comprised 865 final, 96 readback, eight query and one
clear. The reason totals balanced separately in every report.

The local evidence directory is `experiments/output/command-defaults-20261216-0640/`.
`checks/*-auditfull*.log` and the matching result, command and staged-build
JSON files identify the final run. `validate_final.py` compares the executable
and library hashes with the staged files and `staged.sha256`, checks the
reported results and writes `validated.json`. The earlier files without
`audit` used the initial integrated build.

## Native controls

The separate `dxmt9-command-stream-metal-oracle-spec` exercises failed and
stale mapping attempts, retry, a late GPU stamp on the old backing, failed
overflow allocation and a triangle fan with a nonzero index offset in a
packed slab. The [pass oracle](../../../../specs/backend/pass-lowering/spec.md#41-pass-and-fusion-diagnostics)
passed 18 Metal 4 scenes and the resolver with validation and counters on.
`diag-gpu.log` has 141 pass endings and 12 ready edges. The planner visited
11 leading pairs and accepted eight. Two failed vertex evidence and one
failed the write-after-read check. Longer chains account for ten fused
subpasses and ten elided stores. This validates the counters on known
inputs. Game coverage and performance remain open.

## Archived switch comparison

Before integration, the unset mask and `DXMT9_COMMAND_OPTIMIZATIONS=31`
both passed the eight readback grids on the two architectures. Only the
masked build path recorded repeated draws, adaptive allocations and shared UP
calls in that comparison. The archived local evidence directory is
`experiments/output/command-stream-20261215-2354/checks/`. The paired
`x86-31-fullfinal` and `x64-31-fullfinal` logs include the query controls.
`x86-default-basefinal` and `x64-default-basefinal` record default behavior.
The other controls are `x86-31-smalllocked` and `x64-31-debug`. The command
JSON files record executable and library hashes. The public fixtures cover
the builtin Wine lane and these fixed inputs. They cannot qualify other
drivers, allocation failures or all possible interleavings.
