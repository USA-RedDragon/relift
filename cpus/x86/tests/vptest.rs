use relift_cpu_x86::lift::{FAULT_BASE, lift_bytes, lift_bytes64_zen2};
use relift_ir::Flow;

#[test]
fn vptest_lifts_both_vector_widths_and_all_modrm_modes() {
    for vex in [0x79, 0xf9, 0x7d, 0xfd] {
        for (modrm, len) in [(0xc1, 5), (0x00, 5), (0x40, 6), (0x80, 9)] {
            let bytes = [0xc4, 0xe2, vex, 0x17, modrm, 0x20, 0, 0, 0];
            let code = &bytes[..len];
            for lifted in [lift_bytes(code, 0x1000), lift_bytes64_zen2(code, 0x1000)] {
                let lifted = lifted.unwrap_or_else(|e| panic!("VPTEST {code:02x?}: {e:?}"));
                assert_eq!(lifted.len as usize, len);
                assert_eq!(lifted.block.exit.flow, Flow::Jump);
            }
        }
    }
}

#[test]
fn vptest_rejects_wrong_mandatory_prefix_and_vvvv() {
    for vex in [0x39, 0x3d, 0x71, 0x75, 0x78, 0x7c] {
        let code = [0xc4, 0xe2, vex, 0x17, 0xc1];
        for lifted in [lift_bytes(&code, 0x1000), lift_bytes64_zen2(&code, 0x1000)] {
            assert_eq!(
                lifted.expect("#UD block").block.exit.flow,
                Flow::Trap(FAULT_BASE + 6),
                "VEX {vex:02x}"
            );
        }
    }
}
