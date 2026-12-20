// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, resource_lifetime_reclaim_sequence, ResourceLifetimeCommand};

fn cmd(op: u32, slot: u32, size: u32, flags: u32) -> ResourceLifetimeCommand {
    ResourceLifetimeCommand { op, slot, size, flags }
}

#[test]
fn rejects_invalid_and_enforces_waterline_and_low4gb_pool_caps() {
    assert_eq!(
        resource_lifetime_reclaim_sequence(&[cmd(99, 0, 0, 0)]).error,
        1
    );
    let seq = [
        cmd(0, 0, 0, 3),
        cmd(1, 0, 4, 0),
        cmd(2, 0, 0, 1),
        cmd(4, 0, 0, 0),
        cmd(3, 0, 8, 0),
        cmd(4, 0, 0, 0),
        cmd(5, 0, 128 * 1024, 0),
        cmd(6, 0, 90 * 1024, 0),
    ];
    let res = resource_lifetime_reclaim_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.reclaims, 1);
    assert_eq!(res.pool_hits, 1);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);
    let (mut reclaims, mut hits, mut evictions, mut allocs) = (0u64, 0u64, 0u64, 0u64);

    let interesting_sizes = [
        0u32,
        1024,
        64 * 1024,
        128 * 1024,
        512 * 1024,
        1024 * 1024,
        4 * 1024 * 1024,
        8 * 1024 * 1024,
        16 * 1024 * 1024,
    ];

    for case in 0..cases {
        let len = 18 + (next_seed(&mut rng) % 24) as usize;
        let mut seq = Vec::with_capacity(len + 20);
        for _ in 0..len {
            let r = next_seed(&mut rng);
            let op = (r % 7) as u32;
            let slot = ((r >> 4) % 16) as u32;
            let size = if op == 5 || op == 6 {
                interesting_sizes[((r >> 12) as usize) % interesting_sizes.len()]
            } else {
                ((r >> 12) % 16) as u32
            };
            let flags = ((r >> 20) & 0x1f) as u32;
            seq.push(cmd(op, slot, size, flags));
        }
        seq.push(cmd(3, 0, 15, 0));
        for s in 0..16u32 {
            seq.push(cmd(4, s, 0, 0));
        }

        let res = resource_lifetime_reclaim_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, resource_lifetime_reclaim_sequence(&seq));
        }
        reclaims += res.reclaims;
        hits += res.pool_hits;
        evictions += res.pool_evictions;
        allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(seed, cases, reclaims, hits, evictions);
    println!(
        "Resource lifetime & pool PBT: seed={seed} sequences={cases} reclaims={reclaims} pool_hits={hits} pool_evictions={evictions} warm_heap_allocs={allocs}"
    );
}
