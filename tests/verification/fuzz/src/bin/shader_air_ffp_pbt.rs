// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, shader_air_ffp_sequence, ShaderAirFfpCommand};

fn cmd(op: u32, a: u32, b: u32, c: u32, seed: u64) -> ShaderAirFfpCommand {
    ShaderAirFfpCommand { op, a, b, c, seed }
}

#[test]
fn rejects_invalid_and_exercises_d3dbc_ffp_and_air_emitter() {
    assert_eq!(shader_air_ffp_sequence(&[cmd(99, 0, 0, 0, 1)]).error, 1);
    let seq = [
        cmd(0, 0, 0, 0, 101),
        cmd(0, 1, 0, 0, 202),
        cmd(0, 2, 0, 0, 303),
        cmd(0, 3, 1, 0, 350),
        cmd(1, 1, 0, 0, 404),
        cmd(1, 2, 1, 1, 505),
        cmd(2, 1, 0, 0, 606),
        cmd(2, 3, 1, 1, 707),
    ];
    let res = shader_air_ffp_sequence(&seq);
    assert_eq!(res.error, 0, "res={res:?}");
    assert!(res.scan_valid >= 1);
    assert!(res.scan_rejected >= 1);
    assert!(res.ffp_vs_lowered >= 1);
    assert!(res.ffp_vs_air_emitted >= 1);
    assert!(res.ffp_ps_lowered >= 1);
    assert!(res.ffp_ps_air_emitted >= 1);
    assert!(res.air_traces_emitted >= 1);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 1000);
    let mut rng = seed.max(1);

    let mut total_scan_valid = 0u64;
    let mut total_scan_rej = 0u64;
    let mut total_dec_ok = 0u64;
    let mut total_dec_rej = 0u64;
    let mut total_vs_low = 0u64;
    let mut total_vs_air = 0u64;
    let mut total_ps_low = 0u64;
    let mut total_ps_air = 0u64;
    let mut total_traces = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(16);
        for _ in 0..12 {
            let r = next_seed(&mut rng);
            let op = (r % 3) as u32;
            let a = ((r >> 8) & 0xFFFF) as u32;
            let b = ((r >> 24) & 0xFFFF) as u32;
            let c = ((r >> 40) & 0xFFFF) as u32;
            seq.push(cmd(op, a, b, c, next_seed(&mut rng)));
        }
        let res = shader_air_ffp_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        total_scan_valid += res.scan_valid;
        total_scan_rej += res.scan_rejected;
        total_dec_ok += res.decode_ok;
        total_dec_rej += res.decode_rejected;
        total_vs_low += res.ffp_vs_lowered;
        total_vs_air += res.ffp_vs_air_emitted;
        total_ps_low += res.ffp_ps_lowered;
        total_ps_air += res.ffp_ps_air_emitted;
        total_traces += res.air_traces_emitted;
    }

    dxmt9_ephyra::require_hits!(
        seed,
        cases,
        total_scan_valid,
        total_scan_rej,
        total_dec_ok,
        total_dec_rej,
        total_vs_low,
        total_vs_air,
        total_ps_low,
        total_ps_air,
        total_traces,
    );
    println!(
        "Shader AIR/FFP/D3DBC PBT: seed={seed} cases={cases} scan(ok={total_scan_valid} rej={total_scan_rej}) dec(ok={total_dec_ok} rej={total_dec_rej}) ffp_vs(low={total_vs_low} air={total_vs_air}) ffp_ps(low={total_ps_low} air={total_ps_air}) traces={total_traces}"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
