// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{
    next_seed, pass_elision_rules_sequence, pass_store_elision_sequence, ElisionCommand,
    PassRulesCommand,
};

fn cmd(op: u32, ds: u32, aspects: u32, rect_count: u32, scissor_en: u32, full_clip: u32, value: u32, aux: u32) -> ElisionCommand {
    ElisionCommand { op, ds, aspects, rect_count, scissor_en, full_clip, value, aux }
}

fn rcmd(op: u32, a: u32, b: u32, c: u32, d: u32, value: u32) -> PassRulesCommand {
    PassRulesCommand { op, a, b, c, d, value }
}

#[test]
fn rules_strip_stencil_dead_draw_and_dead_clear() {
    let seq = [
        // Overwritten unread clear on RT0 (Rule I!) -> Switch RT1 -> Draw -> Clear RT0 -> Draw
        rcmd(0, 0, 0, 0, 0, 0),
        rcmd(4, 1, 0, 0, 0, 0xaa),
        rcmd(0, 1, 0, 0, 0, 0),
        rcmd(3, 0, 0, 0, 0, 0x11),
        rcmd(0, 0, 0, 0, 0, 0),
        rcmd(4, 1, 0, 0, 0, 0xbb),
        rcmd(3, 0, 0, 0, 0, 0x12),
        // Separate chunk: depth-only pass with cwe0=0 (no color clear!) -> strips RT0 (Rule H) + unwritten stencil elided (Gate 1)
        rcmd(8, 0, 0, 0, 0, 0),
        rcmd(1, 0, 0, 1 | 2 | 4, 0, 0), // cwe0=0, zEn=1, zWr=1, stEn=1, stWr=0, stOp=KEEP
        rcmd(3, 0, 0, 0, 0, 0x22),
        // Dead draw (no color, no depth, no stencil, no query) -> skipped (Gate 3)
        rcmd(1, 0, 0, 0, 0, 0),
        rcmd(3, 0, 0, 0, 0, 0x33),
        // Same state inside occlusion query -> NOT skipped!
        rcmd(5, 0, 2, 0, 0, 0),
        rcmd(3, 0, 0, 0, 0, 0x44),
        rcmd(5, 0, 1, 0, 0, 0),
        // Close chunk 2 so Rule H strips RT0 on the depth-only pass, then chunk 3 writes RT0 + stencil
        rcmd(8, 0, 0, 0, 0, 0),
        rcmd(1, 15, 0, 1 | 2 | 4 | 8 | 16, 0, 0),
        rcmd(3, 0, 0, 0, 0, 0x55),
        rcmd(8, 0, 0, 0, 0, 0),
    ];
    let res = pass_elision_rules_sequence(&seq);
    assert_eq!(res.error, 0, "{res:?}");
    assert!(res.stripped_color_attachments >= 1, "{res:?}");
    assert!(res.unwritten_stencil_elided >= 1, "{res:?}");
    assert_eq!(res.dead_draws_skipped, 1, "{res:?}");
    assert_eq!(res.occlusion_draws_preserved, 1, "{res:?}");
    assert!(res.dead_clears_culled >= 1, "{res:?}");
    assert_eq!(res.warm_heap_allocs, 0, "{res:?}");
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

    // Campaign 2: Adversarial differential fuzzing of PassElisionRulesRefinement
    // (Rule H/G color stripping, Gate 1 unwritten stencil, Gate 3 dead draws +
    // occlusion queries, Rules F & I dead/overwritten clear culling).
    let mut r_chunks = 0u64;
    let mut r_passes = 0u64;
    let mut r_draws = 0u64;
    let mut r_stripped_color = 0u64;
    let mut r_reopen_color = 0u64;
    let mut r_unwritten_stencil = 0u64;
    let mut r_stencil_preserved = 0u64;
    let mut r_dead_draws = 0u64;
    let mut r_occ_preserved = 0u64;
    let mut r_dead_clears = 0u64;
    let mut r_live_clears = 0u64;
    let mut r_allocs = 0u64;

    for case in 0..cases {
        let mut rseq = Vec::with_capacity(80);
        let chunks = 2 + (case % 3);
        for c in 0..chunks {
            let rt0 = (next_seed(&mut rng) % 2) as u32;
            let rt1 = (next_seed(&mut rng) % 3) as u32; // 0=null, 1=RT0, 2=RT1
            let ds = (next_seed(&mut rng) % 3) as u32;  // 0=DS0, 1=DS1, 2=null
            rseq.push(rcmd(0, rt0, rt1, ds, 0, 0));
            let ops = 8 + (next_seed(&mut rng) % 14) as usize;
            for _ in 0..ops {
                let r = next_seed(&mut rng);
                match (r % 12) as u32 {
                    0 => {
                        let nrt0 = ((r >> 4) % 2) as u32;
                        let nrt1 = ((r >> 6) % 3) as u32;
                        let nds = ((r >> 8) % 3) as u32;
                        rseq.push(rcmd(0, nrt0, nrt1, nds, 0, 0));
                    }
                    1 | 2 => {
                        let cwe0 = if ((r >> 4) % 3) == 0 { 0 } else { 15 };
                        let cwe1 = if ((r >> 6) % 2) == 0 { 0 } else { 15 };
                        let bits = ((r >> 8) & 0x7f) as u32;
                        rseq.push(rcmd(1, cwe0, cwe1, bits, 0, 0));
                    }
                    3 => {
                        let tex = ((r >> 4) % 5) as u32;
                        rseq.push(rcmd(2, tex, 0, 0, 0, 0));
                    }
                    4 | 5 | 6 => {
                        rseq.push(rcmd(3, 0, 0, 0, 0, ((r >> 8) & 0xffff) as u32));
                    }
                    7 | 8 => {
                        let asp = [1u32, 2, 4, 3, 6, 7][((r >> 4) as usize) % 6];
                        let partial = if ((r >> 8) % 5) == 0 { 1 } else { 0 };
                        rseq.push(rcmd(4, asp, partial, 0, 0, ((r >> 12) & 0xffff) as u32));
                    }
                    9 => {
                        let q = ((r >> 4) & 1) as u32;
                        let fl = if ((r >> 5) & 1) != 0 { 2 } else { 1 };
                        rseq.push(rcmd(5, q, fl, 0, 0, 0));
                    }
                    10 => {
                        let kind = ((r >> 4) & 1) as u32;
                        let dst = ((r >> 5) & 1) as u32;
                        let partial = if ((r >> 6) % 4) == 0 { 1 } else { 0 };
                        rseq.push(rcmd(6, kind, dst, partial, 0, ((r >> 12) & 0xffff) as u32));
                    }
                    _ => {
                        rseq.push(rcmd(7, 0, 0, 0, 0, 0));
                    }
                }
            }
            let defer_end = if c + 1 < chunks && (next_seed(&mut rng) & 1) != 0 { 1 } else { 0 };
            rseq.push(rcmd(8, defer_end, 0, 0, 0, 0));
        }
        let res = pass_elision_rules_sequence(&rseq);
        assert_eq!(res.error, 0, "rules fuzz failed: seed={seed} case={case} res={res:?} seq={rseq:?}");
        assert_eq!(res.warm_heap_allocs, 0, "rules warm heap alloc: seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, pass_elision_rules_sequence(&rseq));
        }
        r_chunks += res.chunks;
        r_passes += res.passes;
        r_draws += res.encoded_draws;
        r_stripped_color += res.stripped_color_attachments;
        r_reopen_color += res.reopen_after_color_strip;
        r_unwritten_stencil += res.unwritten_stencil_elided;
        r_stencil_preserved += res.stencil_written_then_preserved;
        r_dead_draws += res.dead_draws_skipped;
        r_occ_preserved += res.occlusion_draws_preserved;
        r_dead_clears += res.dead_clears_culled;
        r_live_clears += res.live_clears_preserved;
        r_allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(seed, cases,
        r_chunks, r_passes, r_draws, r_stripped_color, r_reopen_color,
        r_unwritten_stencil, r_stencil_preserved, r_dead_draws,
        r_occ_preserved, r_dead_clears, r_live_clears,
    );
    println!(
        "Pass elision rules PBT: seed={seed} sequences={cases} chunks={r_chunks} passes={r_passes} draws={r_draws} strip_color={r_stripped_color} reopen_color={r_reopen_color} unwritten_stencil={r_unwritten_stencil} stencil_kept={r_stencil_preserved} dead_draws={r_dead_draws} occ_kept={r_occ_preserved} dead_clears={r_dead_clears} live_clears={r_live_clears} warm_heap_allocs={r_allocs}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
