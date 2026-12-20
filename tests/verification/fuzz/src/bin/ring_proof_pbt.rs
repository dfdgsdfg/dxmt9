// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, ring_proof_sequence, RingProofCommand};

fn cmd(op: u32, a: u32, b: u32, c: u32, d: u32) -> RingProofCommand {
    RingProofCommand { op, a, b, c, d, reserved: 0 }
}

#[test]
fn rejects_invalid_and_verifies_all_five_ring_families() {
    assert_eq!(ring_proof_sequence(&[cmd(99, 0, 0, 0, 0)]).error, 1);
    let seq = [
        cmd(0, 4, 0, 0, 0),
        cmd(1, 0, 0, 0, 0),
        cmd(2, 0, 0, 0, 0),
        cmd(3, 0, 0, 0, 0),
        cmd(4, 0, 0, 0, 0),
        cmd(4, 1, 0, 0, 0),
        cmd(5, 0, 0, 0, 0),
        cmd(1, 0, 0, 0, 0),
        cmd(10, 40000, 1, 0, 0),
        cmd(10, 30000, 0, 0, 0),
        cmd(11, 0, 0, 0, 0),
        cmd(12, 0, 0, 0, 0),
        cmd(20, 2, 300, 128, 0),
        cmd(21, 2, 0, 0, 0),
        cmd(30, 4, 1, 1, 0),
        cmd(31, 1_048_576, 500, 100, 0),
        cmd(40, 0, 0, 0, 0),
        cmd(40, 2, 200, 0, 0),
        cmd(41, 1024, 8, 64, 0),
    ];
    let res = ring_proof_sequence(&seq);
    assert_eq!(res.error, 0, "res={res:?}");
    assert_eq!(res.cmd_publishes, 1);
    assert_eq!(res.cmd_adopts, 1);
    assert_eq!(res.cmd_finishes, 1);
    assert_eq!(res.cmd_failstop_blocks, 1);
    assert!(res.upl_allocs >= 1);
    assert_eq!(res.uma_allocs, 1);
    assert_eq!(res.bump_finds, 1);
    assert_eq!(res.ren_rotations, 1);
    assert_eq!(res.ren_packed_plans, 1);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 5000);
    let mut rng = seed.max(1);

    let mut total_cmd_pub = 0u64;
    let mut total_cmd_adopt = 0u64;
    let mut total_cmd_finish = 0u64;
    let mut total_cmd_failstop = 0u64;
    let mut total_upl_alloc = 0u64;
    let mut total_upl_wrap = 0u64;
    let mut total_upl_holdback = 0u64;
    let mut total_upl_catchup = 0u64;
    let mut total_uma_alloc = 0u64;
    let mut total_uma_up = 0u64;
    let mut total_bump_find = 0u64;
    let mut total_bump_merge = 0u64;
    let mut total_bump_pool = 0u64;
    let mut total_ren_rot = 0u64;
    let mut total_ren_trim = 0u64;
    let mut total_ren_plan = 0u64;
    let mut total_allocs = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(128);
        let init_slots = (next_seed(&mut rng) % 15) as u32;
        seq.push(cmd(0, init_slots, 0, 0, 0));

        let ops = 64 + (next_seed(&mut rng) % 48) as usize;
        for step in 0..ops {
            let r = next_seed(&mut rng);
            let family = (r % 5) as u32;
            let sub = ((r >> 8) % 8) as u32;
            let a = ((r >> 16) & 0xFFFF) as u32;
            let b = ((r >> 32) & 0xFFFF) as u32;
            let c = ((r >> 48) & 0xFFFF) as u32;
            match family {
                0 => {
                    // Shared Command Ring
                    let op = match sub {
                        0 | 1 | 2 => 1, // publish
                        3 | 4 => 2,     // adopt
                        5 => 3,         // finish
                        6 => 4,         // flush/ack
                        _ => {
                            if step + 8 >= ops {
                                5 // fail-stop near end of sequence
                            } else {
                                1
                            }
                        }
                    };
                    seq.push(cmd(op, a & 1, 0, 0, 0));
                }
                1 => {
                    // Shared Upload Ring
                    let op = match sub {
                        0..=3 => 10, // alloc (deferred or non-deferred)
                        4 | 5 => 11, // complete non-deferred
                        _ => 12,     // complete deferred
                    };
                    let sz = match a % 5 {
                        0 => 1,
                        1 => 4096,
                        2 => 20000,
                        3 => 36000,
                        _ => 1 + (a % 65535),
                    };
                    seq.push(cmd(op, sz, b & 1, 0, 0));
                }
                2 => {
                    // UMA Constant & UP Ring
                    let op = if sub < 5 { 20 } else { 21 };
                    seq.push(cmd(op, a, b, c, (r >> 3) as u32 & 1));
                }
                3 => {
                    // Metal Backend Shared Bump Ring Policy
                    let op = if sub < 6 { 30 } else { 31 };
                    seq.push(cmd(op, a, b, c, 0));
                }
                _ => {
                    // Dynamic Buffer Rename & Packed Direct Ring
                    let op = if sub < 6 { 40 } else { 41 };
                    seq.push(cmd(op, a, b, c, 0));
                }
            }
        }

        let res = ring_proof_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, ring_proof_sequence(&seq));
        }

        total_cmd_pub += res.cmd_publishes;
        total_cmd_adopt += res.cmd_adopts;
        total_cmd_finish += res.cmd_finishes;
        total_cmd_failstop += res.cmd_failstop_blocks;
        total_upl_alloc += res.upl_allocs;
        total_upl_wrap += res.upl_wraps;
        total_upl_holdback += res.upl_deferred_holdbacks;
        total_upl_catchup += res.upl_deferred_catchups;
        total_uma_alloc += res.uma_allocs;
        total_uma_up += res.uma_up_checks;
        total_bump_find += res.bump_finds;
        total_bump_merge += res.bump_reused_merges;
        total_bump_pool += res.bump_pool_checks;
        total_ren_rot += res.ren_rotations;
        total_ren_trim += res.ren_trims;
        total_ren_plan += res.ren_packed_plans;
        total_allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(
        seed,
        cases,
        total_cmd_pub,
        total_cmd_adopt,
        total_cmd_finish,
        total_cmd_failstop,
        total_upl_alloc,
        total_upl_wrap,
        total_upl_holdback,
        total_upl_catchup,
        total_uma_alloc,
        total_uma_up,
        total_bump_find,
        total_bump_merge,
        total_bump_pool,
        total_ren_rot,
        total_ren_trim,
        total_ren_plan,
    );
    println!(
        "Ring proof PBT (5 families): seed={seed} sequences={cases} cmd(pub={total_cmd_pub} adopt={total_cmd_adopt} fin={total_cmd_finish} fs={total_cmd_failstop}) upl(alloc={total_upl_alloc} wrap={total_upl_wrap} hold={total_upl_holdback} catch={total_upl_catchup}) uma(alloc={total_uma_alloc} up={total_uma_up}) bump(find={total_bump_find} merge={total_bump_merge} pool={total_bump_pool}) ren(rot={total_ren_rot} trim={total_ren_trim} plan={total_ren_plan}) warm_heap_allocs={total_allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
