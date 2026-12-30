---
type: "Spec"
title: "Triggered Capture, Control Plane, xctrace Sidecar, and Built-in MCP"
description: "Declarative runtime capture triggers, engine AF_UNIX control socket, external xctrace windowed/attach sidecar, CLI, and built-in MCP analysis server."
tags: [specs, tracing, triggers, sidecar, mcp]
---

# Triggered Capture, Control Plane, xctrace Sidecar, and Built-in MCP

## Overview

This specification defines conditional, event-driven, and externally controlled
capture layered on top of dxmt9's existing engine-integrated Perfetto session
controller, flight recorder, `os_signpost` markers, and external `xcrun xctrace`
workflows. It satisfies `R-HARN-TRACE-20.1`–`20.9` and declares planned formal
proof obligations `F-TRACE-2.1`–`2.2`.

Companions:
- [requirements](../requirements.md) — normative contracts (`R-HARN-TRACE-20.1`–`20.9`, `F-TRACE-2.1`–`2.2`).
- [parent tracing spec](../spec.md) — collection lifecycle, clocks, bundle provenance, and Perfetto ownership.
- [collection spec](../collection/spec.md) and [clocks spec](../clocks/spec.md) — bounded producers, async drain, and clock qualification.
- [configuration requirements](../../configuration/requirements.md) — `dxmt9.conf` and `DXMT9_*` cold-snapshot precedence (`R-CFG-1.2`–`1.3`).
- [decision log](../log.md) — accepted layering and v1 exclusion ADRs.
- [gap tracker](../gap.md) — active implementation and qualification status.

## Context & Boundaries

The design splits observation, transport, external collector supervision, and
agent-facing analysis across strict process and binary boundaries. The unix
provider exposes only a minimal, opt-in local control socket (`AF_UNIX` NDJSON).
All `xcrun xctrace` orchestration, developer CLI interaction, and MCP serving
execute out of process under `scripts/tracing/` via `scripts/run_python.sh` in
the repository's uv-locked Python environment.

| Component | Location / Binary | Owned Responsibility | Explicitly Excluded |
|---|---|---|---|
| PE frontend | `d3d9.dll`, `winemetal_dxmt9.dll` | Existing D3D9 COM semantics and bounded PE trace batch emission (`R-HARN-TRACE-4.3`). | Sockets, Perfetto SDK, `xctrace`, MCP, hotkey hooks. |
| Unix provider | `winemetal_dxmt9.so` (`src/dxmt9/tracing/`, `src/dxmt9/perf/`, `src/dxmt9/present/hud/`) | Cold trigger table, Present/CB predicate evaluation, `Perfetto` wake, `flight::dump`, `os_signpost`, opt-in `AF_UNIX` NDJSON server (`dxmt9.trace.control.v1`), read-only HUD status label. | `fork/exec` of `xcrun xctrace`, HTTP/MCP server, Python runtime, interactive HUD UI, `CGEventTap`. |
| Catalogue runner | `scripts/run_apps/run_experiment.py`, `scripts/run_apps/tracing_harness.py` | Freeze trigger/sidecar configuration before launch, expose dry-run plan, supervise sidecar lifecycle, separate workload/trigger/collector outcomes, bind digests in `observations.sqlite`. | Hot-path engine mutation or baseline FPS rewriting. |
| External sidecar | `scripts/tracing/tracing_sidecar.py` (generalizing `scripts/perf/run_3dmark05_system_trace_sidecar.sh`) | Preflight Xcode/templates/disk (`>= 4096 MiB`), listen to `AF_UNIX` events, manage `xctrace` in `attach-on-trigger` or `window-pretrigger` (`--window` + `SIGINT`), emit `dxmt9.sidecar.receipt.v1`. | Modifying target binaries, killing unowned processes, treating interrupted trims as complete. |
| Thin CLI | `scripts/tracing/trace_ctl.py` | Local developer client over `dxmt9.trace.control.v1` (`discover`, `status`, `arm`, `disarm`, `fire`, `stop`, `watch`, `sidecar`). | Direct engine memory inspection or alternate socket protocols. |
| Built-in MCP server | `scripts/tracing/trace_mcp_server.py` | Local `stdio` JSON-RPC 2.0 MCP server combining live socket control, `run_experiment.py` dry-run/triggered launch, and read-only analysis of sealed artifacts (`observations.sqlite`, `.pftrace`, `xctrace`, `.flight`). | Network listener by default, mutating sealed evidence, bypassing pinned Trace Processor. |
| External OS tools | Apple `xcrun xctrace`, QuartzCore `_CADeveloperHUDProperties` | Native Instruments recording/trim/export; WindowServer-composited read-only HUD metric display. | Unqualified guest-PC attribution, pointer hit-testing callbacks in HUD. |

```mermaid
flowchart LR
    subgraph Wine["Wine Target Process (winemetal_dxmt9.so)"]
        Eval["Present / CB Trigger Eval (POD, lock-free)"]
        Sess["Perfetto Session & Flight Recorder & os_signpost"]
        Hud["HudOverlay (read-only com.dxmt9.trace)"]
        Ctrl["Cold Control Thread (poll, 0600 AF_UNIX)"]
        Eval --> Sess
        Eval --> Hud
        Eval -->|"bounded queue"| Ctrl
        Ctrl -->|"arm / fire / stop"| Eval
    end

    Sock["AF_UNIX NDJSON Socket (dxmt9.trace.control.v1)"]
    Ctrl <--> Sock

    subgraph Host["Host Python Tools (scripts/run_python.sh)"]
        Runner["run_experiment.py / tracing_harness.py"]
        Sidecar["tracing_sidecar.py"]
        Cli["trace_ctl.py"]
        Mcp["trace_mcp_server.py (stdio JSON-RPC 2.0)"]
    end

    Sock <--> Sidecar
    Sock <--> Cli
    Sock <--> Mcp
    Runner -->|"supervise"| Sidecar
    Runner -->|"spawn with frozen config"| Wine
    Mcp -->|"dry-run / bounded run"| Runner

    Xctrace["xcrun xctrace record (--attach / --all-processes / --window)"]
    Sidecar -->|"spawn + SIGINT trim"| Xctrace

    Store["Sealed Artifacts (observations.sqlite, .pftrace, .trace, .flight)"]
    Runner -->|"seal"| Store
    Xctrace -->|".trace + TOC/export"| Store
    Mcp -->|"read-only + pinned Trace Processor"| Store
```

## Constraints & Solution Strategy

1. **Zero-overhead disabled path (`R-HARN-TRACE-4.1`)**: When no trigger rules are armed and the control socket is disabled, measured paths perform at most one relaxed atomic bool check with no clock reads, allocations, formatting, or socket calls.
2. **Present-boundary evaluation**: Trigger predicates MUST NOT evaluate inside per-draw or per-state encoding loops. GPU execution duration peaks update via relaxed atomics on completion (`MetalDirectBackendOps::onCbCompleted`), and rule evaluation runs once per Present boundary or hitch classification callback.
3. **Bounded static storage**: Rule storage (max `8` rules), recent fire records, and control-thread outbound queues use fixed preallocated capacities after arming. Overflow increments explicit drop counters rather than blocking producers or allocating on measured threads.
4. **Pre-trigger vs post-trigger timing**: `MTL4CommitFeedback` (`GPUEndTime - GPUStartTime`) and `CAMetalDrawable.presentedTime` arrive *after* GPU execution completes. The capture mode MUST match the question:

| Timing Question | Recommended Mode | Captures Triggering Frame? | Overhead & Qualification Note |
|---|---|---|---|
| Sustained red GPU regime (`consecutive_frames >= N`), frame/elapsed milestone, metric threshold | `perfetto_start` (forward `Armed -> Collecting`) or `xctrace` `attach-on-trigger` | No (captures subsequent `duration_ms` window) | Minimal idle overhead while `Armed`; `xctrace` attach latency is excluded from pre-attach coverage. |
| Single-frame GPU spike or sudden `AsyncPresentHitchCause` | `flight_dump` (trailing 2048 lock-free events) and/or `xctrace` `window-pretrigger` (`--window <W>` + `post_trigger_ms` + `SIGINT`) | Yes (retains trailing window before trigger and optional post-trigger tail) | `window-pretrigger` keeps `xctrace` active before firing; MUST set `pretrigger_recorder_active = true` and MUST NOT qualify as baseline FPS. |
| Optional future single-frame engine timeline | Perfetto `ring-pretrigger` (continuous overwrite ring) | Yes (engine events in ring prior to freeze) | Deferred extension; MUST record ring overwrite counts and treat truncated spans as partial. |

5. **Explicit v1 exclusions**:
   - **Interactive HUD record buttons**: Excluded. `HudOverlay` (`src/dxmt9/present/hud/dxmt9_hud.mm`) writes read-only metrics into QuartzCore's private `_CADeveloperHUDProperties` SPI, which exposes no hit-testing or click callbacks. A custom Metal/ImGui overlay would interfere with TBDR pass lowering, `framebufferOnly`, frame pacing, and Wine input routing. `HudOverlay` MAY instead render one read-only status label (`com.dxmt9.trace`).
   - **In-process keyboard hotkeys (`dxmt9.conf` keybindings)**: Excluded from v1. Installing `CGEventTap` triggers macOS Accessibility permission prompts, and routing Win32/macOS keys couples `winemac.so` and the PE bridge for an uncommon manual workflow. Users who want a global shortcut MAY bind macOS Shortcuts or Hammerspoon to `trace_ctl.py fire`.

## Building Blocks

### Trigger Engine & Evaluation Points

All trigger configuration and fire records inside `src/dxmt9/tracing/` MUST be
pointer-free POD types with fixed capacities:

- **Maximum active rules**: `8` (`kMaxTriggerRules`).
- **`TriggerKind`**:
  - `manual` — fired explicitly via `fire_now` on the control socket.
  - `elapsed_ms` — monotonic elapsed milliseconds since device/session arming reaches `threshold`.
  - `frame_ordinal` — encoded Present ordinal reaches `threshold`.
  - `gpu_time_ms` — CB GPU execution duration exceeds `threshold` (either absolute milliseconds or a ratio of the active display frame budget `1000.0 / refreshHz`, matching the red GPU-time region without reading QuartzCore HUD pixels).
  - `present_hitch` — `AsyncPresentHitchCause` (`src/dxmt9/present/policy/dxmt9_present_pacer.hpp`) matches the configured cause mask (`GpuBound`, `PsoCompile`, `CpuStarved`, `CompositorMiss`, `DrawableNil`, or any non-`None` hitch).
  - `metric_threshold` — selected `CounterSnapshot` field (`src/dxmt9/perf/dxmt9_perf_counters.hpp`), `pipelineBuilds`, or `asyncPresentHitches` exceeds `threshold` in either `delta` (per Present window) or `cumulative` mode.
- **`TriggerRule` (POD)**:
  - `rule_id` (`uint32_t`)
  - `kind` (`TriggerKind`)
  - `metric_field` (`uint16_t`, enum ID when `kind == metric_threshold`)
  - `comparison_mode` (`uint8_t`: `gt`, `ge`, `delta_gt`, `delta_ge`, `refresh_budget_ratio_gt`)
  - `threshold` (`uint64_t`: integer count, ordinal, milliseconds, nanoseconds, or fixed-point ratio)
  - `consecutive_frames` (`uint32_t`, default `1`; hysteresis count)
  - `duration_ms` (`uint32_t`; forward capture window for `perfetto_start` or `attach-on-trigger`)
  - `post_trigger_ms` (`uint32_t`; post-fire tail delay for `window-pretrigger` before `SIGINT`)
  - `cooldown_ms` (`uint32_t`; minimum gap before the same rule can re-fire)
  - `max_fires` (`uint32_t`, default `1`; bounded one-shot or multi-fire budget)
  - `actions` (`uint32_t` bitmask: `perfetto_start`, `flight_dump`, `os_signpost`, `control_event`)
- **`TriggerFireRecord` (POD)**:
  - `fire_seq` (`uint64_t`, monotonic per process incarnation)
  - `rule_id` (`uint32_t`)
  - `kind` (`TriggerKind`)
  - `hitch_cause` (`uint8_t`)
  - `host_monotonic_ns` (`uint64_t`)
  - `frame_ordinal` (`uint64_t`)
  - `observed_value` (`uint64_t`)
  - `threshold_value` (`uint64_t`)
  - `process_id` (`uint32_t`)

#### Engine Evaluation & Action Sites

| Site (`path` + symbol) | Role |
|---|---|
| `src/dxmt9/metal/encoder/dxmt9_direct_metal_encoder.mm` (`MetalDirectBackendOps::onCbCompleted`) | Updates relaxed atomic per-interval CB GPU execution peak nanoseconds without locking or allocating. |
| `src/dxmt9/present/async/dxmt9_async_presenter.mm` (`classifyAsyncPresentHitch`) | Reports classified `AsyncPresentHitchCause` to the trigger engine when triggers are armed. |
| `src/dxmt9/present/wsi/dxmt9_presenter.mm` + Present completion path | Evaluates armed `TriggerRule` predicates once per Present boundary against frame ordinal, elapsed time, CB GPU peak, and `CounterSnapshot` deltas. |
| `src/dxmt9/present/hud/dxmt9_hud.mm` (`HudOverlay::tickPresent`) | Reads an atomic trigger/capture status snapshot on the existing 300 ms refresh cadence to render optional read-only metric `com.dxmt9.trace` (`ARMED`, `REC 2.1/5.0s`, `XCTRACE REC`, `SAVED #1`, `ERR`). |
| `src/dxmt9/tracing/dxmt9_trace.cpp` (`prepare_and_start`) & `src/dxmt9/tracing/dxmt9_trace_internal.hpp` (`Session::condition`) | `perfetto_start` wakes an `Armed` session controller waiting on `Session::condition`. Multi-fire runs write `<stem>.fire-NNN.{pftrace,receipt.json}` and MUST pass `mayRearmDiagnostic` (`src/dxmt9/tracing/session_state.hpp`) and reject rearm if `SessionQuarantine` (`src/dxmt9/tracing/perfetto_export.cpp`) holds a timed-out SDK session. |
| `src/dxmt9/perf/dxmt9_flight_recorder.hpp` (`dxmt9::flight::dump`) | `flight_dump` triggers an async-safe throttled dump of the trailing 2048-event ring buffer. |
| `os_signpost` (subsystem `com.dxmt9.tracing`, category `trigger`) | `os_signpost` emits a timestamped trigger event/interval visible inside active Instruments / `xctrace` recordings. |

`control_event` pushes a `TriggerFireRecord` into a bounded lock-free ring
consumed by the cold control thread. When the ring is full, the event is dropped
and `control_event_drops` increments; the producer MUST NOT wait or allocate.

### Engine Control Plane (`dxmt9.trace.control.v1`)

The control socket is disabled by default. When opted in via
`DXMT9_TRACE_CONTROL_SOCKET=<path>` or `DXMT9_TRACE_CONTROL=1` (creating a
`0600` socket inside a private per-user runtime directory), the unix tracing
module spawns one dedicated cold thread running non-blocking `poll(2)`:

- **Protocol**: newline-delimited JSON (`NDJSON`), schema tag `dxmt9.trace.control.v1`.
- **Resource bounds**: maximum `4` concurrent clients; maximum `16 KiB` per inbound NDJSON line; bounded per-client outbound buffer. Slow, unresponsive, or oversized clients MUST be disconnected without blocking engine threads or other clients.
- **Security**: socket file permissions `0600` inside a `0700` runtime directory; reject symlink paths at bind time; no TCP/IP or network listener.
- **Identity binding**: `hello` returns `pid`, `process_start_id`, executable basename, staged ABI hash, active device generation, `socket_path`, and `perfetto_compiled` capability so callers verify target incarnation before sending commands.

| Direction | Message `type` | Purpose / Key Fields |
|---|---|---|
| Request/Response | `hello` | Handshake; returns schema version, process incarnation, ABI hash, capabilities, and active `run_id` / `attempt_id` if set. |
| Request/Response | `status` | Snapshot of trigger engine state, armed rules, `fire_count`, `control_event_drops`, Perfetto `TraceState` + generation, HUD/external state, latest `TriggerFireRecord`, and recent artifact paths. |
| Request/Response | `arm_triggers` | Validate and install up to `8` `TriggerRule` entries atomically when safe; rejects malformed fields or out-of-range capacities. |
| Request/Response | `disarm_triggers` | Disarm all rules without interrupting an already-finalizing capture. |
| Request/Response | `fire_now` | Emit a `manual` trigger with optional `reason`, `duration_ms`, `post_trigger_ms`, and `actions`. |
| Request/Response | `stop_capture` | Request graceful stop/finalize of the active Perfetto session (bounded by configured deadline). |
| Request/Response | `dump_flight` | Invoke `dxmt9::flight::dump` immediately with caller-provided label and return target path. |
| Request/Response | `set_external_state` | Report external sidecar state (`idle`, `armed_window`, `recording`, `saving`, `saved`, `error`) so `HudOverlay` can display `com.dxmt9.trace` status accurately. |
| Event (push) | `trigger_fired` | Pushed on rule fire with full `TriggerFireRecord`, rule metadata, `duration_ms`, and `post_trigger_ms`. |
| Event (push) | `capture_state_changed` | Pushed on Perfetto state transitions (`Armed`, `Collecting`, `Closing`, `Sealed`, `Failed`) and generation changes. |
| Event (push) | `hitch_observed` | Optional throttled notification when `AsyncPresentHitchCause != None` (diagnostic visibility even if no rule fired). |
| Event (push) | `process_exiting` | Best-effort event emitted during clean teardown so connected sidecars exit or flush cleanly. |

### External xctrace Sidecar & `run_experiment.py` Integration

`scripts/tracing/tracing_sidecar.py` generalizes the existing
`scripts/perf/run_3dmark05_system_trace_sidecar.sh` pattern into a reusable
sidecar operable both standalone and under `scripts/run_apps/run_experiment.py`
+ `scripts/run_apps/tracing_harness.py`. All `xctrace` collection constraints
from [xctrace rules](../../../agents/rules/trace_xctrace.rules.md) apply:

- **Preflight**: Verify full Xcode `xcrun xctrace version`, requested template/instrument availability, macOS session-unlock guard when required by the workload, unique non-existing output path, and free disk space (`>= 4096 MiB` default; lower values only via explicit override marking partial-run risk).
- **Target-mode selection**: Templates requiring system-wide capture (for example, `Metal System Trace`) MUST use `--all-processes` and filter the target PID during export. Per-process templates (`Time Profiler`, `System Trace`) MUST use `--attach <pid>` bound to the verified Wine child incarnation reported by `hello`.
- **Mode 1 — `attach-on-trigger`**:
  1. Connect to `AF_UNIX` control socket and remain idle while watching `trigger_fired`.
  2. On fire, re-check free disk space and target PID/incarnation, then launch `xcrun xctrace record --template <T> (--attach <pid> | --all-processes) --time-limit <duration_ms>ms --no-prompt --output <out.trace>`.
  3. Update engine HUD via `set_external_state("recording")`, await normal save completion within `save_timeout_sec`, then update `set_external_state("saved")` or `"error"`.
- **Mode 2 — `window-pretrigger`**:
  1. Pre-launch `xcrun xctrace record --template <T> --window <W> (--attach <pid> | --all-processes) --notify-tracing-started <darwin_notification> --no-prompt --output <out.trace>` (rolling end-time window).
  2. Wait for the `--notify-tracing-started` readiness signal before notifying the engine via `set_external_state("armed_window")`.
  3. On `trigger_fired`, wait bounded `post_trigger_ms` (validated `< W` so the triggering instant stays inside the retained tail), update `set_external_state("saving")`, then send **`SIGINT`** (never `SIGKILL` or `SIGTERM`) so `xctrace` performs its normal trim and save.
  4. Wait up to `save_timeout_sec`. If `xctrace` fails to exit cleanly or trim is interrupted, record `status = "incomplete"` / `reason = "interrupted-trim"` and disqualify the trace.
  5. If the target exits before any trigger fires, stop `xctrace` cleanly and record `trigger_outcome = "not_fired"` (retaining or discarding the unrequested buffer per policy; never sealing it as a fired capture).
- **Overhead disclosure**: `window-pretrigger` keeps an active `xctrace` collector running before the trigger fires. `dxmt9.sidecar.receipt.v1` MUST record `pretrigger_recorder_active = true`, and runs using this mode MUST NOT qualify as unperturbed baseline FPS (`R-HARN-TRACE-8.1`–`8.2`).
- **`run_experiment.py` supervision**:
  - Freeze trigger rules, sidecar mode, template, window, `post_trigger_ms`, `save_timeout_sec`, disk guard, and `require_fire` inside the attempt request before launch.
  - Expose the full resolved plan under `--trace-dry-run` without launching Wine or `xctrace`.
  - Keep `workload_status`, `trigger_outcome` (`fired` | `not_fired` | `failed`), and `collector_status` (`complete` | `incomplete` | `skipped` | `failed`) strictly separate (`R-HARN-TRACE-1.3`).
  - Write immutable `dxmt9.sidecar.receipt.v1` (tool/template versions, target PID/incarnation, trigger record, `xctrace` stderr path, exit signal/code, `pretrigger_recorder_active`, output `.trace` SHA-256, and TOC/summary export status).
  - Bind the receipt and exported summary tables into `observations.sqlite` and the parent attempt manifest (`R-HARN-TRACE-12.5`).

### Thin CLI & Built-in Repository MCP Server

Both tools live in `scripts/tracing/`, run via `scripts/run_python.sh`, and share
the same `AF_UNIX` client library and sealed-artifact readers:

#### Thin CLI (`scripts/tracing/trace_ctl.py`)

| Subcommand | Action |
|---|---|
| `discover` | Scan private runtime socket dir, run `hello`, print active Wine/dxmt9 targets and capabilities. |
| `status` | Fetch and print `status` JSON (or formatted summary) for a selected socket/PID. |
| `arm` | Install trigger rules from flags or JSON spec via `arm_triggers`. |
| `disarm` | Clear armed trigger rules via `disarm_triggers`. |
| `fire` | Send `fire_now` with optional `--reason`, `--duration-ms`, `--post-trigger-ms`, and `--actions`. |
| `stop` | Send `stop_capture` for the active Perfetto session. |
| `watch` | Stream `trigger_fired`, `capture_state_changed`, `hitch_observed`, and `process_exiting` events. |
| `sidecar` | Launch `tracing_sidecar.py` against an already-running process socket in `attach-on-trigger` or `window-pretrigger` mode. |

#### Built-in MCP Server (`scripts/tracing/trace_mcp_server.py`)

The repository ships a local `stdio` JSON-RPC 2.0 MCP server (no network
listener by default) so AI agents can control live runs, launch bounded
triggered experiments, and query sealed evidence even after the target Wine
process has exited:

| Category | Tool Name | Behavior & Key Constraints |
|---|---|---|
| Live control | `trace_list_sessions` | Discover active `AF_UNIX` sessions and return `hello` identity metadata. |
| Live control | `trace_status` | Query live trigger/capture/external state snapshot. |
| Live control | `trace_arm_triggers` | Validate and install trigger rules on an opted-in live session. |
| Live control | `trace_disarm_triggers` | Clear armed trigger rules. |
| Live control | `trace_fire_now` | Trigger immediate capture/dump with bounded duration/actions. |
| Live control | `trace_stop_capture` | Request bounded graceful stop of the active Perfetto session. |
| Supervised execution | `trace_plan_run` | Execute `run_experiment.py --trace-dry-run` with trigger/sidecar args and return the frozen plan without launching Wine. |
| Supervised execution | `trace_run_triggered` | Launch a bounded, timeout-enforced triggered attempt via `run_experiment.py` (never bypassing disk/session/runtime preflight). |
| Offline read-only | `trace_list_artifacts` | List sealed attempts and artifact types under allowed roots (`experiments/output/`, `traces/`). |
| Offline read-only | `trace_query_observations` | Run read-only SQLite (`mode=ro`) queries against `observations.sqlite` with row and timeout caps. |
| Offline read-only | `trace_query_pftrace` | Query `.pftrace` via the pinned Trace Processor (`scripts/tracing/tracing_toolchain.lock.json`) with read-only SQL and bounded rows. |
| Offline read-only | `trace_inspect_xctrace` | Inspect exported TOC and supported summary tables from sealed `.trace` artifacts without inventing schemas. |
| Offline read-only | `trace_read_flight` | Parse and return bounded chronological records from `.flight` dumps. |

Read-only MCP resources:
- `dxmt9://sessions` — discovered active control sockets and `hello` snapshots.
- `dxmt9://attempts/{run_id}/manifest` — sealed attempt manifest JSON (read-only).
- `dxmt9://attempts/{run_id}/receipt` — sealed Perfetto and sidecar receipts JSON (read-only).

Security and qualification invariants for the MCP server:
- **Path containment**: Offline file access MUST resolve symlinks and reject paths outside configured repository roots (`experiments/output/`, `traces/`).
- **Read-only stores**: SQLite databases MUST be opened read-only (`file:...?mode=ro&immutable=1` where sealed) with explicit row and wall-time query caps.
- **No silent downgrade**: `.pftrace` queries MUST invoke the pinned Trace Processor binary verified against `scripts/tracing/tracing_toolchain.lock.json` (`R-HARN-TRACE-5.2`).
- **Mandatory provenance envelope**: Every MCP analysis or capture response MUST carry `qualification`, `loss`, `clock_domain`, `pretrigger_recorder_active` (when applicable), and `artifact_digests` so agents cannot treat partial, unqualified, or uncalibrated data as complete attribution.

### Configuration Surface

All runtime trigger settings are cold-parsed once at initialization following
`R-CFG-1.2`–`1.3` precedence (individual env > `DXMT9_CONFIG` > `dxmt9.conf` >
defaults). No keyboard-hotkey keys are included in v1.

| Surface | Key / Flag | Purpose | Default |
|---|---|---|---|
| Env / `dxmt9.conf` | `DXMT9_TRACE_CONTROL` | Enable opt-in `AF_UNIX` NDJSON control socket in private runtime dir (`1`/`0`). | `0` |
| Env / `dxmt9.conf` | `DXMT9_TRACE_CONTROL_SOCKET` | Explicit `AF_UNIX` socket path (implies control enabled; rejects symlinks). | unset |
| Env / `dxmt9.conf` | `DXMT9_TRACE_TRIGGER` | Semicolon-separated declarative trigger rules (e.g., `gpu_ms>16.7:frames=3:duration=5000`). | unset |
| `dxmt9.trace.request.v1` | `triggers`, `control_socket`, `pretrigger_mode` | Frozen trigger rules, socket identity, and optional `none` / `flight` / `ring-pretrigger` mode. | omitted (legacy timer mode) |
| `run_experiment.py` | `--trace-trigger`, `--trace-sidecar`, `--trace-sidecar-window`, `--trace-sidecar-post-ms`, `--trace-require-fire` | Configure triggered Perfetto and external `xctrace` sidecar (`off` / `attach-on-trigger` / `window-pretrigger`), window length, post-trigger tail, and whether non-firing fails the tracing gate. | sidecar `off`, `require_fire=false` |

## Runtime Behavior

### Windowed Pre-Trigger Capture Flow

```mermaid
sequenceDiagram
    participant Runner as run_experiment.py
    participant Sidecar as tracing_sidecar.py
    participant Xctrace as xcrun xctrace
    participant Engine as winemetal_dxmt9.so
    participant Hud as HudOverlay
    participant Store as observations.sqlite
    participant Mcp as trace_mcp_server.py

    Runner->>Runner: Freeze trigger/sidecar config & preflight disk (>=4 GiB)
    Runner->>Engine: Launch Wine with DXMT9_TRACE_CONTROL_SOCKET & request
    Runner->>Sidecar: Start sidecar (mode=window-pretrigger, window=W)
    Sidecar->>Engine: AF_UNIX hello (verify pid & incarnation)
    Sidecar->>Xctrace: xctrace record --window W --notify-tracing-started
    Xctrace-->>Sidecar: Tracing started notification
    Sidecar->>Engine: set_external_state("armed_window")
    Engine->>Hud: Show com.dxmt9.trace = "ARMED (WIN)"
    Note over Engine: CB GPU spike crosses threshold for N consecutive frames
    Engine->>Engine: Wake Perfetto Armed session & emit os_signpost
    Engine-->>Sidecar: Event trigger_fired (TriggerFireRecord)
    Sidecar->>Sidecar: Wait post_trigger_ms (< W)
    Sidecar->>Engine: set_external_state("saving")
    Sidecar->>Xctrace: Send SIGINT (graceful trim & save)
    Xctrace-->>Sidecar: Exit 0, sealed .trace
    Sidecar->>Engine: set_external_state("saved")
    Engine->>Hud: Show com.dxmt9.trace = "SAVED #1"
    Sidecar->>Runner: Emit dxmt9.sidecar.receipt.v1
    Runner->>Store: Seal receipts, exports & SHA-256 digests
    Mcp->>Store: Read-only agent query (with qualification envelope)
```

### Trigger & Sidecar Lifecycle State Machine

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Armed: preflight ok (+ notify-tracing-started for window mode)
    Idle --> Failed: preflight / bind / template error
    Armed --> Recording: trigger_fired (attach-on-trigger)
    Armed --> PostDelay: trigger_fired (window-pretrigger)
    Armed --> NotFired: process_exiting before trigger
    Recording --> Saving: time-limit reached or stop
    PostDelay --> Saving: post_trigger_ms elapsed (send SIGINT)
    PostDelay --> Saving: process_exiting (send SIGINT)
    Saving --> Exporting: xctrace exit 0 (trim complete)
    Saving --> IncompleteTrim: save_timeout_sec exceeded / killed / error
    Exporting --> Sealed: receipt & TOC/summary written
    Exporting --> IncompleteTrim: required export failed
    NotFired --> [*]
    IncompleteTrim --> [*]
    Sealed --> [*]
    Failed --> [*]
```

### Failure & Fail-Closed Behavior

| Failure Condition | Required Behavior |
|---|---|
| Control socket bind fails (path exists, symlink, permission error) | Log `Warn`, keep rendering and existing timer-based tracing intact, report `control_socket_failed` in status/receipt. |
| Slow, malformed, or oversized (`> 16 KiB`) socket client | Disconnect that client only; increment drop/error counter; never block Present, encode, or completion threads. |
| Perfetto `SessionQuarantine` occupied or previous drain active | Reject `perfetto_start` rearm cleanly (`mayRearmDiagnostic` false); emit `capture_state_changed` failure while permitting `flight_dump` / `os_signpost` / `control_event`. |
| Free disk `< 4096 MiB` or missing full Xcode / denied TCC permission | Sidecar fails preflight (or trigger-time re-check) before recording; retain stderr and capability error; never emit empty success trace. |
| `xctrace` trim hangs past `save_timeout_sec` or exits nonzero | Escalate teardown only for the owned recorder PID, mark `dxmt9.sidecar.receipt.v1` `status = "incomplete"`, `reason = "interrupted-trim"`, and fail the tracing gate independently of workload status. |
| Trigger never fires before process exit | Mark `trigger_outcome = "not_fired"`. Exit nonzero only when `--trace-require-fire` is set; keep workload outcome separate (`R-HARN-TRACE-1.3`). |
| MCP query targets path outside allowed roots or unqualified attempt | Reject out-of-root paths fail-closed; return explicit `qualification`, `loss`, and `reason` metadata for partial/failed attempts without fabricating empty success metrics. |

## Trade-offs / Pros & Cons

#### Approach: Engine `AF_UNIX` NDJSON control socket + repo-built-in `stdio` MCP server

- **Pros:** Keeps `winemetal_dxmt9.so` free of HTTP/MCP/Python dependencies and network listeners; allows one shared client protocol for sidecar, CLI, and MCP; lets agents analyze sealed artifacts after Wine exits.
- **Cons:** Adds one cold `poll(2)` thread and small NDJSON parser inside the unix tracing module; requires separate Python server invocation under `scripts/run_python.sh`.
- **Considered alternatives:** In-process HTTP/MCP server inside `winemetal_dxmt9.so` (rejected because it expands attack surface inside Wine, links extra dependencies, and dies when the target process exits); file-polling control channel (rejected due to latency and race-prone cleanup).
- **Why this won:** Minimizes engine perturbation and security surface while supporting both live control and post-exit agent analysis.

#### Approach: External `xctrace` sidecar with `--window` + `SIGINT` pre-trigger mode

- **Pros:** Preserves multithreaded Wine/ObjC/Metal isolation from `fork/exec`; reuses Xcode preflight, 4 GiB disk guard, and TOC export contracts; captures single-frame spikes retroactively via rolling `--window` plus `SIGINT` trim.
- **Cons:** Active `--window` collector adds measurable runtime overhead (must be marked non-baseline); requires Darwin notification readiness sync and clean `SIGINT` save wait.
- **Considered alternatives:** Spawning `xcrun xctrace` directly from `winemetal_dxmt9.so` (rejected due to FD/env inheritance, signal hazards, and corrupt traces on abrupt app exit); attach-on-trigger only (rejected as sole mode because post-completion GPU callbacks miss single-frame spikes).
- **Why this won:** It is the only way to satisfy `xctrace` lifecycle safety rules while still capturing the moments preceding a single-frame hitch.

#### Approach: Read-only HUD status label + CLI/MCP (no interactive HUD button or `dxmt9.conf` hotkeys in v1)

- **Pros:** Preserves Metal Performance HUD simplicity via `_CADeveloperHUDProperties` without adding render passes, input hooks, `CGEventTap` Accessibility prompts, or game keybind conflicts.
- **Cons:** Users wanting one-key manual recording must invoke `trace_ctl.py fire` or bind a host-level shortcut wrapper.
- **Considered alternatives:** Custom Metal/ImGui clickable overlay (rejected because it perturbs TBDR, `framebufferOnly`, frame pacing, and Wine input); in-process `CGEventTap` / Win32 hotkey hook configured in `dxmt9.conf` (rejected for v1 due to permission prompts, `winemac.so` coupling, and low expected user demand).
- **Why this won:** Matches real automated/agent-driven workflows while keeping the hot path and configuration surface clean.

## Verification

| Requirements | Verification Layer / Planned Target | Observable Assertion | Exclusions |
|---|---|---|---|
| `R-HARN-TRACE-20.1`, `20.2`, `20.3`, `F-TRACE-2.1` | Lean 4 predicate model (`Dxmt9Semantics.TracingHresultSemantics`) + generated table (`dxmt9_tracing_policy_tables.generated.hpp`) + native C++ spec (`dxmt9-tracing-trigger-spec`) | Zero-overhead disabled gate; exact evaluation of all `TriggerKind` values; hysteresis reset/saturation; cooldown and `max_fires` budget monotonicity; non-interference with Present return values. | `refresh_budget_ratio_gt` `__uint128` scaling, delta-metric state, OS clock jitter, and Metal driver callback latency remain in C++/runtime tests. |
| `R-HARN-TRACE-20.4`, `F-TRACE-2.2` | TLA+ model (`formal/tla/tracing/TracingTriggerSidecar.tla`) + 3 named negative controls + `dxmt9-tracing-trigger-spec` | No double-fire, no append-after-seal across multi-fire rearm, permanent `SessionQuarantine` rejection, `Armed -> NotFired` stop path, bounded dispatch queue/drops, and unique `<stem>.fire-NNN.*` outputs. | Disk I/O latency, socket I/O, and `xctrace` internal trim implementation. |
| `R-HARN-TRACE-20.5` | Native C++ loopback `AF_UNIX` protocol spec | `0600` socket creation, symlink refusal, `hello` incarnation binding, 4-client cap, `16 KiB` line cap, slow-client disconnect without blocking producers, malformed JSON rejection. | Cross-host networking (explicitly unsupported). |
| `R-HARN-TRACE-20.6`, `20.7` | Python deterministic fake-`xctrace` & runner tests (`tests/scripts/test_tracing_sidecar.py`) | Preflight disk/Xcode/permission failures, `attach-on-trigger` and `window-pretrigger` (`--notify-tracing-started` + `post_trigger_ms` + `SIGINT` exit 0), `incomplete`/`interrupted-trim` on timeout, `pretrigger_recorder_active` disclosure, separate `workload_status`/`trigger_outcome`/`collector_status`, `--trace-dry-run` output. | Actual Instruments kernel/AGX counter accuracy requires macOS hardware run. |
| `R-HARN-TRACE-20.8` | Python CLI & MCP protocol tests (`tests/scripts/test_trace_mcp_server.py`) | `stdio` JSON-RPC 2.0 round trips for live socket tools, `trace_plan_run`, read-only SQLite `mode=ro` query caps, path-traversal rejection, pinned Trace Processor verification, mandatory qualification/loss/clock/digest envelope. | Third-party MCP client UI rendering. |
| `R-HARN-TRACE-20.9` | Bounded macOS Wine integration run (Sikarugir runtime) | Real `gpu_time_ms` or `frame_ordinal` trigger fires Perfetto + `window-pretrigger` `xctrace` sidecar with `os_signpost` marker, HUD `com.dxmt9.trace` status transitions, sealed `observations.sqlite`, and MCP readback with zero unowned leftover processes. | Does not qualify observer overhead as negligible without matched 3-rep OFF/ON controls (`R-HARN-TRACE-8.1`–`8.2`). |
