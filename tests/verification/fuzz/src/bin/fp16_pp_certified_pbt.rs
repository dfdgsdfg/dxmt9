// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{fp16_pp_certified_sequence, next_seed, Fp16PpCommand};

fn cmd(mode: u32, op_count: u32, flags: u32, aux: u32, seed: u64) -> Fp16PpCommand {
    Fp16PpCommand {
        mode,
        op_count,
        flags,
        aux,
        seed,
    }
}

#[test]
fn certifies_all_four_fp16_modes_and_rejects_bad_mode() {
    assert_eq!(fp16_pp_certified_sequence(&[cmd(99, 8, 0, 0, 1)]).error, 1);
    let seq = [
        cmd(0, 14, 0x0, 0, 101),
        cmd(0, 14, 0x1, 1, 202),
        cmd(0, 12, 0x3, 2, 303),
        cmd(0, 10, 0x2, 3, 404),
        cmd(1, 150, 0x3, 0, 505),
        cmd(2, 16, 0x1, 0, 606),
        cmd(2, 18, 0x7, 1, 707),
        cmd(3, 16, 0xf, 0, 808),
    ];
    let res = fp16_pp_certified_sequence(&seq);
    assert_eq!(
        res.error, 0,
        "failed_step={} error={}",
        res.failed_step, res.error
    );
    assert_eq!(res.cases_checked, 8);
    assert!(res.modules_narrowed >= 1);
    assert!(res.strict_mode_checks == 8);
    assert!(res.pp_lean_certified == 8);
    assert!(res.pp_negative_rejected >= 1);
    assert!(res.msl_lean_certified == 8);
    assert!(res.air_lean_certified == 8);
    assert!(res.abi_lean_certified == 2);
    assert!(res.vm_evals >= 15);
    assert!(res.vm_subnormal_hazard_checks >= 5);
    assert!(res.split_cond_narrowed >= 1);
    assert!(res.d3dbc_pp_lowered == 2);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 2000);
    let mut rng = seed.max(1);

    let mut cases_checked = 0u64;
    let mut modules_narrowed = 0u64;
    let mut strict_mode_checks = 0u64;
    let mut pp_lean_certified = 0u64;
    let mut pp_negative_rejected = 0u64;
    let mut msl_lean_certified = 0u64;
    let mut air_lean_certified = 0u64;
    let mut abi_lean_certified = 0u64;
    let mut vm_evals = 0u64;
    let mut vm_subnormal_hazard_checks = 0u64;
    let mut split_cond_narrowed = 0u64;
    let mut d3dbc_pp_lowered = 0u64;
    let mut total_narrowed_insts = 0u64;
    let mut total_inserted_casts = 0u64;
    let mut total_narrowed_alu_ops = 0u64;
    let mut max_inserted_casts = 0u64;
    let mut max_cast_to_alu_x100 = 0u64;
    let mut casts_exceeded_alu_count = 0u64;
    let mut worst_cost_seed = 0u64;

    for case_idx in 0..cases {
        let mode = (case_idx % 4) as u32;
        let op_count = match mode {
            0 => 8 + (next_seed(&mut rng) % 16) as u32,
            1 => 140 + (next_seed(&mut rng) % 31) as u32,
            2 => 6 + (next_seed(&mut rng) % 10) as u32,
            _ => 8 + (next_seed(&mut rng) % 17) as u32,
        };
        let flags = (next_seed(&mut rng) & 0x1f) as u32;
        let aux = (next_seed(&mut rng) & 0xff) as u32;
        let item_seed = next_seed(&mut rng);
        let res = fp16_pp_certified_sequence(&[cmd(mode, op_count, flags, aux, item_seed)]);
        assert_eq!(
            res.error, 0,
            "fp16_pp_certified mismatch seed={seed} case={case_idx} mode={mode} op_count={op_count} flags=0x{flags:x} aux={aux} item_seed={item_seed} failed_step={} error={}",
            res.failed_step, res.error
        );
        cases_checked += res.cases_checked;
        modules_narrowed += res.modules_narrowed;
        strict_mode_checks += res.strict_mode_checks;
        pp_lean_certified += res.pp_lean_certified;
        pp_negative_rejected += res.pp_negative_rejected;
        msl_lean_certified += res.msl_lean_certified;
        air_lean_certified += res.air_lean_certified;
        abi_lean_certified += res.abi_lean_certified;
        vm_evals += res.vm_evals;
        vm_subnormal_hazard_checks += res.vm_subnormal_hazard_checks;
        split_cond_narrowed += res.split_cond_narrowed;
        d3dbc_pp_lowered += res.d3dbc_pp_lowered;
        total_narrowed_insts += res.total_narrowed_insts;
        total_inserted_casts += res.total_inserted_casts;
        total_narrowed_alu_ops += res.total_narrowed_alu_ops;
        if res.max_inserted_casts > max_inserted_casts {
            max_inserted_casts = res.max_inserted_casts;
        }
        if res.max_cast_to_alu_x100 > max_cast_to_alu_x100 {
            max_cast_to_alu_x100 = res.max_cast_to_alu_x100;
            worst_cost_seed = res.worst_cost_seed;
        }
        casts_exceeded_alu_count += res.casts_exceeded_alu_count;
    }

    dxmt9_ephyra::require_hits!(
        seed,
        cases,
        cases_checked,
        modules_narrowed,
        strict_mode_checks,
        pp_lean_certified,
        pp_negative_rejected,
        msl_lean_certified,
        air_lean_certified,
        abi_lean_certified,
        vm_evals,
        vm_subnormal_hazard_checks,
        split_cond_narrowed,
        d3dbc_pp_lowered,
        total_narrowed_insts,
        total_narrowed_alu_ops,
    );
    println!(
        "fp16_pp_certified_pbt OK: cases={cases} seed={seed} checked={cases_checked} narrowed={modules_narrowed} strict={strict_mode_checks} pp_lean={pp_lean_certified} pp_neg={pp_negative_rejected} msl_lean={msl_lean_certified} air_lean={air_lean_certified} abi_lean={abi_lean_certified} vm={vm_evals} subnormal={vm_subnormal_hazard_checks} split_cond={split_cond_narrowed} d3dbc={d3dbc_pp_lowered} narrowed_insts={total_narrowed_insts} inserted_casts={total_inserted_casts} narrowed_alu={total_narrowed_alu_ops} max_inserted_casts={max_inserted_casts} max_cast_to_alu_x100={max_cast_to_alu_x100} casts_exceeded_alu={casts_exceeded_alu_count} worst_cost_seed={worst_cost_seed}"
    );
    println!("Discovery only: no GPU, metal-driver, concurrency, exhaustive proof or benchmark timing claim");
}
