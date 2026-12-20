// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{d3dbc_msl_lowering_sequence, next_seed, ShaderLoweringCommand};

fn cmd(
    op: u32,
    stage: u32,
    major: u32,
    opcode_kind: u32,
    reg_index: u32,
    flags: u32,
    seed: u64,
) -> ShaderLoweringCommand {
    ShaderLoweringCommand {
        op,
        stage,
        major,
        opcode_kind,
        reg_index,
        flags,
        seed,
    }
}

#[test]
fn translates_valid_rejects_malformed_and_publishes_pso_slots() {
    assert_eq!(
        d3dbc_msl_lowering_sequence(&[cmd(99, 0, 0, 0, 0, 0, 0)]).error,
        1
    );
    let seq = [
        cmd(1, 0, 3, 1, 0, 1, 11),
        cmd(2, 1, 3, 2, 1, 1, 22),
        cmd(3, 0, 3, 0, 0, 1, 33),
        cmd(4, 1, 2, 3, 0, 0, 44),
        cmd(4, 0, 3, 5, 4, 2, 55),
        cmd(5, 0, 0, 0, 3, 9, 66),
    ];
    let res = d3dbc_msl_lowering_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.vertex_translations, 1);
    assert_eq!(res.fragment_translations, 1);
    assert_eq!(res.paired_translations, 1);
    assert_eq!(res.adversarial_inputs, 2);
    assert_eq!(res.pso_slots_published, 1);
    assert!(res.max_msl_bytes > 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 5000);
    let mut rng = seed.max(1);
    let mut total_steps = 0u64;
    let mut total_vs = 0u64;
    let mut total_ps = 0u64;
    let mut total_paired = 0u64;
    let mut total_adv = 0u64;
    let mut total_rejected = 0u64;
    let mut total_slots = 0u64;

    for case_idx in 0..cases {
        let len = 8 + (next_seed(&mut rng) % 16) as usize;
        let mut seq = Vec::with_capacity(len);
        for step in 0..len {
            let pick = (next_seed(&mut rng) % 100) as u32;
            let op = if step + 1 == len && (next_seed(&mut rng) % 4) == 0 {
                0
            } else if pick < 22 {
                1
            } else if pick < 44 {
                2
            } else if pick < 60 {
                3
            } else if pick < 80 {
                4
            } else {
                5
            };
            let stage = (next_seed(&mut rng) & 1) as u32;
            let major = if (next_seed(&mut rng) & 1) == 0 { 2 } else { 3 };
            let opcode_kind = (next_seed(&mut rng) % 8) as u32;
            let reg_index = (next_seed(&mut rng) % 32) as u32;
            let flags = (next_seed(&mut rng) % 128) as u32;
            let item_seed = next_seed(&mut rng);
            seq.push(cmd(op, stage, major, opcode_kind, reg_index, flags, item_seed));
        }

        let res = d3dbc_msl_lowering_sequence(&seq);
        assert_eq!(
            res.error, 0,
            "d3dbc_msl_lowering failure seed={seed} case={case_idx} failed_step={}",
            res.failed_step
        );
        total_steps += res.steps;
        total_vs += res.vertex_translations;
        total_ps += res.fragment_translations;
        total_paired += res.paired_translations;
        total_adv += res.adversarial_inputs;
        total_rejected += res.adversarial_rejected;
        total_slots += res.pso_slots_published;
    }

    dxmt9_ephyra::require_hits!(seed, cases,
        total_steps, total_vs, total_ps, total_paired,
        total_adv, total_rejected, total_slots,
    );
    println!(
        "d3dbc_msl_lowering_pbt OK: cases={cases} seed={seed} steps={total_steps} vs={total_vs} ps={total_ps} paired={total_paired} adv={total_adv} rejected={total_rejected} slots={total_slots}"
    );
}
