use relift_cpu_x86::lift::{FAULT_BASE, lift_bytes64};
use relift_ir::Flow;

#[test]
fn vcvtps2ph_lifts_both_vector_widths_to_register_and_memory() {
    for vex in [0x79, 0x7d] {
        for modrm in [0xc1, 0x00] {
            let code = [0xc4, 0xe3, vex, 0x1d, modrm, 0x00];
            let lifted = lift_bytes64(&code, 0x1000).expect("VCVTPS2PH");
            assert_eq!(lifted.len as usize, code.len());
        }
    }
}

#[test]
fn vcvtps2ph_rejects_wrong_mandatory_prefix_w_and_vvvv() {
    for vex in [0x78, 0xf9, 0x71] {
        let lifted = lift_bytes64(&[0xc4, 0xe3, vex, 0x1d, 0xc1, 0], 0x1000).expect("#UD block");
        assert_eq!(
            lifted.block.exit.flow,
            Flow::Trap(FAULT_BASE + 6),
            "VEX {vex:02x}"
        );
    }
}
