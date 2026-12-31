use relift_gpu_amdgpu::lower::fast_body::SlotKey;
use relift_orbis_stage::fast_aot::geometry::unit::UnitPin;
use std::fmt::Write;

#[cfg(test)]
#[path = "tests.rs"]
mod tests;
#[cfg(test)]
#[path = "unit_chain.rs"]
mod unit_chain;
#[cfg(test)]
#[path = "unit_many.rs"]
mod unit_many;
#[cfg(test)]
#[path = "unit_store_link.rs"]
mod unit_store_link;
#[cfg(test)]
#[path = "unitparam.rs"]
mod unitparam;

const USERS: [u8; 9] = [0, 1, 2, 4, 5, 6, 7, 8, 9];
const SLOTS: SlotKey = SlotKey {
    declared: [3, 1],
    reserved: [3, 1],
};

/// The authored single-phase slot-budget program, with one trailing word
/// outside the reachable span. The SH table ends at the last header byte.
fn input() -> (Vec<u8>, Vec<u8>) {
    let code: Vec<_> = [
        0xbf850002, 0x887c0802, 0xbf900009, 0xbefe0309, 0xf8000941, 7, 0xbf8cff0f, 0xbefe0400,
        0xf80008cf, 0x03020100, 0xbf810000, 0x12345678,
    ]
    .into_iter()
    .flat_map(u32::to_le_bytes)
    .collect();
    let mut h = vec![0; 96];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    h[8] = 136;
    h[24] = 72;
    h[32] = 188;
    h[40] = 160;
    h[64] = 252;
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    h[88] = 20;
    h[90..93].copy_from_slice(&[2, 6, 4]);
    for word in [
        0x1b1u32, 128, 0x1c3, 4, 0x207, 0, 0x1c2, 1, 0x2d3, 1, 0x2e4, 0,
    ] {
        h.extend(word.to_le_bytes());
    }
    h.resize(220, 0);
    for word in [0xc8u32, 0, 0xc9, 0, 0x8a, 0x002c0007, 0x8b, 18] {
        h.extend(word.to_le_bytes());
    }
    (h, code)
}

/// Guarded XYZ followed by the same triangle. s4:s5 points at exactly the
/// four loaded descriptor words; v5 is zero only on lane zero.
fn store_input() -> (Vec<u8>, Vec<u8>) {
    let (mut h, code) = input();
    let mut body: Vec<_> = [
        0xbefe04c1, 0xf4080402, 0xfa000000, 0xbf8cc07f, 0x7da40a80, 0xbf880006, 0x7e200206,
        0x7e220207, 0x7e240208, 0x7e260209, 0xe07c2000, 0x80041110,
    ]
    .into_iter()
    .flat_map(u32::to_le_bytes)
    .collect();
    body.extend(code);
    h[68..72].copy_from_slice(&(body.len() as u32).to_le_bytes());
    (h, body)
}

pub(super) fn generate(store: bool) -> Result<String, String> {
    let mut out = String::new();
    for name in ["build", "offer"] {
        let (prefix, adapter, row) = if store {
            let (h, code) = store_input();
            (
                "store",
                3,
                UnitPin::store_fixture(&h, &code, &USERS, SLOTS)?,
            )
        } else {
            let (h, code) = input();
            (
                "unit",
                1,
                UnitPin::compile(&h, &code, &USERS, SLOTS)?.record().clone(),
            )
        };
        let r = &row.geometry;
        writeln!(out, "static const rl_fast_unit_pin {prefix}_{name} = {{ .adapter = {adapter}, .contract = {}, .groups = {}, .start_valid = {},", row.contract, r.groups, r.start_valid).unwrap();
        out.push_str(".slots = {\n");
        for key in row.slots {
            let [dv, dp] = key.declared;
            let [rv, rp] = key.reserved;
            writeln!(
                out,
                "{{ .declared = {{ {dv}, {dp} }}, .reserved = {{ {rv}, {rp} }} }},"
            )
            .unwrap();
        }
        out.push_str("},\n");
        super::candidate::payload(&mut out, r)?;
        out.push_str(";\n");
    }
    Ok(out)
}
