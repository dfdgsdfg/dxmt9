// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, ring_lifecycle_sequence, RingLifecycleCommand};

fn cmd(op: u32, a: u32, b: u32, c: u32, d: u32) -> RingLifecycleCommand {
    RingLifecycleCommand { op, a, b, c, d, reserved: 0 }
}

#[test]
fn rejects_invalid_and_exercises_all_four_lifecycle_families() {
    assert_eq!(ring_lifecycle_sequence(&[cmd(99, 0, 0, 0, 0)]).error, 1);
    let seq = [
        cmd(0, 1024, 0, 0, 0),
        cmd(1, 0, 0, 0, 0),
        cmd(2, 4, 0, 0, 0),
        cmd(0, 1024, 0, 0, 0),
        cmd(3, 65536, 0, 0, 0),
        cmd(3, 65536, 1, 0, 0),
        cmd(3, 8_388_608, 2, 0, 0),
        cmd(10, 4096, 1, 0, 0),
        cmd(10, 4096, 0, 0, 0),
        cmd(11, 1, 0, 0, 0),
        cmd(12, 0, 0, 0, 0),
        cmd(13, 0, 0, 0, 0),
        cmd(14, 0, 0, 0, 0),
        cmd(20, 0, 1, 0, 0),
        cmd(21, 0, 0, 0, 0),
        cmd(20, 0, 1, 0, 0),
        cmd(22, 0, 0, 0, 0),
        cmd(23, 0, 0, 0, 0),
        cmd(30, 0, 0, 0, 0),
        cmd(31, 0, 1, 0, 0),
        cmd(32, 0, 0, 0, 0),
        cmd(30, 0, 0, 0, 0),
        cmd(33, 0, 0, 0, 0),
        cmd(31, 0, 1, 0, 0),
        cmd(34, 0, 0, 0, 0),
        cmd(34, 0, 0, 0, 0),
        cmd(34, 0, 0, 0, 0),
        cmd(34, 0, 0, 0, 0),
        cmd(34, 0, 0, 0, 0),
        cmd(35, 10, 0, 0, 0),
        cmd(34, 0, 0, 0, 0),
    ];
    let res = ring_lifecycle_sequence(&seq);
    assert_eq!(res.error, 0, "res={res:?}");
    assert!(res.direct_slab_switches >= 1);
    assert!(res.direct_slab_aborts >= 1);
    assert!(res.low4gb_pool_hits >= 1);
    assert!(res.ingress_publishes >= 2);
    assert!(res.ingress_deferred_retries >= 1);
    assert!(res.ingress_reset_drains >= 1);
    assert!(res.const_cache_hits >= 1);
    assert!(res.const_cache_cross_cb_reuses >= 1);
    assert!(res.const_wrap_epochs >= 1);
    assert!(res.present_frames_presented >= 1);
    assert!(res.present_stale_drops >= 1);
    assert!(res.present_gen_bumps >= 1);
    assert!(res.alloc_ring_reclaims >= 1);
    assert!(res.alloc_ring_grows >= 1);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 5000);
    let mut rng = seed.max(1);

    let mut total_direct_sw = 0u64;
    let mut total_direct_ab = 0u64;
    let mut total_low4gb_hit = 0u64;
    let mut total_low4gb_evict = 0u64;
    let mut total_ing_pub = 0u64;
    let mut total_ing_retry = 0u64;
    let mut total_ing_reset = 0u64;
    let mut total_ing_catch = 0u64;
    let mut total_const_hit = 0u64;
    let mut total_const_xcb = 0u64;
    let mut total_const_promo = 0u64;
    let mut total_const_wrap = 0u64;
    let mut total_pres_done = 0u64;
    let mut total_pres_stale = 0u64;
    let mut total_pres_gen = 0u64;
    let mut total_alloc_rec = 0u64;
    let mut total_alloc_grow = 0u64;
    let mut total_heap = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(140);
        let ops = 80 + (next_seed(&mut rng) % 48) as usize;
        for _ in 0..ops {
            let r = next_seed(&mut rng);
            let family = (r % 4) as u32;
            let sub = ((r >> 8) % 8) as u32;
            let a = ((r >> 16) & 0xFFFF) as u32;
            let b = ((r >> 32) & 0xFFFF) as u32;
            let c = ((r >> 48) & 0xFFFF) as u32;
            match family {
                0 => {
                    // B-1: DirectDynamicBufferRing + Low4GBBlockPool
                    let op = match sub {
                        0 | 1 => 0,
                        2 => 1,
                        3 | 4 => 2,
                        _ => 3,
                    };
                    let req = match a % 5 {
                        0 => 4096,
                        1 => 65536,
                        2 => 262144,
                        3 => 1_048_576,
                        _ => 8_388_608,
                    };
                    seq.push(cmd(op, if op == 3 { req } else { a }, b, c, 0));
                }
                1 => {
                    // B-2: SharedCommandRing + DirectWireSlab + DeferredIngest + UploadTracker
                    let op = match sub {
                        0 | 1 => 10,
                        2 | 3 => 11,
                        4 => 12,
                        5 | 6 => 13,
                        _ => 14,
                    };
                    seq.push(cmd(op, a, b, c, 0));
                }
                2 => {
                    // B-3: UmaConstRing Cross-CB + ConstBankSliceCache + Static Promotion
                    let op = match sub {
                        0..=3 => 20,
                        4 => 21,
                        5 => 22,
                        _ => 23,
                    };
                    seq.push(cmd(op, a, b, c, 0));
                }
                _ => {
                    // B-4: AsyncLatestFrameRingState + Metal4AllocatorRingPolicy
                    let op = match sub {
                        0 | 1 => 30,
                        2 => 31,
                        3 => 32,
                        4 => 33,
                        5 | 6 => 34,
                        _ => 35,
                    };
                    seq.push(cmd(op, a, b, c, 0));
                }
            }
        }

        let res = ring_lifecycle_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, ring_lifecycle_sequence(&seq));
        }

        total_direct_sw += res.direct_slab_switches;
        total_direct_ab += res.direct_slab_aborts;
        total_low4gb_hit += res.low4gb_pool_hits;
        total_low4gb_evict += res.low4gb_pool_evictions;
        total_ing_pub += res.ingress_publishes;
        total_ing_retry += res.ingress_deferred_retries;
        total_ing_reset += res.ingress_reset_drains;
        total_ing_catch += res.ingress_upload_catchups;
        total_const_hit += res.const_cache_hits;
        total_const_xcb += res.const_cache_cross_cb_reuses;
        total_const_promo += res.const_static_promotions;
        total_const_wrap += res.const_wrap_epochs;
        total_pres_done += res.present_frames_presented;
        total_pres_stale += res.present_stale_drops;
        total_pres_gen += res.present_gen_bumps;
        total_alloc_rec += res.alloc_ring_reclaims;
        total_alloc_grow += res.alloc_ring_grows;
        total_heap += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(
        seed,
        cases,
        total_direct_sw,
        total_direct_ab,
        total_low4gb_hit,
        total_low4gb_evict,
        total_ing_pub,
        total_ing_retry,
        total_ing_reset,
        total_ing_catch,
        total_const_hit,
        total_const_xcb,
        total_const_promo,
        total_const_wrap,
        total_pres_done,
        total_pres_stale,
        total_pres_gen,
        total_alloc_rec,
        total_alloc_grow,
    );
    println!(
        "Ring lifecycle PBT (B-1..B-4): seed={seed} sequences={cases} b1(sw={total_direct_sw} ab={total_direct_ab} hit={total_low4gb_hit} evict={total_low4gb_evict}) b2(pub={total_ing_pub} retry={total_ing_retry} reset={total_ing_reset} catch={total_ing_catch}) b3(hit={total_const_hit} xcb={total_const_xcb} promo={total_const_promo} wrap={total_const_wrap}) b4(pres={total_pres_done} stale={total_pres_stale} gen={total_pres_gen} rec={total_alloc_rec} grow={total_alloc_grow}) warm_heap_allocs={total_heap}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
