//! Emit the two bitwise gfx1030 stages for an oversized triangle and a
//! constant USER_SGPR colour. Vertex IDs 0, 1, 2 give (-1,-1), (3,-1),
//! (-1,3) by XORing -1.0 with a masked 0xffc00000.

use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};
use std::io::{self, Write};

const VS: &[u32] = &[
    0x36020081, 0x2c040081, 0x4c020280, 0x4c040480, 0x360202ff, 0xffc00000, 0x360404ff, 0xffc00000,
    0x3a0202f3, 0x3a0404f3, 0x7e060280, 0x7e0802f2, 0xf80008cf, 0x04030201, 0xbf810000,
];
const PS: &[u32] = &[
    0x7e000200, 0x7e020201, 0x7e040202, 0x7e060203, 0xf800180f, 0x03020100, 0xbf810000,
];

fn main() -> io::Result<()> {
    let isa = Isa::Gfx10_3;
    let mut out = io::stdout().lock();
    for (stage, code, users) in [(Stage::Vertex, VS, 0), (Stage::Pixel, PS, 4)] {
        let program = isa.decode_all(code).expect("decode triangle stage");
        let spv = isa
            .lower(&program, &Options::graphics(stage, users, 0))
            .expect("lower triangle stage");
        writeln!(out, "static const uint32_t {stage:?}[] = {{")?;
        for row in spv.chunks(8) {
            for word in row {
                write!(out, "0x{word:08x},")?;
            }
            writeln!(out)?;
        }
        writeln!(out, "}};")?;
    }
    out.flush()
}
