"""Multi-family TLA+ control audits, TLC trace projectors, and Python reference monitors."""

from __future__ import annotations

from hashlib import sha256
from pathlib import Path
import re

from query_monitor import Violation


# Each target maps to a tuple of model control descriptors:
#   (model, domain, positive_cfg, progress_cfg_or_None, [(suffix, kind, prop), ...])
FAMILY_CONTROLS: dict[str, tuple[dict, ...]] = {
    "pass": (
        {
            "model": "PassStoreElisionRefinement",
            "domain": "direct_wire",
            "positive_cfg": "PassStoreElisionRefinement.cfg",
            "progress_cfg": None,
            "controls": (
                (".chunk-end-discard.counterexample.cfg", "INVARIANT",
                 "ObservedDepthStencilMatchesReference"),
                (".partial-clear-discard.counterexample.cfg", "INVARIANT",
                 "ObservedDepthStencilMatchesReference"),
                (".ignore-physical-split.counterexample.cfg", "INVARIANT",
                 "ObservedDepthStencilMatchesReference"),
            ),
        },
        {
            "model": "TbdrBarrierLiveness",
            "domain": "direct_wire",
            "positive_cfg": "TbdrBarrierLiveness.cfg",
            "progress_cfg": None,
            "controls": (
                (".skip-raw-wait.counterexample.cfg", "INVARIANT", "NoRawHazardViolation"),
                (".skip-war-wait.counterexample.cfg", "INVARIANT", "NoWarHazardViolation"),
                (".conflate-producer-stages.counterexample.cfg", "INVARIANT",
                 "NoRawHazardViolation"),
                (".reset-on-commit.counterexample.cfg", "INVARIANT", "NoRawHazardViolation"),
                (".skip-watermark-wait.counterexample.cfg", "INVARIANT", "NoRawHazardViolation"),
            ),
        },
        {
            "model": "TbdrDeferredHazardAndAlias",
            "domain": "direct_wire",
            "positive_cfg": "TbdrDeferredHazardAndAlias.cfg",
            "progress_cfg": None,
            "controls": (
                (".skip-deferred-hazard-wait.counterexample.cfg", "INVARIANT",
                 "NoMissedDeferredRawHazard"),
                (".skip-pass-revalidate.counterexample.cfg", "INVARIANT",
                 "NoActiveAttachmentTextureAlias"),
                (".ignore-depth-alias-group.counterexample.cfg", "INVARIANT",
                 "DepthAliasEquivalenceSound"),
                (".war-advances-device-vis.counterexample.cfg", "INVARIANT",
                 "WarNeverSatisfiesDeviceVis"),
            ),
        },
        {
            "model": "ComputeEncoderCoalescing",
            "domain": "direct_wire",
            "positive_cfg": "ComputeEncoderCoalescing.cfg",
            "progress_cfg": None,
            "controls": (
                (".skip-raw-waw-barrier.counterexample.cfg", "INVARIANT",
                 "NoIntraRawWawHazard"),
                (".war-drops-written-set.counterexample.cfg", "INVARIANT",
                 "WarPreservesWrittenSet"),
                (".zero-submask-not-all.counterexample.cfg", "INVARIANT",
                 "ZeroSubmaskCoversAll"),
            ),
        },
        {
            "model": "MemorylessResidencyPromotion",
            "domain": "resources",
            "positive_cfg": "MemorylessResidencyPromotion.cfg",
            "progress_cfg": None,
            "controls": (
                (".register-memoryless-residency.counterexample.cfg", "INVARIANT",
                 "MemorylessNeverInResidency"),
                (".view-on-memoryless.counterexample.cfg", "INVARIANT",
                 "NoTextureViewOnMemoryless"),
                (".skip-residency-on-promote.counterexample.cfg", "INVARIANT",
                 "PromotedPrivateInResidency"),
            ),
        },
    ),
    "3dmark06": (
        {
            "model": "PassStoreElisionRefinement",
            "domain": "direct_wire",
            "positive_cfg": "PassStoreElisionRefinement.cfg",
            "progress_cfg": None,
            "controls": (
                (".chunk-end-discard.counterexample.cfg", "INVARIANT",
                 "ObservedDepthStencilMatchesReference"),
            ),
        },
        {
            "model": "TbdrBarrierLiveness",
            "domain": "direct_wire",
            "positive_cfg": "TbdrBarrierLiveness.cfg",
            "progress_cfg": None,
            "controls": (
                (".skip-raw-wait.counterexample.cfg", "INVARIANT", "NoRawHazardViolation"),
            ),
        },
    ),
    "present": (
        {
            "model": "PresentFrameLatency",
            "domain": "present",
            "positive_cfg": "PresentFrameLatency.cfg",
            "progress_cfg": "PresentFrameLatency.progress.cfg",
            "controls": (
                (".stalled-present-complete.counterexample.cfg", "PROPERTY",
                 "SubmittedPresentsEventuallyComplete"),
            ),
        },
        {
            "model": "AsyncLatestFrameRing",
            "domain": "present",
            "positive_cfg": "AsyncLatestFrameRing.cfg",
            "progress_cfg": "AsyncLatestFrameRing.progress.cfg",
            "controls": (
                (".recycle-while-presenting.counterexample.cfg", "INVARIANT",
                 "NoRecycleWhilePresenting"),
                (".stale-serial-overwrite.counterexample.cfg", "INVARIANT",
                 "LatestSerialMonotone"),
                (".present-stale-generation.counterexample.cfg", "INVARIANT",
                 "GenerationMismatchNeverPresented"),
            ),
        },
    ),
    "queue": (
        {
            "model": "CommandQueue",
            "domain": "rings",
            "positive_cfg": "CommandQueue.cfg",
            "progress_cfg": "CommandQueue.progress.cfg",
            "controls": (
                (".stalled-finish.counterexample.cfg", "PROPERTY", "PendingEventuallyFree"),
            ),
        },
    ),
    "buffer": (
        {
            "model": "DynamicBufferStagedRingRefinement",
            "domain": "resources",
            "positive_cfg": "DynamicBufferStagedRingRefinement.cfg",
            "progress_cfg": None,
            "controls": (
                (".missing-hazard-flush.counterexample.cfg", "INVARIANT",
                 "DrawsObserveCommittedBytes"),
                (".reuse-in-flight-backing.counterexample.cfg", "INVARIANT",
                 "NoOverwriteInFlightBacking"),
            ),
        },
    ),
    "stream": (
        {
            "model": "DynamicBufferStagedRingRefinement",
            "domain": "resources",
            "positive_cfg": "DynamicBufferStagedRingRefinement.cfg",
            "progress_cfg": None,
            "controls": (
                (".missing-hazard-flush.counterexample.cfg", "INVARIANT",
                 "DrawsObserveCommittedBytes"),
                (".reuse-in-flight-backing.counterexample.cfg", "INVARIANT",
                 "NoOverwriteInFlightBacking"),
            ),
        },
    ),
    "d3d8": (
        {
            "model": "D3d8WrapperCacheLifetime",
            "domain": "d3d8",
            "positive_cfg": "D3d8WrapperCacheLifetime.cfg",
            "progress_cfg": "D3d8WrapperCacheLifetime.progress.cfg",
            "controls": (
                (".evict-after-destroy.counterexample.cfg", "INVARIANT",
                 "NoUseAfterFreeOnCacheHit"),
                (".duplicate-wrapper.counterexample.cfg", "INVARIANT",
                 "WrapperIdentityUnique"),
                (".double-inner-release.counterexample.cfg", "INVARIANT",
                 "ExactInnerD3d9RefConservation"),
                (".skip-lock-on-one.counterexample.cfg", "INVARIANT",
                 "NoUseAfterFreeOnCacheHit"),
            ),
        },
        {
            "model": "D3d8HandleStateBlockProtocol",
            "domain": "d3d8",
            "positive_cfg": "D3d8HandleStateBlockProtocol.cfg",
            "progress_cfg": "D3d8HandleStateBlockProtocol.progress.cfg",
            "controls": (
                (".delete-leaves-bound-vs.counterexample.cfg", "INVARIANT",
                 "NoDanglingBoundShader"),
                (".apply-skips-base-vertex.counterexample.cfg", "INVARIANT",
                 "ShadowMatchesInnerD3d9"),
                (".set-rt-null-clobbers-rt.counterexample.cfg", "INVARIANT",
                 "ShadowMatchesInnerD3d9"),
                (".fvf-handle-threshold-bug.counterexample.cfg", "INVARIANT",
                 "HandleFvfDisjoint"),
                (".set-fvf-ignore-unbind-fail.counterexample.cfg", "INVARIANT",
                 "ShadowSyncElisionSound"),
                (".apply-keeps-shadow-synced.counterexample.cfg", "INVARIANT",
                 "ShadowSyncElisionSound"),
            ),
        },
    ),
}

# Required state variables and expected verdict kind per supported model.
_MODEL_SPECS: dict[str, dict] = {
    "PassStoreElisionRefinement": {
        "fields": ("chunk", "cursor", "passOpen", "mismatch"),
        "bool_fields": ("passOpen", "mismatch"),
        "int_fields": ("chunk", "cursor"),
        "str_fields": (),
        "liveness_props": frozenset(),
        "valid_props": frozenset({"ObservedDepthStencilMatchesReference", "Safety"}),
    },
    "TbdrBarrierLiveness": {
        "fields": ("epoch", "rawFault", "warFault", "wawFault"),
        "bool_fields": ("rawFault", "warFault", "wawFault"),
        "int_fields": ("epoch",),
        "str_fields": (),
        "liveness_props": frozenset(),
        "valid_props": frozenset({"NoRawHazardViolation", "NoWarHazardViolation",
                                  "NoWawHazardViolation"}),
    },
    "TbdrDeferredHazardAndAlias": {
        "fields": ("texWriteEpoch", "waitedExec", "waitedDeviceVis",
                   "rawHazardFault", "aliasFault", "depthGroupFault", "warVisFault"),
        "bool_fields": ("rawHazardFault", "aliasFault", "depthGroupFault", "warVisFault"),
        "int_fields": ("texWriteEpoch", "waitedExec", "waitedDeviceVis"),
        "str_fields": (),
        "liveness_props": frozenset(),
        "valid_props": frozenset({"NoMissedDeferredRawHazard",
                                  "NoActiveAttachmentTextureAlias",
                                  "DepthAliasEquivalenceSound",
                                  "WarNeverSatisfiesDeviceVis"}),
    },
    "ComputeEncoderCoalescing": {
        "fields": ("writtenPending", "readPending", "rawWawFault", "warDropFault",
                   "zeroMaskFault"),
        "bool_fields": ("writtenPending", "readPending", "rawWawFault", "warDropFault",
                        "zeroMaskFault"),
        "int_fields": (),
        "str_fields": (),
        "liveness_props": frozenset(),
        "valid_props": frozenset({"NoIntraRawWawHazard",
                                  "WarPreservesWrittenSet",
                                  "ZeroSubmaskCoversAll"}),
    },
    "MemorylessResidencyPromotion": {
        "fields": ("isMemoryless", "inResidency", "hasTextureView", "promoted",
                   "retireSeq", "lastUsedSeq", "residencyFault", "viewFault",
                   "promoteMissFault"),
        "bool_fields": ("isMemoryless", "inResidency", "hasTextureView", "promoted",
                        "residencyFault", "viewFault", "promoteMissFault"),
        "int_fields": ("retireSeq", "lastUsedSeq"),
        "str_fields": (),
        "liveness_props": frozenset(),
        "valid_props": frozenset({"MemorylessNeverInResidency",
                                  "NoTextureViewOnMemoryless",
                                  "PromotedPrivateInResidency"}),
    },
    "AsyncLatestFrameRing": {
        "fields": ("readySlot", "presentingSlot", "latestPublishedSerial", "currentGen",
                   "everViolatedRecycle", "everPresentedStaleGen"),
        "bool_fields": ("everViolatedRecycle", "everPresentedStaleGen"),
        "int_fields": ("readySlot", "presentingSlot", "latestPublishedSerial", "currentGen"),
        "str_fields": (),
        "optional_int_fields": ("readySerial",),
        "liveness_props": frozenset({"SubmittedEventuallyResolves",
                                     "PresentingEventuallyFinishes",
                                     "ReadyEventuallyConsumedOrRetired"}),
        "valid_props": frozenset({"NoRecycleWhilePresenting", "LatestSerialMonotone",
                                  "GenerationMismatchNeverPresented"}),
    },
    "PresentFrameLatency": {
        "fields": ("currentSeqId", "completedSeqId", "stop"),
        "bool_fields": ("stop",),
        "int_fields": ("currentSeqId", "completedSeqId"),
        "str_fields": (),
        "liveness_props": frozenset({"SubmittedPresentsEventuallyComplete",
                                     "WaitEventuallyReturnsOrStops"}),
        "valid_props": frozenset({"SubmittedPresentsEventuallyComplete",
                                  "WaitEventuallyReturnsOrStops"}),
    },
    "CommandQueue": {
        "fields": ("currentSeqId", "completedSeqId"),
        "bool_fields": (),
        "int_fields": ("currentSeqId", "completedSeqId"),
        "str_fields": (),
        "liveness_props": frozenset({"PendingEventuallyFree", "EventuallyDrained"}),
        "valid_props": frozenset({"PendingEventuallyFree", "EventuallyDrained"}),
    },
    "DynamicBufferStagedRingRefinement": {
        "fields": ("seq", "completedSeq", "active", "overwriteFault", "drawMismatch"),
        "bool_fields": ("overwriteFault", "drawMismatch"),
        "int_fields": ("seq", "completedSeq"),
        "str_fields": ("active",),
        "liveness_props": frozenset(),
        "valid_props": frozenset({"DrawsObserveCommittedBytes",
                                  "NoOverwriteInFlightBacking", "Safety"}),
    },
    "D3d8WrapperCacheLifetime": {
        "fields": ("wrapperAlive", "wrapperId", "extRefs", "cacheSlot",
                   "evicting", "innerRefs", "uafHit", "dupWrapper"),
        "bool_fields": ("wrapperAlive", "evicting", "uafHit", "dupWrapper"),
        "int_fields": ("wrapperId", "extRefs", "cacheSlot", "innerRefs"),
        "str_fields": (),
        "liveness_props": frozenset({"EventuallyReclaimed"}),
        "valid_props": frozenset({"WrapperIdentityUnique", "NoUseAfterFreeOnCacheHit",
                                  "ExactInnerD3d9RefConservation", "PendingReleaseHoldsLiveRef",
                                  "EventuallyReclaimed"}),
    },
    "D3d8HandleStateBlockProtocol": {
        "fields": ("d8Vs", "d9Vs", "d8BaseVtx", "d9BaseVtx", "d8Rt", "d9Rt",
                   "d8Ds", "d9Ds", "recording", "sbLive", "fvfDisjointOk"),
        "bool_fields": ("recording", "sbLive", "fvfDisjointOk"),
        "int_fields": ("d8Vs", "d9Vs", "d8BaseVtx", "d9BaseVtx", "d8Rt", "d9Rt",
                       "d8Ds", "d9Ds"),
        "str_fields": (),
        "liveness_props": frozenset({"EventuallyCleanTeardown"}),
        "valid_props": frozenset({"HandleFvfDisjoint", "NoDanglingBoundShader",
                                  "ShadowMatchesInnerD3d9", "ShadowSyncElisionSound",
                                  "StateBlockRecordingWellFormed", "EventuallyCleanTeardown"}),
    },
}

_STATE_SPLIT_RE = re.compile(r"(?m)^State (\d+): ")
_ACTION_RE = re.compile(r"<([A-Za-z0-9_]+)(?: [^>]*)?>")


def _cfg_declares_prop(text: str, kind: str, prop: str) -> bool:
    section_headers = {
        "SPECIFICATION", "INIT", "NEXT", "CONSTANT", "CONSTANTS",
        "CHECK_DEADLOCK", "INVARIANT", "INVARIANTS", "PROPERTY", "PROPERTIES",
        "CONSTRAINT", "ACTION_CONSTRAINT", "SYMMETRY", "VIEW",
    }
    target_headers = {kind, kind + "S"}
    in_section = False
    for line in text.splitlines():
        stripped = line.split("\\*", 1)[0].strip()
        if not stripped:
            continue
        tokens = stripped.split()
        head = tokens[0]
        if head in section_headers:
            in_section = head in target_headers
            if in_section and prop in tokens[1:]:
                return True
        elif in_section and prop in tokens:
            return True
    return False


def audit_family_controls(target: str, repo_root: Path) -> dict[str, str]:
    """Verify every TLA+ model, positive cfg, progress cfg, and mutant cfg for `target`."""
    specs = FAMILY_CONTROLS.get(target)
    if not specs:
        raise ValueError(f"unsupported family control target: {target}")
    tla_root = repo_root / "formal/tla"
    digests: dict[str, str] = {}
    for entry in specs:
        domain_dir = tla_root / entry["domain"]
        model_name = entry["model"]
        tla_path = domain_dir / f"{model_name}.tla"
        if not tla_path.is_file():
            raise ValueError(f"missing TLA model: {tla_path}")
        model_text = tla_path.read_text(encoding="utf-8")
        digests[tla_path.name] = sha256(tla_path.read_bytes()).hexdigest()

        pos_path = domain_dir / entry["positive_cfg"]
        if not pos_path.is_file():
            raise ValueError(f"missing positive config: {pos_path}")
        digests[pos_path.name] = sha256(pos_path.read_bytes()).hexdigest()

        prog_cfg = entry.get("progress_cfg")
        if prog_cfg is not None:
            prog_path = domain_dir / prog_cfg
            if not prog_path.is_file():
                raise ValueError(f"missing progress config: {prog_path}")
            digests[prog_path.name] = sha256(prog_path.read_bytes()).hexdigest()

        for suffix, kind, prop in entry["controls"]:
            ce_name = model_name + suffix
            ce_path = domain_dir / ce_name
            if not ce_path.is_file():
                raise ValueError(f"missing counterexample config: {ce_path}")
            ce_text = ce_path.read_text(encoding="utf-8")
            if f"\n{prop} ==" not in model_text:
                raise ValueError(f"missing definition for {prop} in {tla_path.name}")
            if not _cfg_declares_prop(ce_text, kind, prop):
                raise ValueError(f"unbound control {prop} ({kind}) in {ce_name}")
            digests[ce_name] = sha256(ce_path.read_bytes()).hexdigest()
    return digests


def _extract_field(block: str, name: str, pattern: str) -> str:
    # Matches both top-level `name = val` and record-field `name |-> val`.
    match = re.search(rf"\b{re.escape(name)}\s*(?:\|->|=)\s*({pattern})", block)
    if not match:
        raise ValueError(f"missing TLC field {name}")
    return match.group(1)


def project_family_tlc(model: str, text: str, prop: str) -> tuple[list[str], list[dict]]:
    """Parse a TLC counterexample log strictly for supported non-query models."""
    spec = _MODEL_SPECS.get(model)
    if spec is None:
        raise ValueError(f"unsupported TLC projection model: {model}")
    if prop not in spec["valid_props"]:
        raise ValueError(f"unmapped property {prop} for {model}")
    is_liveness = prop in spec["liveness_props"]
    expected_verdict = (
        f"Temporal property {prop} was violated" if is_liveness
        else f"Invariant {prop} is violated"
    )
    if f"Error: {expected_verdict}." not in text:
        raise ValueError(f"wrong TLC verdict for {model}.{prop}")

    blocks = _STATE_SPLIT_RE.split(text)
    if len(blocks) < 3:
        raise ValueError(f"incomplete TLC witness for {model}.{prop}")

    actions: list[str] = []
    states: list[dict] = []
    for i in range(1, len(blocks), 2):
        idx = int(blocks[i])
        expected_idx = (i + 1) // 2
        if idx != expected_idx:
            raise ValueError(f"missing TLC state {expected_idx} (got {idx})")
        block = blocks[i + 1]
        if block.startswith("Stuttering"):
            if i + 2 != len(blocks) or not is_liveness:
                raise ValueError(f"unexpected stuttering in {model}.{prop}")
            actions.append("Stutter")
            continue
        act_match = _ACTION_RE.match(block)
        action = act_match.group(1) if act_match else ("Initial" if expected_idx == 1 else "Step")
        state: dict = {}
        for name in spec["bool_fields"]:
            raw = _extract_field(block, name, r"TRUE|FALSE")
            state[name] = (raw == "TRUE")
        for name in spec["int_fields"]:
            state[name] = int(_extract_field(block, name, r"-?\d+"))
        for name in spec["str_fields"]:
            state[name] = _extract_field(block, name, r'"[^"]*"').strip('"')
        for name in spec.get("optional_int_fields", ()):
            match = re.search(rf"\b{re.escape(name)}\s*(?:\|->|=)\s*(-?\d+)", block)
            if match:
                state[name] = int(match.group(1))
        if expected_idx > 1:
            actions.append(action)
        states.append(state)

    if not states:
        raise ValueError(f"empty TLC witness for {model}.{prop}")
    if is_liveness and (not actions or actions[-1] != "Stutter"):
        raise ValueError(f"incomplete liveness witness for {model}.{prop}")
    if not is_liveness and not actions:
        raise ValueError(f"incomplete safety witness for {model}.{prop}")
    return actions, states


def monitor_async_frame_ring(states: list[dict], prop: str | None = None) -> None:
    """Pure Python reference monitor for AsyncLatestFrameRing safety invariants."""
    if not states:
        raise ValueError("empty AsyncLatestFrameRing state sequence")
    for step, st in enumerate(states):
        if st["everViolatedRecycle"] and prop in (None, "NoRecycleWhilePresenting"):
            raise Violation("NoRecycleWhilePresenting", step, st["everViolatedRecycle"], False)
        if st["everPresentedStaleGen"] and prop in (None, "GenerationMismatchNeverPresented"):
            raise Violation("GenerationMismatchNeverPresented", step,
                            st["everPresentedStaleGen"], False)
        if (st["readySlot"] != 0 and "readySerial" in st
                and st["readySerial"] < st["latestPublishedSerial"]
                and prop in (None, "LatestSerialMonotone")):
            raise Violation("LatestSerialMonotone", step,
                            st["readySerial"], st["latestPublishedSerial"])
