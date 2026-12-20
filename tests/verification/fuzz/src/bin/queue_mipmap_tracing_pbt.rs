// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{next_seed, queue_mipmap_tracing_sequence, QueueMipmapTracingCommand};

fn cmd(op: u32, slot: u32, size: u32, flags: u32) -> QueueMipmapTracingCommand {
    QueueMipmapTracingCommand {
        op,
        slot,
        size,
        flags,
    }
}

#[test]
fn rejects_invalid_and_verifies_queue_mipmap_and_tracing() {
    assert_eq!(
        queue_mipmap_tracing_sequence(&[cmd(99, 0, 0, 0)]).error,
        1
    );
    let seq = [
        cmd(0, 0, 128, 3),
        cmd(1, 0, 64, 0),
        cmd(2, 0, 0, 1),
        cmd(2, 0, 0, 0),
        cmd(3, 0, 0, 0),
        cmd(5, 0, 0, 0),
        cmd(6, 3, 0, 0),
        cmd(6, 3, 0, 2),
        cmd(7, 1, 0, 0),
        cmd(7, 1, 0, 1),
        cmd(4, 0, 0, 5),
        cmd(0, 0, 64, 0),
    ];
    let res = queue_mipmap_tracing_sequence(&seq);
    assert_eq!(res.error, 0);
    assert_eq!(res.chunks_enqueued, 1);
    assert_eq!(res.mutations_enqueued, 1);
    assert_eq!(res.items_encoded, 2);
    assert_eq!(res.completions_retired, 1);
    assert_eq!(res.rejected_enqueues, 1);
    assert_eq!(res.leaked_owners, 0);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 10000);
    let mut rng = seed.max(1);
    let (mut chunks, mut muts, mut encoded, mut retired, mut mips, mut trace) =
        (0u64, 0u64, 0u64, 0u64, 0u64, 0u64);

    for case in 0..cases {
        let len = 18 + (next_seed(&mut rng) % 28) as usize;
        let mut seq = Vec::with_capacity(len);
        for step in 0..len {
            let r = next_seed(&mut rng);
            let pick = (r % 100) as u32;
            // Bias failStop/shutdown (op=4) toward rare or late steps so queues run deep.
            let op = if pick < 22 {
                0
            } else if pick < 36 {
                1
            } else if pick < 56 {
                2
            } else if pick < 70 {
                3
            } else if pick < 74 && step + 3 >= len {
                4
            } else if pick < 82 {
                5
            } else if pick < 91 {
                6
            } else {
                7
            };
            let slot = ((r >> 8) % 24) as u32;
            let size = ((r >> 14) % 512) as u32;
            let flags = ((r >> 23) & 0x7) as u32;
            seq.push(cmd(op, slot, size, flags));
        }

        let res = queue_mipmap_tracing_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        assert_eq!(res.leaked_owners, 0, "seed={seed} case={case}");
        chunks += res.chunks_enqueued;
        muts += res.mutations_enqueued;
        encoded += res.items_encoded;
        retired += res.completions_retired;
        mips += res.mipmap_transitions;
        trace += res.tracing_transitions;
    }

    dxmt9_ephyra::require_hits!(seed, cases, chunks, muts, encoded, retired, mips, trace);
    println!(
        "Queue, mipmap & GPU tracing PBT: seed={seed} sequences={cases} chunks={chunks} muts={muts} encoded={encoded} retired={retired} mips={mips} trace={trace}"
    );
}
