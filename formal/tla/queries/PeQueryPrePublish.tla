---- MODULE PeQueryPrePublish ----
EXTENDS Naturals, TLC

(*
  Bounded model of pending-chunk pre-publication on GetData(D3DGETDATA_FLUSH)
  coupled with exact query-sequence flush targeting (`lastQueryPublishedSeq`),
  fallback non-ring query commits (`PublishFallbackQ2`), and per-slot Unix
  ingress flush acknowledgement (`slotMap[requestedFlush]`).

  Chunk A (producerSeq = 1, chunkSeq = 1) contains query Q1.
  Optional fallback Chunk Q2 (non-ring commit) advances admittedChunkSeq without
  advancing producerSeq, sets lastCommitUsedSharedRing = FALSE, and must clear
  lastQueryPublishedSeq to 0 so a subsequent non-query shared-ring Chunk B
  cannot leave lastQueryPublishedSeq pointing at Chunk A and underflush Q2.
  Chunk B (producerSeq = 2) holds unrelated work (>= kQueryPrePublishMinRecords)
  and optionally carries a pending occlusion hint group (`groupPending`).
*)
CONSTANT Mutation
ASSUME Mutation \in {
  "None",
  "NonFlushPublish",
  "BumpFlushToChunkB",
  "SplitOcclusionGroup",
  "StaleFallbackQuerySeq"
}

Queries == {"Q1", "Q2"}
VARIABLES
  producerSeq, lastQueryPublishedSeq, requestedFlush,
  consumerSeq, ackedFlush, flushThroughSeq,
  admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
  q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
  chunkAPublished, chunkBPending, chunkBPublished, groupPending,
  chunkAEncoded, chunkBEncoded,
  cbASubmitted, cbADone, cbBSubmitted,
  queryFlushed, queryReady,
  badNonFlushPublish, badGroupSplit

vars == <<
  producerSeq, lastQueryPublishedSeq, requestedFlush,
  consumerSeq, ackedFlush, flushThroughSeq,
  admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
  q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
  chunkAPublished, chunkBPending, chunkBPublished, groupPending,
  chunkAEncoded, chunkBEncoded,
  cbASubmitted, cbADone, cbBSubmitted,
  queryFlushed, queryReady,
  badNonFlushPublish, badGroupSplit
>>

Init ==
  /\ producerSeq = 0
  /\ lastQueryPublishedSeq = 0
  /\ requestedFlush = 0
  /\ consumerSeq = 0
  /\ ackedFlush = 0
  /\ flushThroughSeq = 0
  /\ admittedChunkSeq = 0
  /\ slotMap = [p \in 1..2 |-> 0]
  /\ lastCommitUsedSharedRing = FALSE
  /\ q2FallbackPublished = FALSE
  /\ q2ChunkSeq = 0
  /\ q2Flushed = FALSE
  /\ q2FlushedViaRing = FALSE
  /\ q2Ready = FALSE
  /\ chunkAPublished = FALSE
  /\ chunkBPending \in BOOLEAN
  /\ chunkBPublished = FALSE
  /\ groupPending \in BOOLEAN
  /\ chunkAEncoded = FALSE
  /\ chunkBEncoded = FALSE
  /\ cbASubmitted = FALSE
  /\ cbADone = FALSE
  /\ cbBSubmitted = FALSE
  /\ queryFlushed = [q \in Queries |-> FALSE]
  /\ queryReady = [q \in Queries |-> FALSE]
  /\ badNonFlushPublish = FALSE
  /\ badGroupSplit = FALSE

PublishChunkA ==
  /\ ~chunkAPublished
  /\ chunkAPublished' = TRUE
  /\ producerSeq' = 1
  /\ lastQueryPublishedSeq' = 1
  /\ admittedChunkSeq' = 1
  /\ slotMap' = [slotMap EXCEPT ![1] = 1]
  /\ lastCommitUsedSharedRing' = TRUE
  /\ UNCHANGED <<
       requestedFlush, consumerSeq, ackedFlush, flushThroughSeq,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbADone, cbBSubmitted,
       queryFlushed, queryReady,
       badNonFlushPublish, badGroupSplit
     >>

PublishFallbackQ2 ==
  /\ chunkAPublished
  /\ ~q2FallbackPublished
  /\ LET nextChunk == admittedChunkSeq + 1
     IN /\ q2FallbackPublished' = TRUE
        /\ q2ChunkSeq' = nextChunk
        /\ admittedChunkSeq' = nextChunk
        /\ lastCommitUsedSharedRing' = FALSE
        /\ lastQueryPublishedSeq' = IF Mutation = "StaleFallbackQuerySeq"
                                    THEN lastQueryPublishedSeq
                                    ELSE 0
        /\ UNCHANGED <<
             producerSeq, requestedFlush, consumerSeq, ackedFlush, flushThroughSeq,
             slotMap, q2Flushed, q2FlushedViaRing, q2Ready,
             chunkAPublished, chunkBPending, chunkBPublished, groupPending,
             chunkAEncoded, chunkBEncoded,
             cbASubmitted, cbADone, cbBSubmitted,
             queryFlushed, queryReady,
             badNonFlushPublish, badGroupSplit
           >>

TargetFlushSeq ==
  IF Mutation = "BumpFlushToChunkB" THEN producerSeq
  ELSE IF lastQueryPublishedSeq > 0 /\ lastQueryPublishedSeq <= producerSeq
       THEN lastQueryPublishedSeq
       ELSE producerSeq

CanPrePublishChunkB ==
  /\ chunkAPublished
  /\ chunkBPending
  /\ ~chunkBPublished
  /\ (Mutation = "SplitOcclusionGroup" \/ ~groupPending)

PollFlush(q) ==
  /\ chunkAPublished
  /\ ~queryReady[q]
  /\ LET target == TargetFlushSeq
         doPrePub == CanPrePublishChunkB
         nextReq == IF target > requestedFlush THEN target ELSE requestedFlush
         nextChunk == admittedChunkSeq + 1
     IN /\ requestedFlush' = nextReq
        /\ queryFlushed' = [queryFlushed EXCEPT ![q] = TRUE]
        /\ chunkBPublished' = (chunkBPublished \/ doPrePub)
        /\ chunkBPending' = (IF doPrePub THEN FALSE ELSE chunkBPending)
        /\ producerSeq' = (IF doPrePub THEN 2 ELSE producerSeq)
        /\ admittedChunkSeq' = (IF doPrePub THEN nextChunk ELSE admittedChunkSeq)
        /\ slotMap' = (IF doPrePub THEN [slotMap EXCEPT ![2] = nextChunk] ELSE slotMap)
        /\ lastCommitUsedSharedRing' = (IF doPrePub THEN TRUE ELSE lastCommitUsedSharedRing)
        /\ badGroupSplit' = (badGroupSplit \/ (doPrePub /\ groupPending))
        /\ UNCHANGED <<
             lastQueryPublishedSeq, consumerSeq, ackedFlush, flushThroughSeq,
             q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
             chunkAPublished, groupPending,
             chunkAEncoded, chunkBEncoded,
             cbASubmitted, cbADone, cbBSubmitted,
             queryReady, badNonFlushPublish
           >>

PollFlushQ2 ==
  /\ q2FallbackPublished
  /\ ~q2Ready
  /\ IF lastCommitUsedSharedRing
     THEN LET target == TargetFlushSeq
              nextReq == IF target > requestedFlush THEN target ELSE requestedFlush
          IN /\ requestedFlush' = nextReq
             /\ q2Flushed' = TRUE
             /\ q2FlushedViaRing' = TRUE
             /\ UNCHANGED <<
                  producerSeq, lastQueryPublishedSeq, consumerSeq, ackedFlush, flushThroughSeq,
                  admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
                  q2FallbackPublished, q2ChunkSeq, q2Ready,
                  chunkAPublished, chunkBPending, chunkBPublished, groupPending,
                  chunkAEncoded, chunkBEncoded,
                  cbASubmitted, cbADone, cbBSubmitted,
                  queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
                >>
     ELSE /\ flushThroughSeq' = IF q2ChunkSeq > flushThroughSeq
                                THEN q2ChunkSeq ELSE flushThroughSeq
          /\ q2Flushed' = TRUE
          /\ UNCHANGED <<
               producerSeq, lastQueryPublishedSeq, requestedFlush, consumerSeq, ackedFlush,
               admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
               q2FallbackPublished, q2ChunkSeq, q2FlushedViaRing, q2Ready,
               chunkAPublished, chunkBPending, chunkBPublished, groupPending,
               chunkAEncoded, chunkBEncoded,
               cbASubmitted, cbADone, cbBSubmitted,
               queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
             >>

PollNonFlush(q) ==
  /\ chunkAPublished
  /\ ~queryReady[q]
  /\ IF Mutation = "NonFlushPublish" /\ CanPrePublishChunkB
     THEN LET nextChunk == admittedChunkSeq + 1
          IN /\ chunkBPublished' = TRUE
             /\ chunkBPending' = FALSE
             /\ producerSeq' = 2
             /\ admittedChunkSeq' = nextChunk
             /\ slotMap' = [slotMap EXCEPT ![2] = nextChunk]
             /\ lastCommitUsedSharedRing' = TRUE
             /\ badNonFlushPublish' = TRUE
             /\ UNCHANGED <<
                  lastQueryPublishedSeq, requestedFlush, consumerSeq, ackedFlush,
                  flushThroughSeq, q2FallbackPublished, q2ChunkSeq, q2Flushed,
                  q2FlushedViaRing, q2Ready, chunkAPublished, groupPending,
                  chunkAEncoded, chunkBEncoded,
                  cbASubmitted, cbADone, cbBSubmitted,
                  queryFlushed, queryReady, badGroupSplit
                >>
     ELSE UNCHANGED vars

IngestSlot ==
  /\ consumerSeq < producerSeq
  /\ consumerSeq' = consumerSeq + 1
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       ackedFlush, flushThroughSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbADone, cbBSubmitted,
       queryFlushed, queryReady,
       badNonFlushPublish, badGroupSplit
     >>

SyncSharedFlush ==
  /\ requestedFlush > ackedFlush
  /\ consumerSeq >= requestedFlush
  /\ ackedFlush' = requestedFlush
  /\ LET targetChunk == slotMap[requestedFlush]
     IN flushThroughSeq' = IF targetChunk > flushThroughSeq
                           THEN targetChunk ELSE flushThroughSeq
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush, consumerSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbADone, cbBSubmitted,
       queryFlushed, queryReady,
       badNonFlushPublish, badGroupSplit
     >>

EncodeChunkA ==
  /\ consumerSeq >= 1
  /\ ~chunkAEncoded
  /\ chunkAEncoded' = TRUE
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       consumerSeq, ackedFlush, flushThroughSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkBEncoded, cbASubmitted, cbADone, cbBSubmitted,
       queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
     >>

SubmitCbA ==
  /\ chunkAEncoded
  /\ ~cbASubmitted
  /\ flushThroughSeq >= 1
  /\ cbASubmitted' = TRUE
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       consumerSeq, ackedFlush, flushThroughSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbADone, cbBSubmitted,
       queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
     >>

CompleteCbA ==
  /\ cbASubmitted
  /\ ~cbADone
  /\ cbADone' = TRUE
  /\ queryReady' = [q \in Queries |-> TRUE]
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       consumerSeq, ackedFlush, flushThroughSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbBSubmitted,
       queryFlushed, badNonFlushPublish, badGroupSplit
     >>

CompleteFallbackQ2 ==
  /\ q2FallbackPublished
  /\ ~q2Ready
  /\ cbASubmitted
  /\ flushThroughSeq >= q2ChunkSeq
  /\ q2Ready' = TRUE
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       consumerSeq, ackedFlush, flushThroughSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbADone, cbBSubmitted,
       queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
     >>

EncodeChunkB ==
  /\ chunkAEncoded
  /\ consumerSeq >= 2
  /\ ~chunkBEncoded
  /\ chunkBEncoded' = TRUE
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       consumerSeq, ackedFlush, flushThroughSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, cbASubmitted, cbADone, cbBSubmitted,
       queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
     >>

SubmitCbB ==
  /\ chunkBEncoded
  /\ cbASubmitted
  /\ ~cbBSubmitted
  /\ cbBSubmitted' = TRUE
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       consumerSeq, ackedFlush, flushThroughSeq,
       admittedChunkSeq, slotMap, lastCommitUsedSharedRing,
       q2FallbackPublished, q2ChunkSeq, q2Flushed, q2FlushedViaRing, q2Ready,
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbADone,
       queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
     >>

Next ==
  \/ PublishChunkA
  \/ PublishFallbackQ2
  \/ (\E q \in Queries : PollFlush(q) \/ PollNonFlush(q))
  \/ PollFlushQ2
  \/ IngestSlot
  \/ SyncSharedFlush
  \/ EncodeChunkA
  \/ SubmitCbA
  \/ CompleteCbA
  \/ CompleteFallbackQ2
  \/ EncodeChunkB
  \/ SubmitCbB

Spec == Init /\ [][Next]_vars

ProgressSpec ==
  /\ Spec
  /\ WF_vars(IngestSlot)
  /\ WF_vars(SyncSharedFlush)
  /\ WF_vars(EncodeChunkA)
  /\ WF_vars(SubmitCbA)
  /\ WF_vars(CompleteCbA)
  /\ WF_vars(CompleteFallbackQ2)
  /\ WF_vars(EncodeChunkB)
  /\ WF_vars(SubmitCbB)

TypeOK ==
  /\ producerSeq \in 0..2
  /\ lastQueryPublishedSeq \in 0..1
  /\ requestedFlush \in 0..2
  /\ consumerSeq \in 0..2
  /\ ackedFlush \in 0..2
  /\ flushThroughSeq \in 0..3
  /\ admittedChunkSeq \in 0..3
  /\ slotMap \in [1..2 -> 0..3]
  /\ lastCommitUsedSharedRing \in BOOLEAN
  /\ q2FallbackPublished \in BOOLEAN
  /\ q2ChunkSeq \in 0..3
  /\ q2Flushed \in BOOLEAN
  /\ q2FlushedViaRing \in BOOLEAN
  /\ q2Ready \in BOOLEAN
  /\ chunkAPublished \in BOOLEAN
  /\ chunkBPending \in BOOLEAN
  /\ chunkBPublished \in BOOLEAN
  /\ groupPending \in BOOLEAN
  /\ chunkAEncoded \in BOOLEAN
  /\ chunkBEncoded \in BOOLEAN
  /\ cbASubmitted \in BOOLEAN
  /\ cbADone \in BOOLEAN
  /\ cbBSubmitted \in BOOLEAN
  /\ queryFlushed \in [Queries -> BOOLEAN]
  /\ queryReady \in [Queries -> BOOLEAN]
  /\ badNonFlushPublish \in BOOLEAN
  /\ badGroupSplit \in BOOLEAN

NonFlushNeverPublishes == ~badNonFlushPublish
GroupNeverSplit == ~badGroupSplit
ChunkBNotForcedCommit == ~q2FallbackPublished => requestedFlush <= 1
FallbackQueryNeverUnderflushed ==
  q2FlushedViaRing => (requestedFlush > 0 /\ slotMap[requestedFlush] >= q2ChunkSeq)
QueryCoverageSound == \A q \in Queries : queryFlushed[q] => requestedFlush >= 1
NoEarlyResult == \A q \in Queries : queryReady[q] => (cbASubmitted /\ cbADone)

Safety ==
  /\ TypeOK
  /\ NonFlushNeverPublishes
  /\ GroupNeverSplit
  /\ ChunkBNotForcedCommit
  /\ FallbackQueryNeverUnderflushed
  /\ QueryCoverageSound
  /\ NoEarlyResult

QueryEventuallyCompletes ==
  (\A q \in Queries : queryFlushed[q] ~> queryReady[q]) /\
  (q2Flushed ~> q2Ready)
ChunkBEventuallyPreEncoded == (chunkBPublished /\ chunkAEncoded) ~> chunkBEncoded
====
