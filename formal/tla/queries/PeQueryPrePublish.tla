---- MODULE PeQueryPrePublish ----
EXTENDS Naturals, TLC

(*
  Bounded model of pending-chunk pre-publication on GetData(D3DGETDATA_FLUSH)
  coupled with exact query-sequence flush targeting (`lastQueryPublishedSeq`)
  and per-slot Unix ingress flush acknowledgement.

  Chunk A (producerSeq = 1) contains queries Q1 and Q2.
  Chunk B (producerSeq = 2) holds unrelated work (>= kQueryPrePublishMinRecords)
  and optionally carries a pending occlusion hint group (`groupPending`).
  Pre-publishing Chunk B lets the encode worker ingest and encode Chunk B behind
  CB_A without raising requestedFlushProducerSeq beyond Chunk A.
*)
CONSTANT Mutation
ASSUME Mutation \in {"None", "NonFlushPublish", "BumpFlushToChunkB", "SplitOcclusionGroup"}

Queries == {"Q1", "Q2"}
VARIABLES
  producerSeq, lastQueryPublishedSeq, requestedFlush,
  consumerSeq, ackedFlush, flushThroughSeq,
  chunkAPublished, chunkBPending, chunkBPublished, groupPending,
  chunkAEncoded, chunkBEncoded,
  cbASubmitted, cbADone, cbBSubmitted,
  queryFlushed, queryReady,
  badNonFlushPublish, badGroupSplit

vars == <<
  producerSeq, lastQueryPublishedSeq, requestedFlush,
  consumerSeq, ackedFlush, flushThroughSeq,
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
  /\ UNCHANGED <<
       requestedFlush, consumerSeq, ackedFlush, flushThroughSeq,
       chunkBPending, chunkBPublished, groupPending,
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
     IN /\ requestedFlush' = nextReq
        /\ queryFlushed' = [queryFlushed EXCEPT ![q] = TRUE]
        /\ chunkBPublished' = (chunkBPublished \/ doPrePub)
        /\ chunkBPending' = (IF doPrePub THEN FALSE ELSE chunkBPending)
        /\ producerSeq' = (IF doPrePub THEN 2 ELSE producerSeq)
        /\ badGroupSplit' = (badGroupSplit \/ (doPrePub /\ groupPending))
        /\ UNCHANGED <<
             lastQueryPublishedSeq, consumerSeq, ackedFlush, flushThroughSeq,
             chunkAPublished, groupPending,
             chunkAEncoded, chunkBEncoded,
             cbASubmitted, cbADone, cbBSubmitted,
             queryReady, badNonFlushPublish
           >>

PollNonFlush(q) ==
  /\ chunkAPublished
  /\ ~queryReady[q]
  /\ IF Mutation = "NonFlushPublish" /\ CanPrePublishChunkB
     THEN /\ chunkBPublished' = TRUE
          /\ chunkBPending' = FALSE
          /\ producerSeq' = 2
          /\ badNonFlushPublish' = TRUE
          /\ UNCHANGED <<
               lastQueryPublishedSeq, requestedFlush, consumerSeq, ackedFlush,
               flushThroughSeq, chunkAPublished, groupPending,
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
  /\ flushThroughSeq' = IF requestedFlush > flushThroughSeq
                        THEN requestedFlush ELSE flushThroughSeq
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush, consumerSeq,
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
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbBSubmitted,
       queryFlushed, badNonFlushPublish, badGroupSplit
     >>

EncodeChunkB ==
  /\ chunkAEncoded
  /\ consumerSeq >= 2
  /\ ~chunkBEncoded
  /\ chunkBEncoded' = TRUE
  /\ UNCHANGED <<
       producerSeq, lastQueryPublishedSeq, requestedFlush,
       consumerSeq, ackedFlush, flushThroughSeq,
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
       chunkAPublished, chunkBPending, chunkBPublished, groupPending,
       chunkAEncoded, chunkBEncoded,
       cbASubmitted, cbADone,
       queryFlushed, queryReady, badNonFlushPublish, badGroupSplit
     >>

Next ==
  \/ PublishChunkA
  \/ (\E q \in Queries : PollFlush(q) \/ PollNonFlush(q))
  \/ IngestSlot
  \/ SyncSharedFlush
  \/ EncodeChunkA
  \/ SubmitCbA
  \/ CompleteCbA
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
  /\ WF_vars(EncodeChunkB)
  /\ WF_vars(SubmitCbB)

TypeOK ==
  /\ producerSeq \in 0..2
  /\ lastQueryPublishedSeq \in 0..1
  /\ requestedFlush \in 0..2
  /\ consumerSeq \in 0..2
  /\ ackedFlush \in 0..2
  /\ flushThroughSeq \in 0..2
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
ChunkBNotForcedCommit == requestedFlush <= 1
QueryCoverageSound == \A q \in Queries : queryFlushed[q] => requestedFlush >= 1
NoEarlyResult == \A q \in Queries : queryReady[q] => (cbASubmitted /\ cbADone)

Safety ==
  /\ TypeOK
  /\ NonFlushNeverPublishes
  /\ GroupNeverSplit
  /\ ChunkBNotForcedCommit
  /\ QueryCoverageSound
  /\ NoEarlyResult

QueryEventuallyCompletes == \A q \in Queries : queryFlushed[q] ~> queryReady[q]
ChunkBEventuallyPreEncoded == (chunkBPublished /\ chunkAEncoded) ~> chunkBEncoded
====
