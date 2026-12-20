// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, ssa_opt_diff_sequence, SsaOptDiffCommand};

fn cmd(topology: u32, op_count: u32, pass_mask: u32, flags: u32, seed: u64) -> SsaOptDiffCommand {
    SsaOptDiffCommand {
        topology,
        op_count,
        pass_mask,
        flags,
        seed,
    }
}

#[test]
fn verifies_random_ssa_opt_equivalence_and_rejects_bad_topology() {
    assert_eq!(ssa_opt_diff_sequence(&[cmd(99, 8, 0x1f, 0x3, 1)]).error, 1);
    let seq = [
        cmd(0, 14, 0x1f, 0x3, 101),
        cmd(1, 12, 0x1f, 0x3, 202),
        cmd(1, 12, 0x1f, 0x7, 303),
        cmd(2, 12, 0x1f, 0x3, 404),
        cmd(3, 10, 0x1f, 0x3, 505),
    ];
    let res = ssa_opt_diff_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.modules_checked, 5);
    assert_eq!(res.dag_modules, 1);
    assert_eq!(res.branch_modules, 2);
    assert_eq!(res.nested_branch_modules, 1);
    assert_eq!(res.loop_modules, 1);
    assert!(res.total_evals >= 25);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 4000);
    let mut rng = seed.max(1);

    let mut total_modules = 0u64;
    let mut total_dag = 0u64;
    let mut total_branch = 0u64;
    let mut total_nested = 0u64;
    let mut total_loop = 0u64;
    let mut total_evals = 0u64;
    let mut total_special = 0u64;
    let mut total_folded = 0u64;
    let mut total_algebra = 0u64;
    let mut total_cse = 0u64;
    let mut total_dead_br = 0u64;
    let mut total_dce = 0u64;

    for case_idx in 0..cases {
        let batch = 4 + (next_seed(&mut rng) % 8) as usize;
        let mut seq = Vec::with_capacity(batch);
        for _ in 0..batch {
            let topology = (next_seed(&mut rng) % 4) as u32;
            let op_count = 6 + (next_seed(&mut rng) % 24) as u32;
            let pass_pick = (next_seed(&mut rng) % 8) as u32;
            let pass_mask = if pass_pick < 5 {
                0x1fu32
            } else {
                1u32 + ((next_seed(&mut rng) % 31) as u32)
            };
            let flags = (next_seed(&mut rng) & 0x7) as u32;
            let item_seed = next_seed(&mut rng);
            seq.push(cmd(topology, op_count, pass_mask, flags, item_seed));
        }

        let res = ssa_opt_diff_sequence(&seq);
        assert_eq!(
            res.error, 0,
            "ssa_opt_diff mismatch seed={seed} case={case_idx} failed_step={} error={}",
            res.failed_step, res.error
        );
        total_modules += res.modules_checked;
        total_dag += res.dag_modules;
        total_branch += res.branch_modules;
        total_nested += res.nested_branch_modules;
        total_loop += res.loop_modules;
        total_evals += res.total_evals;
        total_special += res.special_float_evals;
        total_folded += res.total_folded;
        total_algebra += res.total_algebra;
        total_cse += res.total_cse;
        total_dead_br += res.total_dead_branches;
        total_dce += res.total_dce;
    }

    dxmt9_ephyra::require_hits!(
        seed, cases,
        total_modules, total_dag, total_branch, total_nested, total_loop,
        total_evals, total_special, total_folded, total_algebra, total_cse,
        total_dead_br, total_dce,
    );
    println!(
        "ssa_opt_diff_pbt OK: cases={cases} seed={seed} modules={total_modules} dag={total_dag} br={total_branch} nested={total_nested} loop={total_loop} evals={total_evals} special={total_special} folded={total_folded} alg={total_algebra} cse={total_cse} dead_br={total_dead_br} dce={total_dce}"
    );
}
