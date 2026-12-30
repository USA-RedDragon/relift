//! Paired VOP3 interpolation with a distinct SRC2 and a shared packed destination.

use relift_gpu_amdgpu::lower::{Options, Stage, lower_pixel_snapshot};
use relift_gpu_amdgpu::{Decode, Isa};

#[test]
fn packed_parameter_center_module() {
    let words = [
        0xbefc0300, 0xf4080401, 0xfa000000, 0xbf8cc07f, 0xd7420002, 0x00020002, 0xd75a0003,
        0x040a0202, 0xd7420004, 0x00020102, 0xd75a4003, 0x04120302, 0xf800180f, 0x01000302,
        0xbf810000,
    ];
    let program = Isa::Ps5.decode_all(&words).unwrap();
    let mut o = Options::graphics(Stage::Pixel, 0, 2);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.dx10_clamp = Some(true);
    o.color_format = 9;
    let spv = lower_pixel_snapshot(&program, &o).unwrap();
    assert_eq!(spv[0], 0x07230203);
    for (k, bit) in [(4, 1 << 11), (5, 1 << 9), (6, 1 << 15), (7, 1 << 29)] {
        let mut bad = words;
        bad[k] ^= bit;
        let p = Isa::Ps5.decode_all(&bad).unwrap();
        assert!(lower_pixel_snapshot(&p, &o).is_err());
    }
    o.dx10_clamp = Some(false);
    assert!(lower_pixel_snapshot(&program, &o).is_err());
}
