// SPDX-License-Identifier: MIT
//! Concrete traces use decimal u32 fields, in C ABI order, from fresh state.
use crate::{
    encoder_sequence, query_lifecycle_sequence, EncoderChunk, EncoderCommand, EncoderResult,
    QueryCommand, QueryResult,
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
    let mut next = 0;
    let mut fault = false;
    for line in lines.filter(|l| !l.starts_with('#')) {
        let (key, rest) = line.split_once(' ')?;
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
    }

    #[test]
    #[should_panic(expected = "positive case count")]
    fn zero_cases_cannot_pass() {
        crate::case_count(Some(&"0".to_string()), 1);
    }
}
