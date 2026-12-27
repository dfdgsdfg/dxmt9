// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{d3d8_shim_sequence, next_seed, D3d8ShimCommand};

fn cmd(op: u32, a: u32, b: u32, c: u32, d: u32, seed: u32) -> D3d8ShimCommand {
    D3d8ShimCommand { op, a, b, c, d, seed }
}

#[test]
fn rejects_invalid_op_and_preserves_invariants() {
    assert_eq!(d3d8_shim_sequence(&[cmd(99, 0, 0, 0, 0, 1)]).error, 1);

    // Deleted VS inside a StateBlock must not violate NoDanglingBoundShader on Apply.
    let seq = [
        cmd(6, 0, 0, 2, 0, 0),  // create VS slot 0 (constCount=2)
        cmd(9, 0, 0, 0, 0, 0),  // begin SB
        cmd(7, 1, 0, 0, 0, 0),  // record VS slot 0
        cmd(9, 1, 0, 0, 0, 0),  // end SB slot 0
        cmd(6, 0, 1, 0, 0, 0),  // delete VS slot 0
        cmd(10, 0, 0, 0, 0, 0), // apply SB slot 0
        cmd(11, 0, 0, 0, 0, 0), // reset
    ];
    let res = d3d8_shim_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.warm_heap_allocs, 0);
    assert_eq!(res.sb_transitions, 4);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);

    let mut decl_valid = 0u64;
    let mut decl_rejected = 0u64;
    let mut shader_valid = 0u64;
    let mut shader_rejected = 0u64;
    let mut dcl_synthesized = 0u64;
    let mut format_checked = 0u64;
    let mut wrap_hits = 0u64;
    let mut wrap_misses = 0u64;
    let mut wrap_evictions = 0u64;
    let mut sb_transitions = 0u64;
    let mut const_replays = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(48);
        let ops = 20 + (next_seed(&mut rng) % 24) as usize;
        for _ in 0..ops {
            let r = next_seed(&mut rng);
            let op = (r % 12) as u32;
            seq.push(cmd(
                op,
                ((r >> 4) & 0xffff) as u32,
                ((r >> 20) & 0xffff) as u32,
                ((r >> 36) & 0xffff) as u32,
                ((r >> 52) & 0xfff) as u32,
                r as u32,
            ));
        }
        // Guarantee regular coverage of parser/fuzzer/format/const replay across short runs too.
        if case % 16 == 0 {
            seq.push(cmd(0, (case as u32) % 8, 3, 1, 0, seed as u32 ^ case as u32));
            seq.push(cmd(1, (case as u32) % 12, case as u32, 0, 0, seed as u32 ^ case as u32));
            seq.push(cmd(2, case as u32, case as u32, 16, 5, 0));
            seq.push(cmd(6, 0, 0, 2, 0, 0));
            seq.push(cmd(7, 1, 0, 2, 0, 0));
        }

        let res = d3d8_shim_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, d3d8_shim_sequence(&seq));
        }
        decl_valid += res.decl_valid;
        decl_rejected += res.decl_rejected;
        shader_valid += res.shader_valid;
        shader_rejected += res.shader_rejected;
        dcl_synthesized += res.dcl_synthesized;
        format_checked += res.format_checked;
        wrap_hits += res.wrap_hits;
        wrap_misses += res.wrap_misses;
        wrap_evictions += res.wrap_evictions;
        sb_transitions += res.sb_transitions;
        const_replays += res.const_replays;
    }

    dxmt9_ephyra::require_hits!(
        seed,
        cases,
        decl_valid,
        decl_rejected,
        shader_valid,
        shader_rejected,
        dcl_synthesized,
        format_checked,
        wrap_hits,
        wrap_misses,
        wrap_evictions,
        sb_transitions,
        const_replays
    );
    println!(
        "D3D8 shim PBT: seed={seed} sequences={cases} decl_valid={decl_valid} decl_rejected={decl_rejected} shader_valid={shader_valid} shader_rejected={shader_rejected} dcl_synthesized={dcl_synthesized} format_checked={format_checked} wrap_hits={wrap_hits} wrap_misses={wrap_misses} wrap_evictions={wrap_evictions} sb_transitions={sb_transitions} const_replays={const_replays} warm_heap_allocs=0"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
