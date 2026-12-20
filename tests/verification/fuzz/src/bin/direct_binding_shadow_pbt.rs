// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{direct_binding_shadow_sequence, next_seed, ShadowCommand};

fn cmd(op: u32, slot: u32, handle: u64, offset: u64, a: u32, b: u32, c: u32, d: u32) -> ShadowCommand {
    ShadowCommand { op, slot, handle, offset, a, b, c, d }
}

#[test]
fn rejects_invalid_and_matches_smoke() {
    assert_eq!(direct_binding_shadow_sequence(&[cmd(2, 0, 1, 0, 0, 0, 0, 0)]).error, 1);
    assert_eq!(direct_binding_shadow_sequence(&[cmd(99, 0, 0, 0, 0, 0, 0, 0)]).error, 1);
    let seq = [
        cmd(0, 0, 0, 0, 0, 0, 0, 0),
        cmd(2, 0, 1, 0, 0, 0, 0, 0),
        cmd(4, 0, 10, 0, 0, 0, 0, 0),
        cmd(4, 0, 10, 128, 0, 0, 0, 0),
        cmd(13, 0, 0, 0, 0, 0, 0, 0),
        cmd(1, 0, 0, 0, 0, 0, 0, 0),
    ];
    let res = direct_binding_shadow_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.set_offset_ops, 1);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);
    let mut total_passes = 0u64;
    let mut total_draws = 0u64;
    let mut total_set_buf = 0u64;
    let mut total_set_off = 0u64;
    let mut total_skips = 0u64;
    let mut total_allocs = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(96);
        let passes = 2 + (case % 3);
        let aba_handle = 10 + (next_seed(&mut rng) % 4);
        let alt_handle = 20 + (next_seed(&mut rng) % 4);
        for pass in 0..passes {
            seq.push(cmd(0, 0, 0, 0, 0, 0, 0, 0));
            // Rebind identical values across pass boundaries to exercise resetPass().
            if pass > 0 && (case & 1) == 0 {
                seq.push(cmd(2, 0, 1 + (pass as u64 & 1), 0, 0, 0, 0, 0));
                seq.push(cmd(4, 0, aba_handle, 64, 0, 0, 0, 0));
                seq.push(cmd(3, 0, aba_handle, 128, 0, 0, 0, 0));
                seq.push(cmd(6, 0, 100, 0, 0, 0, 0, 0));
                seq.push(cmd(8, 0, 200, 0, 0, 0, 0, 0));
                seq.push(cmd(10, 0, 0, 0, 0, 1, 0, 0));
                seq.push(cmd(11, 0, 0, 0, 0, 64, 0, 255));
                seq.push(cmd(12, 0, 0, 0, 0, 0, 64, 64));
                seq.push(cmd(13, 0, 0, 0, 0, 0, 0, 0));
            }
            let ops_in_pass = 12 + (next_seed(&mut rng) % 16) as usize;
            for _ in 0..ops_in_pass {
                let r = next_seed(&mut rng);
                let sel = (r % 12) as u32;
                let handle = match (r >> 8) % 5 {
                    0 => 0,
                    1 | 2 => aba_handle,
                    3 => alt_handle,
                    _ => 30 + ((r >> 16) % 4),
                };
                let off = ((r >> 20) & 7) * 64;
                let slot = ((r >> 24) & 31) as u32;
                match sel {
                    0 => seq.push(cmd(2, 0, 1 + (r % 4), 0, 0, 0, 0, 0)),
                    1 => seq.push(cmd(3, slot, handle, off, 0, 0, 0, 0)),
                    2 => seq.push(cmd(4, slot, handle, off, 0, 0, 0, 0)),
                    3 => {
                        // DrawUP then immediately rebind original user stream 0 handle/offset.
                        seq.push(cmd(5, 0, 0x8000 | (1 + (r & 3)), off, 0, 0, 0, 0));
                        seq.push(cmd(4, 0, aba_handle, 64, 0, 0, 0, 0));
                        seq.push(cmd(13, 0, 0, 0, 0, 0, 0, 0));
                    }
                    4 => seq.push(cmd(6, slot, if handle == 0 { 0 } else { 100 + handle }, 0, 0, 0, 0, 0)),
                    5 => seq.push(cmd(7, slot, if handle == 0 { 0 } else { 150 + handle }, 0, 0, 0, 0, 0)),
                    6 => seq.push(cmd(8, slot, if handle == 0 { 0 } else { 200 + handle }, 0, 0, 0, 0, 0)),
                    7 => seq.push(cmd(9, slot, if handle == 0 { 0 } else { 250 + handle }, 0, 0, 0, 0, 0)),
                    8 => seq.push(cmd(10, 0, 0, 0, (r & 3) as u32, ((r >> 2) & 3) as u32,
                                      ((r >> 4) & 7) as u32, ((r >> 7) & 7) as u32)),
                    9 => seq.push(cmd(11, 0, 0, 0, r as u32, (r >> 12) as u32,
                                      (r >> 24) as u32, (r >> 32) as u32)),
                    10 => seq.push(cmd(12, 0, 0, 0, (r & 31) as u32, ((r >> 5) & 31) as u32,
                                       64 + ((r >> 10) & 63) as u32, 64 + ((r >> 16) & 63) as u32)),
                    _ => {
                        // Duplicate same-state draw pair + ABA cycle.
                        seq.push(cmd(4, 0, aba_handle, off, 0, 0, 0, 0));
                        seq.push(cmd(13, 0, 0, 0, 0, 0, 0, 0));
                        seq.push(cmd(4, 0, aba_handle, off + 64, 0, 0, 0, 0));
                        seq.push(cmd(13, 0, 0, 0, 0, 0, 0, 0));
                        seq.push(cmd(4, 0, 0, off, 0, 0, 0, 0));
                        seq.push(cmd(13, 0, 0, 0, 0, 0, 0, 0));
                        seq.push(cmd(4, 0, aba_handle, off + 64, 0, 0, 0, 0));
                        seq.push(cmd(13, 0, 0, 0, 0, 0, 0, 0));
                    }
                }
            }
            seq.push(cmd(13, 0, 0, 0, 0, 0, 0, 0));
            seq.push(cmd(1, 0, 0, 0, 0, 0, 0, 0));
        }

        let res = direct_binding_shadow_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case} alloc={}", res.warm_heap_allocs);
        if case < 16 {
            assert_eq!(res, direct_binding_shadow_sequence(&seq));
        }
        total_passes += res.passes;
        total_draws += res.draws;
        total_set_buf += res.set_buffer_ops;
        total_set_off += res.set_offset_ops;
        total_skips += res.skip_ops;
        total_allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(seed, cases,
        total_passes, total_draws, total_set_buf, total_set_off,
        total_skips,
    );
    println!(
        "Direct binding shadow PBT: seed={seed} sequences={cases} passes={total_passes} draws={total_draws} set_buf={total_set_buf} set_off={total_set_off} skips={total_skips} warm_heap_allocs={total_allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
