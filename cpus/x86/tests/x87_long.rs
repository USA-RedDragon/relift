//! The x87 forms with 80-bit memory operands lift in 64-bit mode: their
//! accesses are split into pieces whose offsets take the address width.

use relift_guest::Frontend;

#[test]
fn eighty_bit_loads_and_stores_lift_in_long_mode() {
    let forms: [&[u8]; 9] = [
        &[0xDB, 0x28],
        &[0xDB, 0x2D, 0, 0, 0, 0],
        &[0xDB, 0x38],
        &[0xDB, 0x3C, 0x24],
        &[0xDF, 0x30],
        &[0xDF, 0x28],
        &[0xDF, 0x7D, 0xC8],
        &[0xDD, 0x5D, 0xF0],
        &[0xDB, 0x5D, 0x4C],
    ];
    for code in forms {
        let b = relift_cpu_x86::X64
            .lift(code, 0x1_4000_1000)
            .expect("lifts");
        assert_eq!(b.len as usize, code.len(), "{code:02x?}");
    }
}
