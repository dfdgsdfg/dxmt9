---- MODULE ComputeEncoderCoalescing ----
EXTENDS Naturals, TLC

\* Formal safety model for Track 1: Coalesced MTL4ComputeCommandEncoder
\* intra-encoder RAW/WAW/WAR subresource barrier FSM
\* (`src/dxmt9/metal/dxmt9_direct_metal_ops.mm`: ensureActiveComputeEncoder).
\*
\* Guarantees:
\*  1) Zero submask fails closed to all-subresources overlap check.
\*  2) Overlapping RAW/WAW emits device-visibility barrier and clears both
\*     active read and written sets.
\*  3) Overlapping WAR emits execution-only barrier, clears active read set,
\*     and PRESERVES active written set so subsequent RAW/WAW hazards are caught.

CONSTANTS
  SkipRawWawBarrier,
  WarDropsWrittenSet,
  ZeroSubmaskNotAll

ASSUME SkipRawWawBarrier \in BOOLEAN
ASSUME WarDropsWrittenSet \in BOOLEAN
ASSUME ZeroSubmaskNotAll \in BOOLEAN

VARIABLES
  writtenPending,   \* BOOLEAN: subresource written inside open compute encoder
  readPending,      \* BOOLEAN: subresource read inside open compute encoder
  rawWawFault,      \* BOOLEAN
  warDropFault,     \* BOOLEAN
  zeroMaskFault     \* BOOLEAN

vars == << writtenPending, readPending, rawWawFault, warDropFault, zeroMaskFault >>

Init ==
  /\ writtenPending = FALSE
  /\ readPending = FALSE
  /\ rawWawFault = FALSE
  /\ warDropFault = FALSE
  /\ zeroMaskFault = FALSE

WriteZeroSubmask ==
  /\ ~writtenPending
  /\ IF ZeroSubmaskNotAll
     THEN /\ zeroMaskFault' = TRUE
          /\ writtenPending' = FALSE
     ELSE /\ zeroMaskFault' = zeroMaskFault
          /\ writtenPending' = TRUE
  /\ UNCHANGED << readPending, rawWawFault, warDropFault >>

ReadSameTex ==
  /\ ~readPending
  /\ IF writtenPending /\ SkipRawWawBarrier
     THEN /\ rawWawFault' = TRUE
          /\ readPending' = TRUE
          /\ writtenPending' = writtenPending
     ELSE IF writtenPending
     THEN /\ rawWawFault' = rawWawFault
          /\ readPending' = TRUE
          /\ writtenPending' = FALSE
     ELSE /\ rawWawFault' = rawWawFault
          /\ readPending' = TRUE
          /\ writtenPending' = writtenPending
  /\ UNCHANGED << warDropFault, zeroMaskFault >>

WriteAfterRead ==
  /\ readPending
  /\ IF WarDropsWrittenSet /\ writtenPending
     THEN /\ warDropFault' = TRUE
          /\ writtenPending' = FALSE
     ELSE /\ warDropFault' = warDropFault
          /\ writtenPending' = TRUE
  /\ readPending' = FALSE
  /\ UNCHANGED << rawWawFault, zeroMaskFault >>

CloseEncoder ==
  /\ (writtenPending \/ readPending)
  /\ writtenPending' = FALSE
  /\ readPending' = FALSE
  /\ UNCHANGED << rawWawFault, warDropFault, zeroMaskFault >>

Next ==
  \/ WriteZeroSubmask
  \/ ReadSameTex
  \/ WriteAfterRead
  \/ CloseEncoder

Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ writtenPending \in BOOLEAN
  /\ readPending \in BOOLEAN
  /\ rawWawFault \in BOOLEAN
  /\ warDropFault \in BOOLEAN
  /\ zeroMaskFault \in BOOLEAN

NoIntraRawWawHazard == ~rawWawFault
WarPreservesWrittenSet == ~warDropFault
ZeroSubmaskCoversAll == ~zeroMaskFault

====
