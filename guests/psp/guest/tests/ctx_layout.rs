//! The runtime's Allegrex context holds every register slot of
//! relift-cpu-mips's allegrex profile: `RL_ALLEGREX_SLOTS` in
//! `relift/allegrex/abi.h` lists the profile's register file in slot order,
//! with the same names and widths, and each entry's context field is the
//! one the frontend emits for that slot. A slot added to the profile without
//! its context field fails here.

use relift_cpu_mips::allegrex::regs::regs;
use relift_ir::Reg;
use relift_psp::frontend::field;

fn slots() -> Vec<(String, String, u32)> {
    let h = include_str!("../../../../runtime/cpus/allegrex/include/relift/allegrex/abi.h");
    let start = h
        .find("#define RL_ALLEGREX_SLOTS(X)")
        .expect("the slot table");
    h[start..]
        .lines()
        .skip(1)
        .take_while(|l| l.trim_start().starts_with("X("))
        .map(|l| {
            let inner = l.trim().trim_end_matches('\\').trim();
            let inner = inner
                .strip_prefix("X(")
                .and_then(|x| x.strip_suffix(')'))
                .expect("an X(name, field, bits) entry");
            let parts: Vec<&str> = inner.split(',').map(str::trim).collect();
            assert_eq!(parts.len(), 3, "{l}");
            (
                parts[0].to_owned(),
                parts[1].to_owned(),
                parts[2].parse().expect("a width"),
            )
        })
        .collect()
}

#[test]
fn the_runtime_slot_table_is_the_profile_s_register_file() {
    let file = regs();
    let table = slots();
    assert_eq!(table.len(), file.len(), "slot count");
    for (i, (d, (name, fld, bits))) in file.decls().iter().zip(&table).enumerate() {
        assert_eq!(d.name, name, "slot {i}");
        assert_eq!(d.width.bits(), *bits, "slot {i} ({name}) width");
        assert_eq!(&field(Reg(i as u16)), fld, "slot {i} ({name}) field");
    }
}
