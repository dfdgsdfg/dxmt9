// SPDX-License-Identifier: MIT
use dxmt9_ephyra::{next_seed, segmented_transport_registry_sequence, WireRegistryCommand};

fn cmd(op: u32, slot: u32, kind: u32, mutate_mode: u32, value: u32) -> WireRegistryCommand {
    WireRegistryCommand {
        op,
        slot,
        kind,
        mutate_mode,
        value,
    }
}

#[test]
fn rejects_invalid_and_enforces_aba_reentrancy_and_segmented_transport() {
    assert_eq!(
        segmented_transport_registry_sequence(&[cmd(99, 0, 0, 0, 0)]).error,
        1
    );
    let seq = [
        cmd(0, 0, 2, 0, 11),
        cmd(0, 1, 0, 0, 22),
        cmd(2, 0, 2, 0, 0),
        cmd(3, 0, 2, 0, 8),
        cmd(1, 0, 2, 0, 0),
        cmd(4, 0, 0, 0, 7),
        cmd(4, 0, 0, 3, 7),
        cmd(5, 0, 0, 0, 99),
    ];
    let res = segmented_transport_registry_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.inserts, 2);
    assert_eq!(res.erases, 1);
    assert!(res.aba_rejects >= 1);
    assert!(res.reentrant_guards >= 1);
    assert_eq!(res.segmented_valid, 1);
    assert_eq!(res.segmented_rejected, 1);
    assert_eq!(res.slot_table_appends, 1);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases: usize = args.get(2).map(|s| s.parse().unwrap()).unwrap_or(10000);
    let mut rng = seed.max(1);
    let (mut inserts, mut erases, mut retains, mut aba, mut seg_v, mut seg_r) =
        (0u64, 0u64, 0u64, 0u64, 0u64, 0u64);

    for case in 0..cases {
        let len = 14 + (next_seed(&mut rng) % 20) as usize;
        let mut seq = Vec::with_capacity(len);
        for _ in 0..len {
            let r = next_seed(&mut rng);
            let op = (r % 6) as u32;
            let slot = ((r >> 4) % 16) as u32;
            let kind = ((r >> 8) % 6) as u32;
            let mutate_mode = if (r & 0x1000) == 0 {
                0
            } else {
                (((r >> 13) % 5) + 1) as u32
            };
            let value = ((r >> 16) & 0xffff) as u32;
            seq.push(cmd(op, slot, kind, mutate_mode, value));
        }

        let res = segmented_transport_registry_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        if case < 16 {
            assert_eq!(res, segmented_transport_registry_sequence(&seq));
        }
        inserts += res.inserts;
        erases += res.erases;
        retains += res.retains;
        aba += res.aba_rejects;
        seg_v += res.segmented_valid;
        seg_r += res.segmented_rejected;
    }

    println!(
        "Segmented transport & wire registry PBT: seed={seed} sequences={cases} inserts={inserts} erases={erases} retains={retains} aba_rejects={aba} seg_valid={seg_v} seg_rejected={seg_r}"
    );
}
