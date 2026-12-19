// GENERATED FROM formal/specs/pe_tables.toml — DO NOT HAND-EDIT.
// Regenerate with: bash scripts/run_python.sh formal/generator/generate.py --write --tla
// point, result, action, accepted record, retryable, rollback, poison
DXMT9_PE_RECORDER_SETTLEMENT_ROW(CapacityPre, Succeeded, Continue, False, False, False, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(CapacityPre, FailedPreEffect, RetryUnattempted, False, True, False, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(CapacityPre, FailedEffectUnknown, PoisonFailStop, False, False, False, True)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(Emitter, Succeeded, KeepAccepted, True, False, False, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(Emitter, FailedPreEffect, RollbackEmitter, False, True, True, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(CapacityPost, Succeeded, Continue, True, False, False, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(CapacityPost, FailedPreEffect, KeepAccepted, True, True, False, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(CapacityPost, FailedEffectUnknown, PoisonFailStop, True, False, False, True)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(Bridge, Succeeded, Continue, True, False, False, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(Bridge, FailedPreEffect, RetryUnattempted, False, True, False, False)
DXMT9_PE_RECORDER_SETTLEMENT_ROW(Bridge, FailedEffectUnknown, PoisonFailStop, False, False, False, True)
