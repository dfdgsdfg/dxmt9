// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{chunk, put, sparse, validate};

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().expect("decimal seed")).unwrap_or(1);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);
    let mut accepted = 0;
    let mut rejected = 0;
    let mut max_steps = 0;
    for index in 0..cases {
        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
        // Generated multi-record sparse-state sequences: 1..32 canonical records.
        let count = 1 + (rng as usize % 32);
        let records = (0..count).map(|i| (28, sparse((rng >> (i % 32)) as u32), vec![])).collect::<Vec<_>>();
        let (mut bytes, mut rc, mut hc) = chunk(&records);
        let shape = index % 10;
        let expected = match shape {
            0 | 1 => true,
            2 => { let end = (rng as usize % bytes.len()).min(bytes.len() - 1); bytes.truncate(end); false },
            3 => { put(&mut bytes, 8, u32::MAX); false }, // max-cap/header arithmetic
            4 => { put(&mut bytes, 32, 48); false }, // overlapping tables/payload
            5 => { put(&mut bytes, 48, u32::MAX); false }, // unknown opcode
            6 => { // section overlaps its descriptor table
                let off = 48 + count * 32;
                put(&mut bytes, off + 64, 56); false
            },
            7 => { // stale-shaped zero generation: structurally invalid before lookup
                let mut body = vec![0; 8];
                put(&mut body, 4, 1);
                let generated = chunk(&[(26, body, vec![(6, 0, 1)])]);
                (bytes, rc, hc) = generated;
                false
            },
            8 => { // boundary empty chunk is valid
                (bytes, rc, hc) = chunk(&[]); true
            },
            _ => { put(&mut bytes, 20, u32::MAX); false },
        };
        let first = validate(&bytes, rc, hc);
        assert_eq!(first.valid != 0, expected, "seed={seed} case={index} shape={shape} result={first:?}");
        assert_eq!(first.pre_effect_ok, 1, "pre-effect publication seed={seed} case={index}");
        assert_eq!(first.ub_check, 0, "UB is not proven by an unsanitized run");
        assert_eq!(first.steps, bytes.len() as u64 + 1);
        assert_eq!(first, validate(&bytes, rc, hc), "nondeterministic validation");
        max_steps = max_steps.max(first.steps);
        if expected { accepted += 1; } else { rejected += 1; }
    }
    assert!(cases >= 10 && accepted > 0 && rejected > 0, "all ten V2 shapes required");
    println!("V2 seeded PBT passed: seed={seed} cases={cases} accepted={accepted} rejected={rejected} max_input_work_units={max_steps}");
    println!("Discovery only: no exhaustive proof, live registry, UB proof, measured cost bound, or benchmark timing claim");
}
