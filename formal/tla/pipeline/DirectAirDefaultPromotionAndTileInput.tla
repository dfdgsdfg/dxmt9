---- MODULE DirectAirDefaultPromotionAndTileInput ----
EXTENDS Naturals

\* Formal safety model for Direct AIR default-ON promotion and expanded lowerings:
\*  1) Default-ON Direct AIR + Opt-Out/Fallback MSL Archive Isolation:
\*     - `ShaderVariantKey::airBackend` strictly separates Direct AIR and MSL
\*       pipeline artifacts inside the shared MTL4Archive.
\*  2) Subpass Fusion `[[color(k)]]` Logical-Slot Tile-Input Lowering:
\*     - A fused fragment sampler stage maps via `abi.fusedTileLogicalSlots[i]`
\*       to `air.render_target(slot)` and removes the sampler from texture bindings;
\*       mismatched logical slot binding causes tile read corruption.
\*  3) Fail-Closed MSL Fallback on FFP / Debug Override / AIR Emit Failure:
\*     - Unsupported or FFP shaders fall back to MslShaderPair with `airBackend=FALSE`
\*       and never publish a null/corrupt AIR pipeline.

CONSTANTS
  MaxSteps,
  FaultOmitAirBackendKey,
  FaultWrongTileLogicalSlot,
  FaultSkipMslFallback

ASSUME MaxSteps \in Nat /\ MaxSteps >= 1
ASSUME FaultOmitAirBackendKey \in BOOLEAN
ASSUME FaultWrongTileLogicalSlot \in BOOLEAN
ASSUME FaultSkipMslFallback \in BOOLEAN

LogicalSlots == {0, 1}
ShaderKinds == {"ProgAir", "ProgFusedTile", "FfpOrDebug"}

VARIABLES
  archiveEntryBackend,
  tileBoundSlot,
  tileExpectedSlot,
  lastCompiledKind,
  lastCompiledBackend,
  stepCount,
  archiveAliasFault,
  tileSlotFault,
  missingFallbackFault

vars == <<archiveEntryBackend, tileBoundSlot, tileExpectedSlot,
          lastCompiledKind, lastCompiledBackend, stepCount,
          archiveAliasFault, tileSlotFault, missingFallbackFault>>

TypeInvariant ==
  /\ archiveEntryBackend \in [0..1 -> {"Empty", "Air", "Msl"}]
  /\ tileBoundSlot \in LogicalSlots
  /\ tileExpectedSlot \in LogicalSlots
  /\ lastCompiledKind \in ShaderKinds
  /\ lastCompiledBackend \in {"None", "Air", "Msl"}
  /\ stepCount \in 0..MaxSteps
  /\ archiveAliasFault \in BOOLEAN
  /\ tileSlotFault \in BOOLEAN
  /\ missingFallbackFault \in BOOLEAN

Init ==
  /\ archiveEntryBackend = [k \in 0..1 |-> "Empty"]
  /\ tileBoundSlot = 0
  /\ tileExpectedSlot = 0
  /\ lastCompiledKind = "ProgAir"
  /\ lastCompiledBackend = "None"
  /\ stepCount = 0
  /\ archiveAliasFault = FALSE
  /\ tileSlotFault = FALSE
  /\ missingFallbackFault = FALSE

\* Compile a programmable shader under Default-ON Direct AIR or Opt-Out MSL.
CompileProgrammable(wantAir) ==
  /\ stepCount < MaxSteps
  /\ LET backend == IF wantAir THEN "Air" ELSE "Msl"
         keySlot == IF FaultOmitAirBackendKey THEN 0
                    ELSE IF wantAir THEN 1 ELSE 0
         existing == archiveEntryBackend[keySlot]
     IN
     /\ archiveAliasFault' = (archiveAliasFault \/ (existing /= "Empty" /\ existing /= backend))
     /\ archiveEntryBackend' = [archiveEntryBackend EXCEPT ![keySlot] = backend]
     /\ lastCompiledKind' = "ProgAir"
     /\ lastCompiledBackend' = backend
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<tileBoundSlot, tileExpectedSlot, tileSlotFault, missingFallbackFault>>

\* Compile a Subpass-Fusion shader reading fused tile input logical slot `s` in Direct AIR.
CompileFusedTileAir(expectedSlot) ==
  /\ stepCount < MaxSteps
  /\ LET emittedSlot == IF FaultWrongTileLogicalSlot THEN (1 - expectedSlot) ELSE expectedSlot
     IN
     /\ tileExpectedSlot' = expectedSlot
     /\ tileBoundSlot' = emittedSlot
     /\ tileSlotFault' = (tileSlotFault \/ (emittedSlot /= expectedSlot))
     /\ lastCompiledKind' = "ProgFusedTile"
     /\ lastCompiledBackend' = "Air"
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<archiveEntryBackend, archiveAliasFault, missingFallbackFault>>

\* Compile an FFP or debug-overridden shader under Default-ON Direct AIR -> fail-closed MSL fallback.
CompileFfpOrDebugFallback ==
  /\ stepCount < MaxSteps
  /\ IF FaultSkipMslFallback THEN
       /\ lastCompiledKind' = "FfpOrDebug"
       /\ lastCompiledBackend' = "None"
       /\ missingFallbackFault' = TRUE
       /\ stepCount' = stepCount + 1
       /\ UNCHANGED <<archiveEntryBackend, tileBoundSlot, tileExpectedSlot,
                      archiveAliasFault, tileSlotFault>>
     ELSE
       LET existing == archiveEntryBackend[0] IN
       /\ archiveAliasFault' = (archiveAliasFault \/ (existing /= "Empty" /\ existing /= "Msl"))
       /\ archiveEntryBackend' = [archiveEntryBackend EXCEPT ![0] = "Msl"]
       /\ lastCompiledKind' = "FfpOrDebug"
       /\ lastCompiledBackend' = "Msl"
       /\ stepCount' = stepCount + 1
       /\ UNCHANGED <<tileBoundSlot, tileExpectedSlot, tileSlotFault, missingFallbackFault>>

DoneStutter ==
  /\ stepCount = MaxSteps
  /\ UNCHANGED vars

Next ==
  \/ CompileProgrammable(TRUE)
  \/ CompileProgrammable(FALSE)
  \/ \E s \in LogicalSlots : CompileFusedTileAir(s)
  \/ CompileFfpOrDebugFallback
  \/ DoneStutter

Spec == Init /\ [][Next]_vars

NoCrossBackendArchiveAlias == ~archiveAliasFault
NoTileInputSlotMismatch ==
  (lastCompiledKind = "ProgFusedTile") => (tileBoundSlot = tileExpectedSlot)
NoDroppedUnsupportedFallback ==
  (lastCompiledKind = "FfpOrDebug") => (lastCompiledBackend = "Msl")

====
