---- MODULE SelectiveFp16AndAirDynamicBankSwitch ----
EXTENDS Naturals, TLC

\* Formal safety model for Phase 2A & 2B shader compiler invariants:
\*  1) Selective FP16 precision preservation across `emitSampleTransform`
\*     (`src/dxmt9/dxmt9_shader_runtime_abi.cpp`):
\*     `SampleTex` instructions tagged `PrecisionHint::Partial` preserve `Partial`
\*     through X8 alpha-one select lowering.
\*  2) Archive / PSO debug env key isolation for `DXMT9_SHADER_FP16`
\*     (`src/dxmt9/dxmt9_pipeline_cache.mm`):
\*     enabling/disabling `DXMT9_SHADER_FP16` produces distinct `debugEnvKey`s
\*     so FP16 and FP32 shader variants never alias in the PSO cache or archive.
\*  3) Direct AIR single-load pointer-select dynamic bank access
\*     (`src/dxmt9/dxmt9_shader_air_emitter.cpp`):
\*     dynamic `a0.x` relative constant access clamps index into `0..maxConstIdx`
\*     and selects one bank pointer before issuing a single `kFuncInstLoad`.

CONSTANTS
  EnforcePartialPrecisionPreservation,
  EnforceFp16EnvKeyIsolation,
  EnforceClampedSingleBankLoad

ASSUME EnforcePartialPrecisionPreservation \in BOOLEAN
ASSUME EnforceFp16EnvKeyIsolation \in BOOLEAN
ASSUME EnforceClampedSingleBankLoad \in BOOLEAN

MaxStep == 6

VARIABLES
  sampleWasPartial,
  fp16ToggleDiffers,
  rawIndexOutOfRange,
  stepCount,
  lostPartialPrecisionFault,
  fp16ArchiveAliasFault,
  oobOrMultiBankLoadFault

vars == <<
  sampleWasPartial, fp16ToggleDiffers, rawIndexOutOfRange,
  stepCount,
  lostPartialPrecisionFault, fp16ArchiveAliasFault, oobOrMultiBankLoadFault
>>

Init ==
  /\ sampleWasPartial \in BOOLEAN
  /\ fp16ToggleDiffers \in BOOLEAN
  /\ rawIndexOutOfRange \in BOOLEAN
  /\ stepCount = 0
  /\ lostPartialPrecisionFault = FALSE
  /\ fp16ArchiveAliasFault = FALSE
  /\ oobOrMultiBankLoadFault = FALSE

TypeOK ==
  /\ sampleWasPartial \in BOOLEAN
  /\ fp16ToggleDiffers \in BOOLEAN
  /\ rawIndexOutOfRange \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ lostPartialPrecisionFault \in BOOLEAN
  /\ fp16ArchiveAliasFault \in BOOLEAN
  /\ oobOrMultiBankLoadFault \in BOOLEAN

LowerSampleTransform ==
  /\ stepCount < MaxStep
  /\ LET preserved == IF EnforcePartialPrecisionPreservation THEN sampleWasPartial ELSE FALSE
         bad == sampleWasPartial /\ ~preserved
     IN
     /\ lostPartialPrecisionFault' = (lostPartialPrecisionFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<sampleWasPartial, fp16ToggleDiffers, rawIndexOutOfRange,
                    fp16ArchiveAliasFault, oobOrMultiBankLoadFault>>

ComputeDebugEnvKey ==
  /\ stepCount < MaxStep
  /\ LET keyDistinguished == IF EnforceFp16EnvKeyIsolation THEN fp16ToggleDiffers ELSE FALSE
         bad == fp16ToggleDiffers /\ ~keyDistinguished
     IN
     /\ fp16ArchiveAliasFault' = (fp16ArchiveAliasFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<sampleWasPartial, fp16ToggleDiffers, rawIndexOutOfRange,
                    lostPartialPrecisionFault, oobOrMultiBankLoadFault>>

EmitAirDynamicBankLoad ==
  /\ stepCount < MaxStep
  /\ LET clampedSingle == IF EnforceClampedSingleBankLoad THEN TRUE ELSE ~rawIndexOutOfRange
         bad == ~clampedSingle
     IN
     /\ oobOrMultiBankLoadFault' = (oobOrMultiBankLoadFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<sampleWasPartial, fp16ToggleDiffers, rawIndexOutOfRange,
                    lostPartialPrecisionFault, fp16ArchiveAliasFault>>

Done ==
  /\ stepCount >= MaxStep
  /\ UNCHANGED vars

Next ==
  \/ LowerSampleTransform
  \/ ComputeDebugEnvKey
  \/ EmitAirDynamicBankLoad
  \/ Done

Spec == Init /\ [][Next]_vars

NoLostPartialPrecision == ~lostPartialPrecisionFault
NoFp16ArchiveAlias == ~fp16ArchiveAliasFault
NoOutOfBoundsOrMultiBankLoad == ~oobOrMultiBankLoadFault

====
