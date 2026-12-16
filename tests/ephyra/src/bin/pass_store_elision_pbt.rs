// SPDX-License-Identifier: MIT
use dxmt9_ephyra::{next_seed, pass_store_elision_sequence, ElisionCommand};

fn cmd(op: u32, ds: u32, aspects: u32, rect_count: u32, scissor_en: u32, full_clip: u32, value: u32, aux: u32) -> ElisionCommand {
    ElisionCommand { op, ds, aspects, rect_count, scissor_en, full_clip, value, aux }
}

#[test]
fn rejects_invalid_and_elides_safe_ds_clear() {
    assert_eq!(pass_store_elision_sequence(&[cmd(99, 0, 0, 0, 0, 0, 0, 0)]).error, 1);
    let seq = [
        cmd(0, 1, 0, 0, 0, 1, 0, 1),
        cmd(1, 1, 0, 0, 0, 1, 0x11, 0),
        cmd(3, 0, 0, 0, 0, 0, 0, 0),
        cmd(2, 1, 6, 0, 0, 1, 0x22, 0),
        cmd(1, 1, 0, 0, 0, 1, 0x33, 0),
        cmd(7, 0, 0, 0, 0, 0, 0, 0),
    ];
    let res = pass_store_elision_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.eager_depth_discards, 1);
    assert_eq!(res.eager_stencil_discards, 1);
    assert!(res.boundary_kept >= 1);
    assert_eq!(res.warm_heap_allocs, 0);
}

#[test]
fn discard_only_after_the_last_reload() {
    let draw = cmd(1, 1, 0, 0, 0, 1, 0, 0);
    let clear = cmd(2, 1, 6, 0, 0, 1, 0, 0);
    let srgb = |v| cmd(8, 0, 0, 0, 0, 0, 0, v);
    let texture = |v| cmd(4, 0, 0, 0, 0, 0, 0, v);
    for (initial, change, passes) in [
        (srgb(0), srgb(1), 3),
        (srgb(1), srgb(0), 3),
        (srgb(1), srgb(1), 2),
        (texture(0), texture(1), 3),
        (texture(1), texture(1), 3),
        (texture(1), texture(0), 2),
        (texture(0), texture(2), 2),
        (texture(0), texture(3), 3),
    ] {
        let seq = [initial, draw, change, draw, clear, texture(0), draw];
        let res = pass_store_elision_sequence(&seq);
        assert_eq!(res.error, 0, "{seq:?}: {res:?}");
        assert_eq!(res.passes, passes);
        assert_eq!((res.eager_depth_discards, res.eager_stencil_discards), (1, 1));
        assert_eq!(res.warm_heap_allocs, 0);
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);

    let mut total_chunks = 0u64;
    let mut total_passes = 0u64;
    let mut total_draws = 0u64;
    let mut total_d_discards = 0u64;
    let mut total_s_discards = 0u64;
    let mut total_partial = 0u64;
    let mut total_boundary = 0u64;
    let mut total_allocs = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(64);
        let chunks = 2 + (case % 2);
        for c in 0..chunks {
            let ds = 1 + ((next_seed(&mut rng) % 2) as u32);
            let rt = (next_seed(&mut rng) % 2) as u32;
            seq.push(cmd(0, ds, 0, 0, 0, 1, 0, rt));
            let ops = 6 + (next_seed(&mut rng) % 10) as usize;
            for _ in 0..ops {
                let r = next_seed(&mut rng);
                match (r % 9) as u32 {
                    0 | 1 => seq.push(cmd(1, ds, 0, 0, 0, 1, (r & 0xff) as u32, 0)),
                    2 => {
                        let asp = [2u32, 4u32, 6u32, 7u32][(r >> 4) as usize % 4];
                        let rc = ((r >> 6) & 1) as u32;
                        let sc_en = ((r >> 7) & 1) as u32;
                        let full = if (r >> 8) % 3 != 0 { 1 } else { 0 };
                        seq.push(cmd(2, ds, asp, rc, sc_en, full, ((r >> 12) & 0xff) as u32, 0));
                    }
                    3 => seq.push(cmd(3, 0, 0, 0, 0, 0, 0, 0)),
                    4 => {
                        let alias_tex = ((r >> 16) % 6) as u32;
                        seq.push(cmd(4, 0, 0, 0, 0, 0, 0, alias_tex));
                    }
                    5 => {
                        let next_ds = 1 + (((r >> 20) % 2) as u32);
                        let next_rt = ((r >> 22) % 2) as u32;
                        seq.push(cmd(0, next_ds, 0, 0, 0, 1, 0, next_rt));
                    }
                    6 => seq.push(cmd(5, 0, 0, 0, ((r >> 24) & 1) as u32, ((r >> 25) & 1) as u32, 0, 0)),
                    7 => seq.push(cmd(6, 0, 0, 0, 0, 0, 0, 0)),
                    _ => seq.push(cmd(8, 0, 0, 0, 0, 0, 0, ((r >> 28) & 1) as u32)),
                }
            }
            let per_n = (c & 1) as u32;
            let cap = if per_n != 0 { 1 + (case % 3) as u32 } else { 0 };
            seq.push(cmd(7, 0, 0, cap, 0, 0, 0, per_n));
        }

        let res = pass_store_elision_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, pass_store_elision_sequence(&seq));
        }
        total_chunks += res.chunks;
        total_passes += res.passes;
        total_draws += res.draws;
        total_d_discards += res.eager_depth_discards;
        total_s_discards += res.eager_stencil_discards;
        total_partial += res.partial_kept;
        total_boundary += res.boundary_kept;
        total_allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(seed, cases,
        total_chunks, total_passes, total_draws, total_d_discards,
        total_s_discards, total_partial, total_boundary,
    );
    println!(
        "Pass store elision PBT: seed={seed} sequences={cases} chunks={total_chunks} passes={total_passes} draws={total_draws} eager_d={total_d_discards} eager_s={total_s_discards} partial_kept={total_partial} boundary_kept={total_boundary} warm_heap_allocs={total_allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
