//! Emit the initializer for runtime/guests/orbis/tests/compute_spv.inc.
//! Redirect `cargo run -p relift-gpu-amdgpu --example orbis_compute` there.

use relift_gpu_amdgpu::lower::{Lower, Options};
use relift_gpu_amdgpu::{Decode, Isa};
use std::io::{self, Write};

fn main() -> io::Result<()> {
    let code = [0x7e08_0202, 0xdc70_8000, 0x0000_0400, 0xbf81_0000];
    let isa = Isa::Gfx10_3;
    let program = isa.decode_all(&code).expect("decode store kernel");
    let spv = isa
        .lower(&program, &Options::compute_one(3))
        .expect("lower store kernel");
    let mut out = io::stdout().lock();
    for row in spv.chunks(8) {
        for word in row {
            write!(out, "0x{word:08x},")?;
        }
        writeln!(out)?;
    }
    out.flush()
}
