//! llvm-mc 23.1.1 -triple=amdgcn -mcpu=bonaire -show-encoding.

use super::common::spirv_val;
use relift_gpu_amdgpu::gfx7::lower;

const VS: &[u32] = &[
    0x7e0202f2, 0x7e040280, 0x7d040081, 0x000802f3, 0x7d040082, 0x000a02f3, 0xf80008cf, 0x01020504,
    0xbf810000,
];
const PS: &[u32] = &[0x7e0202f2, 0x7e040280, 0xf800180f, 0x01020201, 0xbf810000];

#[test]
fn gfx7_two_per_lane_vcc_selections_and_red() {
    for (code, pixel) in [(VS, false), (PS, true)] {
        let shader = lower(code, pixel).unwrap();
        spirv_val(&shader);
        assert!(lower(code, !pixel).is_err());
        for n in 0..code.len() {
            assert!(lower(&code[..n], pixel).is_err());
        }
    }
    assert!(lower(&VS[3..], false).is_err());
    let mut bad = VS.to_vec();
    bad[2] = 0xbf820000;
    assert!(lower(&bad, false).is_err());
    bad[2] = 0x7e0c0280;
    assert!(lower(&bad, false).unwrap_err().contains("VCC"));
    for bit in [0, 4, 10, 11, 12, 13, 26] {
        let mut bad = PS.to_vec();
        bad[2] ^= 1 << bit;
        assert!(lower(&bad, true).is_err());
    }
}
