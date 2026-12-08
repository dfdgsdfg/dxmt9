// SPDX-License-Identifier: MIT
use dxmt9_ephyra::{next_seed, query_lifecycle_sequence, QueryCommand};

fn cmd(op: u32, query: u32, value: u32, flags: u32) -> QueryCommand {
    QueryCommand { op, query, value, flags }
}

#[test]
fn rejects_invalid_and_resolves_occlusion_lifecycle() {
    assert_eq!(query_lifecycle_sequence(&[cmd(99, 0, 0, 0)]).error, 1);
    let seq = [
        cmd(0, 0, 0, 0),
        cmd(2, 0, 150, 0),
        cmd(1, 0, 0, 0),
        cmd(3, 0, 0, 0),
        cmd(4, 0, 0, 0),
        cmd(6, 0, 0, 0),
        cmd(6, 0, 0, 1),
    ];
    let res = query_lifecycle_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.ready_reads, 1);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases: usize = args.get(2).map(|s| s.parse().unwrap()).unwrap_or(10000);
    let mut rng = seed.max(1);

    let (mut begins, mut ends, mut samples, mut ready, mut allocs) = (0, 0, 0, 0, 0);
    for case in 0..cases {
        let mut seq = Vec::with_capacity(48);
        let ops = 16 + (next_seed(&mut rng) % 20) as usize;
        for _ in 0..ops {
            let r = next_seed(&mut rng);
            let q = ((r >> 4) % 8) as u32;
            let op = match (r % 10) as u32 {
                0 | 1 => 0,     // IssueBegin
                2 | 3 => 1,     // IssueEnd
                4 | 5 => 2,     // RecordPassDrawContribution
                6 => 3,         // AdvanceInitializerFence
                7 => 4,         // CompleteNextPassContribution
                8 => 5,         // FailNextPassContribution (occasional failure)
                _ => 6,         // GetData
            };
            let val = ((r >> 12) & 0x3ff) as u32;
            let flush = ((r >> 24) & 1) as u32;
            seq.push(cmd(op, q, val, flush));
        }
        // Poll all queries at end.
        for q in 0..8u32 {
            seq.push(cmd(1, q, 0, 0));
            seq.push(cmd(3, q, 0, 0));
            seq.push(cmd(6, q, 0, 1));
        }
        let res = query_lifecycle_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, query_lifecycle_sequence(&seq));
        }
        begins += res.begins;
        ends += res.ends;
        samples += res.scope_samples;
        ready += res.ready_reads;
        allocs += res.warm_heap_allocs;
    }

    println!(
        "Query lifecycle PBT: seed={seed} sequences={cases} begins={begins} ends={ends} scope_samples={samples} ready_reads={ready} warm_heap_allocs={allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
