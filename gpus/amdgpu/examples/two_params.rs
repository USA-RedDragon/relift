use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};

fn main() {
    let words = [
        0xbefc0304, 0xc80a0002, 0xc80e0702, 0xf800180f, 0x02020302, 0xbf810000,
    ];
    let p = Isa::Ps5.decode_all(&words).unwrap();
    let mut o = Options::graphics(Stage::Pixel, 4, 0);
    o.flat_param0 = true;
    o.color_format = 9;
    o.float_mode = 0xf0;
    let spv = Isa::Ps5.lower(&p, &o).unwrap();
    for (name, code) in [("PairCode", &words[..]), ("PairPixel", &spv[..])] {
        println!("static const uint32_t {name}[] = {{");
        for row in code.chunks(8) {
            print!("    ");
            for word in row {
                print!("0x{word:08x},");
            }
            println!();
        }
        println!("}};");
    }
}
