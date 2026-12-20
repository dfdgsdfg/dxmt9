// SPDX-License-Identifier: LGPL-2.1-or-later
//! Concrete traces use decimal u32 fields, in C ABI order, from fresh state.
use crate::{
    direct_binding_shadow_sequence, direct_sequence, encoder_sequence, query_lifecycle_sequence,
    ring_proof_sequence, DirectCommand, DirectResult, EncoderChunk, EncoderCommand, EncoderResult,
    QueryCommand, QueryResult, RingProofCommand, RingProofResult, ShadowCommand, ShadowResult,
};
use std::fmt::Debug;
use std::io::Write;
use std::path::{Path, PathBuf};

pub struct Campaign {
    pub seed: u64,
    pub cases: usize,
    save: Option<(usize, PathBuf)>,
}

impl Campaign {
    pub fn parse(target: &str, default_cases: usize) -> Option<Self> {
        let args: Vec<_> = std::env::args().skip(1).collect();
        if args.first().map(String::as_str) == Some("--replay") {
            assert_eq!(args.len(), 2, "--replay PATH");
            let path = Path::new(&args[1]);
            assert!(path.metadata().unwrap().len() <= 65536, "oversize replay");
            let input = std::fs::read_to_string(path).unwrap();
            let (seed, case, trace) = decode(target, &input).expect("invalid replay");
            let run = Self {
                seed,
                cases: 1,
                save: None,
            };
            match trace {
                Trace::Encoder(commands, chunks) => {
                    println!("{:?}", run.encoder(case, &commands, &chunks))
                }
                Trace::Query(commands) => println!("{:?}", run.query(case, &commands)),
                Trace::DirectState(commands) => println!("{:?}", run.direct_state(case, &commands)),
                Trace::DirectShadow(commands) => {
                    println!("{:?}", run.direct_binding_shadow(case, &commands))
                }
                Trace::RingProof(commands) => println!("{:?}", run.ring_proof(case, &commands)),
            }
            return None;
        }
        assert!(
            args.len() <= 2 || (args.len() == 5 && args[2] == "--save-case"),
            "[SEED CASES [--save-case INDEX PATH]]"
        );
        let seed = args.first().map(|s| s.parse().unwrap()).unwrap_or(12345);
        let cases = crate::case_count(args.get(1), default_cases);
        let save = (args.len() == 5).then(|| {
            let index = args[3].parse().unwrap();
            assert!(index < cases, "case index outside campaign");
            (index, PathBuf::from(&args[4]))
        });
        Some(Self { seed, cases, save })
    }

    fn check<T: Debug + Eq>(
        &self,
        case: usize,
        target: &str,
        execute: impl Fn() -> T,
        valid: impl Fn(&T) -> bool,
        encode: impl Fn() -> String,
        ordinary: bool,
    ) -> T {
        let first = execute();
        let save = self.save.as_ref().filter(|(i, _)| ordinary && *i == case);
        let replay =
            (case < 16 || self.cases == 1 || save.is_some() || !valid(&first)).then(execute);
        let failed = !valid(&first) || replay.as_ref().is_some_and(|r| *r != first);
        if failed || save.is_some() {
            let path = if failed {
                let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("out");
                std::fs::create_dir_all(&dir).unwrap();
                let stamp = std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_nanos();
                dir.join(format!("{target}-{}-{case}-{stamp}.trace", self.seed))
            } else {
                save.unwrap().1.clone()
            };
            let mut file = std::fs::File::create_new(&path).unwrap();
            writeln!(
                file,
                "dxmt9-v1 {target} {} {case}\n{}# first={first:?} replay={replay:?}",
                self.seed,
                encode()
            )
            .unwrap();
            assert!(
                !failed,
                "{target} seed={} case={case} first={first:?} replay={replay:?} trace={path:?}",
                self.seed
            );
        }
        first
    }

    pub fn encoder(
        &self,
        case: usize,
        commands: &[EncoderCommand],
        chunks: &[EncoderChunk],
    ) -> EncoderResult {
        let fault = chunks.iter().any(|c| c.fault_step != u32::MAX);
        self.check(
            case,
            "encoder",
            || encoder_sequence(commands, chunks),
            |r| {
                r.error == 0
                    && r.warm_heap_allocs == 0
                    && r.fault_checks == u64::from(fault)
                    && r.chunks == chunks.len() as u64
                    && r.records == commands.len() as u64
            },
            || encode_encoder(commands, chunks),
            chunks.len() == 3 && !fault,
        )
    }

    pub fn query(&self, case: usize, commands: &[QueryCommand]) -> QueryResult {
        self.check(
            case,
            "query",
            || query_lifecycle_sequence(commands),
            |r| r.error == 0 && r.warm_heap_allocs == 0 && r.steps == commands.len() as u64,
            || encode_query(commands),
            true,
        )
    }

    pub fn direct_state(&self, case: usize, commands: &[DirectCommand]) -> DirectResult {
        self.check(
            case,
            "direct_state",
            || direct_sequence(commands),
            |r| r.error == 0 && r.warm_heap_allocs == 0 && r.steps == commands.len() as u64,
            || encode_direct_state(commands),
            true,
        )
    }

    pub fn direct_binding_shadow(&self, case: usize, commands: &[ShadowCommand]) -> ShadowResult {
        self.check(
            case,
            "direct_binding_shadow",
            || direct_binding_shadow_sequence(commands),
            |r| r.error == 0 && r.warm_heap_allocs == 0 && r.steps == commands.len() as u64,
            || encode_direct_shadow(commands),
            true,
        )
    }

    pub fn ring_proof(&self, case: usize, commands: &[RingProofCommand]) -> RingProofResult {
        self.check(
            case,
            "ring_proof",
            || ring_proof_sequence(commands),
            |r| r.error == 0 && r.warm_heap_allocs == 0 && r.steps == commands.len() as u64,
            || encode_ring_proof(commands),
            true,
        )
    }
}

fn encode_direct_state(commands: &[DirectCommand]) -> String {
    commands
        .iter()
        .map(|c| {
            format!(
                "d {} {} {} {} {} {} {}\n",
                c.op, c.kind, c.slot, c.selector, c.value, c.count, c.flags
            )
        })
        .collect()
}

fn encode_direct_shadow(commands: &[ShadowCommand]) -> String {
    commands
        .iter()
        .map(|c| {
            format!(
                "s {} {} {} {} {} {} {} {}\n",
                c.op, c.slot, c.handle, c.offset, c.a, c.b, c.c, c.d
            )
        })
        .collect()
}

fn encode_ring_proof(commands: &[RingProofCommand]) -> String {
    commands
        .iter()
        .map(|c| {
            format!(
                "r {} {} {} {} {} {}\n",
                c.op, c.a, c.b, c.c, c.d, c.reserved
            )
        })
        .collect()
}

fn encode_query(commands: &[QueryCommand]) -> String {
    commands
        .iter()
        .map(|c| format!("q {} {} {} {}\n", c.op, c.query, c.value, c.flags))
        .collect()
}

fn encode_encoder(commands: &[EncoderCommand], chunks: &[EncoderChunk]) -> String {
    let mut text: String = commands
        .iter()
        .map(|c| format!("e {} {} {} {}\n", c.opcode, c.selector, c.value, c.flags))
        .collect();
    for c in chunks {
        text.push_str(&format!(
            "c {} {} {} {} {} {}\n",
            c.first, c.count, c.policy, c.cap, c.clipped, c.fault_step
        ));
    }
    text
}

enum Trace {
    Encoder(Vec<EncoderCommand>, Vec<EncoderChunk>),
    Query(Vec<QueryCommand>),
    DirectState(Vec<DirectCommand>),
    DirectShadow(Vec<ShadowCommand>),
    RingProof(Vec<RingProofCommand>),
}

fn decode(target: &str, text: &str) -> Option<(u64, usize, Trace)> {
    let mut lines = text.lines();
    let header = lines.next()?.split_whitespace().collect::<Vec<_>>();
    let ["dxmt9-v1", kind, seed, case] = header.as_slice() else {
        return None;
    };
    if *kind != target {
        return None;
    }
    let (mut queries, mut commands, mut chunks) = (vec![], vec![], vec![]);
    let (mut direct_cmds, mut shadow_cmds, mut ring_cmds) = (vec![], vec![], vec![]);
    let mut next = 0;
    let mut fault = false;
    for line in lines.filter(|l| !l.starts_with('#')) {
        let (key, rest) = line.split_once(' ')?;
        if target == "direct_binding_shadow" && key == "s" {
            let vals = rest
                .split_whitespace()
                .map(str::parse::<u64>)
                .collect::<Result<Vec<_>, _>>()
                .ok()?;
            if let &[op, slot, handle, offset, a, b, c, d] = vals.as_slice() {
                if shadow_cmds.len() < 256 {
                    shadow_cmds.push(ShadowCommand {
                        op: op as u32,
                        slot: slot as u32,
                        handle,
                        offset,
                        a: a as u32,
                        b: b as u32,
                        c: c as u32,
                        d: d as u32,
                    });
                    continue;
                }
            }
            return None;
        }
        let values = rest
            .split_whitespace()
            .map(str::parse::<u32>)
            .collect::<Result<Vec<_>, _>>()
            .ok()?;
        match (target, key, values.as_slice()) {
            ("query", "q", &[op, query, value, flags])
                if queries.len() < 64 && op <= 6 && query < 8 && flags <= 1 =>
            {
                queries.push(QueryCommand {
                    op,
                    query,
                    value,
                    flags,
                })
            }
            ("direct_state", "d", &[op, kind, slot, selector, value, count, flags])
                if direct_cmds.len() < 256 =>
            {
                direct_cmds.push(DirectCommand {
                    op,
                    kind,
                    slot,
                    selector,
                    value,
                    count,
                    flags,
                })
            }
            ("ring_proof", "r", &[op, a, b, c, d, reserved]) if ring_cmds.len() < 256 => {
                ring_cmds.push(RingProofCommand {
                    op,
                    a,
                    b,
                    c,
                    d,
                    reserved,
                })
            }
            ("encoder", "e", &[opcode, selector, value, flags])
                if chunks.is_empty() && commands.len() < 1024 =>
            {
                commands.push(EncoderCommand {
                    opcode,
                    selector,
                    value,
                    flags,
                })
            }
            ("encoder", "c", &[first, count, policy, cap, clipped, fault_step])
                if !fault
                    && chunks.len() < 3
                    && first == next
                    && count > 0
                    && count <= 1024
                    && policy <= 2
                    && clipped <= 1 =>
            {
                chunks.push(EncoderChunk {
                    first,
                    count,
                    policy,
                    cap,
                    clipped,
                    fault_step,
                });
                next += count;
                fault = fault_step != u32::MAX;
            }
            _ => return None,
        }
    }
    let trace = match target {
        "query" if !queries.is_empty() => Trace::Query(queries),
        "direct_state" if !direct_cmds.is_empty() => Trace::DirectState(direct_cmds),
        "direct_binding_shadow" if !shadow_cmds.is_empty() => Trace::DirectShadow(shadow_cmds),
        "ring_proof" if !ring_cmds.is_empty() => Trace::RingProof(ring_cmds),
        "encoder" if next != 0 && next as usize == commands.len() => {
            Trace::Encoder(commands, chunks)
        }
        _ => return None,
    };
    Some((seed.parse().ok()?, case.parse().ok()?, trace))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn concrete_order_and_fault_ordinal_round_trip() {
        let text = "dxmt9-v1 encoder 1 2\ne 28 0 1 0\ne 1 0 0 1\nc 0 2 2 1 0 7\n";
        let (1, 2, Trace::Encoder(program, chunks)) = decode("encoder", text).unwrap() else {
            panic!()
        };
        assert!(text.ends_with(&encode_encoder(&program, &chunks)));
        assert!(decode("encoder", &text.replace("c 0", "c 1")).is_none());
        assert!(decode("query", text).is_none());
        let query = "dxmt9-v1 query 7 0\nq 0 3 0 0\nq 2 3 33 0\nq 5 3 0 0\n";
        let (_, _, Trace::Query(commands)) = decode("query", query).unwrap() else {
            panic!()
        };
        assert!(query.ends_with(&encode_query(&commands)));
        assert!(decode("query", "dxmt9-v1 query 1 0\n").is_none());
        assert!(decode("query", &query.replace("q 5", "q 99")).is_none());

        let ds = "dxmt9-v1 direct_state 9 1\nd 1 1 0 7 1 1 0\nd 2 0 0 0 0 0 0\n";
        let (9, 1, Trace::DirectState(ds_cmds)) = decode("direct_state", ds).unwrap() else {
            panic!()
        };
        assert!(ds.ends_with(&encode_direct_state(&ds_cmds)));

        let sh = "dxmt9-v1 direct_binding_shadow 3 4\ns 1 0 42 64 1 2 3 4\n";
        let (3, 4, Trace::DirectShadow(sh_cmds)) = decode("direct_binding_shadow", sh).unwrap()
        else {
            panic!()
        };
        assert!(sh.ends_with(&encode_direct_shadow(&sh_cmds)));

        let rp = "dxmt9-v1 ring_proof 5 6\nr 0 4 0 0 0 0\nr 1 1 0 0 0 0\n";
        let (5, 6, Trace::RingProof(rp_cmds)) = decode("ring_proof", rp).unwrap() else {
            panic!()
        };
        assert!(rp.ends_with(&encode_ring_proof(&rp_cmds)));
    }

    #[test]
    #[should_panic(expected = "positive case count")]
    fn zero_cases_cannot_pass() {
        crate::case_count(Some(&"0".to_string()), 1);
    }
}
