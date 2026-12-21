// SPDX-License-Identifier: LGPL-2.1-or-later
use dxmt9_ephyra::{com_slots_lease_sequence, next_seed, ComSlotsLeaseCommand};

fn cmd(op: u32, a: u32, b: u32, c: u32, seed: u64) -> ComSlotsLeaseCommand {
    ComSlotsLeaseCommand { op, a, b, c, seed }
}

#[test]
fn rejects_invalid_and_exercises_com_slots_lease_and_profiles() {
    assert_eq!(com_slots_lease_sequence(&[cmd(99, 0, 0, 0, 1)]).error, 1);
    let seq = [
        cmd(0, 2, 0, 0, 101),
        cmd(0, 1, 0, 0, 102),
        cmd(0, 1, 0, 0, 103),
        cmd(0, 3, 0, 0, 104),
        cmd(1, 3, 0, 0, 201),
        cmd(1, 3, 0, 0, 202),
        cmd(1, 20, 1, 0, 203),
        cmd(2, 40, 0, 0, 301),
        cmd(3, 0, 0, 0, 401),
        cmd(3, 1, 0, 0, 402),
        cmd(4, 0, 0, 0, 501),
        cmd(4, 1, 0, 0, 502),
    ];
    let res = com_slots_lease_sequence(&seq);
    assert_eq!(res.error, 0, "res={res:?}");
    assert!(res.com_transitions >= 4);
    assert!(res.com_destroys >= 1);
    assert!(res.subresource_hits >= 1);
    assert!(res.level_cache_hits >= 1);
    assert!(res.slot_table_appends >= 20);
    assert!(res.lease_ranges_merged >= 1);
    assert!(res.lease_coalesced_verified >= 1);
    assert!(res.profile_lookups >= 2);
    assert!(res.profile_hits >= 1);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let seed: u64 = args.get(1).map(|s| s.parse().unwrap()).unwrap_or(12345);
    let cases = dxmt9_ephyra::case_count(args.get(2), 5000);
    let mut rng = seed.max(1);

    let mut total_com_tr = 0u64;
    let mut total_com_des = 0u64;
    let mut total_sub_hit = 0u64;
    let mut total_lvl_hit = 0u64;
    let mut total_slot_app = 0u64;
    let mut total_lease_m = 0u64;
    let mut total_lease_c = 0u64;
    let mut total_prof_l = 0u64;
    let mut total_prof_h = 0u64;

    for case in 0..cases {
        let mut seq = Vec::with_capacity(64);
        let ops = 48 + (next_seed(&mut rng) % 32) as usize;
        for _ in 0..ops {
            let r = next_seed(&mut rng);
            let op = (r % 5) as u32;
            let a = ((r >> 8) & 0xFFFF) as u32;
            let b = ((r >> 24) & 0xFFFF) as u32;
            let c = ((r >> 40) & 0xFFFF) as u32;
            seq.push(cmd(op, a, b, c, next_seed(&mut rng)));
        }
        // Always close out with a final takeCoalesced check so every dirty write is verified.
        seq.push(cmd(3, 1, 0, 0, next_seed(&mut rng)));
        let res = com_slots_lease_sequence(&seq);
        assert_eq!(res.error, 0, "seed={seed} case={case} res={res:?}");
        total_com_tr += res.com_transitions;
        total_com_des += res.com_destroys;
        total_sub_hit += res.subresource_hits;
        total_lvl_hit += res.level_cache_hits;
        total_slot_app += res.slot_table_appends;
        total_lease_m += res.lease_ranges_merged;
        total_lease_c += res.lease_coalesced_verified;
        total_prof_l += res.profile_lookups;
        total_prof_h += res.profile_hits;
    }

    dxmt9_ephyra::require_hits!(
        seed,
        cases,
        total_com_tr,
        total_com_des,
        total_sub_hit,
        total_lvl_hit,
        total_slot_app,
        total_lease_m,
        total_lease_c,
        total_prof_l,
        total_prof_h,
    );
    println!(
        "COM/Slots/Lease/Profiles PBT: seed={seed} cases={cases} com(tr={total_com_tr} des={total_com_des}) cache(sub={total_sub_hit} lvl={total_lvl_hit}) slot(app={total_slot_app}) lease(m={total_lease_m} coal={total_lease_c}) prof(l={total_prof_l} h={total_prof_h})"
    );
    println!("Discovery only; no GPU, concurrency, sanitizer, exhaustive proof or benchmark timing claim");
}
