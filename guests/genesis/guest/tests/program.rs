use relift_genesis::{lift, lift_z80_uploads};
use relift_genesis_analyze::synth::Cart;

#[test]
fn z80_upload_without_proven_reset_emits_no_unit() {
    assert!(lift_z80_uploads([], [0; 32]).unwrap().is_none());
    let mut bytes = [0; 0x2000];
    let mut mask = [false; 0x2000];
    bytes[0x38] = 0x76;
    mask[0x38] = true;
    assert!(
        lift_z80_uploads([(&bytes[..], &mask[..])], [0; 32])
            .unwrap()
            .is_none()
    );
}

#[test]
fn z80_uploads_with_different_reset_opcodes_have_a_named_default_stop() {
    let mut halt = [0; 0x2000];
    let mut spin = [0; 0x2000];
    let mut mask = [false; 0x2000];
    halt[0] = 0x76;
    spin[..2].copy_from_slice(&[0x18, 0xfe]);
    mask[..2].fill(true);
    let unit = lift_z80_uploads([(&halt[..], &mask[..]), (&spin[..], &mask[..])], [0; 32])
        .unwrap()
        .unwrap();
    let source = unit
        .output
        .files
        .iter()
        .map(|file| file.text.as_str())
        .collect::<String>();
    assert!(source.contains("md_z80_opcode_word(c, 0)"));
    assert!(source.contains("md_z80_opcode_miss(0)"));
}

#[test]
fn z80_upload_replacement_keeps_both_versions_at_reset() {
    let mut first = [0; 0x2000];
    let mut second = [0; 0x2000];
    let mut mask = [false; 0x2000];
    first[..3].copy_from_slice(&[0x3E, 0x42, 0x76]);
    second[..3].copy_from_slice(&[0x06, 0x55, 0x76]);
    mask[..3].fill(true);
    let unit = lift_z80_uploads([(&first[..], &mask[..]), (&second[..], &mask[..])], [0; 32])
        .unwrap()
        .unwrap();
    assert_eq!(unit.output.undefined, 0);
    let source = unit
        .output
        .files
        .iter()
        .map(|file| file.text.as_str())
        .collect::<String>();
    assert!(source.contains("md_z80_opcode_word(c, 0)"));
}

#[test]
fn z80_lone_index_prefix_guards_the_lookahead_byte() {
    for index in [0xDD, 0xFD] {
        let mut lone = [0; 0x2000];
        let mut indexed = [0; 0x2000];
        let mut mask = [false; 0x2000];
        lone[..5].copy_from_slice(&[index, 0xED, 0x44, 0x76, 0]);
        indexed[..5].copy_from_slice(&[index, 0x21, 0xFF, 0x1F, 0x76]);
        mask[..5].fill(true);
        let unit = lift_z80_uploads([(&lone[..], &mask[..]), (&indexed[..], &mask[..])], [0; 32])
            .expect("lone and indexed prefix guards do not overlap")
            .unwrap();
        let source = unit
            .output
            .files
            .iter()
            .map(|file| file.text.as_str())
            .collect::<String>();
        assert!(source.contains(&format!(
            "(z80_op & UINT32_C(0xffff)) == UINT32_C(0xed{index:02x})"
        )));
        assert!(source.contains(&format!(
            "(z80_op & UINT32_C(0xffff)) == UINT32_C(0x21{index:02x})"
        )));
        assert!(source.contains("md_z80_opcode_miss(0)"));
    }
}

#[test]
fn emits_both_buses_from_a_driver_upload() {
    let mut cart = Cart::new();
    cart.vector(1, 0x400).words(
        0x400,
        &[
            0x33FC, 0x0100, 0x00A1, 0x1100, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x41F9, 0x0000, 0x5000,
            0x43F9, 0x00A0, 0x0000, 0x303C, 0x0005, 0x12D8, 0x51C8, 0xFFFC, 0x33FC, 0x0000, 0x00A1,
            0x1200, 0x33FC, 0x0100, 0x00A1, 0x1200, 0x33FC, 0x0000, 0x00A1, 0x1100, 0x4E72, 0x2700,
        ],
    );
    cart.raw(0x5000, &[0x3e, 0x23, 0x32, 0x00, 0x40, 0x76]);
    let lifted = lift(&cart.bytes).unwrap();
    for cpu in ["main", "z80"] {
        let unit = lifted.units.iter().find(|u| u.dir == cpu).unwrap();
        assert!(unit.instructions >= 3);
        assert_eq!(unit.output.undefined, 0);
        let source = unit
            .output
            .files
            .iter()
            .map(|f| f.text.as_str())
            .collect::<String>();
        assert!(source.contains(&format!("md_{cpu}_write(")));
        assert!(source.contains(&format!("md_{cpu}_read(")));
        let has = |pc| {
            unit.output
                .files
                .iter()
                .flat_map(|f| &f.fns)
                .any(|f| f.0 == pc)
        };
        if cpu == "main" {
            assert!(has(0x400));
            assert!(has(relift_cpu_m68k::entry(0)));
            assert!(has(relift_cpu_m68k::autovector(6)));
        } else {
            assert!(has(0) && has(2) && has(5));
            assert!(has(relift_cpu_z80::Entry::Im1.addr()));
            assert!(source.contains("md_z80_check("));
            assert!(!source.contains("md_z80_opcode_word("));
        }
        assert!(lifted.program_c.contains(&format!("config->{cpu}_units")));
    }
}

#[test]
fn exception_guards_fit_in_the_cpu_dispatch_table() {
    use relift_cpu_m68k::HALT;
    use std::collections::BTreeMap;

    let output = relift_genesis::m68k::emit(
        &BTreeMap::from([(0x200, vec![0x4a, 0xfc])]),
        "sub",
        &["sub.h"],
        ("sub_read", "sub_write"),
        [0; 32],
    )
    .unwrap();
    let mut sites: Vec<_> = output
        .files
        .iter()
        .flat_map(|file| &file.fns)
        .map(|f| f.0)
        .filter(|pc| *pc > HALT)
        .collect();
    sites.sort_unstable();
    assert!(!sites.is_empty());
    for (i, pc) in sites.iter().enumerate() {
        assert_eq!(*pc, HALT + 1 + i as u64);
    }
    let source = output
        .files
        .iter()
        .map(|f| f.text.as_str())
        .collect::<String>();
    assert!(source.contains("rl_m68k_take"));
    assert!(!source.contains("rl_m68k_retake("));
}

#[test]
fn refuses_a_missing_reset_entry() {
    let mut cart = Cart::new();
    cart.vector(1, 0x10000);
    assert!(lift(&cart.bytes).unwrap_err().contains("reset"));
}
