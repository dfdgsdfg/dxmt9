// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.
// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla
// phase, event, next, action, guard
DXMT9_PE_COMMIT_ROW(Any, ExplicitDiscard, Discarded, DiscardAll, NotDiscarded)
DXMT9_PE_COMMIT_ROW(Any, DeviceReset, Discarded, DiscardAll, NotDiscarded)
DXMT9_PE_COMMIT_ROW(Unsealed, SealAccepted, Sealed, Seal, None)
DXMT9_PE_COMMIT_ROW(Unsealed, SealFailed, Unsealed, Retry, None)
DXMT9_PE_COMMIT_ROW(Sealed, BridgeAccepted, Accepted, AcceptCommand, None)
DXMT9_PE_COMMIT_ROW(Sealed, BridgePreEffectFailed, Sealed, Retry, None)
DXMT9_PE_COMMIT_ROW(Sealed, BridgeEffectUnknown, Poisoned, FailStop, None)
DXMT9_PE_COMMIT_ROW(Accepted, DrainPending, Draining, BeginDrain, None)
DXMT9_PE_COMMIT_ROW(Draining, DrainComplete, Drained, FinishDrain, AllDrained)
DXMT9_PE_COMMIT_ROW(Drained, BuilderReset, Reset, ResetBuilder, None)
DXMT9_PE_COMMIT_ROW(Reset, WarmEpochAdvance, WarmAdvanced, AdvanceWarmEpoch, None)
DXMT9_PE_COMMIT_ROW(WarmAdvanced, DrainComplete, Unsealed, NoOp, None)
