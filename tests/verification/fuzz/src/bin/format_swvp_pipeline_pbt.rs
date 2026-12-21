// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{format_swvp_pipeline_sequence, next_seed, FormatSwvpPipelineCommand};

fn cmd(op: u32, a: u32, b: u32, c: u32, seed: u64) -> FormatSwvpPipelineCommand {
    FormatSwvpPipelineCommand { op, a, b, c, seed }
}

#[test]
fn rejects_invalid_and_exercises_swvp_format_and_pipeline_key() {
    assert_eq!(format_swvp_pipeline_sequence(&[cmd(99, 0, 0, 0, 1)]).error, 1);
    let seq = [
        cmd(0, 0, 0, 0, 101),
        cmd(0, 14, 1, 0, 202),
        cmd(1, 0, 0, 0, 303),
        cmd(1, 1, 1, 0, 404),
        cmd(1, 2, 2, 0, 505),
        cmd(2, 0, 0, 0, 606),
        cmd(3, 0, 0, 0, 707),
    ];
    let res = format_swvp_pipeline_sequence(&seq);
    assert_eq!(res.error, 0, "res={res:?}");
    assert!(res.swvp_codec_roundtrips >= 1);
    assert!(res.swvp_special_floats >= 1);
    assert!(res.format_fill_canary_ok >= 1);
    assert!(res.format_copy_stretch_ok >= 1);
    assert!(res.format_depth_fill_ok >= 1);
    assert!(res.shadow_bounds_checked >= 1);
    assert!(res.pipeline_key_perturbations >= 1);
    assert!(res.varying_linkage_checked >= 1);
    assert!(res.vertex_desc_checked >= 1);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 3000);
    let mut rng = seed.max(1);

    let mut total_swvp = 0u64;
    let mut total_special = 0u64;
    let mut total_fill = 0u64;
    let mut total_copy = 0u64;
    let mut total_depth = 0u64;
    let mut total_shadow = 0u64;
    let mut total_pkey = 0u64;
    let mut total_var = 0u64;
    let mut total_vdesc = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(24);
        for _ in 0..20 {
            let r = next_seed(&mut rng);
            let op = (r % 4) as u32;
            let a = ((r >> 8) & 0xFFFF) as u32;
            let b = ((r >> 24) & 0xFFFF) as u32;
            let c = ((r >> 40) & 0xFFFF) as u32;
            seq.push(cmd(op, a, b, c, next_seed(&mut rng)));
        }
        let res = format_swvp_pipeline_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        total_swvp += res.swvp_codec_roundtrips;
        total_special += res.swvp_special_floats;
        total_fill += res.format_fill_canary_ok;
        total_copy += res.format_copy_stretch_ok;
        total_depth += res.format_depth_fill_ok;
        total_shadow += res.shadow_bounds_checked;
        total_pkey += res.pipeline_key_perturbations;
        total_var += res.varying_linkage_checked;
        total_vdesc += res.vertex_desc_checked;
    }

    dxmt9_ephyra::require_hits!(
        seed,
        cases,
        total_swvp,
        total_special,
        total_fill,
        total_copy,
        total_depth,
        total_shadow,
        total_pkey,
        total_var,
        total_vdesc,
    );
    println!(
        "Format/SWVP/PipelineKey PBT: seed={seed} cases={cases} swvp(rt={total_swvp} spec={total_special}) fmt(fill={total_fill} copy={total_copy} depth={total_depth} shadow={total_shadow}) pipe(key={total_pkey} var={total_var} vdesc={total_vdesc})"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
