use relift_gpu_amdgpu::lower::{Options, Stage, lower_ps5_distance};
use relift_gpu_amdgpu::{Decode, Isa};

fn main() {
    let words = [
        0x7e0e02f2, 0x7e0802f3, 0x7e0a02f3, 0x7e0c02ff, 0x40400000, 0x7d840081, 0x02080cf3,
        0x7d840082, 0x020a0cf3, 0xf80008cf, 0x07030504, 0xf800020f, 0x07030307, 0xf800021f,
        0x03030303, 0xbf810000,
    ];
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let mut o = Options::graphics(Stage::Vertex, 0, 0);
    o.float_mode = 0xc0;
    for (name, reg, cull) in [
        ("ClipX", 4, false),
        ("CullX", 4, true),
        ("CullNegative", 8, true),
    ] {
        let mut program = p.clone();
        if reg == 8 {
            program.insert(8, Isa::Ps5.decode(&[0x7e1002f3]).unwrap());
        }
        let spv = lower_ps5_distance(&program, &o, reg, cull).unwrap();
        println!("static const uint32_t {name}[] = {{");
        for row in spv.chunks(8) {
            print!("    ");
            for word in row {
                print!("0x{word:08x},");
            }
            println!();
        }
        println!("}};");
    }
}
