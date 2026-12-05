// SPDX-License-Identifier: MIT
use dxmt9_ephyra::{encoder_sequence, next_seed, EncoderChunk, EncoderCommand};
fn command(opcode: u32, selector: u32, value: u32, flags: u32) -> EncoderCommand {
    EncoderCommand { opcode, selector, value, flags }
}
#[test]
fn empty_chunk_and_input_rejection() {
    let cfg = EncoderChunk { first: 0, count: 0, policy: 0, cap: 0,
        clipped: 0, fault_step: u32::MAX };
    let result = encoder_sequence(&[],&[cfg]);
    assert_eq!(result.error,0);
    assert_eq!(result.committed_sub_cbs,1);
    assert_eq!(result.warm_heap_allocs,0);
    let bad = EncoderChunk { count: 1, ..cfg };
    assert_eq!(encoder_sequence(&[],&[bad]).error,1);
    assert_eq!(encoder_sequence(&[command(99,0,0,0)],&[bad]).error,1);
}
fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases: usize = args.get(2).map(|s| s.parse().unwrap()).unwrap_or(5000);
    let mut rng = seed.max(1);
    let (mut records, mut draws, mut faults, mut allocations) = (0,0,0,0);
    let mut worst = (0u64,0usize,0u64,0u64);
    for case in 0..cases {
        let mut program = Vec::new();
        let mut chunks = Vec::new();
        for generation in 0..3 {
            let first = program.len();
            let r = next_seed(&mut rng);
            // Fake sink compares float banks with IEEE equality; exclude NaNs.
            let value = if generation == 1 { 0x3f000000 | (r as u32 & 0x7fffff) }
                else { seed as u32 & 0x7fffff };
            program.push(command(28,0,(r%6) as u32,0));
            program.push(command(28,3,(r%2) as u32,0));
            for bank in 0..6 { program.push(command(14+bank,case as u32,value,0)); }
            // Clear-only flush, coalesced aspect replacement, partial rectangle,
            // state switch with pending intent, reopened pass and UP/fan bytes.
            for mask in [1,2,4,7] { program.push(command(20,0,value,mask)); }
            program.push(command(28,0,((r+2)%6) as u32,0));
            program.push(command(20,0,!value,6));
            for op in 1..=4 { program.push(command(op,0,value,(r as u32)&3)); }
            program.push(command(28,1,((r+2)%6) as u32,0));
            program.push(command(1,0,value,0));
            program.push(command(1,0,value,0));
            program.push(command(20,0,value,8|((r as u32)%7+1)));
            program.push(command(28,2,(r%12) as u32,(r as u32)&1));
            program.push(command(4,0,value,1));
            for op in [22,23,24,25,26,27,29,30,21] { program.push(command(op,0,0,0)); }
            chunks.push(EncoderChunk { first: first as u32, count: (program.len()-first) as u32,
                policy: (case%3) as u32, cap: (r%5) as u32, clipped: (case%7 == 0) as u32,
                fault_step: u32::MAX });
        }
        let result = encoder_sequence(&program,&chunks);
        assert_eq!(result.error,0,"seed={seed} case={case} result={result:?} chunks={chunks:?} program={program:?}");
        assert_eq!(result.warm_heap_allocs,0);
        if case < 10 { assert_eq!(result,encoder_sequence(&program,&chunks)); }
        records += result.records; draws += result.draws; allocations += result.warm_heap_allocs;
        let cost = result.opened_passes + result.committed_sub_cbs;
        if cost > worst.0 { worst = (cost,case,result.opened_passes,result.committed_sub_cbs); }
        // Sweep every backend failure ordinal on a prefix-committing chunk.
        // The oracle compares the exact visible prefix; no successful tail may
        // escape and draining is mandatory iff some prefix was committed.
        if case < 30 {
            let mut cfg = chunks[0]; cfg.policy = 2; cfg.cap = 1;
            let baseline = encoder_sequence(&program,&[cfg]);
            assert_eq!(baseline.error,0);
            for step in 0..baseline.backend_steps {
                cfg.fault_step = step;
                let failed = encoder_sequence(&program,&[cfg]);
                assert_eq!(failed.error,0,"seed={seed} case={case} fault={step} result={failed:?}");
                assert_eq!(failed.fault_checks,1);
                faults += failed.fault_checks; allocations += failed.warm_heap_allocs;
            }
        }
    }
    println!("Direct encoder PBT: seed={seed} sequences={cases} records={records} draws={draws} fault_checks={faults} warm_heap_allocs={allocations}");
    println!("Worst split cost: seed={seed} case={} opened_passes={} committed_sub_cbs={} cost={}",worst.1,worst.2,worst.3,worst.0);
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
