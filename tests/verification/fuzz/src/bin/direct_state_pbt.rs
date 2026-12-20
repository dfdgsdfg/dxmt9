// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{direct_op, direct_sequence, direct_sparse, next_seed, DirectCommand, DirectSession};

#[test]
fn isolated_color_write_and_alpha_ref_use_distinct_dirty_domains() {
    // Seed 12345, case 9 first diverged at the draw after COLORWRITEENABLE.
    // Consume reset dirtiness first so unrelated writes cannot mask the error.
    for (state, value) in [(168, 1), (24, 128)] {
        let result = direct_sequence(&[
            direct_op(0),
            direct_op(7),
            direct_sparse(1, state, 0, value, false),
            direct_op(7),
        ]);
        assert_eq!(result.error, 0, "state={state} result={result:?}");
        assert_eq!(result.draws, 2);
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 5000);
    assert!(cases >= 5000, "at least 5000 multi-step sequences required");
    let mut rng = seed.max(1);
    let (mut steps, mut draws, mut hazards) = (0, 0, 0);
    for index in 0..cases {
        let mut commands = vec![direct_op(0), direct_op(7)];
        // Every persistent domain, ABA with intervening draws (not just final parity).
        for kind in 1..=23 {
            let r = next_seed(&mut rng);
            let slot = (r >> 32) as u32;
            let selector = (r >> 16) as u32;
            for value in [r as u32, !r as u32, r as u32] {
                commands.push(direct_sparse(kind, slot, selector, value, r & 1 != 0));
                commands.push(direct_op(7));
            }
        }
        // Each scalar RS classification, all 6 standalone constant banks,
        // multiple disjoint/overlapping dirty ranges between draws.
        for rs in [7, 14, 23, 52, 53, 54, 55, 56, 58, 59, 185, 186, 187, 188, 189, 57, 193, 8, 22, 175, 195, 174] {
            commands.push(direct_sparse(1, rs, 0, next_seed(&mut rng) as u32, false));
        }
        for bank in 0..6 {
            for start in [12, 0, 7] {
                commands.push(DirectCommand { op: 2, kind: bank, slot: start,
                    count: 4, value: next_seed(&mut rng) as u32, ..Default::default() });
            }
        }
        commands.push(direct_op(7));
        // Four distinct views canonicalize to one texture; include owner zero.
        for (rt, ds) in [(1, 8), (16, 24), (1, 8)] {
            commands.push(direct_sparse(7, 0, 0, rt, false));
            commands.push(direct_sparse(8, 0, 0, ds, false));
            for (aspects, partial) in [(7, 0), (2, 0), (4, 1), (1, 1), (4, 0)] {
                commands.push(DirectCommand { op: 3, kind: aspects, selector: partial,
                    value: next_seed(&mut rng) as u32, ..Default::default() });
            }
            commands.push(direct_op(5));
            commands.push(DirectCommand { op: 7, slot: rt + 1, ..Default::default() });
            commands.push(direct_op(6));
            // Reopen without mutation must restore every encoder domain.
            commands.push(direct_op(5));
            commands.push(DirectCommand { op: 7, slot: 255, ..Default::default() });
            commands.push(direct_op(6));
        }
        for reason in 0..9 {
            commands.push(DirectCommand { op: 3, kind: 2, value: reason, ..Default::default() });
            commands.push(DirectCommand { op: 4, slot: reason, ..Default::default() });
        }
        // Switch away with unconsumed depth/stencil intent, then switch back.
        commands.push(DirectCommand { op: 3, kind: 6, value: 0x3f000000, ..Default::default() });
        commands.push(direct_sparse(7, 0, 0, 32, false));
        commands.push(DirectCommand { op: 3, kind: 7, value: 99, ..Default::default() });
        commands.push(direct_sparse(8, 0, 0, 40, false));
        commands.push(direct_sparse(7, 0, 0, 1, false));
        commands.push(direct_op(7));
        let result = direct_sequence(&commands);
        assert_eq!(result.error, 0, "seed={seed} case={index} result={result:?} command={:?}", commands.get(result.failed_step.wrapping_sub(1) as usize));
        assert_eq!(result.warm_heap_allocs, 0);
        // Exercise deterministic session/step ABI independently of sequence lifetime.
        if index < 10 {
            let mut session = DirectSession::default();
            let mut incremental = Default::default();
            for c in &commands { incremental = session.step(*c); }
            assert_eq!(result, incremental);
        }
        steps += result.steps; draws += result.draws; hazards += result.hazards;
    }
    dxmt9_ephyra::require_hits!(seed, cases, steps, draws, hazards);
    println!("Direct state PBT passed: seed={seed} sequences={cases} steps={steps} draws={draws} hazards={hazards} warm_heap_allocs=0");
    println!("Discovery only: no exhaustive, sanitizer, GPU, concurrency or benchmark claim");
}
