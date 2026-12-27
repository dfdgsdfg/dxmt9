# Shared-Ring Flat Opcode Stream Prior Art

Reviewed: 2026-12-09.

> **Historical transport baseline.** The shared command ring, conditional
> wakeup, sealed producer slab adoption and separate data rings are now
> implemented. The [follow-up comparison](metal-direct-translation-opportunities.md)
> identifies which Chromium, ANGLE and virtual GPU techniques still apply.

This is an architectural and upstream-design study of cross-boundary shared-ring command transport (no local builds or benchmarks of the four external systems). Recommendations below document prior art and migration constraints for evolving dxmt9's PE↔unix transport beyond per-chunk `SegmentedTransportV1` copies toward a shared-memory ring buffer carrying a flat opcode stream, conditional doorbell elision, and pooled out-of-band bulk transfers.

---

## Cross-System Comparison Matrix

| System | Boundary Crossed | Packet / Wire Layout | Ring Sync & Doorbell Policy | Bulk Payload & Resource Handoff | TOCTOU / Validation Strategy | Reclamation / Fence Model | License & Primary Takeaway for dxmt9 |
|---|---|---|---|---|---|---|---|
| **VMware SVGA3D** | Guest D3D9 / Gallium (`vmwgfx`) ↔ Host hypervisor (`DevVGA-SVGA.cpp`) | 32-bit aligned `SVGA3dCmdHeader` (`id`, `size`) + flat payload (`SVGA_3D_CMD_DRAW_PRIMITIVES`, etc.) | Shared FIFO registers (`SVGA_FIFO_MIN`, `MAX`, `NEXT_CMD`, `STOP`, `RESERVED`); two-phase reserve/commit; host wake on transition | Out-of-band GMR (Guest Memory Regions) / MOBs referenced by ID/offset | Hypervisor header/length validation; historical `vmsvgaFIFOLoop` underflow/bounds CVEs show integer-math risks | `SVGA_FIFO_CAP_FENCE` monotonically advancing fence tokens | MIT headers / GPL-2.0 `vmwgfx` / GPL-3.0 VBox; closest D3D9 state/draw/resource token separation |
| **Mesa Venus** | VM Guest Vulkan (`vn_ring`, `vn_cs_encoder`) ↔ Host `virglrenderer` (`vkr_ring`) | Flat `venus-protocol` binary command stream encoded directly into ring bytes | Atomic `head`/`tail` + `VN_RING_STATUS_IDLE` / `VKR_RING_STATUS_IDLE`; consumer relax (`VN_RING_IDLE_TIMEOUT_NS`); conditional doorbell skip when awake | Pooled `shmem` allocations referenced by resource/ring commands | Decoder bounds-checks protocol stream and object IDs on host | Sequence/head completion gates `shmem` pool reuse | MIT (`mesa`, `virglrenderer`); near 1:1 structural match for shared ring + conditional wake + pooled shmem reuse |
| **Android gfxstream ASG** | VM Guest GLES/Vulkan (`GLEncoder` / `VkEncoder` via Cereal) ↔ Host `RenderThread` (`RingStream`) | Flat Cereal-serialized opcode packets written zero-copy into `asg_ring_storage` (`to_host`) | `asg_context` state machine (`ASG_HOST_STATE_NEED_NOTIFY` vs `ASG_HOST_STATE_CAN_CONSUME`); ping elided while host actively consumes | Separate `to_host_large_xfer` / `from_host_large_xfer` windows outside the hot ring | Host `RingStream` sequential consume + bounded read offsets | Ring consumed position + bidirectional `from_host` completion/return channel | Apache-2.0 / MIT; isolates oversized texture/buffer transfers from small hot command opcodes |
| **Chromium GPU Command Buffer** | Sandboxed Renderer (`CommandBufferHelper`) ↔ GPU process (`CommandParser`) | 32-bit `CommandHeader` (ID + word size) + flat POD args; `kNoop` / `kJump` control opcodes for padding & wrap | `CommandBufferSharedState` (`put_offset` / `get_offset`); IPC flush only on batch/ring pressure or sync points | Shared `TransferBuffer` segments referenced by `(shm_id, offset, size)` | Copy-once into GPU-local memory before validating; harden `kNoop`/`kJump` against loops and OOB jumps | `SyncToken` barriers & ring `get_offset` progress release transfer ranges | BSD-3-Clause; canonical reference for single-pass linear decode and TOCTOU copy-once defense |
| **dxmt9 (Current Baseline)** | Wine PE (`d3d9.dll`) ↔ Unix (`winemetal_dxmt9.so`) | Chunk blob or 3-segment `D9CCommandChunkSegmentedTransportV1` (`records`, `handles`, `payload`) | One `wine_unix_call` per chunk commit; `DirectEncodeQueue` wake + `D9CSharedQueueProgress` read-side page | Inline in chunk `payload` or `DirectManagedMutationTask` / `Low4GBBlockPool` staging | `prepareDirectWireChunk` / `commitDirectWireChunkSegmentedDeferredValidation` validates into `DirectWireSlabPool` | Waterline `completedSeqId` retires `DirectWireCompletionRecord` + slab slots | LGPL-2.1-or-later; ready for next step: eliminate per-chunk `wine_unix_call` & slab-copy hops |

---

## dxmt9 Current Baseline vs. Target Shared-Ring Architecture

dxmt9 already separates PE semantic recording from unix-side Metal encoding using pointer-free, little-endian, generation-checked records (`include/dxmt9/device_c.h`, `src/d3d9/wire/device_c_chunk_schema.hpp`). However, the current `SegmentedTransportV1` lane still incurs two boundary costs per chunk: a `wine_unix_call` transition on every chunk commit and a validation copy into `DirectWireSlabPool` inside `device_c_direct_wire_ingress.cpp`.

```mermaid
flowchart LR
    subgraph Current["Current: Per-Chunk SegmentedTransportV1"]
        C1["PE CommandChunkBuilder\n(records + handles + payload)"] -->|"wine_unix_call per chunk"| C2["commitDirectWireChunkSegmentedDeferredValidation\n(copy + validate into DirectWireSlabPool)"]
        C2 --> C3["DirectEncodeQueue\n(ValidatedWireChunk FIFO)"]
        C3 --> C4["DirectMetalEncoder\n(Metal command buffers)"]
    end

    subgraph Target["Target: Shared-Memory Ring + Flat Opcode Stream"]
        T1["PE Direct Ring Writer\n([opcode + size + payload] flat stream)"] -->|"direct ring write + atomic tail"| T2["Shared Ring + Bulk Pool\n(contiguous wrap via NOP/WRAP)"]
        T1 -.->|"conditional wine_unix_call doorbell\n(only if consumer SLEEPING or sync fence)"| T3["Unix Single-Pass Reader\n(copy-once validate -> Metal encode)"]
        T2 --> T3
        T3 -->|"atomic head + D9CSharedQueueProgress"| T1
    end
```

### Existing dxmt9 Building Blocks

Several primitives already in the tree map directly onto the shared-ring target:

- **Wire schema and handle table (`include/dxmt9/device_c.h`, `src/d3d9/wire/device_c_chunk_schema.hpp`):** `D9CCommandChunkWireRecordHeader`, `D9CCommandChunkWireHandleEntry` (`{kind, generation, objectId}`), and `kRecordRules` already define a closed, pointer-free opcode vocabulary and fixed/variable payload rules.
- **Transport negotiation (`include/dxmt9/device_c.h`):** `D9CCommandChunkNegotiation` separates `peSupportedVersions` from `peSupportedTransports` so a new ring transport bit can coexist alongside `D9CCommandChunkSegmentedTransportV1` for differential verification.
- **PE producer boundary (`src/d3d9/d3d9_pe_chunk_builder.hpp`):** `CommandChunkBuilder` enforces `isWireSafePayloadValue` and `DXMT9_PE_WIRE_SECTION_SCHEMA` so only trivially copyable POD payloads cross the boundary.
- **Unix validation and queue ownership (`src/d3d9/provider/device_c_direct_wire_ingress.hpp`, `src/dxmt9/metal/dxmt9_direct_wire_storage.hpp`, `src/dxmt9/metal/dxmt9_direct_encode_queue.hpp`):** `prepareDirectWireChunk`, `DirectWireSlabPool`, `ValidatedWireChunk`, `DirectWireCompletionRecord`, `DirectEncodeQueue`, and `DirectEncodeQueue::setSharedProgress` (`D9CSharedQueueProgress`) establish bounded queuing, fail-stop via `DirectEncodeQueue::enterFailStop`, and waterline-based retirement.
- **WoW64 sub-4GB memory management (`src/d3d9/provider/device_c_low4gb_pool.hpp`, `include/dxmt9/core_low4gb_backing.hpp`):** `Low4GBBlockPool` and `Low4GBBackingBudget` address the 32-bit PE virtual-address ceiling that any shared ring and bulk-transfer pool must also respect under WoW64.

---

## Case Studies

### 1. VMware SVGA3D (`SVGA3D_FIFOReserve` / `vmsvgaFIFOLoop`)

- **Boundary & Wire Format:** Guest D3D9/Gallium drivers (`vmwgfx`) write 32-bit aligned packets prefixed by `SVGA3dCmdHeader` (`id`, `size`) directly into a guest-host shared FIFO region (e.g., `SVGA_3D_CMD_DRAW_PRIMITIVES`, surface/context commands). Because the guest API itself is D3D9-shaped, state updates, draw packets, and resource tokens split naturally.
- **Ring & Wake Protocol:** The shared FIFO header exposes control registers (`SVGA_FIFO_MIN`, `SVGA_FIFO_MAX`, `SVGA_FIFO_NEXT_CMD`, `SVGA_FIFO_STOP`, and `SVGA_FIFO_RESERVED` under `SVGA_FIFO_CAP_RESERVE`). Writing is two-phase: `SVGA3D_FIFOReserve` claims contiguous space (handling wraparound or bounce-buffer fallback when a command cannot fit contiguously at the ring tail) and writes `SVGA_FIFO_RESERVED`; commit advances `SVGA_FIFO_NEXT_CMD` and clears the reservation before notifying the host `vmsvgaFIFOLoop` when idle.
- **Bulk Data & Sync:** Large vertex buffers, index buffers, and texture payloads do not travel inline in the command FIFO; instead, the guest maps Guest Memory Regions (GMRs) or Memory Objects (MOBs) and embeds region IDs and byte offsets inside FIFO packets. Asynchronous completion uses `SVGA_FIFO_CAP_FENCE` tokens appended to the stream.
- **Transferable Lessons & Pitfalls:**
  - Two-phase reserve/commit prevents the host consumer from observing half-written commands during wraparound or multi-part writes.
  - Historical hypervisor security advisories in `vmsvgaFIFOLoop` (such as integer underflow and command-length validation bugs like CVE-2019-3026) underscore that ring parsers must treat `size` and offset fields from shared memory as untrusted and check overflow before advancing read cursors.

### 2. Mesa Venus (`vn_ring` + `vn_cs_encoder` ↔ `virglrenderer` `vkr_ring`)

- **Boundary & Wire Format:** Mesa's `vn` Vulkan driver (`src/virtio/vulkan/`) serializes API calls via `vn_cs_encoder` into the flat binary `venus-protocol` directly inside a shared-memory ring (`vn_ring`), consumed on the host by `virglrenderer`'s `vkr_ring`.
- **Ring & Wake Protocol:** Producer and consumer synchronize through atomic `head` and `tail` counters alongside a shared ring status word (`VN_RING_STATUS_IDLE` / `VKR_RING_STATUS_IDLE`). Before going to sleep, the host sets the `IDLE` status bit (after spinning for a bounded relax window controlled by `VN_RING_IDLE_TIMEOUT_NS`) and re-checks `tail` using strict store-then-load memory ordering. On the producer side, `vn_ring` stores the updated `tail`, reads the status with matching ordering, and skips the hypervisor doorbell trap whenever the host is not `IDLE`.
- **Bulk Data & Sync:** Command buffers and staging transfers use pooled shared-memory (`shmem`) allocations managed separately from the fixed command ring, with pool blocks recycled only once the ring `head` / sequence watermark passes the command that last referenced them.
- **Transferable Lessons & Pitfalls:**
  - Conditional doorbell elision (`IDLE` flag + relax spin + store-load barrier) is nearly 1:1 isomorphic to eliminating per-chunk `wine_unix_call` overhead in dxmt9 when the Metal encode thread is already active.
  - Any missed-wakeup race in the `ACTIVE`/`IDLE` handshake can deadlock the pipeline; dxmt9 must verify the exact state machine in TLA+ (`specs/verification/`) before enabling doorbell elision.

### 3. Android gfxstream ASG (Address Space Graphics, `RingStream` + Cereal)

- **Boundary & Wire Format:** gfxstream originally forwarded GLES/Vulkan calls from Android guests over copy-based pipes, causing per-call VM exits and redundant buffer copies. ASG redesigned the transport around an `io_uring`-style shared memory ring (`asg_ring_storage` managed by `asg_context`), where Cereal-generated guest encoders (`GLEncoder` / `VkEncoder`) write flat opcode packets zero-copy and a host `RenderThread` consumes them through `RingStream`.
- **Ring & Wake Protocol:** `asg_context` tracks consumer state with explicit states (`ASG_HOST_STATE_NEED_NOTIFY` vs. `ASG_HOST_STATE_CAN_CONSUME`). While the host is in `CAN_CONSUME`, the guest writes packets and advances its write cursor lock-free with zero ping/VM-exit overhead; only `NEED_NOTIFY` triggers a wakeup notification.
- **Bulk Data & Sync:** `asg_ring_storage` explicitly separates traffic by size and direction: `to_host` carries hot command opcodes, `from_host` carries synchronous return data/readbacks, and dedicated `to_host_large_xfer` / `from_host_large_xfer` windows handle bulk uploads/downloads that exceed normal ring capacity.
- **Transferable Lessons & Pitfalls:**
  - Keeping large payloads (`Draw*UP` vertex/index bursts, texture/surface uploads) out of the hot command ring prevents a single oversized upload from stalling or fragmenting small state/draw packets.
  - Separating the return/progress channel (`from_host` or dxmt9's `D9CSharedQueueProgress`) avoids bidirectional contention on the command ring cache lines.

### 4. Chromium GPU Command Buffer (`CommandBufferSharedState` / `CommandParser` / `TransferBuffer`)

- **Boundary & Wire Format:** Chromium isolates untrusted Renderer processes (`CommandBufferHelper`) from the privileged GPU process (`CommandBufferService` / `CommandParser`) over a shared-memory ring buffer. Every packet begins with a 32-bit `CommandHeader` (command ID + word count) followed by flat inline POD arguments. Control opcodes (`kNoop` and `kJump`) pad trailing space at the end of the ring and jump back to offset zero so every real command resides in contiguous ring memory for single-pass decoding.
- **Ring & Wake Protocol:** `CommandBufferSharedState` stores `put_offset` (written by the renderer) and `get_offset` (written by the GPU service). The renderer writes commands locally and only issues an IPC flush when the ring fills past threshold or when synchronization (`SyncToken` / finish) requires GPU service progress.
- **Bulk Data & Sync:** Large vertex arrays, textures, uniforms, and shaders are placed in shared `TransferBuffer` segments and referenced from commands via `(shm_id, offset, size)`.
- **Transferable Lessons & Pitfalls:**
  - **TOCTOU threat model:** Because shared memory remains writable by the producer while the consumer reads it, any pattern that validates a header/payload in shared memory and then re-reads it for execution is vulnerable to Time-of-Check to Time-of-Use corruption. Modern Chromium decoders enforce **copy-once into consumer-private local storage before validation**.
  - **Control-opcode hardening:** `kJump` introduces cycle/infinite-loop and out-of-bounds risks if malformed. In a ring buffer, replacing arbitrary `kJump` with a forward-only `NOP`/`WRAP` sentinel (valid only to advance to ring end or wrap from near-end to offset `0`) eliminates jump-loop bugs while preserving contiguous single-pass decoding.

---

## Design Mapping & Migration Considerations for dxmt9

| Design Dimension | Reference Precedent | Target Constraint for dxmt9 |
|---|---|---|
| **Flat opcode framing & wraparound** | Chromium `CommandHeader` + `kNoop`/`kJump`; SVGA3D `SVGA3dCmdHeader` | Use an 8-byte aligned flat `[opcode, byteSize, flags]` header in the shared ring. Use a forward-only `NOP`/`WRAP` sentinel when remaining tail space cannot fit a packet contiguously; forbid backward/arbitrary jumps. |
| **Conditional doorbell & TLA+ verification** | Mesa Venus `IDLE` flag + relax spin + store-load fence; gfxstream `ASG_HOST_STATE_NEED_NOTIFY` | Maintain atomic `tail` (PE release), atomic `head` (unix release), and `consumerState` (`ACTIVE` / `SLEEPING`). Issue `wine_unix_call` only when `consumerState == SLEEPING` or at hard sync fences (`Present` pacing, `Lock` readback, `GetData` drain, `Reset`, teardown). Verify lost-wakeup freedom in `specs/verification/` before runtime promotion. |
| **WoW64 low-4GB address ceiling** | dxmt9 `Low4GBBlockPool` / `Low4GBBackingBudget` | Under 32-bit WoW64 (`build-win32-x64-builtin` vs `build-win32-x86-builtin`), PE-visible shared ring and bulk-transfer pools must sit below 4 GiB. Bound ring + transfer pool total bytes strictly so texture `LevelByteStorage` promotion is not starved. |
| **Handle validation & waterline lifetime** | SVGA3D GMR/fence; Venus `shmem` seq retirement; dxmt9 `D9CCommandChunkWireHandleEntry` | Keep generation-checked `{kind, objectId, generation}` identities resolved via `WireObjectRegistry`; never embed PE pointers or Metal object pointers in the ring. Gate bulk-pool slot reuse on `DirectEncodeQueue` `completedSeqId` (`DirectWireCompletionRecord` waterline). |
| **Out-of-band bulk transfer pool** | gfxstream `to_host_large_xfer`; Chromium `TransferBuffer`; SVGA3D GMR | Route `DrawPrimitiveUP` / `DrawIndexedPrimitiveUP` bursts, large constant blocks, and dynamic staging uploads through a pooled shared bulk arena referenced by `(poolSlot, generation, offset, size)` rather than inflating the hot opcode ring. |
| **TOCTOU & fail-stop defense** | Chromium copy-once-before-validate; SVGA3D `vmsvgaFIFOLoop` arithmetic bounds checks | Unix consumer must copy each command header and variable payload once from shared ring memory into private stack/scratch storage before rule validation (`kRecordRules`) and Metal encoding. On any malformed header, integer overflow, or wrap violation, transition to `DirectEncodeQueue::enterFailStop` and notify PE via `D9CSharedQueueProgress::failStopOrLost`. |
| **Incremental rollout & measurement** | `D9CCommandChunkNegotiation`; `docs/research/boundary-benchmarks.md` | Gate the shared-ring transport behind `D9CCommandChunkNegotiation` transport negotiation so `SegmentedTransportV1` remains available for differential comparison. Measure B1/B2/B3 gains using the boundary-isolated methodology in `docs/research/boundary-benchmarks.md`. |

---

## License Boundary

Under dxmt9's [reference policy](../../agents/rules/codebase_conventions.rules.md#license-and-reference-policy), dxmt9 code is licensed under LGPL-2.1-or-later:

- **VMware SVGA3D:** Upstream SVGA protocol headers are MIT-licensed; Linux `vmwgfx` kernel code is dual-licensed / GPL-2.0; VirtualBox `DevVGA-SVGA.cpp` is GPL-3.0. Study architecture only; do not import GPL code.
- **Mesa Venus & `virglrenderer`:** MIT-licensed. Architectural patterns are compatible as design references; retain required notices if any MIT snippet were ever adapted.
- **Android gfxstream:** Apache-2.0 / MIT. Study architecture only unless license provenance is explicitly cleared.
- **Chromium GPU Command Buffer:** BSD-3-Clause. Architectural and security-model reference only.

---

## Related dxmt9 Research & References

- [WineMetalGL Research Notes](winemetalgl.md) — contrasting PE/unix batching vs. draw-immediate calls.
- [Boundary-Isolated Benchmarking](boundary-benchmarks.md) — B1–B6 measurement boundaries for validating bridge and queue changes.
- [DXMT Research Notes](dxmt.md) — per-call `winemetal_thunks` baseline.
- [Codebase Conventions](../../agents/rules/codebase_conventions.rules.md) — PE/unix ownership, POD boundary, and license rules.
- External upstream references:
  - Mesa Venus ring & encoder: `src/virtio/vulkan/vn_ring.{c,h}`, `src/virtio/vulkan/vn_cs.{c,h}` in Mesa (`gitlab.freedesktop.org/mesa/mesa`) and `vkr_ring` in `virglrenderer`.
  - Android gfxstream ASG: `asg_ring_storage`, `asg_context`, and `RingStream` in AOSP `platform/hardware/google/gfxstream`.
  - Chromium GPU Command Buffer: `gpu/command_buffer/common/command_buffer_shared.h` (`CommandBufferSharedState`), `cmd_buffer_common.h` (`CommandHeader`), `command_parser.{h,cc}`, and `transfer_buffer.{h,cc}` in Chromium.
  - VMware SVGA3D: `svga_reg.h` / `svga3d_cmd.h` (`SVGA3dCmdHeader`, `SVGA_FIFO_*`) and `vmwgfx` FIFO reserve/commit documentation.
