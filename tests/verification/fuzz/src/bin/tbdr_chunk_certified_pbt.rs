// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, tbdr_chunk_certified_sequence, TbdrChunkCommand};

fn cmd(mode: u32, op_count: u32, flags: u32, aux: u32, seed: u64) -> TbdrChunkCommand {
    TbdrChunkCommand {
        mode,
        op_count,
        flags,
        aux,
        seed,
    }
}

#[test]
fn certifies_all_ten_tbdr_modes_and_rejects_bad_mode() {
    assert_eq!(tbdr_chunk_certified_sequence(&[cmd(99, 4, 0, 0, 1)]).error, 1);
    let seq = [
        cmd(0, 10, 1, 0, 101),
        cmd(1, 6, 0, 0, 202),
        cmd(2, 3, 0, 0, 303),
        cmd(3, 6, 0, 0, 404),
        cmd(4, 32, 0, 0, 505),
        cmd(5, 16, 0, 0, 606),
        cmd(6, 6, 1, 0, 707),
        cmd(7, 6, 0, 0, 808),
        cmd(8, 4, 0, 0, 909),
        cmd(9, 6, 0x1f, 0, 1010),
    ];
    let res = tbdr_chunk_certified_sequence(&seq);
    assert_eq!(res.error, 0, "failed_step={} error={}", res.failed_step, res.error);
    assert_eq!(res.cases_checked, 10);
    assert_eq!(res.dag_certified, 1);
    assert_eq!(res.reorder_certified, 1);
    assert_eq!(res.fusion_certified, 1);
    assert_eq!(res.ps_coord_certified, 1);
    assert!(res.stage1_kernel_checks >= 32);
    assert!(res.encode_state_diffs >= 16);
    assert_eq!(res.island_compose_certified, 1);
    assert_eq!(res.eager_fallback_certified, 1);
    assert_eq!(res.geom_align_certified, 1);
    assert_eq!(res.e2e_lowering_certified, 1);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 4000);
    let mut rng = seed.max(1);

    let mut dag_certified = 0u64;
    let mut reorder_certified = 0u64;
    let mut reorder_hoisted = 0u64;
    let mut fusion_certified = 0u64;
    let mut fusion_elided = 0u64;
    let mut fusion_war_rejected = 0u64;
    let mut ps_coord_certified = 0u64;
    let mut ps_coord_proven = 0u64;
    let mut ps_coord_disqualified = 0u64;
    let mut stage1_kernel_checks = 0u64;
    let mut encode_state_diffs = 0u64;
    let mut island_compose_certified = 0u64;
    let mut eager_fallback_certified = 0u64;
    let mut geom_align_certified = 0u64;
    let mut geom_align_accepted = 0u64;
    let mut geom_align_rejected = 0u64;
    let mut e2e_lowering_certified = 0u64;
    let mut e2e_lowering_reordered = 0u64;
    let mut e2e_lowering_fused = 0u64;
    let mut e2e_lowering_elided = 0u64;

    for case_idx in 0..cases {
        let mode = (case_idx % 10) as u32;
        let op_count = match mode {
            0 => 4 + (next_seed(&mut rng) % 16) as u32,
            1 => 3 + (next_seed(&mut rng) % 10) as u32,
            2 => 2 + (next_seed(&mut rng) % 3) as u32,
            3 => 2 + (next_seed(&mut rng) % 10) as u32,
            4 => 16 + (next_seed(&mut rng) % 48) as u32,
            5 => 8 + (next_seed(&mut rng) % 24) as u32,
            6 => 2 + (next_seed(&mut rng) % 6) as u32,
            7 => 2 + (next_seed(&mut rng) % 10) as u32,
            8 => 3 + (next_seed(&mut rng) % 4) as u32,
            _ => 4 + (next_seed(&mut rng) % 8) as u32,
        };
        let flags = (next_seed(&mut rng) & 0x1f) as u32;
        let aux = (next_seed(&mut rng) & 0xff) as u32;
        let item_seed = next_seed(&mut rng);
        let res = tbdr_chunk_certified_sequence(&[cmd(mode, op_count, flags, aux, item_seed)]);
        assert_eq!(
            res.error, 0,
            "tbdr_chunk_certified mismatch seed={seed} case={case_idx} mode={mode} op_count={op_count} flags={flags} aux={aux} item_seed={item_seed} failed_step={} error={}",
            res.failed_step, res.error
        );
        dag_certified += res.dag_certified;
        reorder_certified += res.reorder_certified;
        reorder_hoisted += res.reorder_hoisted;
        fusion_certified += res.fusion_certified;
        fusion_elided += res.fusion_elided;
        fusion_war_rejected += res.fusion_war_rejected;
        ps_coord_certified += res.ps_coord_certified;
        ps_coord_proven += res.ps_coord_proven;
        ps_coord_disqualified += res.ps_coord_disqualified;
        stage1_kernel_checks += res.stage1_kernel_checks;
        encode_state_diffs += res.encode_state_diffs;
        island_compose_certified += res.island_compose_certified;
        eager_fallback_certified += res.eager_fallback_certified;
        geom_align_certified += res.geom_align_certified;
        geom_align_accepted += res.geom_align_accepted;
        geom_align_rejected += res.geom_align_rejected;
        e2e_lowering_certified += res.e2e_lowering_certified;
        e2e_lowering_reordered += res.e2e_lowering_reordered;
        e2e_lowering_fused += res.e2e_lowering_fused;
        e2e_lowering_elided += res.e2e_lowering_elided;
    }

    dxmt9_ephyra::require_hits!(
        seed, cases,
        dag_certified, reorder_certified, reorder_hoisted,
        fusion_certified, fusion_elided, fusion_war_rejected,
        ps_coord_certified, ps_coord_proven, ps_coord_disqualified,
        stage1_kernel_checks, encode_state_diffs,
        island_compose_certified, eager_fallback_certified,
        geom_align_certified, geom_align_accepted, geom_align_rejected,
        e2e_lowering_certified, e2e_lowering_reordered, e2e_lowering_fused, e2e_lowering_elided,
    );
    println!(
        "tbdr_chunk_certified_pbt OK: cases={cases} seed={seed} dag={dag_certified} reorder={reorder_certified} hoisted={reorder_hoisted} fusion={fusion_certified} elided={fusion_elided} war_rej={fusion_war_rejected} ps={ps_coord_certified} ps_proven={ps_coord_proven} ps_disq={ps_coord_disqualified} stage1={stage1_kernel_checks} enc_diff={encode_state_diffs} island={island_compose_certified} eager={eager_fallback_certified} geom={geom_align_certified} geom_acc={geom_align_accepted} geom_rej={geom_align_rejected} e2e={e2e_lowering_certified} e2e_reord={e2e_lowering_reordered} e2e_fused={e2e_lowering_fused} e2e_elid={e2e_lowering_elided}"
    );
}
