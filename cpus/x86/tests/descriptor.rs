//! `SGDT m` and `SIDT m` in 64-bit mode, which the Sail model's 0F 01 group
//! has no template for: libsystem_malloc on the x86_64 Mac reads its CPU
//! number from SIDT's limit (`sidt [rsp - 0x10]`, 0f 01 4c 24 f0). Each
//! lifts to the [`DESC`] intrinsic of its register and two stores (the
//! limit, then the base two bytes on), after the canonical check of the
//! operand.

use relift_cpu_x86::lift::{DESC, FAULT_BASE, lift_bytes64};
use relift_ir::{Op, Width};

#[test]
fn sidt_and_sgdt_store_the_descriptor_register_after_the_canonical_check() {
    for (code, len, which) in [
        (&[0x0f, 0x01, 0x4c, 0x24, 0xf0][..], 5, 1u128),
        (&[0x0f, 0x01, 0x07][..], 3, 0),
        (&[0x0f, 0x01, 0x0d, 0x10, 0x00, 0x00, 0x00][..], 7, 1),
    ] {
        let l = lift_bytes64(code, 0x7ff8_02c5_3ea7).expect("lifts");
        let b = &l.block;
        assert_eq!(l.len, len, "{code:02x?}");
        let calls: Vec<_> = b
            .insts
            .iter()
            .filter_map(|i| match &i.op {
                Op::Intrinsic(c) if c.name == DESC => Some(c.args[0]),
                _ => None,
            })
            .collect();
        assert_eq!(calls.len(), 1, "{code:02x?}: one {DESC}");
        let arg = b.insts[calls[0].index()].op.clone();
        assert!(
            matches!(arg, Op::Const(v) if v.get() == which),
            "{code:02x?}: {DESC} of register {which}, got {arg:?}"
        );
        let stores: Vec<Option<Width>> = b
            .insts
            .iter()
            .filter_map(|i| match i.op {
                Op::Store { value, .. } => Some(b.width_of(value)),
                _ => None,
            })
            .collect();
        assert_eq!(stores, [Some(Width::W16), Some(Width::W64)], "{code:02x?}");
        // #SS (12) through rsp or rbp, #GP (13) otherwise.
        let guard = b.insts.iter().position(
            |i| matches!(i.op, Op::Guard(_, c) if c == FAULT_BASE + 12 || c == FAULT_BASE + 13),
        );
        let first_store = b
            .insts
            .iter()
            .position(|i| matches!(i.op, Op::Store { .. }));
        assert!(
            guard.is_some() && guard < first_store,
            "{code:02x?}: the canonical check before the stores"
        );
    }
}

#[test]
fn the_register_forms_of_0f01_are_not_descriptor_stores() {
    // 0f 01 c1 is VMCALL, 0f 01 d0 XGETBV: register forms, never SGDT or SIDT.
    for code in [&[0x0f, 0x01, 0xc1][..], &[0x0f, 0x01, 0xd0]] {
        if let Ok(l) = lift_bytes64(code, 0x1000) {
            assert!(
                !l.block
                    .insts
                    .iter()
                    .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == DESC)),
                "{code:02x?}"
            );
        }
    }
}
