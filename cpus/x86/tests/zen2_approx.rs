use relift_cpu_x86::lift::{lift_bytes64, lift_bytes64_jaguar, lift_bytes64_zen2};
use relift_ir::Flow;

#[test]
fn zen2_lifts_reciprocal_scalar_and_vector_register_and_memory_forms() {
    for opcode in [0x52, 0x53] {
        for modrm in [0xc2, 0x02] {
            for code in [
                &[0x0f, opcode, modrm][..],
                &[0xf3, 0x0f, opcode, modrm],
                &[0xc5, 0xf8, opcode, modrm],
                &[0xc5, 0xfc, opcode, modrm],
                &[0xc5, 0xf2, opcode, modrm],
                &[0xc5, 0xf6, opcode, modrm],
            ] {
                let lifted = lift_bytes64_zen2(code, 0x1000)
                    .unwrap_or_else(|err| panic!("{code:02x?}: {err:?}"));
                assert_eq!(lifted.len as usize, code.len());
                assert_eq!(lifted.block.exit.flow, Flow::Jump, "{code:02x?}");
            }
        }
    }
}

#[test]
fn unmeasured_profiles_do_not_use_zen2_coefficients() {
    for code in [&[0x0f, 0x52, 0xc2][..], &[0xc5, 0xf8, 0x53, 0xc2]] {
        assert!(lift_bytes64(code, 0x1000).is_err());
        assert!(lift_bytes64_jaguar(code, 0x1000).is_err());
    }
}
