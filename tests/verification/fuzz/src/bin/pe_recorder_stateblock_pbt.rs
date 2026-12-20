// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, pe_recorder_stateblock_sequence, PeStateBlockCommand};

fn cmd(op: u32, bank: u32, start: u32, count: u32, value: u32, flags: u32) -> PeStateBlockCommand {
    PeStateBlockCommand { op, bank, start, count, value, flags }
}

#[test]
fn rejects_invalid_and_conserves_stateblock_refs() {
    assert_eq!(pe_recorder_stateblock_sequence(&[cmd(99, 0, 0, 0, 0, 0)]).error, 1);
    let seq = [
        cmd(0, 0, 2, 3, 0x3f800000, 0),
        cmd(1, 0, 0, 0, 0, 0),
        cmd(2, 0, 0, 0, 0, 0),
        cmd(3, 0, 0, 0, 1, 0),
        cmd(4, 0, 0, 0, 1, 0),
        cmd(3, 0, 1, 0, 5, 0),
        cmd(5, 0, 0, 0, 0, 1),
        cmd(6, 0, 0, 0, 2, 0),
    ];
    let res = pe_recorder_stateblock_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.leaked_refs, 0);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);

    let (mut commits, mut sb, mut writes, mut flushes, mut allocs) = (0, 0, 0, 0, 0);
    for case in 0..cases {
        let mut seq = Vec::with_capacity(48);
        let ops = 16 + (next_seed(&mut rng) % 16) as usize;
        for _ in 0..ops {
            let r = next_seed(&mut rng);
            let op = (r % 7) as u32;
            seq.push(cmd(
                op,
                ((r >> 4) % 6) as u32,
                ((r >> 8) & 0xff) as u32,
                ((r >> 16) & 3) as u32,
                (r >> 20) as u32,
                ((r >> 52) & 1) as u32,
            ));
        }
        seq.push(cmd(1, 0, 0, 0, 0, 0));

        let res = pe_recorder_stateblock_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.leaked_refs, 0, "seed={seed} case={case}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, pe_recorder_stateblock_sequence(&seq));
        }
        commits += res.commit_transitions;
        sb += res.stateblock_transitions;
        writes += res.const_writes;
        flushes += res.const_flushes;
        allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(seed, cases, commits, sb, writes, flushes);
    println!(
        "PE recorder & StateBlock PBT: seed={seed} sequences={cases} commit_transitions={commits} stateblock_transitions={sb} const_writes={writes} const_flushes={flushes} leaked_refs=0 warm_heap_allocs={allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
