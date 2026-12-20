// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{buffer_rename_ring_sequence, next_seed, RenameCommand};

fn cmd(op: u32, buf: u32, offset: u32, size: u32, val: u32) -> RenameCommand {
    RenameCommand { op, buf, offset, size, val, reserved: 0 }
}

#[test]
fn rejects_invalid_and_verifies_discard_nooverwrite_coalesce() {
    assert_eq!(buffer_rename_ring_sequence(&[cmd(99, 0, 0, 4, 1)]).error, 1);
    assert_eq!(buffer_rename_ring_sequence(&[cmd(0, 4, 0, 4, 1)]).error, 1);
    let seq = [
        cmd(1, 0, 0, 4, 0x11),
        cmd(0, 0, 4, 4, 0x22),
        cmd(2, 0, 0, 8, 0),
        cmd(1, 0, 0, 4, 0x33),
        cmd(2, 0, 0, 4, 0),
        cmd(3, 0, 0, 0, 0),
        cmd(4, 0, 0, 0, 8),
    ];
    let res = buffer_rename_ring_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.coalesced_uploads, 1);
    assert_eq!(res.hazard_seals, 1);
    assert_eq!(res.draws_checked, 2);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);

    let mut total_nooverwrite = 0u64;
    let mut total_discard = 0u64;
    let mut total_coalesced = 0u64;
    let mut total_seals = 0u64;
    let mut total_active_idle = 0u64;
    let mut total_reused_idle = 0u64;
    let mut total_fresh = 0u64;
    let mut total_draws = 0u64;
    let mut total_allocs = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(96);
        // Track defined interval [start..tail) since latest DISCARD per logical buffer.
        let mut start = [0u32; 4];
        let mut tail = [0u32; 4];

        for b in 0..4u32 {
            let v = ((next_seed(&mut rng) & 0xFE) | 1) as u32;
            seq.push(cmd(1, b, 0, 4, v));
            start[b as usize] = 0;
            tail[b as usize] = 4;
        }

        let ops = 24 + (next_seed(&mut rng) % 24) as usize;
        for _ in 0..ops {
            let r = next_seed(&mut rng);
            let b = (r & 3) as u32;
            let bi = b as usize;
            let sel = ((r >> 4) % 10) as u32;
            let val = (((r >> 12) % 250) + 1) as u32;
            match sel {
                0..=2 => {
                    // Coalesced or disjoint NOOVERWRITE append in remaining [tail..16).
                    if tail[bi] < 16 {
                        let avail = 16 - tail[bi];
                        let sz = 1 + ((r >> 20) as u32 % avail.min(4));
                        seq.push(cmd(0, b, tail[bi], sz, val));
                        tail[bi] += sz;
                    } else {
                        let sz = 1 + ((r >> 20) as u32 % 8);
                        seq.push(cmd(1, b, 0, sz, val));
                        start[bi] = 0;
                        tail[bi] = sz;
                    }
                }
                3 | 4 => {
                    // DISCARD on valid range [off..off+sz) inside [0..16).
                    let off = ((r >> 24) & 3) as u32;
                    let sz = 1 + (((r >> 28) & 3) as u32);
                    seq.push(cmd(1, b, off, sz, val));
                    start[bi] = off;
                    tail[bi] = off + sz;
                }
                5 | 6 => {
                    // Draw covering the defined range written since latest DISCARD.
                    if tail[bi] > start[bi] {
                        let len = tail[bi] - start[bi];
                        seq.push(cmd(2, b, start[bi], len, 0));
                    }
                }
                7 => {
                    // Commit chunk explicitly.
                    seq.push(cmd(3, 0, 0, 0, 0));
                }
                8 => {
                    // Advance GPU completion waterline (partial or full).
                    seq.push(cmd(4, 0, 0, 0, 1 + ((r >> 32) & 3) as u32));
                }
                _ => {
                    // Flip replay pin on a backing slot temporarily and unpin.
                    let slot = ((r >> 36) & 3) as u32;
                    let pin = ((r >> 40) & 1) as u32;
                    seq.push(cmd(5, b, slot, 0, pin));
                }
            }
        }
        // Unpin any active replay pins so long sequences settle cleanly too.
        for b in 0..4u32 {
            for s in 0..4u32 {
                seq.push(cmd(5, b, s, 0, 0));
            }
        }
        seq.push(cmd(3, 0, 0, 0, 0));
        seq.push(cmd(4, 0, 0, 0, 64));

        let res = buffer_rename_ring_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, buffer_rename_ring_sequence(&seq));
        }
        total_nooverwrite += res.staged_nooverwrite;
        total_discard += res.staged_discard;
        total_coalesced += res.coalesced_uploads;
        total_seals += res.hazard_seals;
        total_active_idle += res.active_idle_rotations;
        total_reused_idle += res.reused_idle_rotations;
        total_fresh += res.fresh_allocations;
        total_draws += res.draws_checked;
        total_allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(seed, cases,
        total_nooverwrite, total_discard, total_coalesced, total_seals,
        total_active_idle, total_reused_idle, total_fresh, total_draws,
    );
    println!(
        "Buffer rename ring PBT: seed={seed} sequences={cases} nooverwrite={total_nooverwrite} discard={total_discard} coalesced={total_coalesced} hazard_seals={total_seals} active_idle={total_active_idle} reused_idle={total_reused_idle} fresh={total_fresh} draws={total_draws} warm_heap_allocs={total_allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
