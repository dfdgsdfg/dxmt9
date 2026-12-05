// SPDX-License-Identifier: MIT
//! Standalone seeded discovery scaffold, not a vendored upstream Ephyra engine.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ResultCounters {
    pub valid: u32,
    pub error_class: u32,
    pub pre_effect_ok: u32,
    pub ub_check: u32,
    pub steps: u64,
}

#[link(name = "dxmt9_ephyra_v2_validator")]
extern "C" {
    fn dxmt9_ephyra_v2_validator(bytes: *const u8, size: usize, version: u32,
                                record_count: u32, handle_count: u32) -> ResultCounters;
}

pub fn validate(bytes: &[u8], records: u32, handles: u32) -> ResultCounters {
    // Wire tables require 8-byte alignment; Vec<u8> does not promise that.
    let mut aligned = vec![0u64; bytes.len().div_ceil(8)];
    unsafe {
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), aligned.as_mut_ptr().cast(), bytes.len());
        dxmt9_ephyra_v2_validator(aligned.as_ptr().cast(), bytes.len(), 2, records, handles)
    }
}

pub fn put(bytes: &mut [u8], offset: usize, value: u32) {
    bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

/// Independent ABI construction from device_c.h: no production serializer oracle.
pub fn chunk(records: &[(u32, Vec<u8>, Vec<(u32, u32, u64)>)]) -> (Vec<u8>, u32, u32) {
    let count = records.len() as u32;
    let handles = records.iter().map(|r| r.2.len() as u32).sum::<u32>();
    let handle_offset = 48 + 32 * count as usize;
    let payload_offset = handle_offset + 16 * handles as usize;
    let mut bytes = vec![0u8; payload_offset];
    for (i, value) in [2, 48, 32, 16, 48, count, handle_offset as u32, handles,
                       payload_offset as u32, 0, 0, 0].iter().enumerate() {
        put(&mut bytes, i * 4, *value);
    }
    let mut first = 0u32;
    let mut payload = Vec::new();
    for (i, (opcode, body, entries)) in records.iter().enumerate() {
        let alignment = if *opcode == 21 { 8 } else { 4 };
        while payload.len() % alignment != 0 { payload.push(0); }
        for (j, value) in [*opcode, 0, payload.len() as u32, body.len() as u32,
                           first, entries.len() as u32, 0, 0].iter().enumerate() {
            put(&mut bytes, 48 + i * 32 + j * 4, *value);
        }
        for (kind, generation, id) in entries {
            let off = handle_offset + first as usize * 16;
            put(&mut bytes, off, *kind);
            put(&mut bytes, off + 4, *generation);
            bytes[off + 8..off + 16].copy_from_slice(&id.to_le_bytes());
            first += 1;
        }
        payload.extend_from_slice(body);
    }
    put(&mut bytes, 36, payload.len() as u32);
    bytes.extend(payload);
    (bytes, count, handles)
}

pub fn sparse(value: u32) -> Vec<u8> {
    // APPLY_STATE + one render-state section, one {state,value} element.
    let mut bytes = vec![0; 80];
    put(&mut bytes, 40, 1);
    put(&mut bytes, 44, 56);
    put(&mut bytes, 48, 72);
    put(&mut bytes, 56, 1 | (8 << 16));
    put(&mut bytes, 60, 1);
    put(&mut bytes, 64, 72);
    put(&mut bytes, 68, 8);
    put(&mut bytes, 72, 7);
    put(&mut bytes, 76, value);
    bytes
}
