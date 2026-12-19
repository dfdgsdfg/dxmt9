---- MODULE InlineTextureStaging ----
(*
 * Safety model for DXMT9 Wave 1: Ordered Inline GPU Texture Staging Upload.
 *
 * Eliminates `waitForTextureGpuIdle` CPU/GPU pipeline stalls when re-uploading
 * a subresource previously used by DirectWire draws:
 *  - Producer locks subresource (`hostLocked = TRUE`), writes host version, and
 *    unlocks offloaded onto DirectEncodeQueue (`syncPending = TRUE`).
 *  - Re-lock waits only for `syncPending = FALSE` (`WaitSubresource`), which
 *    clears on the encode thread as soon as the host bytes are copied into a
 *    transient staging texture (before GPU completion).
 *  - Encode thread emits `copyFromTexture` into the active command buffer and
 *    retains the staging texture in `cbInlineStagingTextures_` until CB
 *    completion (`StagingRetainedUntilGpuComplete`).
 *
 * Counterexamples:
 *  - FaultDirectReplaceWhileGpuReading = TRUE: writes destination texture via
 *    direct CPU `replaceRegion` while an earlier GPU draw on that texture is
 *    still in-flight -> `NoWriteWhileGpuReading` violated.
 *  - FaultSkipRelockWait = TRUE: skips `~syncPending` check on re-lock -> PE
 *    mutates host storage while worker upload still owns/reads it ->
 *    `NoConcurrentHostAndStagingRead` violated.
 *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
  MaxVersion,
  MaxQueue,
  MaxCbDepth,
  MaxInFlight,
  FaultDirectReplaceWhileGpuReading,
  FaultSkipRelockWait

ASSUME MaxVersion \in Nat /\ MaxVersion >= 1
ASSUME MaxQueue \in Nat /\ MaxQueue >= 1
ASSUME MaxCbDepth \in Nat /\ MaxCbDepth >= 1
ASSUME MaxInFlight \in Nat /\ MaxInFlight >= 1
ASSUME FaultDirectReplaceWhileGpuReading \in BOOLEAN
ASSUME FaultSkipRelockWait \in BOOLEAN

VARIABLES
  hostLocked,
  syncPending,
  hostVer,
  gpuTimelineVer,
  destMemVer,
  queue,
  activeCb,
  inFlightCbs,
  retainedStagings,
  failStop,
  writeWhileGpuReading,
  concurrentHostRead,
  drawsOk

vars == <<hostLocked, syncPending, hostVer, gpuTimelineVer, destMemVer,
          queue, activeCb, inFlightCbs, retainedStagings, failStop,
          writeWhileGpuReading, concurrentHostRead, drawsOk>>

RECURSIVE SeqHasDraw(_)
SeqHasDraw(s) ==
  IF Len(s) = 0 THEN FALSE
  ELSE IF Head(s).kind = "Draw" THEN TRUE
  ELSE SeqHasDraw(Tail(s))

RECURSIVE QueueHasDraw(_)
QueueHasDraw(s) == SeqHasDraw(s)

InFlightHasDraw ==
  \E idx \in 1..Len(inFlightCbs) : SeqHasDraw(inFlightCbs[idx])

RECURSIVE EvalCb(_, _, _)
EvalCb(cmds, ver, ok) ==
  IF Len(cmds) = 0 THEN [ver |-> ver, ok |-> ok]
  ELSE LET h == Head(cmds)
       IN IF h.kind = "Blit" THEN
            EvalCb(Tail(cmds), h.ver, ok /\ (h.staging \in retainedStagings))
          ELSE
            EvalCb(Tail(cmds), ver, ok /\ (ver = h.ver))

RECURSIVE SeqRetainedStagings(_)
SeqRetainedStagings(cmds) ==
  IF Len(cmds) = 0 THEN {}
  ELSE (IF Head(cmds).staging # 0 THEN {Head(cmds).staging} ELSE {})
       \cup SeqRetainedStagings(Tail(cmds))

RemainingRetained(active, inflightSeq) ==
  SeqRetainedStagings(active) \cup
  UNION {SeqRetainedStagings(inflightSeq[i]) : i \in 1..Len(inflightSeq)}

TypeInvariant ==
  /\ hostLocked \in BOOLEAN
  /\ syncPending \in BOOLEAN
  /\ hostVer \in 0..MaxVersion
  /\ gpuTimelineVer \in 0..MaxVersion
  /\ destMemVer \in 0..MaxVersion
  /\ Len(queue) <= MaxQueue
  /\ Len(activeCb) <= MaxCbDepth
  /\ Len(inFlightCbs) <= MaxInFlight
  /\ retainedStagings \subseteq (1..MaxVersion)
  /\ failStop \in BOOLEAN
  /\ writeWhileGpuReading \in BOOLEAN
  /\ concurrentHostRead \in BOOLEAN
  /\ drawsOk \in BOOLEAN

Init ==
  /\ hostLocked = FALSE
  /\ syncPending = FALSE
  /\ hostVer = 0
  /\ gpuTimelineVer = 0
  /\ destMemVer = 0
  /\ queue = <<>>
  /\ activeCb = <<>>
  /\ inFlightCbs = <<>>
  /\ retainedStagings = {}
  /\ failStop = FALSE
  /\ writeWhileGpuReading = FALSE
  /\ concurrentHostRead = FALSE
  /\ drawsOk = TRUE

PeLock ==
  /\ ~failStop
  /\ ~hostLocked
  /\ \/ /\ ~syncPending
        /\ hostLocked' = TRUE
        /\ UNCHANGED concurrentHostRead
     \/ /\ FaultSkipRelockWait
        /\ syncPending
        /\ hostLocked' = TRUE
        /\ concurrentHostRead' = TRUE
  /\ UNCHANGED <<syncPending, hostVer, gpuTimelineVer, destMemVer, queue,
                 activeCb, inFlightCbs, retainedStagings, failStop,
                 writeWhileGpuReading, drawsOk>>

PeUnlockUpload ==
  /\ ~failStop
  /\ hostLocked
  /\ hostVer < MaxVersion
  /\ Len(queue) < MaxQueue
  /\ LET nextV == hostVer + 1 IN
     /\ hostLocked' = FALSE
     /\ hostVer' = nextV
     /\ syncPending' = TRUE
     /\ queue' = Append(queue, [kind |-> "Upload", ver |-> nextV])
  /\ UNCHANGED <<gpuTimelineVer, destMemVer, activeCb, inFlightCbs,
                 retainedStagings, failStop, writeWhileGpuReading,
                 concurrentHostRead, drawsOk>>

PeEnqueueDraw ==
  /\ ~failStop
  /\ ~hostLocked
  /\ Len(queue) < MaxQueue
  /\ queue' = Append(queue, [kind |-> "Draw", ver |-> hostVer])
  /\ UNCHANGED <<hostLocked, syncPending, hostVer, gpuTimelineVer, destMemVer,
                 activeCb, inFlightCbs, retainedStagings, failStop,
                 writeWhileGpuReading, concurrentHostRead, drawsOk>>

WorkerProcessDraw ==
  /\ ~failStop
  /\ Len(queue) > 0
  /\ Head(queue).kind = "Draw"
  /\ Len(activeCb) < MaxCbDepth
  /\ activeCb' = Append(activeCb, [kind |-> "Draw", ver |-> gpuTimelineVer, staging |-> 0])
  /\ queue' = Tail(queue)
  /\ UNCHANGED <<hostLocked, syncPending, hostVer, gpuTimelineVer, destMemVer,
                 inFlightCbs, retainedStagings, failStop,
                 writeWhileGpuReading, concurrentHostRead, drawsOk>>

WorkerProcessUpload ==
  /\ ~failStop
  /\ Len(queue) > 0
  /\ Head(queue).kind = "Upload"
  /\ LET v == Head(queue).ver IN
     /\ \/ /\ Len(activeCb) < MaxCbDepth
           /\ activeCb' = Append(activeCb, [kind |-> "Blit", ver |-> v, staging |-> v])
           /\ retainedStagings' = retainedStagings \cup {v}
           /\ syncPending' = FALSE
           /\ gpuTimelineVer' = v
           /\ queue' = Tail(queue)
           /\ UNCHANGED <<destMemVer, writeWhileGpuReading>>
        \/ /\ FaultDirectReplaceWhileGpuReading
           /\ (SeqHasDraw(activeCb) \/ InFlightHasDraw)
           /\ syncPending' = FALSE
           /\ gpuTimelineVer' = v
           /\ destMemVer' = v
           /\ writeWhileGpuReading' = TRUE
           /\ queue' = Tail(queue)
           /\ UNCHANGED <<activeCb, retainedStagings>>
  /\ UNCHANGED <<hostLocked, hostVer, inFlightCbs, failStop,
                 concurrentHostRead, drawsOk>>

WorkerCommitCb ==
  /\ ~failStop
  /\ Len(activeCb) > 0
  /\ Len(inFlightCbs) < MaxInFlight
  /\ inFlightCbs' = Append(inFlightCbs, activeCb)
  /\ activeCb' = <<>>
  /\ UNCHANGED <<hostLocked, syncPending, hostVer, gpuTimelineVer, destMemVer,
                 queue, retainedStagings, failStop, writeWhileGpuReading,
                 concurrentHostRead, drawsOk>>

GpuCompleteHeadCb ==
  /\ Len(inFlightCbs) > 0
  /\ LET res == EvalCb(Head(inFlightCbs), destMemVer, drawsOk)
         nextInFlight == Tail(inFlightCbs) IN
     /\ destMemVer' = res.ver
     /\ drawsOk' = res.ok
     /\ inFlightCbs' = nextInFlight
     /\ retainedStagings' = RemainingRetained(activeCb, nextInFlight)
  /\ UNCHANGED <<hostLocked, syncPending, hostVer, gpuTimelineVer, queue,
                 activeCb, failStop, writeWhileGpuReading, concurrentHostRead>>

TriggerFailStop ==
  /\ ~failStop
  /\ failStop' = TRUE
  /\ syncPending' = FALSE
  /\ hostLocked' = FALSE
  /\ queue' = <<>>
  /\ activeCb' = <<>>
  /\ retainedStagings' = RemainingRetained(<<>>, inFlightCbs)
  /\ UNCHANGED <<hostVer, gpuTimelineVer, destMemVer, inFlightCbs,
                 writeWhileGpuReading, concurrentHostRead, drawsOk>>

IdleAfterFailStop ==
  /\ failStop
  /\ Len(inFlightCbs) = 0
  /\ UNCHANGED vars

Next ==
  \/ PeLock
  \/ PeUnlockUpload
  \/ PeEnqueueDraw
  \/ WorkerProcessDraw
  \/ WorkerProcessUpload
  \/ WorkerCommitCb
  \/ GpuCompleteHeadCb
  \/ TriggerFailStop
  \/ IdleAfterFailStop

Spec == Init /\ [][Next]_vars

NoWriteWhileGpuReading == ~writeWhileGpuReading
NoConcurrentHostAndStagingRead == ~concurrentHostRead
StagingRetainedUntilGpuComplete ==
  RemainingRetained(activeCb, inFlightCbs) \subseteq retainedStagings
DrawsObserveExactVersion == drawsOk
ShutdownUnblocksWaiters == failStop => (~syncPending /\ ~hostLocked)
====
