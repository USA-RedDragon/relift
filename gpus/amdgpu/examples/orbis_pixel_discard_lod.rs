use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};

const QUERY: &[u32] = &[
    0xbe8c047e, 0xbefe0a7e, 0x100400ff, 0x3e000000, 0x7e0602f0, 0xbefe040c, 0x7e0802f2, 0x7c2200ff,
    0x41840000, 0xbf880006, 0xf1800308, 0x00400802, 0xbf8c3f70, 0xf800180f, 0x04030908, 0xbf810000,
    0xf8001890, 0, 0xbf810000,
];

fn emit(name: &str, words: &[u32]) {
    println!("static const uint32_t {name}[] = {{");
    for row in words.chunks(8) {
        let row: Vec<_> = row.iter().map(|word| format!("0x{word:08x},")).collect();
        println!("    {}", row.join(" "));
    }
    println!("}};");
}

fn main() {
    let program = Isa::Ps5
        .decode_all(QUERY)
        .expect("decode discard LOD query");
    let mut options = Options::graphics(Stage::Pixel, 12, 1 << 8);
    options.wave64 = true;
    options.color_format = 9;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    let spv = Isa::Ps5
        .lower(&program, &options)
        .expect("lower discard LOD query");
    emit("DiscardLodCode", QUERY);
    emit("DiscardLod", &spv);
}
