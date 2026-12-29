use relift_gpu_amdgpu::lower::{Lower, Options, Stage, lower_ngg_parameters, lower_ngg_window};
use relift_gpu_amdgpu::{Decode, Isa};

const VS: &[u32] = &[
    0x9390ff03, 0x00080008, 0x8713ff03, 0x000000ff, 0x8f118c10, 0x887c1311, 0xbf800000, 0xbf900009,
    0x819210c0, 0x90fe12c1, 0xf8000941, 0, 0x819513c0, 0x90fe15c1, 0x340e0a84, 0xe0381000,
    0x80020a07, 0xe0381000, 0x80030e07, 0xbf8c0070, 0xf80008cf, 0x0d0c0b0a, 0xf800020f, 0x0d10100e,
    0xf800021f, 0x0f0f100f, 0xf800022f, 0x10101010, 0xf800023f, 0x11111111, 0xbf810000,
];

fn interp(code: &mut Vec<u32>, dst: u32, attr: u32) {
    let p1 = 0xc8000000 | (dst << 18) | (attr << 8);
    code.extend([p1, p1 | 0x10001]);
}

fn vop2(op: u32, dst: u32, a: u32, b: u32) -> u32 {
    (op << 25) | (dst << 17) | (b << 9) | 256 | a
}

fn main() {
    let mut ps = Vec::new();
    for (dst, attr) in [(2, 0), (3, 4), (4, 8), (5, 12), (6, 3), (12, 5)] {
        interp(&mut ps, dst, attr);
    }
    ps.extend([
        vop2(8, 7, 2, 3),
        0xd51f8004,
        0x00021902,
        vop2(8, 8, 4, 5),
        vop2(8, 9, 4, 2),
        vop2(47, 10, 7, 8),
        vop2(47, 11, 9, 6),
        0xf8001c0f,
        0x00000b0a,
        0xbf810000,
    ]);

    let isa = Isa::Ps5;
    let vs = isa.decode_all(VS).expect("decode NGG");
    let options = Options::graphics(Stage::Geometry, 8, 0);
    let (vertex, _) = lower_ngg_window(&vs, &options).expect("lower NGG");
    let (parameters, _) = lower_ngg_parameters(&vs, &options, None).expect("lower NGG parameters");
    let mut partial_vs = VS.to_vec();
    let export = partial_vs
        .iter_mut()
        .find(|w| **w == 0xf800021f)
        .expect("PARAM1 export");
    *export = 0xf8000213;
    let mut missing_vs = partial_vs.clone();
    *missing_vs
        .iter_mut()
        .find(|w| **w == 0xf8000213)
        .expect("PARAM1 XY export") = 0xf8000211;
    let decoded_partial = isa.decode_all(&partial_vs).expect("decode partial NGG");
    let (partial, _) =
        lower_ngg_parameters(&decoded_partial, &options, None).expect("lower partial NGG");
    let program = isa.decode_all(&ps).expect("decode pixel arithmetic");
    let mut options = Options::graphics(Stage::Pixel, 0, 2);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.dx10_clamp = Some(true);
    let pixel = isa
        .lower(&program, &options)
        .expect("lower pixel arithmetic");
    for (name, words) in [
        ("PixelArithmeticVs", VS),
        ("PixelArithmeticPs", &ps),
        ("PixelArithmeticVertex", &vertex),
        ("PixelArithmeticParameters", &parameters),
        ("PixelArithmeticPartialVs", &partial_vs),
        ("PixelArithmeticMissingVs", &missing_vs),
        ("PixelArithmeticPartial", &partial),
        ("PixelArithmeticFragment", &pixel),
    ] {
        println!("static const uint32_t {name}[] = {{");
        for row in words.chunks(8) {
            let row: Vec<_> = row.iter().map(|word| format!("0x{word:08x},")).collect();
            println!("    {}", row.join(" "));
        }
        println!("}};");
    }
}
