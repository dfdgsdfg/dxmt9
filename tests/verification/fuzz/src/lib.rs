// SPDX-License-Identifier: LGPL-2.1-or-later
//! Standalone seeded discovery scaffold, not a vendored upstream Ephyra engine.
pub mod replay;

/// Each named counter represents an observed outcome in this campaign.
#[macro_export]
macro_rules! require_hits {
    ($seed:expr, $cases:expr, $($counter:ident),+ $(,)?) => {
        $(assert!($counter > 0, "incomplete campaign: seed={} cases={} missing {}",
                  $seed, $cases, stringify!($counter));)+
    };
}

#[test]
#[should_panic(expected = "missing retired")]
fn missing_outcome_cannot_pass() {
    let (queued, retired) = (1, 0);
    require_hits!(7, 1, queued, retired);
}

pub fn case_count(value: Option<&String>, default: usize) -> usize {
    let cases = value.map(|s| s.parse().expect("case count")).unwrap_or(default);
    assert!(cases > 0, "positive case count required");
    cases
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ResultCounters {
    pub valid: u32,
    pub error_class: u32,
    pub pre_effect_ok: u32,
    pub ub_check: u32,
    pub steps: u64,
}

#[link(name = "dxmt9_ephyra_v2_validator")]
extern "C" {
    fn dxmt9_ephyra_v2_validator(bytes: *const u8, size: usize, version: u32,
                                record_count: u32, handle_count: u32) -> ResultCounters;
}

pub fn validate(bytes: &[u8], records: u32, handles: u32) -> ResultCounters {
    // Wire tables require 8-byte alignment; Vec<u8> does not promise that.
    let mut aligned = vec![0u64; bytes.len().div_ceil(8)];
    unsafe {
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), aligned.as_mut_ptr().cast(), bytes.len());
        dxmt9_ephyra_v2_validator(aligned.as_ptr().cast(), bytes.len(), 2, records, handles)
    }
}

/// Structured state-machine command ABI; selectors are bounded by the C++ adapter.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DirectCommand {
    pub op: u32, pub kind: u32, pub slot: u32, pub selector: u32,
    pub value: u32, pub count: u32, pub flags: u32,
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct DirectResult {
    pub steps: u64, pub draws: u64, pub hazards: u64, pub warm_heap_allocs: u64,
    pub error: u32, pub failed_step: u32,
}
#[link(name = "dxmt9_ephyra_direct_state")]
extern "C" {
    fn dxmt9_ephyra_direct_state(commands: *const DirectCommand, count: usize) -> DirectResult;
    fn dxmt9_ephyra_direct_state_create() -> *mut std::ffi::c_void;
    fn dxmt9_ephyra_direct_state_step(session: *mut std::ffi::c_void, command: DirectCommand) -> DirectResult;
    fn dxmt9_ephyra_direct_state_destroy(session: *mut std::ffi::c_void);
}
pub fn direct_sequence(commands: &[DirectCommand]) -> DirectResult {
    unsafe { dxmt9_ephyra_direct_state(commands.as_ptr(), commands.len()) }
}
pub struct DirectSession(*mut std::ffi::c_void);
impl Default for DirectSession {
    fn default() -> Self { Self(unsafe { dxmt9_ephyra_direct_state_create() }) }
}
impl DirectSession {
    pub fn step(&mut self, command: DirectCommand) -> DirectResult {
        unsafe { dxmt9_ephyra_direct_state_step(self.0, command) }
    }
}
impl Drop for DirectSession {
    fn drop(&mut self) { unsafe { dxmt9_ephyra_direct_state_destroy(self.0) } }
}
/// No external randomness or generator dependencies; seed fully determines a replay.
pub fn next_seed(seed: &mut u64) -> u64 {
    *seed ^= *seed << 13; *seed ^= *seed >> 7; *seed ^= *seed << 17; *seed
}
pub fn direct_sparse(kind: u32, slot: u32, selector: u32, value: u32, full: bool) -> DirectCommand {
    DirectCommand { op: 1, kind, slot, selector, value, count: 1, flags: full as u32 }
}
pub fn direct_op(op: u32) -> DirectCommand { DirectCommand { op, ..Default::default() } }

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct EncoderCommand {
    pub opcode: u32, pub selector: u32, pub value: u32, pub flags: u32,
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct EncoderChunk {
    pub first: u32, pub count: u32, pub policy: u32, pub cap: u32,
    pub clipped: u32, pub fault_step: u32,
}
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct EncoderResult {
    pub chunks: u64, pub records: u64, pub draws: u64, pub opened_passes: u64,
    pub fused_clears: u64, pub flushed_clears: u64, pub raw_splits: u64,
    pub committed_sub_cbs: u64, pub warm_heap_allocs: u64, pub fault_checks: u64,
    pub error: u32, pub failed_chunk: u32, pub failed_observation: u32, pub backend_steps: u32,
}
#[link(name = "dxmt9_ephyra_direct_encoder")]
extern "C" {
    fn dxmt9_ephyra_direct_encoder(commands: *const EncoderCommand, count: usize,
        chunks: *const EncoderChunk, chunk_count: usize) -> EncoderResult;
}
pub fn encoder_sequence(commands: &[EncoderCommand], chunks: &[EncoderChunk]) -> EncoderResult {
    unsafe { dxmt9_ephyra_direct_encoder(commands.as_ptr(), commands.len(), chunks.as_ptr(), chunks.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct ShadowCommand {
    pub op: u32,
    pub slot: u32,
    pub handle: u64,
    pub offset: u64,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub d: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ShadowResult {
    pub steps: u64,
    pub passes: u64,
    pub draws: u64,
    pub set_buffer_ops: u64,
    pub set_offset_ops: u64,
    pub skip_ops: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_direct_binding_shadow")]
extern "C" {
    fn dxmt9_ephyra_direct_binding_shadow(
        commands: *const ShadowCommand,
        count: usize,
    ) -> ShadowResult;
}

pub fn direct_binding_shadow_sequence(commands: &[ShadowCommand]) -> ShadowResult {
    unsafe { dxmt9_ephyra_direct_binding_shadow(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct RenameCommand {
    pub op: u32,
    pub buf: u32,
    pub offset: u32,
    pub size: u32,
    pub val: u32,
    pub reserved: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RenameResult {
    pub steps: u64,
    pub staged_nooverwrite: u64,
    pub staged_discard: u64,
    pub coalesced_uploads: u64,
    pub hazard_seals: u64,
    pub active_idle_rotations: u64,
    pub reused_idle_rotations: u64,
    pub fresh_allocations: u64,
    pub draws_checked: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_buffer_rename_ring")]
extern "C" {
    fn dxmt9_ephyra_buffer_rename_ring(
        commands: *const RenameCommand,
        count: usize,
    ) -> RenameResult;
}

pub fn buffer_rename_ring_sequence(commands: &[RenameCommand]) -> RenameResult {
    unsafe { dxmt9_ephyra_buffer_rename_ring(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct ElisionCommand {
    pub op: u32,
    pub ds: u32,
    pub aspects: u32,
    pub rect_count: u32,
    pub scissor_en: u32,
    pub full_clip: u32,
    pub value: u32,
    pub aux: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ElisionResult {
    pub steps: u64,
    pub chunks: u64,
    pub passes: u64,
    pub draws: u64,
    pub eager_depth_discards: u64,
    pub eager_stencil_discards: u64,
    pub partial_kept: u64,
    pub boundary_kept: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct PassRulesCommand {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub d: u32,
    pub value: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PassRulesResult {
    pub chunks: u64,
    pub passes: u64,
    pub encoded_draws: u64,
    pub stripped_color_attachments: u64,
    pub reopen_after_color_strip: u64,
    pub unwritten_stencil_elided: u64,
    pub stencil_written_then_preserved: u64,
    pub dead_draws_skipped: u64,
    pub occlusion_draws_preserved: u64,
    pub dead_clears_culled: u64,
    pub live_clears_preserved: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_chunk: u32,
}

#[link(name = "dxmt9_ephyra_pass_store_elision")]
extern "C" {
    fn dxmt9_ephyra_pass_store_elision(
        commands: *const ElisionCommand,
        count: usize,
    ) -> ElisionResult;
    fn dxmt9_ephyra_pass_elision_rules(
        commands: *const PassRulesCommand,
        count: usize,
    ) -> PassRulesResult;
}

pub fn pass_store_elision_sequence(commands: &[ElisionCommand]) -> ElisionResult {
    unsafe { dxmt9_ephyra_pass_store_elision(commands.as_ptr(), commands.len()) }
}

pub fn pass_elision_rules_sequence(commands: &[PassRulesCommand]) -> PassRulesResult {
    unsafe { dxmt9_ephyra_pass_elision_rules(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct PeStateBlockCommand {
    pub op: u32,
    pub bank: u32,
    pub start: u32,
    pub count: u32,
    pub value: u32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PeStateBlockResult {
    pub steps: u64,
    pub commit_transitions: u64,
    pub stateblock_transitions: u64,
    pub const_writes: u64,
    pub const_flushes: u64,
    pub leaked_refs: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_pe_recorder_stateblock")]
extern "C" {
    fn dxmt9_ephyra_pe_recorder_stateblock(
        commands: *const PeStateBlockCommand,
        count: usize,
    ) -> PeStateBlockResult;
}

pub fn pe_recorder_stateblock_sequence(commands: &[PeStateBlockCommand]) -> PeStateBlockResult {
    unsafe { dxmt9_ephyra_pe_recorder_stateblock(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct QueryCommand {
    pub op: u32,
    pub query: u32,
    pub value: u32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct QueryResult {
    pub steps: u64,
    pub begins: u64,
    pub ends: u64,
    pub scope_samples: u64,
    pub flush_polls: u64,
    pub ready_reads: u64,
    pub failed_reads: u64,
    pub pending_reads: u64,
    pub saturated_checks: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_query_lifecycle")]
extern "C" {
    fn dxmt9_ephyra_query_lifecycle(commands: *const QueryCommand, count: usize) -> QueryResult;
}

pub fn query_lifecycle_sequence(commands: &[QueryCommand]) -> QueryResult {
    unsafe { dxmt9_ephyra_query_lifecycle(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct ShaderLoweringCommand {
    pub op: u32,
    pub stage: u32,
    pub major: u32,
    pub opcode_kind: u32,
    pub reg_index: u32,
    pub flags: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ShaderLoweringResult {
    pub steps: u64,
    pub vertex_translations: u64,
    pub fragment_translations: u64,
    pub paired_translations: u64,
    pub adversarial_inputs: u64,
    pub adversarial_rejected: u64,
    pub pso_slots_published: u64,
    pub max_msl_bytes: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_d3dbc_msl_lowering")]
extern "C" {
    fn dxmt9_ephyra_run_d3dbc_msl(
        commands: *const ShaderLoweringCommand,
        count: usize,
    ) -> ShaderLoweringResult;
}

pub fn d3dbc_msl_lowering_sequence(commands: &[ShaderLoweringCommand]) -> ShaderLoweringResult {
    unsafe { dxmt9_ephyra_run_d3dbc_msl(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct ResourceLifetimeCommand {
    pub op: u32,
    pub slot: u32,
    pub size: u32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ResourceLifetimeResult {
    pub steps: u64,
    pub marks: u64,
    pub reclaims: u64,
    pub pool_hits: u64,
    pub pool_misses: u64,
    pub pool_evictions: u64,
    pub init_checks: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_resource_lifetime_reclaim")]
extern "C" {
    fn dxmt9_ephyra_resource_lifetime_reclaim(
        commands: *const ResourceLifetimeCommand,
        count: usize,
    ) -> ResourceLifetimeResult;
}

pub fn resource_lifetime_reclaim_sequence(
    commands: &[ResourceLifetimeCommand],
) -> ResourceLifetimeResult {
    unsafe { dxmt9_ephyra_resource_lifetime_reclaim(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct WireRegistryCommand {
    pub op: u32,
    pub slot: u32,
    pub kind: u32,
    pub mutate_mode: u32,
    pub value: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct WireRegistryResult {
    pub steps: u64,
    pub inserts: u64,
    pub erases: u64,
    pub retains: u64,
    pub snapshots: u64,
    pub aba_rejects: u64,
    pub reentrant_guards: u64,
    pub segmented_valid: u64,
    pub segmented_rejected: u64,
    pub slot_table_appends: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct PresentWsiCommand {
    pub op: u32,
    pub slot: u32,
    pub latency: u32,
    pub backbuffers: u32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PresentWsiResult {
    pub steps: u64,
    pub policy_checks: u64,
    pub presenter_ops: u64,
    pub aba_null_hits: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_present_wsi_tokens")]
extern "C" {
    fn dxmt9_ephyra_present_wsi_tokens(
        commands: *const PresentWsiCommand,
        count: usize,
    ) -> PresentWsiResult;
}

pub fn present_wsi_tokens_sequence(commands: &[PresentWsiCommand]) -> PresentWsiResult {
    unsafe { dxmt9_ephyra_present_wsi_tokens(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct QueueMipmapTracingCommand {
    pub op: u32,
    pub slot: u32,
    pub size: u32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct QueueMipmapTracingResult {
    pub steps: u64,
    pub chunks_enqueued: u64,
    pub mutations_enqueued: u64,
    pub items_encoded: u64,
    pub completions_retired: u64,
    pub rejected_enqueues: u64,
    pub mipmap_transitions: u64,
    pub tracing_transitions: u64,
    pub leaked_owners: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_queue_mipmap_tracing")]
extern "C" {
    fn dxmt9_ephyra_queue_mipmap_tracing(
        commands: *const QueueMipmapTracingCommand,
        count: usize,
    ) -> QueueMipmapTracingResult;
}

pub fn queue_mipmap_tracing_sequence(
    commands: &[QueueMipmapTracingCommand],
) -> QueueMipmapTracingResult {
    unsafe { dxmt9_ephyra_queue_mipmap_tracing(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct RingProofCommand {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub d: u32,
    pub reserved: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RingProofResult {
    pub steps: u64,
    pub cmd_publishes: u64,
    pub cmd_adopts: u64,
    pub cmd_finishes: u64,
    pub cmd_failstop_blocks: u64,
    pub upl_allocs: u64,
    pub upl_wraps: u64,
    pub upl_deferred_holdbacks: u64,
    pub upl_deferred_catchups: u64,
    pub uma_allocs: u64,
    pub uma_up_checks: u64,
    pub bump_finds: u64,
    pub bump_reused_merges: u64,
    pub bump_pool_checks: u64,
    pub ren_rotations: u64,
    pub ren_trims: u64,
    pub ren_packed_plans: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_ring_proof")]
extern "C" {
    fn dxmt9_ephyra_ring_proof(
        commands: *const RingProofCommand,
        count: usize,
    ) -> RingProofResult;
}

pub fn ring_proof_sequence(commands: &[RingProofCommand]) -> RingProofResult {
    unsafe { dxmt9_ephyra_ring_proof(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct RingLifecycleCommand {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub d: u32,
    pub reserved: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RingLifecycleResult {
    pub steps: u64,
    pub direct_slab_switches: u64,
    pub direct_slab_aborts: u64,
    pub low4gb_pool_hits: u64,
    pub low4gb_pool_evictions: u64,
    pub ingress_publishes: u64,
    pub ingress_deferred_retries: u64,
    pub ingress_reset_drains: u64,
    pub ingress_upload_catchups: u64,
    pub const_cache_hits: u64,
    pub const_cache_cross_cb_reuses: u64,
    pub const_static_promotions: u64,
    pub const_wrap_epochs: u64,
    pub present_frames_presented: u64,
    pub present_stale_drops: u64,
    pub present_gen_bumps: u64,
    pub alloc_ring_reclaims: u64,
    pub alloc_ring_grows: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_ring_lifecycle")]
extern "C" {
    fn dxmt9_ephyra_ring_lifecycle(
        commands: *const RingLifecycleCommand,
        count: usize,
    ) -> RingLifecycleResult;
}

pub fn ring_lifecycle_sequence(commands: &[RingLifecycleCommand]) -> RingLifecycleResult {
    unsafe { dxmt9_ephyra_ring_lifecycle(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct SsaOptDiffCommand {
    pub topology: u32,
    pub op_count: u32,
    pub pass_mask: u32,
    pub flags: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SsaOptDiffResult {
    pub modules_checked: u64,
    pub dag_modules: u64,
    pub branch_modules: u64,
    pub nested_branch_modules: u64,
    pub loop_modules: u64,
    pub total_evals: u64,
    pub special_float_evals: u64,
    pub total_folded: u64,
    pub total_algebra: u64,
    pub total_cse: u64,
    pub total_dead_branches: u64,
    pub total_dce: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_ssa_opt_diff")]
extern "C" {
    fn dxmt9_ephyra_ssa_opt_diff(
        commands: *const SsaOptDiffCommand,
        count: usize,
    ) -> SsaOptDiffResult;
}

pub fn ssa_opt_diff_sequence(commands: &[SsaOptDiffCommand]) -> SsaOptDiffResult {
    unsafe { dxmt9_ephyra_ssa_opt_diff(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct ShaderAirFfpCommand {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ShaderAirFfpResult {
    pub steps: u64,
    pub scan_valid: u64,
    pub scan_rejected: u64,
    pub decode_ok: u64,
    pub decode_rejected: u64,
    pub ffp_vs_lowered: u64,
    pub ffp_vs_air_emitted: u64,
    pub ffp_ps_lowered: u64,
    pub ffp_ps_air_emitted: u64,
    pub air_traces_emitted: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_shader_air_ffp")]
extern "C" {
    fn dxmt9_ephyra_shader_air_ffp(
        commands: *const ShaderAirFfpCommand,
        count: usize,
    ) -> ShaderAirFfpResult;
}

pub fn shader_air_ffp_sequence(commands: &[ShaderAirFfpCommand]) -> ShaderAirFfpResult {
    unsafe { dxmt9_ephyra_shader_air_ffp(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct FormatSwvpPipelineCommand {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct FormatSwvpPipelineResult {
    pub steps: u64,
    pub swvp_codec_roundtrips: u64,
    pub swvp_special_floats: u64,
    pub format_fill_canary_ok: u64,
    pub format_copy_stretch_ok: u64,
    pub format_depth_fill_ok: u64,
    pub shadow_bounds_checked: u64,
    pub pipeline_key_perturbations: u64,
    pub varying_linkage_checked: u64,
    pub vertex_desc_checked: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_format_swvp_pipeline")]
extern "C" {
    fn dxmt9_ephyra_format_swvp_pipeline(
        commands: *const FormatSwvpPipelineCommand,
        count: usize,
    ) -> FormatSwvpPipelineResult;
}

pub fn format_swvp_pipeline_sequence(
    commands: &[FormatSwvpPipelineCommand],
) -> FormatSwvpPipelineResult {
    unsafe { dxmt9_ephyra_format_swvp_pipeline(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct ComSlotsLeaseCommand {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ComSlotsLeaseResult {
    pub steps: u64,
    pub com_transitions: u64,
    pub com_destroys: u64,
    pub subresource_hits: u64,
    pub level_cache_hits: u64,
    pub slot_table_appends: u64,
    pub lease_ranges_merged: u64,
    pub lease_coalesced_verified: u64,
    pub profile_lookups: u64,
    pub profile_hits: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_com_slots_lease")]
extern "C" {
    fn dxmt9_ephyra_com_slots_lease(
        commands: *const ComSlotsLeaseCommand,
        count: usize,
    ) -> ComSlotsLeaseResult;
}

pub fn com_slots_lease_sequence(commands: &[ComSlotsLeaseCommand]) -> ComSlotsLeaseResult {
    unsafe { dxmt9_ephyra_com_slots_lease(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct TbdrChunkCommand {
    pub mode: u32,
    pub op_count: u32,
    pub flags: u32,
    pub aux: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TbdrChunkResult {
    pub cases_checked: u64,
    pub dag_certified: u64,
    pub reorder_certified: u64,
    pub reorder_hoisted: u64,
    pub fusion_certified: u64,
    pub fusion_elided: u64,
    pub fusion_war_rejected: u64,
    pub ps_coord_certified: u64,
    pub ps_coord_proven: u64,
    pub ps_coord_disqualified: u64,
    pub stage1_kernel_checks: u64,
    pub encode_state_diffs: u64,
    pub island_compose_certified: u64,
    pub eager_fallback_certified: u64,
    pub geom_align_certified: u64,
    pub geom_align_accepted: u64,
    pub geom_align_rejected: u64,
    pub e2e_lowering_certified: u64,
    pub e2e_lowering_reordered: u64,
    pub e2e_lowering_fused: u64,
    pub e2e_lowering_elided: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_tbdr_chunk_certified")]
extern "C" {
    fn dxmt9_ephyra_tbdr_chunk_certified(
        commands: *const TbdrChunkCommand,
        count: usize,
    ) -> TbdrChunkResult;
}

pub fn tbdr_chunk_certified_sequence(commands: &[TbdrChunkCommand]) -> TbdrChunkResult {
    unsafe { dxmt9_ephyra_tbdr_chunk_certified(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct D3d8ShimCommand {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub d: u32,
    pub seed: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct D3d8ShimResult {
    pub steps: u64,
    pub decl_valid: u64,
    pub decl_rejected: u64,
    pub shader_valid: u64,
    pub shader_rejected: u64,
    pub dcl_synthesized: u64,
    pub format_checked: u64,
    pub wrap_hits: u64,
    pub wrap_misses: u64,
    pub wrap_evictions: u64,
    pub sb_transitions: u64,
    pub const_replays: u64,
    pub warm_heap_allocs: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_d3d8_shim")]
extern "C" {
    fn dxmt9_ephyra_d3d8_shim(
        commands: *const D3d8ShimCommand,
        count: usize,
    ) -> D3d8ShimResult;
}

pub fn d3d8_shim_sequence(commands: &[D3d8ShimCommand]) -> D3d8ShimResult {
    unsafe { dxmt9_ephyra_d3d8_shim(commands.as_ptr(), commands.len()) }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct Fp16PpCommand {
    pub mode: u32,
    pub op_count: u32,
    pub flags: u32,
    pub aux: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Fp16PpResult {
    pub cases_checked: u64,
    pub modules_narrowed: u64,
    pub strict_mode_checks: u64,
    pub pp_lean_certified: u64,
    pub pp_negative_rejected: u64,
    pub msl_lean_certified: u64,
    pub air_lean_certified: u64,
    pub abi_lean_certified: u64,
    pub vm_evals: u64,
    pub vm_subnormal_hazard_checks: u64,
    pub split_cond_narrowed: u64,
    pub d3dbc_pp_lowered: u64,
    pub total_narrowed_insts: u64,
    pub total_inserted_casts: u64,
    pub total_narrowed_alu_ops: u64,
    pub max_inserted_casts: u64,
    pub max_cast_to_alu_x100: u64,
    pub casts_exceeded_alu_count: u64,
    pub worst_cost_seed: u64,
    pub error: u32,
    pub failed_step: u32,
}

#[link(name = "dxmt9_ephyra_fp16_pp_certified")]
extern "C" {
    fn dxmt9_ephyra_fp16_pp_certified(
        commands: *const Fp16PpCommand,
        count: usize,
    ) -> Fp16PpResult;
}

pub fn fp16_pp_certified_sequence(commands: &[Fp16PpCommand]) -> Fp16PpResult {
    unsafe { dxmt9_ephyra_fp16_pp_certified(commands.as_ptr(), commands.len()) }
}

pub fn put(bytes: &mut [u8], offset: usize, value: u32) {
    bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

/// Independent ABI construction from device_c.h: no production serializer oracle.
pub fn chunk(records: &[(u32, Vec<u8>, Vec<(u32, u32, u64)>)]) -> (Vec<u8>, u32, u32) {
    let count = records.len() as u32;
    let handles = records.iter().map(|r| r.2.len() as u32).sum::<u32>();
    let handle_offset = 48 + 32 * count as usize;
    let payload_offset = handle_offset + 16 * handles as usize;
    let mut bytes = vec![0u8; payload_offset];
    for (i, value) in [2, 48, 32, 16, 48, count, handle_offset as u32, handles,
                       payload_offset as u32, 0, 0, 0].iter().enumerate() {
        put(&mut bytes, i * 4, *value);
    }
    let mut first = 0u32;
    let mut payload = Vec::new();
    for (i, (opcode, body, entries)) in records.iter().enumerate() {
        let alignment = if *opcode == 21 { 8 } else { 4 };
        while payload.len() % alignment != 0 { payload.push(0); }
        for (j, value) in [*opcode, 0, payload.len() as u32, body.len() as u32,
                           first, entries.len() as u32, 0, 0].iter().enumerate() {
            put(&mut bytes, 48 + i * 32 + j * 4, *value);
        }
        for (kind, generation, id) in entries {
            let off = handle_offset + first as usize * 16;
            put(&mut bytes, off, *kind);
            put(&mut bytes, off + 4, *generation);
            bytes[off + 8..off + 16].copy_from_slice(&id.to_le_bytes());
            first += 1;
        }
        payload.extend_from_slice(body);
    }
    put(&mut bytes, 36, payload.len() as u32);
    bytes.extend(payload);
    (bytes, count, handles)
}

pub fn sparse(value: u32) -> Vec<u8> {
    // APPLY_STATE + one render-state section, one {state,value} element.
    let mut bytes = vec![0; 80];
    put(&mut bytes, 40, 1);
    put(&mut bytes, 44, 56);
    put(&mut bytes, 48, 72);
    put(&mut bytes, 56, 1 | (8 << 16));
    put(&mut bytes, 60, 1);
    put(&mut bytes, 64, 72);
    put(&mut bytes, 68, 8);
    put(&mut bytes, 72, 7);
    put(&mut bytes, 76, value);
    bytes
}
