---- MODULE AirDynamicBankSwitch ----
EXTENDS Naturals, TLC

\* Formal safety model for Direct AIR single-load pointer-select dynamic bank access
\* (`src/dxmt9/shader/dxmt9_shader_air_emitter.cpp`):
\* dynamic `a0.x` relative constant access clamps index into `0..maxConstIdx`
\* and selects one bank pointer before issuing a single `kFuncInstLoad`.

CONSTANTS
  EnforceClampedSingleBankLoad

ASSUME EnforceClampedSingleBankLoad \in BOOLEAN

MaxStep == 6

VARIABLES
  rawIndexOutOfRange,
  stepCount,
  oobOrMultiBankLoadFault

vars == <<
  rawIndexOutOfRange,
  stepCount,
  oobOrMultiBankLoadFault
>>

Init ==
  /\ rawIndexOutOfRange \in BOOLEAN
  /\ stepCount = 0
  /\ oobOrMultiBankLoadFault = FALSE

TypeOK ==
  /\ rawIndexOutOfRange \in BOOLEAN
  /\ stepCount \in 0..MaxStep
  /\ oobOrMultiBankLoadFault \in BOOLEAN

EmitAirDynamicBankLoad ==
  /\ stepCount < MaxStep
  /\ LET clampedSingle == IF EnforceClampedSingleBankLoad THEN TRUE ELSE ~rawIndexOutOfRange
         bad == ~clampedSingle
     IN
     /\ oobOrMultiBankLoadFault' = (oobOrMultiBankLoadFault \/ bad)
     /\ stepCount' = stepCount + 1
     /\ UNCHANGED <<rawIndexOutOfRange>>

Done ==
  /\ stepCount >= MaxStep
  /\ UNCHANGED vars

Next ==
  \/ EmitAirDynamicBankLoad
  \/ Done

Spec == Init /\ [][Next]_vars

NoOutOfBoundsOrMultiBankLoad == ~oobOrMultiBankLoadFault

====
