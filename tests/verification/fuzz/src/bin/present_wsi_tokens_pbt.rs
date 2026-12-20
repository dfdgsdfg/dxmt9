// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, present_wsi_tokens_sequence, PresentWsiCommand};

fn cmd(op: u32, slot: u32, latency: u32, backbuffers: u32, flags: u32) -> PresentWsiCommand {
    PresentWsiCommand {
        op,
        slot,
        latency,
        backbuffers,
        flags,
    }
}

#[test]
fn rejects_invalid_and_checks_present_policy_and_aba() {
    assert_eq!(
        present_wsi_tokens_sequence(&[cmd(99, 0, 0, 0, 0)]).error,
        1
    );
    let seq = [
        cmd(0, 3, 3, 2, 0),
        cmd(1, 4, 2, 0, 0),
        cmd(4, 0, 0, 0, 1),
        cmd(4, 0, 0, 0, 2),
        cmd(2, 0, 0, 0, 0), // Retired token operations in older seeds are inert.
        cmd(3, 0, 0, 0, 0),
        cmd(5, 0, 0, 0, 1), // The old reset flag still permits stale-ID checks.
    ];
    let res = present_wsi_tokens_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.steps, seq.len() as u64);
    assert_eq!(res.policy_checks, 2);
    assert_eq!(res.presenter_ops, 2);
    assert_eq!(res.aba_null_hits, 2);
    assert_eq!(res.warm_heap_allocs, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);
    let (mut policy, mut presenter_ops, mut aba, mut allocs) = (0u64, 0u64, 0u64, 0u64);

    for case in 0..cases {
        let len = 18 + (next_seed(&mut rng) % 24) as usize;
        let mut seq = Vec::with_capacity(len);
        for _ in 0..len {
            let r = next_seed(&mut rng);
            let op = (r % 6) as u32;
            let slot = ((r >> 4) % 8) as u32;
            let latency = ((r >> 8) % 8) as u32;
            let backbuffers = ((r >> 12) % 5) as u32;
            let flags = ((r >> 16) & 0xf) as u32;
            seq.push(cmd(op, slot, latency, backbuffers, flags));
        }

        let res = present_wsi_tokens_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.warm_heap_allocs, 0, "seed={seed} case={case}");
        if case < 16 {
            assert_eq!(res, present_wsi_tokens_sequence(&seq));
        }
        policy += res.policy_checks;
        presenter_ops += res.presenter_ops;
        aba += res.aba_null_hits;
        allocs += res.warm_heap_allocs;
    }

    dxmt9_ephyra::require_hits!(seed, cases, policy, presenter_ops, aba);
    println!(
        "Present & WSI tokens PBT: seed={seed} sequences={cases} policy_checks={policy} presenter_ops={presenter_ops} aba_null_hits={aba} warm_heap_allocs={allocs}"
    );
}
