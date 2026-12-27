---- MODULE D3d8HandleStateBlockProtocol ----
EXTENDS Integers

\* Bounded temporal protocol model for F-D3D8-1.2 (R-D3D8-3.1..3.9, 5.1..5.7, 6.1, 11.2):
\* Tracks D3DFVF_RESERVED0 bit-0 handle/FVF discrimination, VS/PS handle lifetime,
\* StateBlock recording/capture/apply/delete lockstep with inner D3D9 shadows
\* (BaseVertexIndex, active VS/FVF), and SetRenderTarget(NULL, ds) RT preservation.
\*
\* Fault toggles drive named *.counterexample.cfg negative controls:
\*   - AllowDeleteLeavesBoundVs: DeleteVertexShader fails to clear active binding.
\*   - AllowApplySkipsBaseVertex: ApplyStateBlock updates inner D3D9 without D3D8 shadow.
\*   - AllowNullRtClobbersRt: SetRenderTarget(NULL, ds) clobbers inner D3D9 RT to slot 1.
\*   - AllowThresholdFvfBug: discriminates VS handle vs FVF using `h < 16` instead of bit 0.

CONSTANTS
  AllowDeleteLeavesBoundVs,
  AllowApplySkipsBaseVertex,
  AllowNullRtClobbersRt,
  AllowThresholdFvfBug

VsSlots == {1, 2}
ValidVsValues == {0, 2, 3, 5, 16}

VARIABLES
  vsLive,
  d8Vs,
  d9Vs,
  d8BaseVtx,
  d9BaseVtx,
  d8Rt,
  d9Rt,
  d8Ds,
  d9Ds,
  recording,
  recHasVs,
  recVs,
  recHasBaseVtx,
  recBaseVtx,
  sbLive,
  sbHasVs,
  sbVs,
  sbHasBaseVtx,
  sbBaseVtx,
  fvfDisjointOk

vars == <<vsLive, d8Vs, d9Vs, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
          recording, recHasVs, recVs, recHasBaseVtx, recBaseVtx,
          sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx, fvfDisjointOk>>

TypeOK ==
  /\ vsLive \in [VsSlots -> BOOLEAN]
  /\ d8Vs \in ValidVsValues
  /\ d9Vs \in ValidVsValues
  /\ d8BaseVtx \in 0..2
  /\ d9BaseVtx \in 0..2
  /\ d8Rt \in {1, 2}
  /\ d9Rt \in {1, 2}
  /\ d8Ds \in 0..1
  /\ d9Ds \in 0..1
  /\ recording \in BOOLEAN
  /\ recHasVs \in BOOLEAN
  /\ recVs \in ValidVsValues
  /\ recHasBaseVtx \in BOOLEAN
  /\ recBaseVtx \in 0..2
  /\ sbLive \in BOOLEAN
  /\ sbHasVs \in BOOLEAN
  /\ sbVs \in ValidVsValues
  /\ sbHasBaseVtx \in BOOLEAN
  /\ sbBaseVtx \in 0..2
  /\ fvfDisjointOk \in BOOLEAN

Init ==
  /\ vsLive = [s \in VsSlots |-> FALSE]
  /\ d8Vs = 0
  /\ d9Vs = 0
  /\ d8BaseVtx = 0
  /\ d9BaseVtx = 0
  /\ d8Rt = 1
  /\ d9Rt = 1
  /\ d8Ds = 0
  /\ d9Ds = 0
  /\ recording = FALSE
  /\ recHasVs = FALSE
  /\ recVs = 0
  /\ recHasBaseVtx = FALSE
  /\ recBaseVtx = 0
  /\ sbLive = FALSE
  /\ sbHasVs = FALSE
  /\ sbVs = 0
  /\ sbHasBaseVtx = FALSE
  /\ sbBaseVtx = 0
  /\ fvfDisjointOk = TRUE

CreateVs(s) ==
  /\ ~vsLive[s]
  /\ vsLive' = [vsLive EXCEPT ![s] = TRUE]
  /\ UNCHANGED <<d8Vs, d9Vs, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasVs, recVs, recHasBaseVtx, recBaseVtx,
                 sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx, fvfDisjointOk>>

DeleteVs(s) ==
  LET h == 2 * s + 1 IN
  /\ vsLive[s]
  /\ vsLive' = [vsLive EXCEPT ![s] = FALSE]
  /\ IF d8Vs = h /\ ~AllowDeleteLeavesBoundVs THEN
       /\ d8Vs' = 0
       /\ d9Vs' = 0
     ELSE
       /\ UNCHANGED <<d8Vs, d9Vs>>
  /\ IF sbLive /\ sbHasVs /\ sbVs = h THEN
       /\ sbHasVs' = FALSE
       /\ sbVs' = 0
     ELSE
       /\ UNCHANGED <<sbHasVs, sbVs>>
  /\ IF recording /\ recHasVs /\ recVs = h THEN
       /\ recHasVs' = FALSE
       /\ recVs' = 0
     ELSE
       /\ UNCHANGED <<recHasVs, recVs>>
  /\ UNCHANGED <<d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasBaseVtx, recBaseVtx,
                 sbLive, sbHasBaseVtx, sbBaseVtx, fvfDisjointOk>>

SetVsHandle(s) ==
  LET h == 2 * s + 1 IN
  /\ vsLive[s]
  /\ d8Vs' = h
  /\ d9Vs' = h
  /\ IF AllowThresholdFvfBug /\ h < 16 THEN
       fvfDisjointOk' = FALSE
     ELSE
       fvfDisjointOk' = fvfDisjointOk
  /\ IF recording THEN
       /\ recHasVs' = TRUE
       /\ recVs' = h
     ELSE
       /\ UNCHANGED <<recHasVs, recVs>>
  /\ UNCHANGED <<vsLive, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasBaseVtx, recBaseVtx,
                 sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx>>

SetFvf(f) ==
  /\ d8Vs' = f
  /\ d9Vs' = f
  /\ IF AllowThresholdFvfBug /\ f >= 16 THEN
       fvfDisjointOk' = FALSE
     ELSE
       fvfDisjointOk' = fvfDisjointOk
  /\ IF recording THEN
       /\ recHasVs' = TRUE
       /\ recVs' = f
     ELSE
       /\ UNCHANGED <<recHasVs, recVs>>
  /\ UNCHANGED <<vsLive, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasBaseVtx, recBaseVtx,
                 sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx>>

SetIndices(b) ==
  /\ d8BaseVtx' = b
  /\ d9BaseVtx' = b
  /\ IF recording THEN
       /\ recHasBaseVtx' = TRUE
       /\ recBaseVtx' = b
     ELSE
       /\ UNCHANGED <<recHasBaseVtx, recBaseVtx>>
  /\ UNCHANGED <<vsLive, d8Vs, d9Vs, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasVs, recVs,
                 sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx, fvfDisjointOk>>

SetRenderTarget(rt, ds) ==
  /\ d8Rt' = IF rt = 0 THEN d8Rt ELSE rt
  /\ d9Rt' = IF rt = 0 THEN (IF AllowNullRtClobbersRt THEN 1 ELSE d9Rt) ELSE rt
  /\ d8Ds' = ds
  /\ d9Ds' = ds
  /\ UNCHANGED <<vsLive, d8Vs, d9Vs, d8BaseVtx, d9BaseVtx,
                 recording, recHasVs, recVs, recHasBaseVtx, recBaseVtx,
                 sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx, fvfDisjointOk>>

CreateStateBlockAll ==
  /\ ~recording
  /\ ~sbLive
  /\ sbLive' = TRUE
  /\ sbHasVs' = TRUE
  /\ sbVs' = d8Vs
  /\ sbHasBaseVtx' = TRUE
  /\ sbBaseVtx' = d8BaseVtx
  /\ UNCHANGED <<vsLive, d8Vs, d9Vs, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasVs, recVs, recHasBaseVtx, recBaseVtx, fvfDisjointOk>>

BeginStateBlock ==
  /\ ~recording
  /\ recording' = TRUE
  /\ recHasVs' = FALSE
  /\ recVs' = 0
  /\ recHasBaseVtx' = FALSE
  /\ recBaseVtx' = 0
  /\ UNCHANGED <<vsLive, d8Vs, d9Vs, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx, fvfDisjointOk>>

EndStateBlock ==
  /\ recording
  /\ recording' = FALSE
  /\ sbLive' = TRUE
  /\ sbHasVs' = recHasVs
  /\ sbVs' = recVs
  /\ sbHasBaseVtx' = recHasBaseVtx
  /\ sbBaseVtx' = recBaseVtx
  /\ recHasVs' = FALSE
  /\ recVs' = 0
  /\ recHasBaseVtx' = FALSE
  /\ recBaseVtx' = 0
  /\ UNCHANGED <<vsLive, d8Vs, d9Vs, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds, fvfDisjointOk>>

ApplyStateBlock ==
  /\ ~recording
  /\ sbLive
  /\ IF sbHasVs /\ ((sbVs % 2 = 0) \/ vsLive[(sbVs - 1) \div 2]) THEN
       /\ d8Vs' = sbVs
       /\ d9Vs' = sbVs
     ELSE
       /\ UNCHANGED <<d8Vs, d9Vs>>
  /\ IF sbHasBaseVtx THEN
       /\ d8BaseVtx' = IF AllowApplySkipsBaseVertex THEN d8BaseVtx ELSE sbBaseVtx
       /\ d9BaseVtx' = sbBaseVtx
     ELSE
       /\ UNCHANGED <<d8BaseVtx, d9BaseVtx>>
  /\ UNCHANGED <<vsLive, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasVs, recVs, recHasBaseVtx, recBaseVtx,
                 sbLive, sbHasVs, sbVs, sbHasBaseVtx, sbBaseVtx, fvfDisjointOk>>

CaptureStateBlock ==
  /\ ~recording
  /\ sbLive
  /\ sbVs' = IF sbHasVs THEN d8Vs ELSE sbVs
  /\ sbBaseVtx' = IF sbHasBaseVtx THEN d8BaseVtx ELSE sbBaseVtx
  /\ UNCHANGED <<vsLive, d8Vs, d9Vs, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasVs, recVs, recHasBaseVtx, recBaseVtx,
                 sbLive, sbHasVs, sbHasBaseVtx, fvfDisjointOk>>

DeleteStateBlock ==
  /\ ~recording
  /\ sbLive
  /\ sbLive' = FALSE
  /\ sbHasVs' = FALSE
  /\ sbVs' = 0
  /\ sbHasBaseVtx' = FALSE
  /\ sbBaseVtx' = 0
  /\ UNCHANGED <<vsLive, d8Vs, d9Vs, d8BaseVtx, d9BaseVtx, d8Rt, d9Rt, d8Ds, d9Ds,
                 recording, recHasVs, recVs, recHasBaseVtx, recBaseVtx, fvfDisjointOk>>

Next ==
  \/ \E s \in VsSlots : CreateVs(s) \/ DeleteVs(s) \/ SetVsHandle(s)
  \/ \E f \in {2, 16} : SetFvf(f)
  \/ \E b \in 0..2 : SetIndices(b)
  \/ \E rt \in {0, 1, 2}, ds \in 0..1 : SetRenderTarget(rt, ds)
  \/ CreateStateBlockAll
  \/ BeginStateBlock
  \/ EndStateBlock
  \/ ApplyStateBlock
  \/ CaptureStateBlock
  \/ DeleteStateBlock

Spec == Init /\ [][Next]_vars

SpecProgress ==
  /\ Init
  /\ [][Next]_vars
  /\ WF_vars(EndStateBlock)
  /\ SF_vars(DeleteStateBlock)
  /\ \A s \in VsSlots : WF_vars(DeleteVs(s))

HandleFvfDisjoint == fvfDisjointOk

NoDanglingBoundShader ==
  (d8Vs % 2 = 1) => vsLive[(d8Vs - 1) \div 2]

ShadowMatchesInnerD3d9 ==
  /\ d8Vs = d9Vs
  /\ d8BaseVtx = d9BaseVtx
  /\ d8Rt = d9Rt
  /\ d8Ds = d9Ds

StateBlockRecordingWellFormed ==
  /\ (~sbLive) => (~sbHasVs /\ ~sbHasBaseVtx)
  /\ (~recording) => (~recHasVs /\ ~recHasBaseVtx)

EventuallyCleanTeardown ==
  /\ (recording ~> ~recording)
  /\ (sbLive ~> ~sbLive)
  /\ (\A s \in VsSlots : vsLive[s] ~> ~vsLive[s])

====
