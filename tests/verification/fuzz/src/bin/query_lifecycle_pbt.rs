// SPDX-License-Identifier: LGPL-2.1-or-later
#[cfg(test)]
use dxmt9_ephyra::query_lifecycle_sequence;
use dxmt9_ephyra::{next_seed, QueryCommand};

fn cmd(op: u32, query: u32, value: u32, flags: u32) -> QueryCommand {
    QueryCommand {
        op,
        query,
        value,
        flags,
    }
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
    assert_eq!((res.pending_reads, res.failed_reads), (1, 0));
    assert_eq!(res.warm_heap_allocs, 0);
}

#[test]
fn failed_contribution_stays_unreadable_after_flush_and_reissue_recovers() {
    let seq = [
        cmd(0, 0, 0, 0),
        cmd(2, 0, 17, 0),
        cmd(1, 0, 0, 0),
        cmd(3, 0, 0, 0),
        cmd(6, 0, 0, 0),
        cmd(5, 0, 0, 0),
        cmd(6, 0, 0, 1),
        cmd(0, 0, 0, 0),
        cmd(1, 0, 0, 0),
        cmd(3, 0, 0, 0),
        cmd(6, 0, 0, 1),
    ];
    let res = query_lifecycle_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(
        (res.pending_reads, res.failed_reads, res.ready_reads),
        (1, 1, 1)
    );
    assert_eq!(res.flush_polls, 2);
}

fn main() {
    let Some(run) = dxmt9_ephyra::replay::Campaign::parse("query", 10000) else {
        return;
    };
    let (seed, cases) = (run.seed, run.cases);
    let mut rng = seed.max(1);

    let (mut failed, mut pending, mut flush) = (0, 0, 0);
    let (mut begins, mut ends, mut samples, mut ready, mut allocs) = (0, 0, 0, 0, 0);
    for case in 0..cases {
        let mut seq = Vec::with_capacity(48);
        let ops = 16 + (next_seed(&mut rng) % 20) as usize;
        for _ in 0..ops {
            let r = next_seed(&mut rng);
            let q = ((r >> 4) % 8) as u32;
            let op = match (r % 10) as u32 {
                0 | 1 => 0, // IssueBegin
                2 | 3 => 1, // IssueEnd
                4 | 5 => 2, // RecordPassDrawContribution
                6 => 3,     // AdvanceInitializerFence
                7 => 4,     // CompleteNextPassContribution
                8 => 5,     // FailNextPassContribution (occasional failure)
                _ => 6,     // GetData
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
        let res = run.query(case, &seq);
        failed += res.failed_reads;
        pending += res.pending_reads;
        flush += res.flush_polls;
        begins += res.begins;
        ends += res.ends;
        samples += res.scope_samples;
        ready += res.ready_reads;
        allocs += res.warm_heap_allocs;
    }

    assert!([begins, ends, samples, ready, failed, pending, flush].iter().all(|n| *n > 0),
            "missing query coverage: begins={begins} ends={ends} samples={samples} ready={ready} failed={failed} pending={pending} flush={flush}");
    println!("failed_reads={failed} pending_reads={pending} flush_polls={flush}");
    println!(
        "Query lifecycle PBT: seed={seed} sequences={cases} begins={begins} ends={ends} scope_samples={samples} ready_reads={ready} warm_heap_allocs={allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
